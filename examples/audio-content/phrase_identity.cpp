// Optional TVCG 29(8) phrase-identity check for issue #1226.
// Kept outside the main C6 validation gate.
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
constexpr uint32 BAR_FRAMES = BEAT_FRAMES * 4;
constexpr uint32 TRANSITION_FRAME = BAR_FRAMES * 2;
constexpr uint32 CAPTURE_FRAMES = BAR_FRAMES * 3;
constexpr uint32 ARRIVE_ACCENT_OFFSET = BEAT_FRAMES;
constexpr uint32 EXPLORE_ACCENT_OFFSET = 0;
constexpr uint32 RENDER_BLOCK = 512;
constexpr uint32 CADENCE_60HZ = DEFAULT_SAMPLE_RATE / 60;
constexpr uint32 CADENCE_30HZ = DEFAULT_SAMPLE_RATE / 30;
constexpr usize CHANNEL_COUNT = 2;
constexpr uint32 MAX_POLLS = 5000;
constexpr uint32 PRE_TRANSITION_OFFSET = 2400;
constexpr float32 POSITIVE_THRESHOLD = 0.2F;
constexpr float32 NEGATIVE_THRESHOLD = -0.2F;
constexpr uint32 MAX_MARKERS = 8;
constexpr int REPORT_PATH_ARGUMENT = 3;

struct PresentationMarker final
{
    ludus::content::ResourceId Section;
    uint64 SourceFrame = 0;
    uint64 PresentedFrame = 0;
    int32 Polarity = 0;
};

struct CadenceResult final
{
    uint32 CadenceFrames = 0;
    uint64 TransitionAppliedFrame = 0;
    uint32 WrongSectionCues = 0;
    uint32 DuplicateCues = 0;
    int64 MaxAudioOffsetFrames = 0;
    uint32 ControlWrongSectionCues = 0;
    uint32 MarkerCount = 0;
    PresentationMarker Markers[MAX_MARKERS]{};
};

bool IsSameSectionAndFrame(const PresentationMarker& first, const PresentationMarker& second)
{
    return first.Section.View() == second.Section.View() && first.SourceFrame == second.SourceFrame;
}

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

