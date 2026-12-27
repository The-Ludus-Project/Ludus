#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/audio/audio_system.h>
#include <ludus/content/limits.h>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/gameplay/ambience/ambience_mixer.h>

#include <string_view>

namespace ludus::first_person
{
struct PlayerAmbienceBinding;
struct PlayerAmbienceZones;
class AmbienceZonePlayback;

/// What one presented frame of a World gives to its ambience.
struct PlayerAmbienceFrame final
{
    const PlayerAmbienceBinding& Binding;             ///< The World loop; its cue is empty without one.
    const PlayerAmbienceZones* ZonesOrNull = nullptr; ///< The World's ambience zones.
    gameplay::ambience::AmbienceListener Listener{};  ///< The player's head, with the time and weather there.
    foundation::uint64 Tick = 0;                      ///< Ticks since Play started. A smaller one restarts the zones.
    /// Whether the World is on screen. A hosted launch waits for the Editor's session-local receipt.
    bool IsVisible = false;
    bool IsPaused = false; ///< Silences the zones and holds their loops. The World loop continues.
    /// Make zone gains independent of how long the disk takes, for a scripted walk.
    bool ShouldWaitForCues = false;
    audio::Mode Mode = audio::Mode::Device; ///< Output of the audio system that the first visible frame opens.
};

/// One control owner per Play session. No device or file work until its first visible presentation.
class PlayerAmbience final
{
public:
    enum class State : foundation::uint8
    {
        Waiting,
        Silent,
        Preparing,
        Playing,
        Failed,
    };

    PlayerAmbience() noexcept;
    ~PlayerAmbience() noexcept;
    PlayerAmbience(const PlayerAmbience&) = delete;
    PlayerAmbience& operator=(const PlayerAmbience&) = delete;
    PlayerAmbience(PlayerAmbience&&) = delete;
    PlayerAmbience& operator=(PlayerAmbience&&) = delete;

    /// Supply the launch snapshot or route file. All staged audio directories are siblings of that file.
    void SetSnapshotPath(std::string_view path) noexcept;
    /// After a destination presents, detach outgoing zones and World loops before retiring the snapshot.
    /// A pending or playing session loop keeps its original cue, gain, ramp and audio clock.
    void OnWorldActivated() noexcept;
    /// Called after successful presentation.
    void Service(const PlayerAmbienceFrame& frame) noexcept;
    /// Service a World that has no zones.
    void Service(const PlayerAmbienceBinding& binding, bool isVisible, audio::Mode mode = audio::Mode::Device) noexcept;
    /// Report device-clock and output evidence for a scripted doorway fixture.
    void ReportRouteLoop(foundation::uint32 frame) const noexcept;
    /// Playing while zones can be heard. Without zones, the state of the World loop.
    [[nodiscard]] State GetState() const noexcept;
    /// Zone mix and accepted gains; null without zones or before the first visible frame.
    [[nodiscard]] AmbienceZonePlayback* GetZonesOrNull() noexcept;
    [[nodiscard]] audio::AudioSystem* GetSystemOrNull() noexcept;

private:
    struct Session;
    void openSession(const PlayerAmbienceFrame& frame) noexcept;
    foundation::core::UniquePtr<Session> mSession;
    foundation::StaticString<content::MAX_ROOT_BYTES> mDirectory;
    State mState = State::Waiting;
};
} // namespace ludus::first_person
