#include "internal/bank.h"
#include "internal/recipe.h"
#include "internal/timeline.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/audio/audio_source.h>
#include <ludus/content/json.h>
#include <ludus/content/limits.h>

#include <string_view>

#include "miniaudio.h"

namespace ludus::audio::midi
{
namespace
{
using namespace internal;
using foundation::int16;
using ludus::content::JsonValue;
constexpr Diagnostic OUT_OF_MEMORY{Status::OutOfMemory, {}, "Free memory and retry loading the bank."};
constexpr Diagnostic CANCELLED{Status::Cancelled, {}, "Bank preparation cancelled. Retry to decode the samples."};
constexpr Diagnostic BAD_AUDIO{Status::Malformed, {}, "Re-export this sample as finite mono 48 kHz WAV or FLAC."};
constexpr Diagnostic BAD_MANIFEST{Status::Malformed,
                                  {},
                                  "Supply a project directory and a nonempty bank within the Content document limit."};

Diagnostic CheckCount(usize count) noexcept
{
    if (count == 0 || count > MAX_PATCHES)
    {
        return {Status::Limit, {}, "Supply between one and 256 patch rows.", count, MAX_PATCHES};
    }
    return {};
}

Diagnostic CheckPatch(const Patch& patch, usize frames) noexcept
{
    if (patch.Channel != 0 && (patch.Channel == PERCUSSION_CHANNEL) != patch.IsDrum)
    {
        return {Status::Malformed, {}, "Use drum keys on channel 10 and melodic programs on other channels."};
    }
    if (patch.Channel > CHANNEL_COUNT || patch.Number > MAX_DATA || patch.Root > MAX_DATA || patch.Bank > MAX_BANK ||
        patch.Gain > UNITY_GAIN || patch.Attack > MAX_TAIL_FRAMES || patch.Release > MAX_TAIL_FRAMES || frames == 0 ||
        (patch.IsDrum == true && (patch.Release != 0 || patch.End != 0 || frames > MAX_TAIL_FRAMES)))
    {
        return {Status::Malformed,
                {},
                "Check MIDI ranges, gain and envelope. Use unlooped drums up to two seconds with zero release."};
    }
    if ((patch.Begin != 0 || patch.End != 0) && (patch.Begin >= patch.End || patch.End > frames))
    {
        return {Status::Malformed,
                {},
                "Use an increasing sample loop within the decoded frames or set both ends to zero.",
                patch.End,
                frames};
    }
    return {};
}

Diagnostic DecodeFrames(ma_decoder& inoutDecoder, Patch& inoutPatch, Cancellation cancellation) noexcept
{
    foundation::StaticArray<float32, COLD_DECODE_UNIT_FRAMES> samples;
    usize cursor = 0;
    while (cursor < inoutPatch.Pcm.GetSize())
    {
        if (IsCancelled(cancellation) == true)
        {
            return CANCELLED;
        }
        const usize remaining = inoutPatch.Pcm.GetSize() - cursor;
        const usize count = remaining < samples.GetSize() ? remaining : samples.GetSize();
        ma_uint64 read = 0;
        const ma_result result = ma_decoder_read_pcm_frames(&inoutDecoder, samples.GetData(), count, &read);
        if ((result != MA_SUCCESS && result != MA_AT_END) || read != count)
        {
            return BAD_AUDIO;
        }
        for (usize i = 0; i < count; ++i)
        {
            const float32 value = samples[i];
            if (foundation::math::IsFinite(value) == false || value < -1 || value > 1)
            {
                return BAD_AUDIO;
            }
            const int32 rounded = static_cast<int32>(value * PCM_SCALE + (value < 0 ? -0.5F : 0.5F));
            inoutPatch.Pcm[cursor++] =
                static_cast<int16>(rounded == static_cast<int32>(PCM_SCALE) ? rounded - 1 : rounded);
        }
    }
    return {};
}

Diagnostic
LoadSample(const SampleSource& source, Patch& inoutPatch, usize& inoutBytes, Cancellation cancellation) noexcept
{
    const std::string_view path = inoutPatch.Sample.View();
    const bool isFlac = path.ends_with(".flac");
    if (ludus::content::ValidPath(path) == false || (isFlac == false && path.ends_with(".wav") == false))
    {
        return {Status::Malformed, {}, "Choose a project-relative .wav or .flac sample path without traversal."};
    }
    foundation::BorrowedView<const uint8> encoded;
    const Diagnostic loaded = source.Load(source.ContextOrNull, path, encoded);
    if (loaded.Result != Status::Ok)
    {
        return loaded;
    }
    SourceInfo info;
    if (InspectSource(foundation::MakeSpan(encoded), isFlac == true ? SourceFormat::Flac : SourceFormat::Wav, info) !=
            audio::Status::Ok ||
        info.Channels != 1 || info.SampleRate != DEFAULT_SAMPLE_RATE)
    {
        return BAD_AUDIO;
    }
    if (info.Frames > (MAX_BANK_BYTES - inoutBytes) / sizeof(int16))
    {
        return {Status::Limit,
                {},
                "Shorten samples or remove patches to fit the decoded bank.",
                info.Frames,
                (MAX_BANK_BYTES - inoutBytes) / sizeof(int16)};
    }
    const usize frames = static_cast<usize>(info.Frames);
    const Diagnostic check = CheckPatch(inoutPatch, frames);
    if (check.Result != Status::Ok)
    {
        return check;
    }
    if (inoutPatch.Pcm.TryResize(frames) == false)
    {
        return OUT_OF_MEMORY;
    }
    inoutBytes += frames * sizeof(int16);
    ma_decoder decoder{};
    ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, 0);
    config.encodingFormat = isFlac == true ? ma_encoding_format_flac : ma_encoding_format_wav;
    if (ma_decoder_init_memory(encoded.GetDataOrNull(), encoded.GetSize(), &config, &decoder) != MA_SUCCESS)
    {
        return BAD_AUDIO;
    }
    const Diagnostic decoded = DecodeFrames(decoder, inoutPatch, cancellation);
    ma_decoder_uninit(&decoder);
    return decoded;
}

struct ProjectSamples final
{
    foundation::BorrowedView<const char> Root;
    ludus::content::Bytes Encoded;
};

Diagnostic LoadProjectSample(void* contextOrNull,
                             std::string_view path,
                             foundation::BorrowedView<const uint8>& outEncoded) noexcept
{
    ProjectSamples& project = *static_cast<ProjectSamples*>(contextOrNull);
    // Free the previous sample before reading the next one.
    project.Encoded = ludus::content::Bytes();
    if (ludus::content::ReadFile({project.Root.GetDataOrNull(), project.Root.GetSize()},
                                 path,
                                 BROWSER_ENCODED_CAP_BYTES,
                                 project.Encoded) != ludus::content::Status::Ok)
    {
        return SAMPLE_UNREADABLE;
    }
    outEncoded = foundation::MakeBorrowedView(std::span<const uint8>(project.Encoded.Data()));
    return {};
}

bool ReadPatch(JsonValue row, Patch& outPatch) noexcept
{
    std::string_view path;
    return row.Fields(
               {"sample", "bank", "channel", "drum", "number", "root", "gain", "attack", "release", "begin", "end"}) ==
               true &&
           row.Get("sample").String(path) == true && outPatch.Sample.Set(path) == true &&
           row.Get("drum").Boolean(outPatch.IsDrum) == true && ReadInteger(row, "bank", outPatch.Bank) == true &&
           ReadInteger(row, "channel", outPatch.Channel) == true &&
           ReadInteger(row, "number", outPatch.Number) == true && ReadInteger(row, "root", outPatch.Root) == true &&
           ReadInteger(row, "gain", outPatch.Gain) == true && ReadInteger(row, "attack", outPatch.Attack) == true &&
           ReadInteger(row, "release", outPatch.Release) == true && ReadInteger(row, "begin", outPatch.Begin) == true &&
           ReadInteger(row, "end", outPatch.End) == true;
}

// Original starter-v1 timbres. Eleven A3 cycles in 2400 samples loop exactly.
// The drum sweeps down through a triangle while its amplitude decays to zero.
constexpr uint32 PERIOD = 2400;
constexpr uint32 CYCLES = 11;
constexpr uint32 DRUM_FRAMES = 7200;
constexpr uint32 AMPLITUDE = 9000;
constexpr uint8 ROOT_KEY = 57;
constexpr uint8 REED_PROGRAM = 41;
constexpr uint8 KICK_KEY = 36;
constexpr uint32 ATTACK_FRAMES = 96;
constexpr uint32 RELEASE_FRAMES = 4800;

bool MakeSample(Patch& outPatch, uint8 number, bool isDrum) noexcept
{
    const bool isReed = number == REED_PROGRAM;
    outPatch.Number = number;
    outPatch.IsDrum = isDrum;
    outPatch.Root = ROOT_KEY;
    outPatch.Attack = ATTACK_FRAMES;
    outPatch.Release = isDrum == true ? 0 : RELEASE_FRAMES;
    outPatch.End = isDrum == true ? 0 : PERIOD;
    const uint32 count = isDrum == true ? DRUM_FRAMES : PERIOD;
    if (outPatch.Sample.Set(isDrum == true ? "Kick" : (isReed == true ? "Reed" : "Triangle")) == false ||
        outPatch.Pcm.TryResize(count) == false)
    {
        return false;
    }
    constexpr uint32 FULL_SWING = 2 * AMPLITUDE;
    constexpr uint32 FINAL_STEP = 3;
    uint32 phase = 0;
    for (uint32 i = 0; i < count; ++i)
    {
        const uint32 distance = phase < PERIOD / 2 ? phase : PERIOD - phase;
        const int32 triangle = static_cast<int32>(distance * FULL_SWING / (PERIOD / 2)) - static_cast<int32>(AMPLITUDE);
        const int32 saw = static_cast<int32>(phase * FULL_SWING / PERIOD) - static_cast<int32>(AMPLITUDE);
        const int32 value = isReed == true ? (triangle + saw) / 2 : triangle;
        outPatch.Pcm[i] = static_cast<int16>(
            isDrum == true ? value * static_cast<int32>(count - i) / static_cast<int32>(count) : value);
        phase = (phase + (isDrum == true ? FINAL_STEP + CYCLES * (count - i) / count : CYCLES)) % PERIOD;
    }
    return true;
}
} // namespace

