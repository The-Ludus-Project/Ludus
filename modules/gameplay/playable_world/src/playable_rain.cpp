#include <ludus/gameplay/playable_world/playable_rain.h>

#include <ludus/content/weather_format/weather_format.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/weather/cloud_deck.h>
#include <ludus/gameplay/weather/wind.h>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
using parsing::JsonValue;
namespace weather = gameplay::weather;
namespace renderer = graphics::renderer;

bool ReadMetres(JsonValue value, float32& outValue) noexcept
{
    constexpr float64 LIMIT_METRES = 10000000;
    float64 number = 0;
    return value.Number(number) == true && math::Abs(number) <= LIMIT_METRES &&
           math::TryConvertToFloat32(number, outValue) == true;
}
} // namespace

bool TryReadPlayableRain(JsonValue value, PlayableRain& outRain) noexcept
{
    PlayableRain rain;
    if (value.Valid() == false)
    {
        outRain = rain;
        return true;
    }
    uint64 budget = 0;
    const JsonValue porosity = value.Get("porosity");
    if ((value.Fields({"groundY", "roof", "particles", "heightMap"}) == false &&
         value.Fields({"groundY", "roof", "particles", "heightMap", "porosity"}) == false) ||
        ReadMetres(value.Get("groundY"), rain.GroundYWorld) == false ||
        value.Get("particles").Integer(budget) == false || budget > renderer::MAX_RAIN_PARTICLES ||
        value.Get("heightMap").Boolean(rain.ShouldSampleHeightMap) == false ||
        (porosity.Valid() == true &&
         (ReadMetres(porosity, rain.Porosity) == false || rain.Porosity < 0 || rain.Porosity > 1)))
    {
        return false;
    }
    rain.ParticleBudget = static_cast<uint32>(budget);
    const JsonValue roof = value.Get("roof");
    if (roof.Null() == false)
    {
        float32 west = 0;
        float32 north = 0;
        float32 east = 0;
        float32 south = 0;
        float32 height = 0;
        if (roof.Fields({"west", "north", "east", "south", "height"}) == false ||
            ReadMetres(roof.Get("west"), west) == false || ReadMetres(roof.Get("north"), north) == false ||
            ReadMetres(roof.Get("east"), east) == false || ReadMetres(roof.Get("south"), south) == false ||
            ReadMetres(roof.Get("height"), height) == false || height <= rain.GroundYWorld)
        {
            return false;
        }
        rain.Shelter = {true,
                        static_cast<float64>(west),
                        static_cast<float64>(north),
                        static_cast<float64>(east),
                        static_cast<float64>(south),
                        static_cast<float64>(height)};
        if (weather::IsValidRainShelter(rain.Shelter) == false)
        {
            return false;
        }
    }
    outRain = rain;
    return true;
}

renderer::RainDescription MakePlayableRain(const PlayableRain& settings,
                                           const weather::WeatherSimulation& simulation) noexcept
{
    renderer::RainDescription rain;
    if (simulation.IsMounted() == false)
    {
        return rain;
    }
    math::Vector3d sampleWorld{0, static_cast<float64>(settings.GroundYWorld), 0};
    weather::GetCloudDeckSamplePosition(simulation.GetClimate(), sampleWorld.X, sampleWorld.Z);
    weather::RainSample sample;
    if (weather::TrySampleRain(simulation, settings.Shelter, sampleWorld, sample) !=
        weather::WeatherSimulationStatus::Success)
    {
        return rain;
    }
    constexpr float32 HEAVY_RAIN = 40 * content::weather_format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR;
    const uint32 ticksPerSecond = simulation.GetClimate().GetHeader().TicksPerSecond;
    const uint32 ticksPerCycle = ticksPerSecond * static_cast<uint32>(renderer::RAIN_PERIOD_SECONDS);
    const math::Vector3d windWorld = weather::ConvertWindVelocity(sample.WindWorld);
    const uint32 total = sample.OutdoorRate + sample.OutdoorSnowRate;
    rain.Intensity = math::Min(1.0F, static_cast<float32>(total) / HEAVY_RAIN);
    rain.SnowFraction = total == 0 ? 0 : static_cast<float32>(sample.OutdoorSnowRate) / static_cast<float32>(total);
    rain.SnowCover = static_cast<float32>(simulation.GetState().Snow) /
                     static_cast<float32>(weather::GetSnowCapacity(ticksPerSecond));
    const uint32 snowCycle = ticksPerSecond * static_cast<uint32>(renderer::SNOW_PERIOD_SECONDS);
    rain.SnowPhaseSeconds =
        static_cast<float32>(simulation.GetTick() % snowCycle) / static_cast<float32>(ticksPerSecond);
    rain.Wetness =
        static_cast<float32>(simulation.GetState().Wetness) / static_cast<float32>(weather::SATURATED_WETNESS);
    rain.Porosity = settings.Porosity;
    rain.PhaseSeconds =
        static_cast<float32>(simulation.GetTick() % ticksPerCycle) / static_cast<float32>(ticksPerSecond);
    rain.WindWorld = {static_cast<float32>(windWorld.X), static_cast<float32>(windWorld.Z)};
    const weather::RainShelter& shelter = settings.Shelter;
    if (shelter.IsEnabled == true)
    {
        rain.RoofBoundsWorld = {static_cast<float32>(shelter.MinimumXWorld),
                                static_cast<float32>(shelter.MinimumZWorld),
                                static_cast<float32>(shelter.MaximumXWorld),
                                static_cast<float32>(shelter.MaximumZWorld)};
        rain.RoofYWorld = static_cast<float32>(shelter.RoofYWorld);
    }
    rain.GroundYWorld = settings.GroundYWorld;
    rain.ParticleBudget = settings.ParticleBudget;
    rain.ShouldSampleHeightMap = settings.ShouldSampleHeightMap;
    return rain;
}
} // namespace ludus::first_person
