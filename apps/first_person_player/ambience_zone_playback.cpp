#include "ambience_zone_playback.h"

#include <ludus/audio/content/definitions.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::first_person
{
using namespace foundation;
namespace zone_format = content::ambience;
namespace mix = gameplay::ambience;

namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_ZONES, "AmbienceZones");
constexpr usize BUS_COUNT = 3;
constexpr StaticArray<std::string_view, BUS_COUNT> BUS_NAMES{{"master", "sfx", "music"}};
/// Each gain change glides over this long. It spans several presented frames, so a slow frame is not heard as a step.
constexpr uint32 GAIN_RAMP_MILLISECONDS = 50;
constexpr uint32 MILLISECONDS_PER_SECOND = 1000;
/// Gain change that is sent to the audio system; smaller ones are inaudible.
constexpr float64 GAIN_STEP = 1.0e-5;
/// Most ticks mixed for one presented frame. A longer hitch fades on from where it was.
constexpr uint32 MAX_TICKS_PER_UPDATE = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND / 4;
/// Longest wait of a scripted walk for the files of one cue.
constexpr uint64 CUE_WAIT_SECONDS = 10;
} // namespace

AmbienceZonePlayback::AmbienceZonePlayback(audio::AudioSystem& inoutSystem) noexcept
    : mSystem(inoutSystem), mLoader(inoutSystem)
{
}

AmbienceZonePlayback::~AmbienceZonePlayback() noexcept
{
    mLoader.Cancel();
    for (usize i = 0; i < mTracks.GetSize(); ++i)
    {
        const bool hasLease = mTracks[i].State == TrackState::Loaded || mTracks[i].State == TrackState::Playing;
        stopVoice(i);
        if (hasLease == true)
        {
            static_cast<void>(mLoader.Release(mTracks[i].Lease));
        }
    }
}

bool AmbienceZonePlayback::TryConfigure(const zone_format::AmbienceZones& zones,
                                        std::string_view root,
                                        uint32 voiceLimit)
{
    if (mTracks.IsEmpty() == false || mRoot.TryAssign(root) != StringStatus::Ok ||
        mMixer.TryConfigure(zones, voiceLimit, content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND) == false)
    {
        return false;
    }
    for (usize i = 0; i < mMixer.GetCues().GetSize(); ++i)
    {
        const bool isAdded = mTracks.TryAdd({});
        LUDUS_ASSERT(isAdded == true);
        static_cast<void>(isAdded);
    }
    return true;
}

void AmbienceZonePlayback::Service(const AmbienceZoneUpdate& update) noexcept
{
    mLoader.Service();
    serviceLoading();
    const uint32 ticks = update.IsPaused == true ? 0 : math::Min(update.Ticks, MAX_TICKS_PER_UPDATE);
    for (uint32 i = 0; i < ticks; ++i)
    {
        mMixer.Advance(update.Listener);
        applyDecisions();
        if (update.ShouldWaitForCues == true)
        {
            waitForStarts();
        }
    }
    for (usize i = 0; i < mTracks.GetSize(); ++i)
    {
        checkVoice(i);
        applyGain(i, update.IsPaused);
    }
    beginLoading();
}

void AmbienceZonePlayback::Restart() noexcept
{
    mMixer.Reset();
    for (usize i = 0; i < mTracks.GetSize(); ++i)
    {
        stopVoice(i);
    }
}

float64 AmbienceZonePlayback::GetAcceptedGain(usize cue) const noexcept
{
    return cue < mTracks.GetSize() ? mTracks[cue].AcceptedGain : 0;
}

uint32 AmbienceZonePlayback::GetPlayingVoiceCount() const noexcept
{
    uint32 count = 0;
    for (const Track& track : mTracks)
    {
        count += track.State == TrackState::Playing ? 1U : 0U;
    }
    return count;
}

bool AmbienceZonePlayback::isStarting(usize cue) const noexcept
{
    return mMixer.GetCues()[cue].State == mix::AmbienceCueState::Starting;
}

void AmbienceZonePlayback::fail(usize cue) noexcept
{
    stopVoice(cue);
    mTracks[cue].State = TrackState::Broken;
    mMixer.ReportUnavailable(cue);
    const content::ResourceId& name = mMixer.GetCues()[cue].Cue;
    for (usize i = 0; i < mMixer.GetZones().GetSize(); ++i)
    {
        if (mMixer.GetZones()[i].Cue == cue)
        {
            LUDUS_LOG_ERROR(LOG_ZONES,
                            "Ambience zone \"{}\" cannot play {}. Restore the cue in Audio content or bind the zone to "
                            "another cue in Environment > Ambience Zones, then prepare the World again.",
                            mMixer.GetConfiguredZones().Zones[i].Name.GetView(),
                            name.View());
        }
    }
}

void AmbienceZonePlayback::serviceLoading() noexcept
{
    if (mLoading >= mTracks.GetSize())
    {
        return;
    }
    Track& track = mTracks[mLoading];
    content::Diagnostic diagnostic;
    const content::Status status =
        mLoader.Poll({{BUS_NAMES.GetData(), BUS_NAMES.GetSize()}, {}}, track.Lease, diagnostic);
    if (status == content::Status::Pending)
    {
        return;
    }
    const usize cue = mLoading;
    mLoading = zone_format::MAX_AMBIENCE_CUES;
    audio::content::Music music;
    if (status != content::Status::Ok)
    {
        fail(cue);
        return;
    }
    track.State = TrackState::Loaded;
    if (mLoader.GetMusic(track.Lease, music) != content::Status::Ok || music.Region.Enabled == false)
    {
        static_cast<void>(mLoader.Release(track.Lease));
        fail(cue);
        return;
    }
    track.CueGain = music.Gain;
    track.Priority = music.Priority;
}

