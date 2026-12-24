#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/weather/cloud_deck.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/graphics/renderer/atmosphere.hpp>

namespace ludus::first_person
{
/// Presents the session's mounted climate as a weather-driven cloud layer.
///
/// Every tick resolves the cloud deck at GetCloudDeckSamplePosition, as the Editor did when it prepared the World,
/// and carries the coverage map by the simulation's cloud displacement, projected onto the layer's axes. The simulation
/// integrates and saves that displacement, so changing wind, a schedule loop or a restored state moves the clouds
/// without a jump.
/// Thread affinity: Play's main thread.
class PlayerCloudWeather final
{
public:
    /// Resolve the initial deck when the World has weather-driven clouds.
    /// @return Whether a weather-driven cloud layer also needs presentation updates.
    bool Start(const graphics::renderer::AtmosphereDescription& atmosphere,
               const gameplay::weather::WeatherSimulation& simulation) noexcept;

    /// Whether Start accepted the cloud layer.
    [[nodiscard]] LUDUS_INLINE bool IsActive() const noexcept
    {
        return mHasDeck;
    }

    /// Take the simulation's new displacement and resolve the new deck after one accepted session tick.
    [[nodiscard]] bool AdvanceTick(const gameplay::weather::WeatherSimulation& simulation) noexcept;

    /// Write the current coverage, deck and displacement into an Atmosphere's cloud layer.
    void Apply(graphics::renderer::AtmosphereDescription& inoutAtmosphere) const noexcept;

private:
    bool sampleDeck(const gameplay::weather::WeatherSimulation& simulation) noexcept;

    gameplay::weather::CloudDeck mDeck{};
    foundation::math::Vector3d mAxisXWorld{1, 0, 0};
    foundation::math::Vector3d mAxisZWorld{0, 0, 1};
    foundation::float64 mSampleXWorld = 0;
    foundation::float64 mSampleZWorld = 0;
    bool mHasDeck = false;
    foundation::float64 mDisplacementXMetres = 0;
    foundation::float64 mDisplacementZMetres = 0;
};
} // namespace ludus::first_person
