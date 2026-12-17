#include "player_scene.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/world/celestial_transform.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/lighting.hpp>

namespace ludus::first_person
{
using namespace foundation;
namespace rr = graphics::renderer;
namespace world = gameplay::world;

bool PlayerScene::SampleEarthSky(const PlayerEarthSettings& earth,
                                 float64 utcDays,
                                 rr::AtmosphereDescription& inoutAtmosphere) noexcept
{
    if (EarthLights.IsEmpty() == true)
    {
        return true;
    }
    world::EarthCelestialLighting sun;
    world::EarthCelestialLighting moon;
    if (world::TrySampleEarthCelestialLighting(world::EarthCelestialBody::Sun,
                                               utcDays,
                                               earth.LatitudeDegrees,
                                               earth.LongitudeDegrees,
                                               sun) == false ||
        world::TrySampleEarthCelestialLighting(world::EarthCelestialBody::Moon,
                                               utcDays,
                                               earth.LatitudeDegrees,
                                               earth.LongitudeDegrees,
                                               moon) == false)
    {
        return false;
    }
    rr::CelestialBackgroundDescription& background = inoutAtmosphere.Celestial;
    if (background.MilkyWayRadiance > 0)
    {
        world::EarthNightSkySample sky;
        if (world::TrySampleEarthNightSky(utcDays, earth.LatitudeDegrees, earth.LongitudeDegrees, sky) == false)
        {
            return false;
        }
        background.GalacticNorthWorld = sky.GalacticNorthWorld;
        background.GalacticCenterWorld = sky.GalacticCenterWorld;
        static_assert(world::EARTH_VISIBLE_PLANET_COUNT <= rr::ATMOSPHERE_PLANET_CAPACITY);
        for (usize i = 0; i < sky.Planets.GetSize(); ++i)
        {
            const world::EarthPlanetSample& planet = sky.Planets[i];
            background.Planets[i] = { .DirectionWorld = planet.DirectionWorld, .Illuminance = planet.Illuminance };
        }
    }
    for (usize i = 0; i < EarthLights.GetSize(); ++i)
    {
        const PlayerEarthLight& binding = earth.Lights[i];
        const EarthLightState& state = EarthLights[i];
        const world::EarthCelestialLighting& sample = binding.Body == world::EarthCelestialBody::Sun ? sun : moon;
        const math::Vector3 directionToBodyWorld = math::Rotate(sample.Transform.Rotation, {0, 0, 1});
        const math::Vector3 ground =
            binding.HasManualPhotometry == true ? binding.AuthoredIlluminance : sample.GroundIlluminance;
        rr::DirectLight& light = Lights[state.LightIndex];
        light.Direction = -directionToBodyWorld;
        light.AngularRadiusRadians = math::Min(sample.AngularRadiusRadians, rr::MAX_DIRECTIONAL_ANGULAR_RADIUS_RADIANS);
        light.Intensity = state.IsEnabled == true && sample.Transform.IsAboveHorizon == true
                              ? math::Max(ground.X, math::Max(ground.Y, ground.Z))
                              : 0;
        light.Color = light.Intensity > 0 ? ground / light.Intensity : math::Vector3{1, 1, 1};
        if (inoutAtmosphere.IsEnabled == false)
        {
            continue;
        }
        if (light.SourceId == inoutAtmosphere.SunSourceId)
        {
            inoutAtmosphere.DirectionToSunWorld = directionToBodyWorld;
            inoutAtmosphere.SolarAngularRadiusRadians = sample.AngularRadiusRadians;
            const math::Vector3 boundary =
                binding.HasManualPhotometry == true ? binding.AuthoredIlluminance : sample.BoundaryIlluminance;
            inoutAtmosphere.SolarIlluminance = state.IsEnabled == true ? boundary : math::Vector3{};
        }
        if (light.SourceId == earth.MoonSourceId)
        {
            // Like the Sun, the Moon's light reaches surfaces from above the air, through it and the cloud layer.
            inoutAtmosphere.MoonSourceId = light.SourceId;
            const math::Vector3 boundary =
                binding.HasManualPhotometry == true ? binding.AuthoredIlluminance : sample.BoundaryIlluminance;
            inoutAtmosphere.LunarIlluminance = state.IsEnabled == true ? boundary : math::Vector3{};
            background.DirectionToMoonWorld = directionToBodyWorld;
            background.DirectionToSunAtMoonWorld = sample.DirectionToSunAtMoonWorld;
            background.LunarAngularRadiusRadians = state.IsEnabled == true ? sample.AngularRadiusRadians : 0;
            background.LunarPeakRadiance = sample.LunarPeakRadiance;
            if (binding.HasManualPhotometry == true || sample.DirectionToSunAtMoonWorld == math::Vector3{})
            {
                constexpr float32 LAMBERTIAN_FULL_PHASE_SCALE = 1.5F; // Mean projected cosine is two thirds.
                const float32 sine = math::Sin(sample.AngularRadiusRadians);
                background.LunarPeakRadiance =
                    binding.AuthoredIlluminance * (LAMBERTIAN_FULL_PHASE_SCALE / (math::kPiF * sine * sine));
            }
        }
    }
    return true;
}
} // namespace ludus::first_person
