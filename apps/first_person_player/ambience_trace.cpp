#include "ambience_trace.h"

#include "ambience_zone_playback.h"

#include <ludus/audio/audio_system.h>
#include <ludus/content/content.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <span>
#include <string_view>

namespace ludus::first_person
{
using namespace foundation;
namespace mix = gameplay::ambience;

namespace
{
constexpr uint64 SAMPLES_PER_SECOND = 10;
constexpr uint64 SAMPLE_INTERVAL_TICKS = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND / SAMPLES_PER_SECOND;
constexpr usize MAX_MINUTES = 30;
constexpr usize SECONDS_PER_MINUTE = 60;
constexpr usize MAX_SAMPLES = MAX_MINUTES * SECONDS_PER_MINUTE * SAMPLES_PER_SECOND;
constexpr usize MAX_EVENTS = usize{16} * 1024;
/// Longest JSON spelling of one number with its separator.
constexpr usize NUMBER_BYTES = 32;
constexpr usize SAMPLE_COLUMNS = 6;
constexpr usize EVENT_BYTES = 96;
constexpr usize HEADER_BYTES = 1024;
} // namespace

bool AmbienceTrace::Record(AmbienceZonePlayback& inoutZones, const math::Vector3d& listenerWorld) noexcept
{
    const mix::AmbienceMixer& mixer = inoutZones.GetMixer();
    const BorrowedView<const mix::AmbienceEvent> events = mixer.GetEvents();
    const usize kept = math::Min(events.GetSize(), MAX_EVENTS - mEvents.GetSize());
    for (usize i = 0; i < kept; ++i)
    {
        if (mEvents.TryAdd(events[i]) == false)
        {
            return false;
        }
    }
    mDroppedEvents += mixer.GetDroppedEventCount() + (events.GetSize() - kept);
    inoutZones.ClearEvents();
    const uint32 voices = inoutZones.GetPlayingVoiceCount();
    mMaximumVoices = math::Max(mMaximumVoices, voices);
    if (mixer.GetTick() < mNextSampleTick)
    {
        return true;
    }
    if (mSamples.GetSize() == MAX_SAMPLES)
    {
        mIsTruncated = true;
        return true;
    }
    mNextSampleTick = mixer.GetTick() + SAMPLE_INTERVAL_TICKS;
    for (usize i = 0; i < mixer.GetCues().GetSize(); ++i)
    {
        if (mGains.TryAdd(inoutZones.GetAcceptedGain(i)) == false)
        {
            return false;
        }
    }
    return mSamples.TryAdd({ .Tick = mixer.GetTick(), .ListenerWorld = listenerWorld, .Voices = voices });
}

bool AmbienceTrace::TryWrite(const AmbienceZonePlayback& zones,
                             const audio::AudioSystem& system,
                             Array<uint8>& outBytes) const noexcept
{
    const BorrowedView<const mix::AmbienceCueMix> cues = zones.GetMixer().GetCues();
    Array<uint8> bytes;
    if (bytes.TryResize(HEADER_BYTES + cues.GetSize() * content::MAX_RESOURCE_ID_BYTES +
                        mSamples.GetSize() * (SAMPLE_COLUMNS + cues.GetSize()) * NUMBER_BYTES +
                        mEvents.GetSize() * EVENT_BYTES) == false)
    {
        return false;
    }
    parsing::JsonWriter writer({bytes.GetData(), bytes.GetSize()});
    writer.Raw(R"({"version":1,"cues":[)");
    for (usize i = 0; i < cues.GetSize(); ++i)
    {
        writer.Raw(i == 0 ? "" : ",");
        writer.String(cues[i].Cue.View());
    }
    writer.Raw(R"(],"maximumVoices":)");
    writer.Integer(mMaximumVoices);
    writer.Raw(R"(,"truncated":)");
    writer.Raw(mIsTruncated == true ? "true" : "false");
    writer.Raw(R"(,"droppedEvents":)");
    writer.Integer(mDroppedEvents);
    writer.Raw(R"(,"events":[)");
    for (usize i = 0; i < mEvents.GetSize(); ++i)
    {
        writer.Raw(i == 0 ? "[" : ",[");
        writer.Integer(mEvents[i].Tick);
        writer.Raw(",");
        writer.String(mix::GetAmbienceEventName(mEvents[i].Kind));
        writer.Raw(",");
        writer.Integer(mEvents[i].Cue);
        writer.Raw("]");
    }
    // Each sample is the tick, the listener in metres, the voices and one gain for each cue.
    writer.Raw(R"(],"samples":[)");
    for (usize i = 0; i < mSamples.GetSize(); ++i)
    {
        writer.Raw(i == 0 ? "[" : ",[");
        writer.Integer(mSamples[i].Tick);
        writer.Raw(",");
        writer.Number(mSamples[i].ListenerWorld.X);
        writer.Raw(",");
        writer.Number(mSamples[i].ListenerWorld.Y);
        writer.Raw(",");
        writer.Number(mSamples[i].ListenerWorld.Z);
        writer.Raw(",");
        writer.Integer(mSamples[i].Voices);
        for (usize cue = 0; cue < cues.GetSize(); ++cue)
        {
            writer.Raw(",");
            writer.Number(mGains[i * cues.GetSize() + cue]);
        }
        writer.Raw("]");
    }
    audio::SystemSnapshot audio;
    system.GetSystemSnapshot(audio);
    writer.Raw(R"(],"audio":{"renderFrames":)");
    writer.Integer(audio.RenderFrame);
    writer.Raw(R"(,"sampleRate":)");
    writer.Integer(audio.SampleRate);
    writer.Raw(R"(,"starvations":)");
    writer.Integer(audio.StreamStarvations);
    writer.Raw(R"(,"endedStreams":)");
    writer.Integer(audio.EofEvents);
    writer.Raw(R"(,"clippedFrames":)");
    writer.Integer(audio.PreClipFrames);
    writer.Raw(R"(,"errors":)");
    writer.Integer(audio.Errors);
    writer.Raw("}}");
    std::span<const uint8> output;
    if (writer.Finish(output) != parsing::ParseStatus::Ok || bytes.TryResize(output.size()) == false)
    {
        return false;
    }
    outBytes.Swap(bytes);
    return true;
}
} // namespace ludus::first_person
