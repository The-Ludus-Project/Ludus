#include "../src/internal/stream.hpp"
#include "wav_fixture.h"
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <ludus/audio/audio_source.h>
#include <ludus/audio/audio_system.h>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <new>

using namespace ludus::audio;
using namespace ludus::foundation;
namespace threading = ludus::foundation::threading;
namespace timing = ludus::foundation::time;

namespace
{
// 192 mono frames of a constant 0.5 at 48 kHz. The padding block after STREAMINFO makes the decoder
// walk the metadata, where miniaudio 0.11.26 probes the file size with an end-relative seek.
constexpr uint8 CONSTANT_FLAC[] = {
    0x66, 0x4C, 0x61, 0x43, 0x00, 0x00, 0x00, 0x22, 0x00, 0xC0, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x0B, 0xB8, 0x00, 0xF0, 0x00, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x81, 0x00, 0x00, 0x04, 0x00, 0x00,
    0x00, 0x00, 0xFF, 0xF8, 0x6A, 0x08, 0x00, 0xBF, 0x13, 0x00, 0x40, 0x00, 0xFE, 0x03,
};
constexpr uint64 CONSTANT_FLAC_FRAMES = 192;

/// Borrowed bytes behind the callback decoder path that file-backed streams use.
class MemoryInput final : public StreamInput
{
public:
    explicit MemoryInput(std::span<const uint8> bytes) noexcept : mBytes(bytes) {}
    [[nodiscard]] Status Read(std::span<uint8> outBytes, usize& outCount) noexcept override
    {
        const usize remaining = mBytes.size() - mOffset;
        outCount = outBytes.size() < remaining ? outBytes.size() : remaining;
        if (outCount != 0)
        {
            std::memcpy(outBytes.data(), mBytes.data() + mOffset, outCount);
        }
        mOffset += outCount;
        return Status::Ok;
    }
    [[nodiscard]] Status Seek(int64 offset, bool isRelative) noexcept override
    {
        const int64 target = isRelative == true ? static_cast<int64>(mOffset) + offset : offset;
        if (target < 0 || target > static_cast<int64>(mBytes.size()))
        {
            return Status::InvalidArgument;
        }
        mOffset = static_cast<usize>(target);
        return Status::Ok;
    }

private:
    std::span<const uint8> mBytes;
    usize mOffset = 0;
};
} // namespace