void AmbienceZonePlayback::beginLoading() noexcept
{
    if (mLoading < mTracks.GetSize())
    {
        return;
    }
    // Read every cue ahead of time, those that are needed now first. A crossing then starts without a delay, and a
    // missing file is reported before the player reaches its zone.
    usize next = mTracks.GetSize();
    for (usize i = 0; i < mTracks.GetSize(); ++i)
    {
        if (mTracks[i].State == TrackState::Unloaded &&
            (next == mTracks.GetSize() || (isStarting(i) == true && isStarting(next) == false)))
        {
            next = i;
        }
    }
    if (next == mTracks.GetSize())
    {
        return;
    }
    if (mLoader.Begin(mRoot.GetView(), mMixer.GetCues()[next].Cue.View()) != content::Status::Pending)
    {
        fail(next);
        return;
    }
    mTracks[next].State = TrackState::Loading;
    mLoading = next;
}

void AmbienceZonePlayback::applyDecisions() noexcept
{
    for (usize i = 0; i < mTracks.GetSize(); ++i)
    {
        if (mTracks[i].State == TrackState::Playing && mMixer.GetCues()[i].HasVoice() == false)
        {
            stopVoice(i);
        }
    }
    for (usize i = 0; i < mTracks.GetSize(); ++i)
    {
        if (isStarting(i) == true && mTracks[i].State == TrackState::Loaded)
        {
            startVoice(i);
        }
    }
}

void AmbienceZonePlayback::startVoice(usize cue) noexcept
{
    Track& track = mTracks[cue];
    audio::Status status = mLoader.PrepareMusicStream(track.Lease, track.Stream);
    if (status == audio::Status::StreamCapacity)
    {
        // A stopped voice still drains. The cue stays Starting and is tried again.
        return;
    }
    constexpr uint32 STEREO_CHANNELS = 2;
    if (status == audio::Status::Ok && track.Stream.Channels == STEREO_CHANNELS)
    {
        const float32 silence = 0;
        status = mSystem.PlayStreamGroup({&track.Stream.Handle, 1},
                                         {&silence, 1},
                                         track.Stream.Bus,
                                         track.Priority,
                                         track.Voice);
    }
    else if (status == audio::Status::Ok)
    {
        status = audio::Status::Unsupported;
    }
    if (status == audio::Status::Ok)
    {
        track.State = TrackState::Playing;
        track.AcceptedGain = 0;
        mMixer.ReportStarted(cue);
        return;
    }
    if (track.Stream.Handle.IsValid() == true)
    {
        static_cast<void>(mSystem.RetireStream(track.Stream.Handle));
        track.Stream = {};
    }
    if (status != audio::Status::QueueFull && status != audio::Status::VoiceCapacity)
    {
        static_cast<void>(mLoader.Release(track.Lease));
        fail(cue);
    }
}

void AmbienceZonePlayback::stopVoice(usize cue) noexcept
{
    Track& track = mTracks[cue];
    if (track.State != TrackState::Playing)
    {
        return;
    }
    static_cast<void>(mSystem.Stop(track.Voice));
    static_cast<void>(mSystem.RetireStream(track.Stream.Handle));
    track.Voice = {};
    track.Stream = {};
    track.AcceptedGain = 0;
    track.State = TrackState::Loaded;
}

void AmbienceZonePlayback::applyGain(usize cue, bool isPaused) noexcept
{
    Track& track = mTracks[cue];
    const float64 gain = isPaused == true ? 0 : mMixer.GetCues()[cue].Gain;
    const bool isSettled = gain == 0 ? track.AcceptedGain == 0 : math::Abs(gain - track.AcceptedGain) < GAIN_STEP;
    if (track.State != TrackState::Playing || isSettled == true)
    {
        return;
    }
    audio::SystemSnapshot snapshot;
    mSystem.GetSystemSnapshot(snapshot);
    const uint32 frames =
        static_cast<uint32>(uint64{GAIN_RAMP_MILLISECONDS} * mSystem.GetSampleRate() / MILLISECONDS_PER_SECOND);
    const float32 target = static_cast<float32>(math::Clamp(gain * static_cast<float64>(track.CueGain), 0.0, 1.0));
    // A full queue keeps the previous ramp, and the next frame sends the gain again.
    if (mSystem.SetStreamGroupGains(track.Voice, {&target, 1}, {snapshot.RenderFrame, frames}) == audio::Status::Ok)
    {
        track.AcceptedGain = gain;
    }
}

void AmbienceZonePlayback::checkVoice(usize cue) noexcept
{
    Track& track = mTracks[cue];
    audio::VoiceInfo info;
    if (track.State != TrackState::Playing ||
        (mSystem.GetVoiceInfo(track.Voice, info) == audio::Status::Ok && info.State != audio::VoiceState::Terminal))
    {
        return;
    }
    stopVoice(cue);
    static_cast<void>(mLoader.Release(track.Lease));
    fail(cue);
}

void AmbienceZonePlayback::waitForStarts() noexcept
{
    const uint64 start = time::NowTicks();
    for (usize i = 0; i < mTracks.GetSize(); ++i)
    {
        // A cue that is loaded waits only for a draining voice, which needs the output to advance, not this thread.
        while (isStarting(i) == true && mTracks[i].State != TrackState::Loaded &&
               time::NowTicks() - start < CUE_WAIT_SECONDS * time::NANOSECONDS_PER_SECOND)
        {
            beginLoading();
            threading::SleepFor(time::Milliseconds(1));
            mLoader.Service();
            serviceLoading();
            applyDecisions();
        }
    }
}
} // namespace ludus::first_person
