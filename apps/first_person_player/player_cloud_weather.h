#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/weather/cloud_deck.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/graphics/renderer/atmosphere.hpp>

namespace ludus::first_person
{
/// Advances a mounted climate on Play's fixed ticks and drives the snapshot's weather-driven cloud layer from it.
///
/// Every frame resolves the cloud deck at GetCloudDeckSamplePosition, as the Editor did when it prepared the World,
/// and carries the coverage map with the cloud wind. The displacement integrates the wind over Play's simulated time
/// in binary64 from zero at the first tick, so changing or reversing wind moves the clouds without jumps.
/// Thread affinity: Play's main thread. The simulation is borrowed and must outlive this object.
class PlayerCloudWeather final
{
public:
    /// Most fixed ticks one Advance applies. A longer stall drops the excess instead of stalling further.
    static constexpr foundation::uint32 MAX_TICKS_PER_ADVANCE = 240;

    /// Start driving the layer when the snapshot's clouds follow the climate and a climate is mounted.
    /// @param atmosphere The snapshot's Atmosphere; its anchor, up and cloud axis fix the layer frame.
    /// @param inoutWeather Mounted simulation at its first tick; advanced by Advance.
    /// @return Whether the layer is driven. False leaves the snapshot's clouds as they are.
    bool Start(const graphics::renderer::AtmosphereDescription& atmosphere,
               gameplay::weather::WeatherSimulation& inoutWeather) noexcept;

    /// Whether Start accepted the layer.
    [[nodiscard]] LUDUS_INLINE bool IsActive() const noexcept
    {
        return mWeatherOrNull != nullptr;
    }

    /// Advance the simulation by whole fixed ticks of elapsed time, keeping the remainder for the next call, and
    /// resolve the deck at the new tick.
    /// @param elapsedSeconds Finite, nonnegative frame time.
    /// @return False when the simulation rejects a tick or the sample; the previous deck is kept.
    bool Advance(foundation::float64 elapsedSeconds) noexcept;

    /// Write the current coverage, deck and displacement into an Atmosphere's cloud layer.
    void Apply(graphics::renderer::AtmosphereDescription& inoutAtmosphere) const noexcept;

private:
    bool sampleDeck() noexcept;

    gameplay::weather::WeatherSimulation* mWeatherOrNull = nullptr;
    gameplay::weather::CloudDeck mDeck{};
    foundation::math::Vector3d mCloudWindWorld{};
    foundation::math::Vector3d mAxisXWorld{1, 0, 0};
    foundation::math::Vector3d mAxisZWorld{0, 0, 1};
    foundation::float64 mSampleXWorld = 0;
    foundation::float64 mSampleZWorld = 0;
    /// Elapsed time not yet simulated, in ticks; kept in [0, 1) by subtracting whole ticks exactly.
    foundation::float64 mPendingTicks = 0;
    foundation::float64 mDisplacementXMetres = 0;
    foundation::float64 mDisplacementZMetres = 0;
};
} // namespace ludus::first_person
