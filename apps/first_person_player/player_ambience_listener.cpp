#include "player_ambience_listener.h"

#include "player_simulation.h"

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>

namespace ludus::first_person
{
using namespace foundation;

float64 ComputeAmbienceHour(const PlayableSnapshot& snapshot, float64 utcDays) noexcept
{
    return snapshot.Earth.Lights.IsEmpty() == true
               ? snapshot.AmbienceZones.StartSolarHour
               : content::ambience::ComputeAmbienceSolarHour(utcDays, snapshot.Earth.LongitudeDegrees);
}

gameplay::ambience::AmbienceListener
MakeAmbienceListener(const PlayerSimulation& simulation, const math::Vector3d& eyeWorld, float64 solarHour) noexcept
{
    namespace weather = gameplay::weather;
    gameplay::ambience::AmbienceListener listener;
    listener.PositionWorld = eyeWorld;
    listener.Conditions.SolarHour = solarHour;
    weather::WeatherSample sample;
    // A World without a climate is dry and still.
    if (simulation.Weather.TrySample(eyeWorld.X, eyeWorld.Z, sample) == weather::WeatherSimulationStatus::Success)
    {
        listener.Conditions.Precipitation =
            weather::ConvertWeatherChannels(sample.Channels).PrecipitationMillimetresPerHour;
        listener.Conditions.WindSpeed = math::Length(simulation.SamplePresentedWind(eyeWorld));
    }
    return listener;
}
} // namespace ludus::first_person
