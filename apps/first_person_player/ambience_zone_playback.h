#pragma once

// Plays the ambience zones of a World through one audio system. Editor Play, an exported app and the Editor's audition
// use this one adapter, so they accept the same cues at the same gains
// (docs/architecture/world-building.md#spatial-ambience-zones-wb10-implemented).

#include <ludus/foundation/base/core.h>

#include <ludus/audio/audio_system.h>
#include <ludus/audio/content/loader.h>
#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/content/content.h>
#include <ludus/content/limits.h>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/gameplay/ambience/ambience_mixer.h>

#include <string_view>

namespace ludus::first_person
{
/// One presented frame of ambience.
struct AmbienceZoneUpdate final
{
    gameplay::ambience::AmbienceListener Listener{}; ///< The player's head, never the Editor's or a debug camera.
    foundation::uint32 Ticks = 0;                    ///< Simulation ticks since the last update; none while paused.
    bool IsPaused = false;                           ///< Fades every zone to silence and holds its voice.
    /// Wait for the files of a cue that is starting, up to a bound. A scripted walk uses it, so that the time a disk
    /// takes does not change its gains.
    bool ShouldWaitForCues = false;
};

/// Audio side of the zones. Construct, use and destroy it on the audio system's control owner, and destroy it first.
class AmbienceZonePlayback final
{
public:
    explicit AmbienceZonePlayback(audio::AudioSystem& inoutSystem) noexcept;
    ~AmbienceZonePlayback() noexcept;
    AmbienceZonePlayback(const AmbienceZonePlayback&) = delete;
    AmbienceZonePlayback& operator=(const AmbienceZonePlayback&) = delete;
    AmbienceZonePlayback(AmbienceZonePlayback&&) = delete;
    AmbienceZonePlayback& operator=(AmbienceZonePlayback&&) = delete;

    /// Load zones whose cues are in the content directory root. Call once.
    /// @return False for invalid zones, a path that is too long, or without memory.
    [[nodiscard]] bool
    TryConfigure(const content::ambience::AmbienceZones& zones, std::string_view root, foundation::uint32 voiceLimit);
    /// Advance the mix and apply it. Failed cues are logged once with the zone to repair and stay silent.
    void Service(const AmbienceZoneUpdate& update) noexcept;
    /// Stop every voice and start the session again at tick zero, as after a World restart.
    void Restart() noexcept;

    /// The decisions behind what is heard, including events since the last ClearEvents.
    [[nodiscard]] LUDUS_INLINE const gameplay::ambience::AmbienceMixer& GetMixer() const noexcept
    {
        return mMixer;
    }
    /// Forget the mixer's events after recording them.
    LUDUS_INLINE void ClearEvents() noexcept
    {
        mMixer.ClearEvents();
    }
    /// Gain last accepted by the audio system for a cue, without the cue's own authored gain.
    [[nodiscard]] foundation::float64 GetAcceptedGain(foundation::usize cue) const noexcept;
    /// Zone voices the audio system holds.
    [[nodiscard]] foundation::uint32 GetPlayingVoiceCount() const noexcept;

private:
    enum class TrackState : foundation::uint8
    {
        Unloaded, ///< Files not requested yet.
        Loading,  ///< The loader reads the files.
        Loaded,   ///< The definition is leased; no voice.
        Playing,  ///< Voice is live.
        Broken,   ///< The files or the voice failed.
    };
    /// One cue's files and voice, at the cue's index in the mixer.
    struct Track final
    {
        TrackState State = TrackState::Unloaded;
        audio::content::Lease Lease{};
        audio::content::PreparedMusicStream Stream{};
        audio::VoiceHandle Voice{};
        foundation::float32 CueGain = 1;
        foundation::uint8 Priority = 0;
        foundation::float64 AcceptedGain = 0;
    };

    void serviceLoading() noexcept;
    void beginLoading() noexcept;
    void applyDecisions() noexcept;
    void startVoice(foundation::usize cue) noexcept;
    void stopVoice(foundation::usize cue) noexcept;
    void applyGain(foundation::usize cue, bool isPaused) noexcept;
    void checkVoice(foundation::usize cue) noexcept;
    void waitForStarts() noexcept;
    void fail(foundation::usize cue) noexcept;
    [[nodiscard]] bool isStarting(foundation::usize cue) const noexcept;

    audio::AudioSystem& mSystem;
    audio::content::Loader mLoader;
    gameplay::ambience::AmbienceMixer mMixer;
    foundation::FixedArray<Track, content::ambience::MAX_AMBIENCE_CUES> mTracks;
    foundation::StaticString<content::MAX_ROOT_BYTES> mRoot;
    foundation::usize mLoading = content::ambience::MAX_AMBIENCE_CUES;
};
} // namespace ludus::first_person
