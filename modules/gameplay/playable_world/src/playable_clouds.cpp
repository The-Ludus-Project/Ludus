#include <ludus/gameplay/playable_world/playable_clouds.h>

#include <ludus/content/weather_format/weather_format.h>
#include <ludus/gameplay/weather/climate.h>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
namespace weather = gameplay::weather;
namespace format = content::weather_format;
namespace renderer = graphics::renderer;

/// Erode by at most 1/32 of unit density, since base * (1 - base) is at most one quarter.
constexpr float32 EDGE_EROSION = 0.125F;

renderer::CloudWeatherCell MakeCell(const weather::WeatherConditions& conditions) noexcept
{
    return
    {
        .Coverage = static_cast<float32>(conditions.CloudCoverage),
        .Type = static_cast<float32>(conditions.CloudType),
        .Density = static_cast<float32>(conditions.CloudDensityScale),
    };
}
} // namespace

bool TrySamplePlayableClouds(const weather::WeatherSimulation& simulation, PlayableClouds& outClouds) noexcept
{
    if (simulation.IsMounted() == false)
    {
        return false;
    }
    const weather::Climate& climate = simulation.GetClimate();
    float64 xWorld = 0;
    float64 zWorld = 0;
    weather::GetCloudDeckSamplePosition(climate, xWorld, zWorld);
    weather::WeatherSample sample;
    if (simulation.TrySample(xWorld, zWorld, sample) != weather::WeatherSimulationStatus::Success)
    {
        return false;
    }
    PlayableClouds candidate;
    const weather::WeatherConditions conditions = weather::ConvertWeatherChannels(sample.Channels);
    candidate.FogExtinctionPerMetre = static_cast<float32>(conditions.FogExtinctionPerMetre);
    candidate.FogScaleHeightMetres = static_cast<float32>(conditions.FogScaleHeightMetres);
    candidate.Deck = weather::ResolveCloudDeck(conditions);
    if (climate.GetRegions().IsEmpty() == true)
    {
        outClouds = candidate;
        return true;
    }
    const renderer::CloudWeatherCell reference = MakeCell(conditions);
    const format::WeatherBoundsWorld& domain = climate.GetHeader().DomainWorld;
    constexpr float64 HALF_METRES_PER_CODE = 0.5 / format::LENGTH_CODES_PER_METRE;
    renderer::CloudWeatherMap& map = candidate.Map;
    map.CenterWorld = {static_cast<float64>(domain.MinimumX + domain.MaximumX) * HALF_METRES_PER_CODE,
                       static_cast<float64>(domain.MinimumZ + domain.MaximumZ) * HALF_METRES_PER_CODE};
    // Sample the centers of nine equal tiles. Using TrySample preserves the simulation's override and feather rules.
    constexpr float64 METRES_PER_TILE_CODE = 1.0 / (static_cast<float64>(format::LENGTH_CODES_PER_METRE) *
                                                    static_cast<float64>(renderer::CloudWeatherMap::SIDE));
    map.SpacingMetres = {static_cast<float64>(domain.MaximumX - domain.MinimumX) * METRES_PER_TILE_CODE,
                         static_cast<float64>(domain.MaximumZ - domain.MinimumZ) * METRES_PER_TILE_CODE};
    for (usize z = 0; z < renderer::CloudWeatherMap::SIDE; ++z)
    {
        for (usize x = 0; x < renderer::CloudWeatherMap::SIDE; ++x)
        {
            const float64 cellXWorld = map.CenterWorld.X + (static_cast<float64>(x) - 1) * map.SpacingMetres.X;
            const float64 cellZWorld = map.CenterWorld.Y + (static_cast<float64>(z) - 1) * map.SpacingMetres.Y;
            if (simulation.TrySample(cellXWorld, cellZWorld, sample) != weather::WeatherSimulationStatus::Success)
            {
                return false;
            }
            const renderer::CloudWeatherCell cell = MakeCell(weather::ConvertWeatherChannels(sample.Channels));
            map.Cells[z * renderer::CloudWeatherMap::SIDE + x] = cell;
            map.IsEnabled = map.IsEnabled == true || cell != reference;
        }
    }
    outClouds = candidate;
    return true;
}

bool TryApplyPlayableClouds(const PlayableClouds& clouds,
                            math::Vector3d displacementWorld,
                            renderer::AtmosphereDescription& inoutAtmosphere) noexcept
{
    renderer::CloudLayerDescription& layer = inoutAtmosphere.Clouds;
    math::Vector3 upWorld;
    math::Vector3 axisXWorld;
    if (math::TryNormalize(inoutAtmosphere.SurfaceUpWorld, upWorld) != math::MathStatus::Success ||
        math::TryNormalize(layer.AxisXWorld - upWorld * math::Dot(layer.AxisXWorld, upWorld), axisXWorld) !=
            math::MathStatus::Success)
    {
        return false;
    }
    const auto project = [displacementWorld](math::Vector3 axisWorld) noexcept {
        return displacementWorld.X * static_cast<float64>(axisWorld.X) +
               displacementWorld.Y * static_cast<float64>(axisWorld.Y) +
               displacementWorld.Z * static_cast<float64>(axisWorld.Z);
    };
    const weather::CloudDeck& deck = clouds.Deck;
    layer.BaseHeightMetres =
        static_cast<float32>(weather::ComputeCloudBaseAboveAnchorMetres(inoutAtmosphere.SurfaceAnchorWorld,
                                                                        inoutAtmosphere.SurfaceUpWorld,
                                                                        deck));
    layer.ThicknessMetres = static_cast<float32>(deck.ThicknessMetres);
    layer.Density = static_cast<float32>(deck.DensityScale);
    layer.ExtinctionPerMetre = static_cast<float32>(deck.ExtinctionPerMetre);
    layer.Weather.Coverage = static_cast<float32>(deck.Coverage);
    layer.Weather.Type = static_cast<float32>(deck.Type);
    layer.Weather.DisplacementXMetres = project(axisXWorld);
    layer.Weather.DisplacementZMetres = project(math::Cross(axisXWorld, upWorld));
    layer.Weather.Erosion = EDGE_EROSION;
    layer.Weather.Map = clouds.Map;
    if (inoutAtmosphere.Fog.ShouldUseClimate == true)
    {
        inoutAtmosphere.Fog.HeightExtinctionPerMetre = clouds.FogExtinctionPerMetre;
        inoutAtmosphere.Fog.ScaleHeightMetres = clouds.FogScaleHeightMetres > 0
                                                    ? clouds.FogScaleHeightMetres
                                                    : renderer::FogDescription::DEFAULT_SCALE_HEIGHT_METRES;
    }
    return true;
}
} // namespace ludus::first_person