TEST_CASE("Streaming instances refill concurrently, replay and retire independently",
          "[audio][stream][concurrency][native-audio-worker]")
{
    AudioSystem system;
    SystemConfig config;
    config.SystemMode = Mode::Offline;
    REQUIRE(system.Initialize(config) == Status::Ok);
    const auto wav = test::MakeSineWav(44100, 2, 44100, 440, 0.4);
    StreamDescriptor descriptor;
    descriptor.Looping = true;
    descriptor.SourceLoopBegin = 4410;
    descriptor.SourceLoopEnd = 22050;
    StreamHandle streams[4];
    VoiceHandle voices[4];
    for (usize i = 0; i < 4; ++i)
    {
        REQUIRE(system.PrepareStream(wav, descriptor, streams[i]) == Status::Ok);
        REQUIRE(system.PlayStream(streams[i], 0, 6, 0.2F, voices[i]) == Status::Ok);
    }
    StreamHandle overflow;
    REQUIRE(system.PrepareStream(wav, descriptor, overflow) == Status::StreamCapacity);
    VoiceHandle replay;
    REQUIRE(system.PlayStream(streams[0], 0, 6, 0.2F, replay) == Status::NotReady);
    float32 output[1024];
    float32 peak = 0;
    for (uint32 i = 0; i < 200; ++i)
    {
        REQUIRE(system.RenderOffline(output, ChannelLayout::Stereo, BufferLayout::Interleaved, 512) == Status::Ok);
        for (const auto sample : output)
        {
            REQUIRE(std::isfinite(sample));
            const auto level = std::fabs(sample);
            if (level > peak)
            {
                peak = level;
            }
        }
        if (i == 20)
        {
            REQUIRE(system.RetireStream(streams[0]) == Status::Ok);
            REQUIRE(system.Stop(voices[0]) == Status::Ok);
        }
        system.Service();
        threading::SleepFor(timing::Milliseconds(1));
    }
    REQUIRE(peak > 0.1F);
    StreamHandle replacement;
    REQUIRE(system.PrepareStream(wav, descriptor, replacement) == Status::Ok);
    REQUIRE(replacement != streams[0]);
    REQUIRE(system.RetireStream(replacement) == Status::Ok);
    system.StopAll();
    REQUIRE(system.BeginShutdown() == Status::Ok);
    PlayParams params;
    REQUIRE(system.PlayClip(params, replay) == Status::NotReady);
}
TEST_CASE("A stream in a reused voice slot reports no progress before it is mixed",
          "[audio][stream][native-audio-worker]")
{
    AudioSystem system;
    SystemConfig config;
    config.SystemMode = Mode::Offline;
    config.LogicalVoiceCapacity = 1;
    config.MixedVoiceCapacity = 1;
    REQUIRE(system.Initialize(config) == Status::Ok);
    const Array<uint8> wav = test::MakeSineWav(48000, 2, 48000, 440, 0.4);
    StreamDescriptor descriptor;
    descriptor.Looping = true;
    StreamHandle previousStream;
    VoiceHandle previous;
    REQUIRE(system.PrepareStream(wav, descriptor, previousStream) == Status::Ok);
    REQUIRE(system.PlayStream(previousStream, 0, 6, 0.2F, previous) == Status::Ok);
    float32 output[1024];
    VoiceInfo info;
    for (uint32 i = 0; i < 200 && info.CursorFrame < 2048; ++i)
    {
        REQUIRE(system.RenderOffline(output, ChannelLayout::Stereo, BufferLayout::Interleaved, 512) == Status::Ok);
        system.Service();
        REQUIRE(system.GetVoiceInfo(previous, info) == Status::Ok);
        threading::SleepFor(timing::Milliseconds(1));
    }
    REQUIRE(info.CursorFrame >= 2048);
    REQUIRE(system.RetireStream(previousStream) == Status::Ok);
    REQUIRE(system.Stop(previous) == Status::Ok);

    StreamHandle stream;
    VoiceHandle voice;
    REQUIRE(system.PrepareStream(wav, descriptor, stream) == Status::Ok);
    Status admitted = Status::VoiceCapacity;
    for (uint32 i = 0; i < 200 && admitted == Status::VoiceCapacity; ++i)
    {
        REQUIRE(system.RenderOffline(output, ChannelLayout::Stereo, BufferLayout::Interleaved, 512) == Status::Ok);
        system.Service();
        admitted = system.PlayStream(stream, 0, 6, 0.2F, voice);
    }
    REQUIRE(admitted == Status::Ok);
    REQUIRE(voice.Slot == previous.Slot);
    REQUIRE(system.GetVoiceInfo(voice, info) == Status::Ok);
    CHECK(info.State == VoiceState::Pending);
    CHECK(info.CursorFrame == 0);
    CHECK(info.StartFrame == 0);
    system.StopAll();
    REQUIRE(system.BeginShutdown() == Status::Ok);
}
TEST_CASE("A WAV with a forged format chunk size is rejected instead of hanging the decoder", "[audio][source]")
{
    // A decoder that loops here never returns, so the regression is the CTest deadline.
    PreparedClip clip;
    REQUIRE(clip.Decode(test::FORGED_FORMAT_SIZE_WAV, {}, 48000) == Status::DecodeError);
    REQUIRE(clip.Bytes() == 0);

    SourceInfo info;
    REQUIRE(InspectSource(test::FORGED_FORMAT_SIZE_WAV, SourceFormat::Wav, info) == Status::DecodeError);

    MemoryInput malformed(test::FORGED_FORMAT_SIZE_WAV);
    REQUIRE(InspectSource(malformed, SourceFormat::Wav, info) == Status::DecodeError);

    const Array<uint8> wav = test::MakeSineWav(44100, 1, 4410, 440, 0.4);
    MemoryInput valid(wav);
    REQUIRE(InspectSource(valid, SourceFormat::Wav, info) == Status::Ok);
    REQUIRE(info.Frames == 4410);
}
TEST_CASE("Streamed WAV with an unknown data size measures only its samples", "[audio][source]")
{
    // Live recorders leave 0xFFFFFFFF in the data chunk, and the decoder then counts the remaining bytes.
    constexpr usize DATA_SIZE_OFFSET = 40;
    Array<uint8> wav = test::MakeSineWav(44100, 1, 4410, 440, 0.4);
    std::memset(wav.GetData() + DATA_SIZE_OFFSET, 0xFF, sizeof(uint32));
    SourceInfo resident;
    REQUIRE(InspectSource(wav, SourceFormat::Wav, resident) == Status::Ok);
    MemoryInput input(wav);
    SourceInfo streamed;
    REQUIRE(InspectSource(input, SourceFormat::Wav, streamed) == Status::Ok);
    REQUIRE(streamed.Frames == 4410);
    REQUIRE(streamed.Frames == resident.Frames);
}
TEST_CASE("Streamed FLAC metadata decodes without an end-relative seek", "[audio][source]")
{
    MemoryInput input(CONSTANT_FLAC);
    SourceInfo info;
    float32 peak[1]{};
    REQUIRE(InspectSource(input, SourceFormat::Flac, info, peak) == Status::Ok);
    REQUIRE(info.Frames == CONSTANT_FLAC_FRAMES);
    REQUIRE(info.SampleRate == 48000);
    REQUIRE(info.Channels == 1);
    REQUIRE(info.Peak == 0.5F);
}
TEST_CASE("Source metadata and direct loop conversion reject invalid bounds", "[audio][source]")
{
    const auto wav = test::MakeSineWav(44100, 1, 4410, 440, 0.4);
    SourceInfo info;
    float32 peaks[64];
    REQUIRE(InspectSource(wav, SourceFormat::Wav, info, peaks) == Status::Ok);
    REQUIRE(info.SampleRate == 44100);
    REQUIRE(info.Frames == 4410);
    REQUIRE(info.Channels == 1);
    REQUIRE(info.Peak > 0.3F);
    REQUIRE(InspectSource(wav, SourceFormat::Flac, info) == Status::DecodeError);
    REQUIRE(InspectSource(wav, static_cast<SourceFormat>(255), info) == Status::Unsupported);
    AudioSystem system;
    SystemConfig config;
    REQUIRE(system.Initialize(config) == Status::Ok);
    ClipDescriptor clip;
    clip.SourceLoopBegin = 100;
    clip.SourceLoopEnd = 4411;
    ClipHandle handle;
    REQUIRE(system.PrepareClip(wav, clip, handle) == Status::InvalidArgument);
    clip.SourceLoopBegin = 441;
    clip.SourceLoopEnd = 2205;
    REQUIRE(system.PrepareClip(wav, clip, handle) == Status::Ok);
    StreamDescriptor stream;
    stream.Looping = true;
    stream.SourceLoopEnd = 4411;
    StreamHandle source;
    REQUIRE(system.PrepareStream(wav, stream, source) == Status::InvalidArgument);
    stream.SourceLoopEnd = 4410;
    stream.Looping = false;
    REQUIRE(system.PrepareStream(wav, stream, source) == Status::InvalidArgument);
}