Diagnostic internal::ValidateBank(const Bank& bank) noexcept
{
    const Diagnostic count = CheckCount(bank.Patches.GetSize());
    if (count.Result != Status::Ok)
    {
        return count;
    }
    usize bytes = 0;
    for (usize i = 0; i < bank.Patches.GetSize(); ++i)
    {
        const Patch& patch = bank.Patches[i];
        const Location source{ .Ordinal = static_cast<uint32>(i) };
        if (patch.Pcm.GetSize() > (MAX_BANK_BYTES - bytes) / sizeof(int16))
        {
            return {Status::Limit,
                    source,
                    "Shorten samples to fit the decoded bank.",
                    patch.Pcm.GetSize(),
                    (MAX_BANK_BYTES - bytes) / sizeof(int16)};
        }
        bytes += patch.Pcm.GetSize() * sizeof(int16);
        Diagnostic check = CheckPatch(patch, patch.Pcm.GetSize());
        if (check.Result != Status::Ok)
        {
            check.Source = source;
            return check;
        }
        for (usize j = 0; j < i; ++j)
        {
            const Patch& other = bank.Patches[j];
            if (other.Bank == patch.Bank && other.Channel == patch.Channel && other.IsDrum == patch.IsDrum &&
                other.Number == patch.Number)
            {
                return {Status::Malformed, source, "Remove this duplicate instrument mapping or change its channel."};
            }
        }
    }
    return {};
}

