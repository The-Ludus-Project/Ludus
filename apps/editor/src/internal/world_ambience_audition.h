#pragma once

#include <ludus/audio/audio_system.h>
#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/gameplay/ambience/ambience_mixer.h>

#include <QString>

namespace ludus::first_person
{
class AmbienceZonePlayback;
}

namespace ludus::editor
{
/// Plays a World's zones with the player's own adapter, straight from the project's Audio content.
/// Use it from one thread.
class WorldAmbienceAudition final
{
public:
    WorldAmbienceAudition() noexcept;
    ~WorldAmbienceAudition() noexcept;
    WorldAmbienceAudition(const WorldAmbienceAudition&) = delete;
    WorldAmbienceAudition& operator=(const WorldAmbienceAudition&) = delete;
    WorldAmbienceAudition(WorldAmbienceAudition&&) = delete;
    WorldAmbienceAudition& operator=(WorldAmbienceAudition&&) = delete;

    /// Open the audio device, or an offline mixer for tests, and load the zones.
    /// @param contentDirectory Directory with the project's audio catalog.
    /// @param outError On failure, the problem and its repair.
    [[nodiscard]] bool Start(const content::ambience::AmbienceZones& zones,
                             const QString& contentDirectory,
                             audio::Mode mode,
                             QString& outError);
    /// Stop every voice and close the device.
    void Stop() noexcept;
    /// Hear the zones from the listener's position, some simulation ticks later.
    void Service(const gameplay::ambience::AmbienceListener& listener, foundation::uint32 ticks) noexcept;
    /// Whether Start succeeded and Stop was not called.
    [[nodiscard]] bool IsPlaying() const noexcept;
    /// The first cue that could not be played; empty when none failed.
    [[nodiscard]] QString GetFailedCue() const;

private:
    foundation::core::UniquePtr<audio::AudioSystem> mSystem;
    foundation::core::UniquePtr<first_person::AmbienceZonePlayback> mPlayback;
};
} // namespace ludus::editor
