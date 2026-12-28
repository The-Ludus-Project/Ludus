#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/playable_world/playable_clouds.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/graphics/renderer/atmosphere.hpp>

namespace ludus::first_person
{
/// Presents the session's mounted climate as a weather-driven cloud layer.
///
/// Each tick samples the same regional map and deck as the Editor. The simulation owns the wind integral.
/// A failed tick leaves both the map and displacement at the last accepted tick.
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

    PlayableClouds mClouds{};
    foundation::math::Vector3d mDisplacementWorld{};
    bool mHasDeck = false;
};
} // namespace ludus::first_person