TEST_CASE("A held stem freezes every group cursor and a muted stem resumes in sync", "[audio][stream][music]")
{
    using namespace ludus::audio::internal;
    StreamData leader;
    StreamData muted;
    leader.Rate = DEFAULT_SAMPLE_RATE;
    leader.Members[0] = &leader;
    leader.Members[1] = &muted;
    leader.MemberCount = 2;
    leader.Gains[0] = 1;
    leader.Gains[1] = 0;
    leader.Chunks[0].Frames = 8;
    muted.Chunks[0].Frames = 8;
    leader.Chunks[0].Samples[0] = 0.25F;
    muted.Chunks[0].Samples[0] = 0.75F;
    leader.Written.store(1);
    float32 output[8]{};
    REQUIRE(leader.RenderGroup(output, {4, 1, false}, 0).Frames == 0);
    REQUIRE(leader.Offset == 0);
    REQUIRE(muted.Offset == 0);
    muted.Written.store(1);
    REQUIRE(leader.RenderGroup(output, {4, 1, false}, 4).Frames == 4);
    REQUIRE(leader.Offset == 4);
    REQUIRE(muted.Offset == 4);
    REQUIRE(output[0] > 0);
    REQUIRE(output[0] <= 0.25F);
    muted.Chunks[0].Error = true;
    const StreamResult failed = leader.RenderGroup(output, {1, 1, false}, 8);
    REQUIRE(failed.Error);
    REQUIRE(failed.Terminal);
    REQUIRE(leader.Offset == 4);
    REQUIRE(muted.Offset == 4);
}
