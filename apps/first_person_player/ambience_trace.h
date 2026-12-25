#pragma once

// Records what a scripted walk was given to hear, so that Editor Play and an exported app can be compared. What the
// audio device did with it is a separate part of the file (docs/architecture/world-building.md).

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/ambience/ambience_mixer.h>

namespace ludus::audio
{
class AudioSystem;
}

namespace ludus::first_person
{
class AmbienceZonePlayback;

class AmbienceTrace final
{
public:
    /// Take the events and, ten times each second, the accepted gains. Call once after each serviced frame.
    /// @return False without memory.
    [[nodiscard]] bool Record(AmbienceZonePlayback& inoutZones,
                              const foundation::math::Vector3d& listenerWorld) noexcept;
    /// Encode the walk as JSON.
    /// @param zones The recorded zones, which name the cues.
    /// @param system Audio system that played them, for its starvation, end and clipping counts.
    /// @return False without memory, preserving outBytes.
    [[nodiscard]] bool TryWrite(const AmbienceZonePlayback& zones,
                                const audio::AudioSystem& system,
                                foundation::Array<foundation::uint8>& outBytes) const noexcept;
    /// Most zone voices the audio system held at once.
    [[nodiscard]] LUDUS_INLINE foundation::uint32 GetMaximumVoiceCount() const noexcept
    {
        return mMaximumVoices;
    }
    /// Events in the order they happened.
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const gameplay::ambience::AmbienceEvent>
    GetEvents() const noexcept
    {
        return mEvents.AsView();
    }

private:
    struct Sample final
    {
        foundation::uint64 Tick = 0;
        foundation::math::Vector3d ListenerWorld{};
        foundation::uint32 Voices = 0;
    };

    foundation::Array<Sample> mSamples;
    foundation::Array<foundation::float64> mGains; ///< One row of accepted gains, in cue order, for each sample.
    foundation::Array<gameplay::ambience::AmbienceEvent> mEvents;
    foundation::uint64 mDroppedEvents = 0;
    foundation::uint64 mNextSampleTick = 0;
    foundation::uint32 mMaximumVoices = 0;
    bool mIsTruncated = false;
};
} // namespace ludus::first_person
