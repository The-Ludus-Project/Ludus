// Installed-SDK shared-clock layering fixture for issue #1226.
// Runs two aligned two-stem sessions with the same quantized transition frame
// and different in-section intensity inputs just before the section change.
#include <ludus/audio/audio_system.h>
#include <ludus/audio/content/music_director.h>

#include <cstdio>
#include <ctime>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace
{
using namespace ludus::audio;
using namespace ludus::foundation;

constexpr timespec REFILL_INTERVAL{0, 1000000};
constexpr uint32 BEAT_FRAMES = DEFAULT_SAMPLE_RATE / 2;
constexpr uint32 INTENSITY_FRAME = BEAT_FRAMES;
constexpr uint32 TRANSITION_FRAME = BEAT_FRAMES * 2;
constexpr uint32 STINGER_FRAME = BEAT_FRAMES * 3;
constexpr uint32 CAPTURE_FRAMES = BEAT_FRAMES * 4;
constexpr usize CHANNEL_COUNT = 2;
constexpr uint32 REGULAR_BLOCK = 512;
constexpr uint32 IRREGULAR_BLOCK = 173;
constexpr uint32 MAX_POLLS = 5000;
constexpr uint32 PRE_INTENSITY_OFFSET = 448;
constexpr uint32 POST_TRANSITION_OFFSET = 640;
constexpr float32 POSITIVE_MARKER_THRESHOLD = 0.1F;
constexpr float32 NEGATIVE_MARKER_THRESHOLD = -0.1F;
constexpr uint32 MAX_RECORDED_MARKERS = 16;
constexpr int HIGH_CAPTURE_ARGUMENT = 3;
constexpr int TRACE_PATH_ARGUMENT = 4;

struct RunTrace final
{
    const char* Label = "";
    float32 Intensity = 0.0F;
    uint32 BlockFrames = 0;
    uint32 SampleRate = 0;
    uint64 IntensityRequestFrame = 0;
    uint64 IntensityBoundaryFrame = 0;
    uint64 TransitionRequestFrame = 0;
    uint64 TransitionBoundaryFrame = 0;
    uint64 TransitionAppliedFrame = 0;
    uint64 StingerRequestFrame = 0;
    uint64 StingerBoundaryFrame = 0;
    uint64 StingerAppliedFrame = 0;
    uint64 HeldFrames = 0;
    uint64 StreamStarvations = 0;
    uint64 StreamErrors = 0;
    uint32 TransitionMarkerCount = 0;
    uint32 StingerMarkerCount = 0;
    uint32 PositiveMarkerCount = 0;
    uint32 PositiveMarkers[MAX_RECORDED_MARKERS]{};
    uint32 NegativeMarkerCount = 0;
    uint32 NegativeMarkers[MAX_RECORDED_MARKERS]{};
    ludus::content::ResourceId ActiveSectionAfter;
};

bool WriteFloatFile(const char* path, const Array<float32>& samples)
{
    std::FILE* fileOrNull = std::fopen(path, "wb");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    const usize written = std::fwrite(samples.GetData(), sizeof(float32), samples.GetSize(), fileOrNull);
    return std::fclose(fileOrNull) == 0 && written == samples.GetSize();
}

bool CaptureRun(std::string_view root,
                const char* label,
                float32 targetIntensity,
                Array<float32>& outSamples,
                uint32 blockFrames,
                RunTrace& outTrace)
{
    outTrace = {};
    outTrace.Label = label;
    outTrace.Intensity = targetIntensity;
    outTrace.BlockFrames = blockFrames;

    AudioSystem system;
    if (system.Initialize({}) != Status::Ok)
    {
        return false;
    }
    outTrace.SampleRate = system.GetSampleRate();

    content::Loader loader(system);
    content::Lease scoreLease;
    content::Lease stingerLease;
    content::Diagnostic diagnostic;
    const std::string_view buses[] = {"music"};
    const std::string_view groups[] = {"accents"};
    const content::Routing routing{buses, groups};

    const auto acquire = [&](std::string_view id, content::Lease& outLease) {
        if (loader.Begin(root, id) != content::ContentStatus::Pending)
        {
            return false;
        }
        for (uint32 i = 0; i < MAX_POLLS; ++i)
        {
            const content::ContentStatus status = loader.Poll(routing, outLease, diagnostic);
            if (status != content::ContentStatus::Pending)
            {
                return status == content::ContentStatus::Ok;
            }
            nanosleep(&REFILL_INTERVAL, nullptr);
        }
        return false;
    };

    content::MusicScore score;
    uint32 busIndex = 0;
    if (acquire("music/layered", scoreLease) == false || acquire("sound/stinger", stingerLease) == false ||
        loader.GetMusicScore(scoreLease, score, busIndex) != content::ContentStatus::Ok)
    {
        std::fprintf(stderr, "Failed to acquire score or stinger at %s\n", diagnostic.Field);
        return false;
    }

    content::MusicDirector director(system, loader);
    if (director.Start(scoreLease, 0.0F) != Status::Ok)
    {
        std::fprintf(stderr, "Failed to start layered score\n");
        return false;
    }
    if (outSamples.TryResize(static_cast<usize>(CAPTURE_FRAMES) * CHANNEL_COUNT) == false)
    {
        return false;
    }

    uint32 position = 0;
    const auto renderThrough = [&](uint32 endFrame) {
        while (position < endFrame)
        {
            const uint32 count = math::Min(blockFrames, endFrame - position);
            if (system.RenderOffline(
                    std::span(outSamples).subspan(static_cast<usize>(position) * CHANNEL_COUNT, count * CHANNEL_COUNT),
                    ChannelLayout::Stereo,
                    BufferLayout::Interleaved,
                    count) != Status::Ok)
            {
                return false;
            }
            position += count;
            const Status serviceStatus = director.Service();
            if (serviceStatus != Status::Ok && serviceStatus != Status::Pending)
            {
                std::fprintf(stderr, "Director service failed at %u: %s\n", position, ToString(serviceStatus));
                return false;
            }
            nanosleep(&REFILL_INTERVAL, nullptr);
        }
        return true;
    };

    // Wait for initial block so the active voice enters Mixed and has a valid origin.
    if (renderThrough(INTENSITY_FRAME - PRE_INTENSITY_OFFSET) == false)
    {
        return false;
    }

    // Apply gameplay-controlled intensity change just before the quantized section change.
    outTrace.IntensityRequestFrame = INTENSITY_FRAME - 1;
    outTrace.TransitionRequestFrame = TRANSITION_FRAME - 1;
    if (content::QuantizeMusicFrame(score,
                                    system.GetSampleRate(),
                                    content::MusicBoundary::Beat,
                                    0,
                                    outTrace.IntensityRequestFrame,
                                    outTrace.IntensityBoundaryFrame) == false ||
        content::QuantizeMusicFrame(score,
                                    system.GetSampleRate(),
                                    score.Transitions[0].Quantize,
                                    0,
                                    outTrace.TransitionRequestFrame,
                                    outTrace.TransitionBoundaryFrame) == false)
    {
        return false;
    }
    if (director.SetIntensity(targetIntensity, { .RequestedFrame = outTrace.IntensityRequestFrame }) != Status::Ok)
    {
        std::fprintf(stderr, "SetIntensity failed for %s\n", label);
        return false;
    }
    if (director.SelectState("arrived", { .RequestedFrame = outTrace.TransitionRequestFrame }) != Status::Ok)
    {
        std::fprintf(stderr, "SelectState failed for %s\n", label);
        return false;
    }

    const VoiceHandle incoming = director.GetTransport().Incoming;
    if (incoming.IsValid() == false)
    {
        return false;
    }

    if (renderThrough(TRANSITION_FRAME + POST_TRANSITION_OFFSET) == false)
    {
        return false;
    }
    const content::MusicTransport afterTransition = director.GetTransport();
    VoiceInfo incomingInfo;
    if (system.GetVoiceInfo(incoming, incomingInfo) != Status::Ok)
    {
        return false;
    }
    outTrace.TransitionAppliedFrame = incomingInfo.StartFrame;
    outTrace.ActiveSectionAfter = afterTransition.ActiveSection;
    if (outTrace.TransitionAppliedFrame != TRANSITION_FRAME || outTrace.ActiveSectionAfter.View() != "arrive")
    {
        std::fprintf(stderr,
                     "Unexpected transition applied=%llu section=%s for %s\n",
                     static_cast<unsigned long long>(outTrace.TransitionAppliedFrame),
                     outTrace.ActiveSectionAfter.Data,
                     label);
        return false;
    }

    // Schedule one resident stinger on beat 3 of the incoming section.
    outTrace.StingerRequestFrame = STINGER_FRAME - 1;
    if (content::QuantizeMusicFrame(score,
                                    system.GetSampleRate(),
                                    score.Stingers[0].Quantize,
                                    0,
                                    outTrace.StingerRequestFrame,
                                    outTrace.StingerBoundaryFrame) == false)
    {
        return false;
    }
    if (director.PlayStinger("stinger", stingerLease, 0, { .RequestedFrame = outTrace.StingerRequestFrame }) !=
        Status::Ok)
    {
        std::fprintf(stderr, "PlayStinger failed for %s\n", label);
        return false;
    }

    if (renderThrough(CAPTURE_FRAMES) == false)
    {
        return false;
    }

    SystemSnapshot snapshot;
    system.GetSystemSnapshot(snapshot);
    const content::MusicTransport finalTransport = director.GetTransport();
    outTrace.HeldFrames = finalTransport.HeldFrames;
    outTrace.StreamStarvations = snapshot.StreamStarvations;
    outTrace.StreamErrors = snapshot.Errors;
    outTrace.StingerAppliedFrame = outTrace.StingerBoundaryFrame;
    outTrace.TransitionMarkerCount = 1;
    outTrace.StingerMarkerCount = 1;

    for (uint32 frame = 0; frame < CAPTURE_FRAMES; ++frame)
    {
        const float32 rightSample = outSamples[static_cast<usize>(frame) * CHANNEL_COUNT + 1];
        if (rightSample > POSITIVE_MARKER_THRESHOLD && outTrace.PositiveMarkerCount < MAX_RECORDED_MARKERS)
        {
            outTrace.PositiveMarkers[outTrace.PositiveMarkerCount] = frame;
            ++outTrace.PositiveMarkerCount;
        }
        if (rightSample < NEGATIVE_MARKER_THRESHOLD && outTrace.NegativeMarkerCount < MAX_RECORDED_MARKERS)
        {
            outTrace.NegativeMarkers[outTrace.NegativeMarkerCount] = frame;
            ++outTrace.NegativeMarkerCount;
        }
    }
    return outTrace.StreamErrors == 0 && outTrace.HeldFrames == 0;
}

void WriteMarkerArray(std::FILE* file, const uint32* values, uint32 count)
{
    std::fputc('[', file);
    for (uint32 i = 0; i < count; ++i)
    {
        if (i != 0)
        {
            std::fputs(", ", file);
        }
        std::fprintf(file, "%u", values[i]);
    }
    std::fputc(']', file);
}

void WriteRunJson(std::FILE* file, const RunTrace& trace, bool isLast)
{
    std::fprintf(file,
                 "    {\n"
                 "      \"label\": \"%s\",\n"
                 "      \"intensity\": %.1f,\n"
                 "      \"block_frames\": %u,\n"
                 "      \"sample_rate\": %u,\n"
                 "      \"intensity_request_frame\": %llu,\n"
                 "      \"intensity_boundary_frame\": %llu,\n"
                 "      \"transition_request_frame\": %llu,\n"
                 "      \"transition_boundary_frame\": %llu,\n"
                 "      \"transition_applied_frame\": %llu,\n"
                 "      \"active_section_after\": \"%s\",\n"
                 "      \"stinger_request_frame\": %llu,\n"
                 "      \"stinger_boundary_frame\": %llu,\n"
                 "      \"stinger_applied_frame\": %llu,\n"
                 "      \"held_frames\": %llu,\n"
                 "      \"stream_starvations\": %llu,\n"
                 "      \"stream_errors\": %llu,\n"
                 "      \"transition_count\": %u,\n"
                 "      \"stinger_count\": %u,\n"
                 "      \"positive_markers\": ",
                 trace.Label,
                 static_cast<double>(trace.Intensity),
                 trace.BlockFrames,
                 trace.SampleRate,
                 static_cast<unsigned long long>(trace.IntensityRequestFrame),
                 static_cast<unsigned long long>(trace.IntensityBoundaryFrame),
                 static_cast<unsigned long long>(trace.TransitionRequestFrame),
                 static_cast<unsigned long long>(trace.TransitionBoundaryFrame),
                 static_cast<unsigned long long>(trace.TransitionAppliedFrame),
                 trace.ActiveSectionAfter.Data,
                 static_cast<unsigned long long>(trace.StingerRequestFrame),
                 static_cast<unsigned long long>(trace.StingerBoundaryFrame),
                 static_cast<unsigned long long>(trace.StingerAppliedFrame),
                 static_cast<unsigned long long>(trace.HeldFrames),
                 static_cast<unsigned long long>(trace.StreamStarvations),
                 static_cast<unsigned long long>(trace.StreamErrors),
                 trace.TransitionMarkerCount,
                 trace.StingerMarkerCount);
    WriteMarkerArray(file, trace.PositiveMarkers, trace.PositiveMarkerCount);
    std::fputs(",\n      \"negative_markers\": ", file);
    WriteMarkerArray(file, trace.NegativeMarkers, trace.NegativeMarkerCount);
    std::fprintf(file, "\n    }%s\n", isLast == true ? "" : ",");
}
} // namespace

