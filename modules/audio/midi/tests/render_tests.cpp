#include "midi_fixture.h"
#include "score_fixture.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/audio/audio_source.h>
#include <ludus/audio/midi/render.h>
#include <ludus/audio/midi/score.h>

#include <initializer_list>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::audio::midi;
using namespace ludus::foundation;
using namespace midi_fixture;

Score Read(BorrowedView<const uint8> bytes)
{
    Score score;
    REQUIRE(ReadScore(bytes, score).Result == Status::Ok);
    return score;
}

// One tick per output frame at the default tempo.
Score MakeScore(std::initializer_list<uint8> events)
{
    return Read(MakeFile(MakeTrack(events), 24000));
}

Bank MakeBank()
{
    Bank bank;
    REQUIRE(MakeStarterBank(bank).Result == Status::Ok);
    for (Patch& patch : bank.Patches)
    {
        patch.Attack = 0;
        patch.Release = 0;
        patch.End = patch.IsDrum == true ? 0 : 1;
        patch.Pcm.Clear();
        patch.Pcm.Add(patch.Number == 0 ? 12000 : 4000);
    }
    return bank;
}

int16 Sample(const Bytes& wav, usize frame, usize channel = 0)
{
    const usize offset = WAV_HEADER_BYTES + frame * FRAME_BYTES + channel * sizeof(int16);
    REQUIRE(offset + sizeof(int16) <= wav.GetSize());
    uint16 bits = 0;
    REQUIRE(TryReadLittleEndian({wav.GetData() + offset, sizeof(int16)}, bits) == true);
    return static_cast<int16>(bits);
}

bool AreEqual(const Bytes& left, const Bytes& right)
{
    if (left.GetSize() != right.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < left.GetSize(); ++i)
    {
        if (left[i] != right[i])
        {
            return false;
        }
    }
    return true;
}

TEST_CASE("MIDI starter renders repeat byte for byte across partitions and preserve loop markers")
{
    Bank bank;
    REQUIRE(MakeStarterBank(bank).Result == Status::Ok);
    CHECK(bank.Origin.View().empty() == false);
    CHECK(bank.Terms.View().starts_with("MIT") == true);
    const Score score = Read(ARC);
    Bytes wav;
    const RenderReport first = RenderScore(score, bank, wav);
    REQUIRE(first.Error.Result == Status::Ok);
    CHECK(first.Peak == 8367);
    CHECK(first.Frames == 60000);
    CHECK(Sample(wav, 0) == -53);
    CHECK(Sample(wav, 59999) == 0);
    ludus::audio::SourceInfo info;
    REQUIRE(ludus::audio::InspectSource(MakeSpan(wav), ludus::audio::SourceFormat::Wav, info) ==
            ludus::audio::Status::Ok);
    CHECK(info.Frames == first.Frames);
    CHECK(info.SampleRate == 48000);
    CHECK(info.Channels == 2);
    Bytes repeated;
    for (uint32 block : {1U, 127U, 128U, 480U, 4096U})
    {
        const RenderReport result =
            RenderScore(score,
                        bank,
                        repeated,
                        { .BlockFrames = block, .HasLoop = true, .BeginTick = 480, .EndTick = 720 });
        REQUIRE(result.Error.Result == Status::Ok);
        CHECK(result.LoopBegin == 24000);
        CHECK(result.LoopEnd == 42000);
        CHECK(result.HasLoopCarry == true);
        CHECK(result.UnmatchedReleases == 0);
        CHECK(AreEqual(wav, repeated) == true);
    }
    const RenderReport pulse = RenderScore(Read(PULSE), bank, wav);
    REQUIRE(pulse.Error.Result == Status::Ok);
    CHECK(pulse.Frames == 28801);
    CHECK(Sample(wav, 25) == 0);
    CHECK(Sample(wav, 26) != 0);
    CHECK(Sample(wav, 24001) != 0);
}

TEST_CASE("MIDI overlapping keys release FIFO with attack-time program binding and bank latching")
{
    Bank bank = MakeBank();
    bank.Patches[1].Bank = 130;
    const Score score = MakeScore({0,    0xb0, 0,   1, 0,    0xb0, 32, 2, 0,    0x90, 60, 127, 1,    0xc0, 41, 0,
                                   0x90, 60,   127, 1, 0x90, 60,   0,  1, 0x80, 60,   0,  1,   0x80, 60,   0});
    Bytes wav;
    const RenderReport result = RenderScore(score, bank, wav);
    REQUIRE(result.Error.Result == Status::Ok);
    CHECK(result.UnmatchedReleases == 1);
    CHECK(Sample(wav, 0) == 12000);
    CHECK(Sample(wav, 1) == 16000);
    CHECK(Sample(wav, 2) == 4000);
    CHECK(Sample(wav, 3) == 0);
    bank.Patches[1].Bank = 0;
    const RenderReport missing = RenderScore(score, bank, wav);
    CHECK(missing.Error.Result == Status::Unsupported);
    CHECK(missing.Error.Source.Tick == 1);
    CHECK(missing.BankNumber == 130);
    CHECK(missing.Channel == 1);
    CHECK(missing.Number == 41);
    CHECK(Sample(wav, 1) == 16000);
    bank.Patches[1].Number = 0;
    bank.Patches[1].Channel = 1;
    REQUIRE(RenderScore(MakeScore({0, 0x90, 60, 127, 1, 0x80, 60, 0}), bank, wav).Error.Result == Status::Ok);
    CHECK(Sample(wav, 0) == 4000);
}