Diagnostic MakeStarterBank(Bank& inoutBank) noexcept
{
    Bank candidate;
    constexpr usize PATCH_COUNT = 3;
    if (candidate.Origin.Set("Ludus starter-v1, original procedural samples (c) 2026 Alegruz") == false ||
        candidate.Terms.Set("MIT. Retain starter-v1-LICENSE.txt when redistributing the bank.") == false ||
        candidate.Patches.TryResize(PATCH_COUNT) == false || MakeSample(candidate.Patches[0], 0, false) == false ||
        MakeSample(candidate.Patches[1], REED_PROGRAM, false) == false ||
        MakeSample(candidate.Patches[2], KICK_KEY, true) == false)
    {
        return OUT_OF_MEMORY;
    }
    inoutBank = foundation::Move(candidate);
    return {};
}

Diagnostic ReadBank(foundation::BorrowedView<const char> root,
                    foundation::BorrowedView<const uint8> manifest,
                    Bank& inoutBank,
                    Cancellation cancellation) noexcept
{
    if (root.IsValid() == false || root.IsEmpty() == true || root.GetSize() > ludus::content::MAX_ROOT_BYTES)
    {
        return BAD_MANIFEST;
    }
    ProjectSamples project;
    project.Root = root;
    return ReadBankFrom({ .ContextOrNull = &project, .Load = LoadProjectSample }, manifest, inoutBank, cancellation);
}