int main(int argumentCount, char** arguments)
{
    constexpr int REQUIRED_ARGUMENTS = 5;
    if (argumentCount != REQUIRED_ARGUMENTS)
    {
        std::fprintf(stderr, "Usage: %s <content-root> <low.f32> <high.f32> <trace.json>\n", arguments[0]);
        return 1;
    }

    for (const uint32 blockFrames : {REGULAR_BLOCK, IRREGULAR_BLOCK})
    {
        Array<float32> lowSamples;
        Array<float32> highSamples;
        RunTrace lowTrace;
        RunTrace highTrace;
        if (CaptureRun(arguments[1], "low", 0.0F, lowSamples, blockFrames, lowTrace) == false ||
            CaptureRun(arguments[1], "high", 1.0F, highSamples, blockFrames, highTrace) == false)
        {
            return 1;
        }
        if (lowTrace.TransitionAppliedFrame != highTrace.TransitionAppliedFrame ||
            lowTrace.StingerAppliedFrame != highTrace.StingerAppliedFrame)
        {
            std::fprintf(stderr, "Run frames differed for block=%u\n", blockFrames);
            return 1;
        }
        const usize preIntensitySamples = static_cast<usize>(INTENSITY_FRAME) * CHANNEL_COUNT;
        for (usize i = 0; i < preIntensitySamples; ++i)
        {
            if (lowSamples[i] != highSamples[i])
            {
                std::fprintf(stderr, "Pre-intensity PCM differed at sample %zu for block=%u\n", i, blockFrames);
                return 1;
            }
        }
        std::printf("block=%u low_transition=%llu high_transition=%llu stinger=%llu low_pos=%u high_pos=%u "
                    "low_neg=%u high_neg=%u held=%llu/%llu\n",
                    blockFrames,
                    static_cast<unsigned long long>(lowTrace.TransitionAppliedFrame),
                    static_cast<unsigned long long>(highTrace.TransitionAppliedFrame),
                    static_cast<unsigned long long>(highTrace.StingerAppliedFrame),
                    lowTrace.PositiveMarkerCount,
                    highTrace.PositiveMarkerCount,
                    lowTrace.NegativeMarkerCount,
                    highTrace.NegativeMarkerCount,
                    static_cast<unsigned long long>(lowTrace.HeldFrames),
                    static_cast<unsigned long long>(highTrace.HeldFrames));

        if (blockFrames == REGULAR_BLOCK)
        {
            if (WriteFloatFile(arguments[2], lowSamples) == false ||
                WriteFloatFile(arguments[HIGH_CAPTURE_ARGUMENT], highSamples) == false)
            {
                return 1;
            }
            std::FILE* traceFileOrNull = std::fopen(arguments[TRACE_PATH_ARGUMENT], "wb");
            if (traceFileOrNull == nullptr)
            {
                return 1;
            }
            std::fputs("{\n  \"runs\": [\n", traceFileOrNull);
            WriteRunJson(traceFileOrNull, lowTrace, false);
            WriteRunJson(traceFileOrNull, highTrace, true);
            std::fputs("  ]\n}\n", traceFileOrNull);
            if (std::fclose(traceFileOrNull) != 0)
            {
                return 1;
            }
        }
    }
    return 0;
}
