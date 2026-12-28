#include "player_cloud_weather.h"

#include <ludus/gameplay/playable_world/playable_clouds.h>

namespace ludus::first_person
{
namespace weather = gameplay::weather;
namespace rr = graphics::renderer;

bool PlayerCloudWeather::Start(const rr::AtmosphereDescription& atmosphere,
                               const weather::WeatherSimulation& simulation) noexcept
{
    if (atmosphere.IsEnabled == false || atmosphere.Clouds.IsEnabled == false ||
        atmosphere.Clouds.Weather.IsEnabled == false)
    {
        *this = {};
        return false;
    }
    PlayerCloudWeather candidate;
    rr::AtmosphereDescription view = atmosphere;
    if (candidate.sampleDeck(simulation) == false ||
        TryApplyPlayableClouds(candidate.mClouds, candidate.mDisplacementWorld, view) == false)
    {
        return false;
    }
    candidate.mHasDeck = true;
    *this = candidate;
    return true;
}

bool PlayerCloudWeather::AdvanceTick(const weather::WeatherSimulation& simulation) noexcept
{
    if (mHasDeck == false || simulation.IsMounted() == false)
    {
        return false;
    }
    return sampleDeck(simulation);
}

void PlayerCloudWeather::Apply(rr::AtmosphereDescription& inoutAtmosphere) const noexcept
{
    if (mHasDeck == true)
    {
        static_cast<void>(TryApplyPlayableClouds(mClouds, mDisplacementWorld, inoutAtmosphere));
    }
}

bool PlayerCloudWeather::sampleDeck(const weather::WeatherSimulation& simulation) noexcept
{
    if (TrySamplePlayableClouds(simulation, mClouds) == false)
    {
        return false;
    }
    mDisplacementWorld = simulation.GetCloudDisplacementWorld();
    return true;
}
} // namespace ludus::first_person