Diagnostic internal::ReadBankFrom(const SampleSource& samples,
                                  foundation::BorrowedView<const uint8> manifest,
                                  Bank& inoutBank,
                                  Cancellation cancellation) noexcept
{
    if (IsCancelled(cancellation) == true)
    {
        return CANCELLED;
    }
    if (manifest.IsValid() == false || manifest.IsEmpty() == true ||
        manifest.GetSize() > ludus::content::MAX_DOCUMENT_BYTES)
    {
        return BAD_MANIFEST;
    }
    Bank candidate;
    ludus::content::JsonDocument document;
    ludus::content::Diagnostic error;
    if (document.Read({reinterpret_cast<const char*>(manifest.GetDataOrNull()), manifest.GetSize()}, error) !=
        ludus::content::Status::Ok)
    {
        return {Status::Malformed, { .ByteOffset = static_cast<uint32>(error.Offset) }, "Fix the bank JSON and retry."};
    }
    const JsonValue map = document.Root();
    const JsonValue rows = map.Get("patches");
    std::string_view origin;
    std::string_view terms;
    uint32 version = 0;
    uint32 rate = 0;
    if (map.Fields({"version", "rate", "origin", "terms", "patches"}) == false ||
        ReadInteger(map, "version", version) == false || version != BANK_VERSION ||
        ReadInteger(map, "rate", rate) == false || rate != DEFAULT_SAMPLE_RATE || rows.Array() == false ||
        map.Get("origin").String(origin) == false || origin.empty() == true || candidate.Origin.Set(origin) == false ||
        map.Get("terms").String(terms) == false || terms.empty() == true || candidate.Terms.Set(terms) == false)
    {
        return {Status::Unsupported, {}, "Use a version 1 bank with rate 48000, origin, terms and a patches array."};
    }
    const Diagnostic count = CheckCount(rows.Count());
    if (count.Result != Status::Ok)
    {
        return count;
    }
    if (candidate.Patches.TryResize(rows.Count()) == false)
    {
        return OUT_OF_MEMORY;
    }
    usize bytes = 0;
    for (usize i = 0; i < rows.Count(); ++i)
    {
        if (IsCancelled(cancellation) == true)
        {
            return CANCELLED;
        }
        Patch& patch = candidate.Patches[i];
        const Location source{ .Ordinal = static_cast<uint32>(i) };
        if (ReadPatch(rows.At(i), patch) == false)
        {
            return {Status::Malformed,
                    source,
                    "Supply all version 1 patch fields with unsigned MIDI and frame values."};
        }
        Diagnostic loaded = LoadSample(samples, patch, bytes, cancellation);
        if (loaded.Result != Status::Ok)
        {
            loaded.Source = source;
            return loaded;
        }
    }
    const Diagnostic check = ValidateBank(candidate);
    if (check.Result != Status::Ok)
    {
        return check;
    }
    if (IsCancelled(cancellation) == true)
    {
        return CANCELLED;
    }
    inoutBank = foundation::Move(candidate);
    return {};
}
} // namespace ludus::audio::midi
