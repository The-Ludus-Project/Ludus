#include "internal/bank.h"
#include "internal/controller.h"
#include "internal/timeline.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/limits.h>

// Thanks to The MIDI Association, Summary of MIDI 1.0 Messages, Table 1,
// https://midi.org/summary-of-midi-1-0-messages and MIDI 1.0 Control Change
// Messages, https://midi.org/midi-1-0-control-change-messages for controller meanings.
// Voice, tuning and rounding policy belongs to Ludus (docs/architecture/midi.md).
namespace ludus::audio::midi
{
namespace
{
using namespace internal;
using foundation::int64;
using foundation::StaticArray;
using Bytes = foundation::Array<uint8>;
constexpr uint32 CENTER = 64;
constexpr int32 BEND_CENTER = 8192;
constexpr int32 STEPS_PER_SEMITONE = BEND_CENTER / 2;
constexpr int32 OCTAVE = 12;
constexpr uint32 PHASE_BITS = 24;
constexpr uint64 UNIT = uint64{1} << PHASE_BITS;
constexpr uint32 BANK_RADIX = MAX_DATA + 1;
constexpr uint32 LEVEL = 65536;
constexpr uint32 MAX_BLOCK = COLD_DECODE_UNIT_FRAMES;
constexpr Diagnostic CANCELLED{Status::Cancelled, {}, "Render cancelled. Retry to prepare this score."};
static_assert(BROWSER_ENCODED_CAP_BYTES <= ludus::content::MAX_SAVE_BYTES);

// Q24 round(2^(i/12) * 2^24), with an endpoint for fractional pitch bend.
constexpr StaticArray<uint64, OCTAVE + 1> RATIOS{{16777216,
                                                  17774841,
                                                  18831788,
                                                  19951585,
                                                  21137968,
                                                  22394897,
                                                  23726566,
                                                  25137421,
                                                  26632170,
                                                  28215802,
                                                  29893600,
                                                  31671166,
                                                  33554432}};

uint64 GetStep(const Patch& patch, uint8 key, int32 bend) noexcept
{
    if (patch.IsDrum == true)
    {
        return UNIT;
    }
    // Offset into a positive octave domain even for key 0, root 127 and full downward bend.
    constexpr int32 BIAS = 11;
    const int32 pitch = (BIAS * OCTAVE + key - patch.Root) * STEPS_PER_SEMITONE + bend - BEND_CENTER;
    const int32 semitone = pitch / STEPS_PER_SEMITONE;
    const usize index = static_cast<usize>(semitone % OCTAVE);
    const uint64 fraction = static_cast<uint64>(pitch % STEPS_PER_SEMITONE);
    const uint64 ratio = RATIOS[index] + (RATIOS[index + 1] - RATIOS[index]) * fraction / STEPS_PER_SEMITONE;
    return (ratio << (semitone / OCTAVE)) >> BIAS;
}

struct Key final
{
    // Retain key ordering even when a non-looping sample ends before its note-off.
    uint32 Pressed = 0;
    uint32 Released = 0;
};

struct Channel final
{
    StaticArray<Key, BANK_RADIX> Keys{};
    uint32 PendingBank = 0;
    uint16 BankNumber = 0;
    uint8 Program = 0;
    uint32 Volume = MAX_DATA;
    uint32 Expression = MAX_DATA;
    uint32 Pan = CENTER;
    int32 Bend = BEND_CENTER;
    bool HasPedal = false;
};

enum class Stage : uint8
{
    Held,
    Sustained,
    Releasing,
    Ended
};

struct Voice final
{
    usize PatchIndex = 0;
    uint32 Press = 0;
    uint8 ChannelIndex = 0;
    uint8 Note = 0;
    uint32 Velocity = 0;
    uint64 Phase = 0;
    uint64 Step = 0;
    uint32 AttackAge = 0;
    uint32 Remaining = 0;
    Stage State = Stage::Held;
};

struct Mixer final
{
    const Bank& Instruments;
    StaticArray<Channel, CHANNEL_COUNT> Channels{};
    StaticArray<Voice, MAX_VOICES> Voices{};
    usize Count = 0;
};

void Release(Voice& inoutVoice, const Patch& patch, bool hasPedal) noexcept
{
    if (patch.IsDrum == true || inoutVoice.State == Stage::Releasing)
    {
        return;
    }
    inoutVoice.Remaining = patch.Release;
    inoutVoice.State = hasPedal == true ? Stage::Sustained : (patch.Release == 0 ? Stage::Ended : Stage::Releasing);
}

void Compact(Mixer& inoutMixer) noexcept
{
    usize count = 0;
    for (usize i = 0; i < inoutMixer.Count; ++i)
    {
        if (inoutMixer.Voices[i].State != Stage::Ended)
        {
            if (count != i)
            {
                inoutMixer.Voices[count] = inoutMixer.Voices[i];
            }
            ++count;
        }
    }
    inoutMixer.Count = count;
}

void Control(Mixer& inoutMixer, const Event& event) noexcept
{
    Channel& channel = inoutMixer.Channels[event.Channel];
    const Controller control = static_cast<Controller>(event.Number);
    const uint32 value = event.Value;
    switch (control)
    {
        case Controller::BankHigh:
            channel.PendingBank = value * BANK_RADIX + channel.PendingBank % BANK_RADIX;
            return;
        case Controller::BankLow:
            channel.PendingBank = channel.PendingBank / BANK_RADIX * BANK_RADIX + value;
            return;
        case Controller::Volume:
            channel.Volume = value;
            return;
        case Controller::Expression:
            channel.Expression = value;
            return;
        case Controller::Pan:
            channel.Pan = value;
            return;
        case Controller::Sustain:
            channel.HasPedal = value >= CENTER;
            if (channel.HasPedal == true)
            {
                return;
            }
            break;
        case Controller::ReleaseAll:
        case Controller::Silence:
            for (Key& key : channel.Keys)
            {
                key.Released = key.Pressed;
            }
            break;
    }
    for (usize i = 0; i < inoutMixer.Count; ++i)
    {
        Voice& voice = inoutMixer.Voices[i];
        if (voice.ChannelIndex != event.Channel)
        {
            continue;
        }
        if (control == Controller::Silence)
        {
            voice.State = Stage::Ended;
        }
        else if (control == Controller::ReleaseAll || voice.State == Stage::Sustained)
        {
            Release(voice, inoutMixer.Instruments.Patches[voice.PatchIndex], channel.HasPedal);
        }
    }
    Compact(inoutMixer);
}

Diagnostic Attack(Mixer& inoutMixer, const Event& event, RenderReport& inoutReport) noexcept
{
    Channel& channel = inoutMixer.Channels[event.Channel];
    const uint8 displayChannel = event.Channel + 1;
    const bool isDrum = displayChannel == PERCUSSION_CHANNEL;
    const uint8 number = isDrum == true ? event.Number : channel.Program;
    const foundation::Array<Patch>& patches = inoutMixer.Instruments.Patches;
    usize selected = patches.GetSize();
    for (usize i = 0; i < patches.GetSize(); ++i)
    {
        const Patch& patch = patches[i];
        if (patch.IsDrum == isDrum && patch.Number == number && patch.Bank == channel.BankNumber)
        {
            if (patch.Channel == displayChannel)
            {
                selected = i;
                break;
            }
            if (patch.Channel == 0)
            {
                selected = i;
            }
        }
    }
    if (selected == patches.GetSize())
    {
        inoutReport.Channel = displayChannel;
        inoutReport.BankNumber = channel.BankNumber;
        inoutReport.Number = number;
        return {Status::Unsupported,
                event.Source,
                "Missing instrument. Map this bank and program or drum key, or choose another bank."};
    }
    if (inoutMixer.Count == MAX_VOICES)
    {
        return {Status::Limit,
                event.Source,
                "Reduce overlapping notes or shorten patch releases.",
                MAX_VOICES + 1,
                MAX_VOICES};
    }
    inoutMixer.Voices[inoutMixer.Count++] = Voice
    {
        .PatchIndex = selected,
        .Press = ++channel.Keys[event.Number].Pressed,
        .ChannelIndex = event.Channel,
        .Note = event.Number,
        .Velocity = event.Value,
        .Step = GetStep(patches[selected], event.Number, channel.Bend),
    };
    return {};
}

Diagnostic Dispatch(Mixer& inoutMixer, const Event& event, RenderReport& inoutReport) noexcept
{
    if (event.Channel >= CHANNEL_COUNT || event.Number > MAX_DATA ||
        (event.Type == Kind::PitchBend && event.Value >= 2 * BEND_CENTER) ||
        ((event.Type == Kind::NoteOn || event.Type == Kind::Control || event.Type == Kind::Program) &&
         event.Value > MAX_DATA))
    {
        return {Status::Malformed, event.Source, "Invalid channel or data byte. Read the score again."};
    }
    Channel& channel = inoutMixer.Channels[event.Channel];
    switch (event.Type)
    {
        case Kind::NoteOn:
            return Attack(inoutMixer, event, inoutReport);
        case Kind::NoteOff: {
            Key& key = channel.Keys[event.Number];
            if (key.Released == key.Pressed)
            {
                ++inoutReport.UnmatchedReleases;
                break;
            }
            ++key.Released;
            for (usize i = 0; i < inoutMixer.Count; ++i)
            {
                Voice& voice = inoutMixer.Voices[i];
                if (voice.ChannelIndex == event.Channel && voice.Note == event.Number && voice.Press == key.Released)
                {
                    Release(voice, inoutMixer.Instruments.Patches[voice.PatchIndex], channel.HasPedal);
                    Compact(inoutMixer);
                    break;
                }
            }
            break;
        }
        case Kind::Control:
            Control(inoutMixer, event);
            break;
        case Kind::Program:
            channel.Program = static_cast<uint8>(event.Value);
            channel.BankNumber = static_cast<uint16>(channel.PendingBank);
            break;
        case Kind::PitchBend:
            channel.Bend = static_cast<int32>(event.Value);
            for (usize i = 0; i < inoutMixer.Count; ++i)
            {
                Voice& voice = inoutMixer.Voices[i];
                if (voice.ChannelIndex == event.Channel)
                {
                    voice.Step = GetStep(inoutMixer.Instruments.Patches[voice.PatchIndex], voice.Note, channel.Bend);
                }
            }
            break;
        default:
            break;
    }
    return {};
}

int64 Advance(Voice& inoutVoice, const Patch& patch, const Channel& channel) noexcept
{
    const usize index = static_cast<usize>(inoutVoice.Phase >> PHASE_BITS);
    const usize end = patch.End == 0 ? patch.Pcm.GetSize() : patch.End;
    const usize next = index + 1 < end ? index + 1 : (patch.End == 0 ? index : patch.Begin);
    const int64 fraction = static_cast<int64>(inoutVoice.Phase % UNIT);
    const int64 sample = patch.Pcm[index] * (static_cast<int64>(UNIT) - fraction) + patch.Pcm[next] * fraction;

    // Q16 level. Products fit in 64 bits even at full scale and maximum polyphony.
    constexpr uint64 FULL_CONTROL = uint64{MAX_DATA} * MAX_DATA * MAX_DATA * UNITY_GAIN;
    uint64 gain = uint64{LEVEL} * inoutVoice.Velocity * channel.Volume * channel.Expression * patch.Gain / FULL_CONTROL;
    if (inoutVoice.AttackAge < patch.Attack)
    {
        // A short note releases from its current level, even during the attack.
        if (inoutVoice.State != Stage::Releasing || inoutVoice.AttackAge == 0)
        {
            ++inoutVoice.AttackAge;
        }
        gain = gain * inoutVoice.AttackAge / patch.Attack;
    }
    if (inoutVoice.State == Stage::Releasing)
    {
        gain = gain * inoutVoice.Remaining / patch.Release;
        if (--inoutVoice.Remaining == 0)
        {
            inoutVoice.State = Stage::Ended;
        }
    }
    inoutVoice.Phase += inoutVoice.Step;
    if (inoutVoice.Phase >= end * UNIT)
    {
        if (patch.End == 0)
        {
            inoutVoice.State = Stage::Ended;
        }
        else
        {
            inoutVoice.Phase = patch.Begin * UNIT + (inoutVoice.Phase - end * UNIT) % ((end - patch.Begin) * UNIT);
        }
    }
    return sample * static_cast<int64>(gain) / static_cast<int64>(UNIT);
}

void WriteSample(int64 level, RenderReport& inoutReport, Bytes& inoutWav) noexcept
{
    constexpr int64 SCALE = int64{LEVEL} * UNITY_GAIN;
    const int64 magnitude = level < 0 ? -level : level;
    const uint32 rounded = static_cast<uint32>((magnitude + SCALE / 2) / SCALE);
    if (rounded > inoutReport.Peak)
    {
        inoutReport.Peak = rounded;
    }
    if (rounded >= PCM_SCALE && (rounded > PCM_SCALE || level > 0))
    {
        inoutReport.Error = {Status::Limit,
                             {},
                             "Mix clips. Lower master gain to the suggested value or reduce patch levels."};
    }
    const uint16 bits = static_cast<uint16>(level < 0 ? -static_cast<int32>(rounded) : static_cast<int32>(rounded));
    constexpr uint32 BYTE_BITS = 8;
    inoutWav.Add(static_cast<uint8>(bits));
    inoutWav.Add(static_cast<uint8>(bits >> BYTE_BITS));
}

void MixFrame(Mixer& inoutMixer, uint32 gain, RenderReport& inoutReport, Bytes& inoutWav) noexcept
{
    int64 left = 0;
    int64 right = 0;
    bool hasEnded = false;
    for (usize i = 0; i < inoutMixer.Count; ++i)
    {
        Voice& voice = inoutMixer.Voices[i];
        const Channel& channel = inoutMixer.Channels[voice.ChannelIndex];
        const int64 sample = Advance(voice, inoutMixer.Instruments.Patches[voice.PatchIndex], channel);
        left += channel.Pan <= CENTER ? sample : sample * (MAX_DATA - channel.Pan) / (MAX_DATA - CENTER);
        right += channel.Pan >= CENTER ? sample : sample * channel.Pan / CENTER;
        hasEnded = hasEnded == true || voice.State == Stage::Ended;
    }
    if (hasEnded == true)
    {
        Compact(inoutMixer);
    }
    WriteSample(left * gain, inoutReport, inoutWav);
    WriteSample(right * gain, inoutReport, inoutWav);
    ++inoutReport.Frames;
}

bool HasCarry(const Mixer& mixer) noexcept
{
    for (const Channel& channel : mixer.Channels)
    {
        if (channel.HasPedal == true)
        {
            return true;
        }
        for (const Key& key : channel.Keys)
        {
            if (key.Pressed != key.Released)
            {
                return true;
            }
        }
    }
    return mixer.Count != 0;
}

void WriteHeader(Bytes& inoutWav) noexcept
{
    constexpr uint32 RIFF = 0x46464952;
    constexpr uint32 WAVE = 0x45564157;
    constexpr uint32 FORMAT = 0x20746d66;
    constexpr uint32 DATA = 0x61746164;
    constexpr uint32 FORMAT_BYTES = 16;
    constexpr uint16 PCM = 1;
    constexpr uint16 STEREO = 2;
    constexpr uint16 BITS = 16;
    const uint32 bytes = static_cast<uint32>(inoutWav.GetSize());
    usize cursor = 0;
    const auto write = [&]<typename Integer>(Integer value) noexcept {
        LUDUS_REQUIRE(
            foundation::TryWriteLittleEndian(value, {inoutWav.GetData() + cursor, WAV_HEADER_BYTES - cursor}) == true);
        cursor += sizeof(Integer);
    };
    write(RIFF);
    write(static_cast<uint32>(bytes - 2 * sizeof(uint32)));
    write(WAVE);
    write(FORMAT);
    write(FORMAT_BYTES);
    write(PCM);
    write(STEREO);
    write(DEFAULT_SAMPLE_RATE);
    write(static_cast<uint32>(DEFAULT_SAMPLE_RATE * FRAME_BYTES));
    write(static_cast<uint16>(FRAME_BYTES));
    write(BITS);
    write(DATA);
    write(static_cast<uint32>(bytes - WAV_HEADER_BYTES));
    LUDUS_ASSERT(cursor == WAV_HEADER_BYTES);
}
} // namespace

RenderReport RenderScore(const Score& score,
                         const Bank& bank,
                         Bytes& inoutWav,
                         RenderOptions options,
                         Cancellation cancellation) noexcept
{
    if (IsCancelled(cancellation) == true)
    {
        return {CANCELLED};
    }
    if (score.Events.IsEmpty() == true || score.Events.GetSize() > MAX_EVENTS || score.EndFrame > MAX_FRAMES ||
        score.Events.GetLast().Frame != score.EndFrame || options.Gain > UNITY_GAIN || options.BlockFrames == 0 ||
        options.BlockFrames > MAX_BLOCK)
    {
        return {{Status::Malformed, {}, "Read a valid score, set gain to 0–1000 and choose a block of 1–4096 frames."}};
    }
    RenderReport report;
    report.Error = ValidateBank(bank);
    if (report.Error.Result != Status::Ok)
    {
        return report;
    }
    if (options.HasLoop == true &&
        (TryGetFrame(score, options.BeginTick, report.LoopBegin) == false ||
         TryGetFrame(score, options.EndTick, report.LoopEnd) == false || report.LoopBegin >= report.LoopEnd))
    {
        return {{Status::Malformed, {}, "Choose two ticks within the score that map to increasing loop frames."}};
    }

    // One staging allocation. Simultaneously live score, bank, previous WAV and candidate
    // fit within the host budget. Decode scratch and encoded samples expire before rendering.
    constexpr uint64 JOB_BYTES = uint64{128} * 1024 * 1024;
    constexpr uint64 SCORE_BYTES = MAX_FILE_BYTES * 2 + MAX_EVENTS * (sizeof(Event) + sizeof(TempoSegment));
    static_assert(SCORE_BYTES + MAX_BANK_BYTES + MAX_PATCHES * sizeof(Patch) + sizeof(Mixer) +
                      2 * BROWSER_ENCODED_CAP_BYTES <
                  JOB_BYTES);
    const uint64 bound = score.EndFrame + MAX_TAIL_FRAMES;
    const uint64 capacity = bound < MAX_FRAMES ? bound : MAX_FRAMES;
    Bytes candidate;
    if (candidate.TryEnsureCapacity(static_cast<usize>(WAV_HEADER_BYTES + capacity * FRAME_BYTES)) == false)
    {
        return {{Status::OutOfMemory, {}, "Free memory or render a shorter selection."}};
    }
    candidate.Resize(WAV_HEADER_BYTES);
    Mixer mixer{bank};
    usize cursor = 0;
    uint32 remaining = 0;
    for (;;)
    {
        if (remaining == 0)
        {
            if (IsCancelled(cancellation) == true)
            {
                return {CANCELLED};
            }
            remaining = options.BlockFrames;
        }
        const uint64 frame = report.Frames;
        if (options.HasLoop == true && (frame == report.LoopBegin || frame == report.LoopEnd) &&
            HasCarry(mixer) == true)
        {
            report.HasLoopCarry = true;
        }
        while (cursor < score.Events.GetSize() && score.Events[cursor].Frame == frame)
        {
            if (IsCancelled(cancellation) == true)
            {
                return {CANCELLED};
            }
            const Diagnostic event = Dispatch(mixer, score.Events[cursor++], report);
            if (event.Result != Status::Ok)
            {
                report.Error = event;
                return report;
            }
        }
        if (frame == score.EndFrame)
        {
            for (usize i = 0; i < mixer.Count; ++i)
            {
                Voice& voice = mixer.Voices[i];
                Release(voice, bank.Patches[voice.PatchIndex], false);
            }
            Compact(mixer);
        }
        if (frame >= score.EndFrame && mixer.Count == 0)
        {
            break;
        }
        if (frame == capacity)
        {
            return {{Status::Limit,
                     score.Events.GetLast().Source,
                     "Tails exceed the WAV limit. Shorten the cue or patch releases.",
                     WAV_HEADER_BYTES + (frame + 1) * FRAME_BYTES,
                     BROWSER_ENCODED_CAP_BYTES}};
        }
        MixFrame(mixer, options.Gain, report, candidate);
        --remaining;
    }
    if (report.Frames == 0)
    {
        return {{Status::Malformed, {}, "The score has no audio frames. Extend the final rest or add a note."}};
    }
    if (report.Error.Result != Status::Ok)
    {
        report.Error.Required = report.Peak;
        report.Error.Allowed = PCM_SCALE - 1;
        report.SuggestedGain = options.Gain * (PCM_SCALE - 1) / report.Peak;
        return report;
    }
    WriteHeader(candidate);
    if (IsCancelled(cancellation) == true)
    {
        return {CANCELLED};
    }
    inoutWav = foundation::Move(candidate);
    return report;
}
} // namespace ludus::audio::midi