TEST_CASE("MIDI pedal defers releases, all notes off respects it and all sound off cuts tails")
{
    Bank bank = MakeBank();
    bank.Patches[0].Release = 4;
    const Score score = MakeScore({0, 0x90, 60,  127, 1, 0xb0, 64, 64, 0, 0x80, 60,  0, 1, 0x90, 61, 127,
                                   0, 0xb0, 123, 0,   2, 0xb0, 64, 63, 2, 0xb0, 120, 0, 1, 0x90, 62, 127});
    Bytes wav;
    const RenderReport result = RenderScore(score, bank, wav);
    REQUIRE(result.Error.Result == Status::Ok);
    CHECK(result.Frames == 11);
    CHECK(Sample(wav, 1) == 12000);
    CHECK(Sample(wav, 3) == 24000);
    CHECK(Sample(wav, 4) == 24000);
    CHECK(Sample(wav, 5) == 18000);
    CHECK(Sample(wav, 6) == 0);
    CHECK(Sample(wav, 7) == 12000);
    CHECK(Sample(wav, 10) == 3000);
}

TEST_CASE("MIDI live gain controls and linear pan affect held notes on the event frame")
{
    Bank bank = MakeBank();
    bank.Patches[0].Attack = 2;
    const Score score =
        MakeScore({0, 0x90, 60, 127, 1, 0xb0, 10, 0, 1, 10, 127, 1, 7, 64, 1, 11, 64, 1, 11, 0, 1, 7, 0});
    Bytes wav;
    REQUIRE(RenderScore(score, bank, wav).Error.Result == Status::Ok);
    CHECK(Sample(wav, 0) == 6000);
    CHECK(Sample(wav, 0, 1) == 6000);
    CHECK(Sample(wav, 1) == 12000);
    CHECK(Sample(wav, 1, 1) == 0);
    CHECK(Sample(wav, 2) == 0);
    CHECK(Sample(wav, 2, 1) == 12000);
    CHECK(Sample(wav, 3, 1) == 6047);
    CHECK(Sample(wav, 4, 1) == 3047);
    CHECK(Sample(wav, 5, 1) == 0);
    bank.Patches[0].Release = 2;
    REQUIRE(RenderScore(MakeScore({0, 0x90, 60, 127, 1, 0x80, 60, 0}), bank, wav).Error.Result == Status::Ok);
    CHECK(Sample(wav, 1) == 6000);
    CHECK(Sample(wav, 2) == 3000);
}

TEST_CASE("MIDI pitch bend interpolates across loop seams and drums ignore pitch and note-off")
{
    Bank bank = MakeBank();
    Patch& pitched = bank.Patches[0];
    pitched.Root = 60;
    pitched.Pcm[0] = 0;
    pitched.Pcm.Add(12000);
    pitched.End = 2;
    Bytes wav;
    const Score score = MakeScore({0, 0x90, 60, 127, 1, 0xe0, 0, 0, 2, 0xe0, 0, 64, 1, 0x80, 60, 0});
    REQUIRE(RenderScore(score, bank, wav).Error.Result == Status::Ok);
    CHECK(Sample(wav, 0) == 0);
    CHECK(Sample(wav, 1) == 12000);
    CHECK(Sample(wav, 2) == 1309);
    CHECK(Sample(wav, 3) == 9382);
    bank.Patches[2].Pcm.Add(-8000);
    const Score drum = MakeScore({0, 0xe9, 127, 127, 0, 0x99, 36, 127, 0, 0x89, 36, 0});
    const RenderReport rendered = RenderScore(drum, bank, wav);
    REQUIRE(rendered.Error.Result == Status::Ok);
    CHECK(rendered.Frames == 2);
    CHECK(Sample(wav, 0) == 4000);
    CHECK(Sample(wav, 1) == -8000);
    CHECK(RenderScore(MakeScore({0, 0x99, 37, 127}), bank, wav).Error.Result == Status::Unsupported);
}

TEST_CASE("MIDI clipping reports full peak and a usable gain while preserving silence")
{
    const Bank bank = MakeBank();
    Bytes wav;
    const Score rest = MakeScore({4, 0xc0, 0});
    const RenderReport silent = RenderScore(rest, bank, wav);
    REQUIRE(silent.Error.Result == Status::Ok);
    CHECK(silent.Frames == 4);
    CHECK(silent.Peak == 0);
    const Score chord = MakeScore({0, 0x90, 60, 127, 0, 61, 127, 0, 62, 127, 1, 63, 127, 1, 0xb0, 120, 0});
    const RenderReport clipped = RenderScore(chord, bank, wav);
    CHECK(clipped.Error.Result == Status::Limit);
    CHECK(clipped.Peak == 48000);
    CHECK(Sample(wav, 1) == 0);
    REQUIRE(RenderScore(chord, bank, wav, { .Gain = clipped.SuggestedGain }).Error.Result == Status::Ok);
    CHECK(Sample(wav, 1) == 32736);
}