bool RunCadence(std::string_view root, uint32 cadenceFrames, Array<float32>& outSamples, CadenceResult& outResult)
{
    outResult = {};
    outResult.CadenceFrames = cadenceFrames;

    AudioSystem system;
    if (system.Initialize({}) != Status::Ok)
    {
        return false;
    }
    content::Loader loader(system);
    content::Lease scoreLease;
    content::Diagnostic diagnostic;
    const std::string_view buses[] = {"music"};
    const std::string_view groups[] = {"accents"};
    const content::Routing routing{buses, groups};
    if (loader.Begin(root, "music/phrase") != content::ContentStatus::Pending)
    {
        return false;
    }
    content::ContentStatus pollStatus = content::ContentStatus::Pending;
    for (uint32 i = 0; i < MAX_POLLS && pollStatus == content::ContentStatus::Pending; ++i)
    {
        pollStatus = loader.Poll(routing, scoreLease, diagnostic);
        if (pollStatus == content::ContentStatus::Pending)
        {
            nanosleep(&REFILL_INTERVAL, nullptr);
        }
    }
    if (pollStatus != content::ContentStatus::Ok)
    {
        std::fprintf(stderr, "Failed to acquire music/phrase at %s\n", diagnostic.Field);
        return false;
    }

    content::MusicDirector director(system, loader);
    if (director.Start(scoreLease, 1.0F) != Status::Ok)
    {
        return false;
    }
    if (outSamples.TryResize(static_cast<usize>(CAPTURE_FRAMES) * CHANNEL_COUNT) == false)
    {
        return false;
    }

    uint32 position = 0;
    uint32 nextPresentation = cadenceFrames;
    bool isTransitionRequested = false;
    bool isTransitionObserved = false;
    VoiceHandle incoming;
    uint64 appliedFrame = 0;

    // Fixture-owned presentation markers for loop start, loop repeat, and incoming phrase.
    uint32 emittedCount = 0;
    PresentationMarker emitted[MAX_MARKERS]{};
    const auto recordMarker = [&](uint64 sourceFrame, std::string_view section, int32 polarity) {
        if (emittedCount >= MAX_MARKERS)
        {
            return;
        }
        const uint64 presentedFrame =
            ((sourceFrame + cadenceFrames - 1) / cadenceFrames) * static_cast<uint64>(cadenceFrames);
        PresentationMarker& marker = emitted[emittedCount];
        (void)marker.Section.Set(section);
        marker.SourceFrame = sourceFrame;
        marker.PresentedFrame = presentedFrame;
        marker.Polarity = polarity;
        ++emittedCount;
    };

    recordMarker(EXPLORE_ACCENT_OFFSET, "explore", 1);
    recordMarker(static_cast<uint64>(BAR_FRAMES) + EXPLORE_ACCENT_OFFSET, "explore", 1);

    while (position < CAPTURE_FRAMES)
    {
        const uint32 count = math::Min(RENDER_BLOCK, CAPTURE_FRAMES - position);
        if (system.RenderOffline(
                std::span(outSamples).subspan(static_cast<usize>(position) * CHANNEL_COUNT, count * CHANNEL_COUNT),
                ChannelLayout::Stereo,
                BufferLayout::Interleaved,
                count) != Status::Ok)
        {
            return false;
        }
        position += count;
        if (position >= nextPresentation)
        {
            nextPresentation += cadenceFrames;
            const Status serviceStatus = director.Service();
            if (serviceStatus != Status::Ok && serviceStatus != Status::Pending)
            {
                std::fprintf(stderr, "Service failed at %u: %s\n", position, ToString(serviceStatus));
                return false;
            }
            if (isTransitionRequested == false && position >= TRANSITION_FRAME - PRE_TRANSITION_OFFSET)
            {
                isTransitionRequested = true;
                if (director.SelectState("arrived", { .RequestedFrame = TRANSITION_FRAME - 1 }) != Status::Ok)
                {
                    std::fprintf(stderr, "SelectState failed at %u\n", position);
                    return false;
                }
                incoming = director.GetTransport().Incoming;
            }
            if (isTransitionRequested == true && isTransitionObserved == false &&
                director.GetTransport().ActiveSection.View() == "arrive")
            {
                VoiceInfo info;
                if (system.GetVoiceInfo(incoming, info) != Status::Ok)
                {
                    return false;
                }
                isTransitionObserved = true;
                appliedFrame = info.StartFrame;
                recordMarker(appliedFrame + ARRIVE_ACCENT_OFFSET, "arrive", -1);
            }
        }
        nanosleep(&REFILL_INTERVAL, nullptr);
    }

    if (isTransitionObserved == false || appliedFrame != TRANSITION_FRAME)
    {
        const content::MusicTransport transport = director.GetTransport();
        std::fprintf(stderr,
                     "Transition did not apply at %u (got %llu, requested=%d, observed=%d, section=%s, hasPlan=%d, "
                     "boundary=%llu)\n",
                     TRANSITION_FRAME,
                     static_cast<unsigned long long>(appliedFrame),
                     isTransitionRequested == true ? 1 : 0,
                     isTransitionObserved == true ? 1 : 0,
                     transport.ActiveSection.Data,
                     transport.HasPlan == true ? 1 : 0,
                     static_cast<unsigned long long>(transport.BoundaryFrame));
        return false;
    }

    // Independently locate PCM phrase-accent transients on the right channel.
    struct DetectedTransient final
    {
        uint64 Frame = 0;
        int32 Polarity = 0;
    };
    DetectedTransient detected[MAX_MARKERS]{};
    uint32 detectedCount = 0;
    for (uint32 frame = 0; frame < CAPTURE_FRAMES; ++frame)
    {
        const float32 right = outSamples[static_cast<usize>(frame) * CHANNEL_COUNT + 1];
        if ((right > POSITIVE_THRESHOLD || right < NEGATIVE_THRESHOLD) && detectedCount < MAX_MARKERS)
        {
            detected[detectedCount].Frame = frame;
            detected[detectedCount].Polarity = right > 0.0F ? 1 : -1;
            ++detectedCount;
        }
    }

    if (detectedCount != emittedCount)
    {
        std::fprintf(stderr, "Detected %u transients vs %u markers\n", detectedCount, emittedCount);
        return false;
    }

    outResult.TransitionAppliedFrame = appliedFrame;
    outResult.MarkerCount = emittedCount;
    for (uint32 i = 0; i < emittedCount; ++i)
    {
        outResult.Markers[i] = emitted[i];
        if (emitted[i].Polarity != detected[i].Polarity)
        {
            ++outResult.WrongSectionCues;
        }
        const int64 offset = static_cast<int64>(emitted[i].SourceFrame) - static_cast<int64>(detected[i].Frame);
        const int64 magnitude = offset < 0 ? -offset : offset;
        if (magnitude > outResult.MaxAudioOffsetFrames)
        {
            outResult.MaxAudioOffsetFrames = magnitude;
        }
        for (uint32 j = 0; j < i; ++j)
        {
            if (IsSameSectionAndFrame(emitted[i], emitted[j]) == true)
            {
                ++outResult.DuplicateCues;
            }
        }
    }

    // Negative control: same beat grid at appliedFrame, but marker falsely refers to outgoing phrase.
    PresentationMarker controlMarker;
    (void)controlMarker.Section.Set("explore");
    controlMarker.SourceFrame = appliedFrame + EXPLORE_ACCENT_OFFSET;
    controlMarker.Polarity = 1;
    if (controlMarker.Polarity != detected[emittedCount - 1].Polarity ||
        controlMarker.SourceFrame != detected[emittedCount - 1].Frame)
    {
        outResult.ControlWrongSectionCues = 1;
    }
    return true;
}