TEST_CASE("MIDI loops reject collapsed or out-of-score ticks and invalid sample maps")
{
    const Score score = Read(PULSE);
    Bank bank = MakeBank();
    Bytes wav;
    CHECK(RenderScore(score, bank, wav, { .HasLoop = true, .BeginTick = 1, .EndTick = 1 }).Error.Result ==
          Status::Malformed);
    CHECK(RenderScore(score, bank, wav, { .HasLoop = true, .EndTick = 961 }).Error.Result == Status::Malformed);
    const Score fast = MakeScore({0, 0xff, 0x51, 3, 0, 0, 1, 2, 0xc0, 0});
    CHECK(RenderScore(fast, bank, wav, { .HasLoop = true, .BeginTick = 1, .EndTick = 2 }).Error.Result ==
          Status::Malformed);
    bank.Patches[0].End = 2;
    CHECK(RenderScore(score, bank, wav).Error.Result == Status::Malformed);
    bank.Patches[0].End = 1;
    bank.Patches[1].Number = 0;
    CHECK(RenderScore(score, bank, wav).Error.Result == Status::Malformed);
}

Score MakeChord(usize count)
{
    Bytes track;
    for (usize i = 0; i < count; ++i)
    {
        Append(track, {0, 0x90, 60, 1, 0, 0x80, 60, 0});
    }
    Append(track, {100, 0xff, 0x2f, 0});
    return Read(MakeFile(track));
}

TEST_CASE("MIDI voices include releasing notes and cancellation discards staging")
{
    Bank bank = MakeBank();
    bank.Patches[0].Release = MAX_TAIL_FRAMES;
    Bytes wav;
    const Score chord = MakeChord(MAX_VOICES);
    const RenderReport result = RenderScore(chord, bank, wav);
    REQUIRE(result.Error.Result == Status::Ok);
    CHECK(result.Frames == MAX_TAIL_FRAMES);
    const uint8* previous = wav.GetData();
    const RenderReport full = RenderScore(MakeChord(MAX_VOICES + 1), bank, wav);
    CHECK(full.Error.Result == Status::Limit);
    CHECK(full.Error.Required == MAX_VOICES + 1);
    CHECK(wav.GetData() == previous);
    struct Poll final
    {
        uint32 Count = 0;
        uint64 Start = 0;
    };
    Poll poll;
    const auto cancel = [](void* contextOrNull) noexcept {
        LUDUS_REQUIRE(contextOrNull != nullptr);
        Poll& state = *static_cast<Poll*>(contextOrNull);
        // Initial poll, first block and the note events at frame zero. Cancel at the next block.
        if (++state.Count == 2 + MAX_VOICES * 2)
        {
            state.Start = time::NowTicks();
        }
        return state.Count > 2 + MAX_VOICES * 2;
    };
    const RenderReport stopped = RenderScore(chord, bank, wav, {}, {cancel, &poll});
    const uint64 elapsed = time::NowTicks() - poll.Start;
    CHECK(stopped.Error.Result == Status::Cancelled);
    CHECK(wav.GetData() == previous);
    CAPTURE(elapsed);
    CHECK(poll.Start != 0);
    bank.Patches[0].Release = MAX_TAIL_FRAMES + 1;
    CHECK(RenderScore(chord, bank, wav).Error.Result == Status::Malformed);
}

TEST_CASE("MIDI decoded sample and output budgets admit the last frame including release")
{
    Bank bank = MakeBank();
    Patch& patch = bank.Patches[0];
    patch.Release = 1;
    patch.Pcm.Resize(MAX_BANK_BYTES / sizeof(int16) - 2);
    const auto makeTail = [](uint32 end) {
        Bytes track;
        AppendVariable(track, end);
        Append(track, {0x90, 60, 127, 0, 0xff, 0x2f, 0});
        return Read(MakeFile(track, 24000));
    };
    Bytes wav;
    REQUIRE(RenderScore(makeTail(MAX_FRAMES - 1), bank, wav).Error.Result == Status::Ok);
    CHECK(wav.GetSize() == ludus::audio::BROWSER_ENCODED_CAP_BYTES);
    const RenderReport over = RenderScore(makeTail(MAX_FRAMES), bank, wav);
    CHECK(over.Error.Result == Status::Limit);
    CHECK(over.Error.Required == wav.GetSize() + FRAME_BYTES);
    patch.Pcm.Resize(patch.Pcm.GetSize() + 1);
    CHECK(RenderScore(Read(PULSE), bank, wav).Error.Result == Status::Limit);
}
} // namespace