void WriteCadenceJson(std::FILE* file, const CadenceResult& result, bool isLast)
{
    std::fprintf(file,
                 "    {\n"
                 "      \"cadence_frames\": %u,\n"
                 "      \"transition_applied_frame\": %llu,\n"
                 "      \"wrong_section_cues\": %u,\n"
                 "      \"duplicate_cues\": %u,\n"
                 "      \"max_audio_offset_frames\": %lld,\n"
                 "      \"control_wrong_section_cues\": %u,\n"
                 "      \"markers\": [\n",
                 result.CadenceFrames,
                 static_cast<unsigned long long>(result.TransitionAppliedFrame),
                 result.WrongSectionCues,
                 result.DuplicateCues,
                 static_cast<long long>(result.MaxAudioOffsetFrames),
                 result.ControlWrongSectionCues);
    for (uint32 i = 0; i < result.MarkerCount; ++i)
    {
        const PresentationMarker& marker = result.Markers[i];
        std::fprintf(file,
                     "        {\"section\": \"%s\", \"source_frame\": %llu, \"presented_frame\": %llu, \"polarity\": "
                     "%d}%s\n",
                     marker.Section.Data,
                     static_cast<unsigned long long>(marker.SourceFrame),
                     static_cast<unsigned long long>(marker.PresentedFrame),
                     marker.Polarity,
                     i + 1 == result.MarkerCount ? "" : ",");
    }
    std::fprintf(file, "      ]\n    }%s\n", isLast == true ? "" : ",");
}
} // namespace

int main(int argumentCount, char** arguments)
{
    constexpr int REQUIRED_ARGUMENTS = 4;
    if (argumentCount != REQUIRED_ARGUMENTS)
    {
        std::fprintf(stderr, "Usage: %s <content-root> <capture.f32> <report.json>\n", arguments[0]);
        return 1;
    }

    Array<float32> sixtySamples;
    Array<float32> thirtySamples;
    CadenceResult sixtyResult;
    CadenceResult thirtyResult;
    if (RunCadence(arguments[1], CADENCE_60HZ, sixtySamples, sixtyResult) == false ||
        RunCadence(arguments[1], CADENCE_30HZ, thirtySamples, thirtyResult) == false)
    {
        return 1;
    }
    if (sixtyResult.WrongSectionCues != 0 || thirtyResult.WrongSectionCues != 0 || sixtyResult.DuplicateCues != 0 ||
        thirtyResult.DuplicateCues != 0 || sixtyResult.MaxAudioOffsetFrames != 0 ||
        thirtyResult.MaxAudioOffsetFrames != 0 || sixtyResult.ControlWrongSectionCues != 1 ||
        thirtyResult.ControlWrongSectionCues != 1)
    {
        return 1;
    }
    if (WriteFloatFile(arguments[2], sixtySamples) == false)
    {
        return 1;
    }
    std::FILE* reportFileOrNull = std::fopen(arguments[REPORT_PATH_ARGUMENT], "wb");
    if (reportFileOrNull == nullptr)
    {
        return 1;
    }
    std::fputs("{\n  \"cadences\": [\n", reportFileOrNull);
    WriteCadenceJson(reportFileOrNull, sixtyResult, false);
    WriteCadenceJson(reportFileOrNull, thirtyResult, true);
    std::fputs("  ]\n}\n", reportFileOrNull);
    if (std::fclose(reportFileOrNull) != 0)
    {
        return 1;
    }
    std::printf("cadence=%u wrong=%u duplicates=%u offset=%lld control_wrong=%u\n",
                sixtyResult.CadenceFrames,
                sixtyResult.WrongSectionCues,
                sixtyResult.DuplicateCues,
                static_cast<long long>(sixtyResult.MaxAudioOffsetFrames),
                sixtyResult.ControlWrongSectionCues);
    std::printf("cadence=%u wrong=%u duplicates=%u offset=%lld control_wrong=%u\n",
                thirtyResult.CadenceFrames,
                thirtyResult.WrongSectionCues,
                thirtyResult.DuplicateCues,
                static_cast<long long>(thirtyResult.MaxAudioOffsetFrames),
                thirtyResult.ControlWrongSectionCues);
    return 0;
}
