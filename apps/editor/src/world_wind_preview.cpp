// Environment tool wind preview: the runtime's authoritative wind query and cloud displacement at one preview tick.
#include "internal/world_wind_preview.h"

#include "internal/world_foliage_species.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/gameplay/weather/wind.h>
#include <ludus/graphics/renderer/foliage_wind.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace weather = gameplay::weather;
namespace format = content::weather_format;
using foundation::float32;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

constexpr uint32 TICKS_PER_SECOND = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
constexpr int CIRCLE_SEGMENTS = 32;
/// Arrowhead length as a fraction of the arrow, and its half width as a fraction of the head's length.
constexpr float64 ARROW_HEAD_FRACTION = 0.25;
constexpr float64 ARROW_HEAD_SLOPE = 0.5;

math::Vector3 ToFloat(const math::Vector3d& value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}

void AppendCircle(const math::Vector3d& centerWorld, float64 radius, QList<QList<math::Vector3>>& inoutLines)
{
    QList<math::Vector3> circle;
    for (int i = 0; i <= CIRCLE_SEGMENTS; ++i)
    {
        const float64 angle = 2 * math::kPi * i / CIRCLE_SEGMENTS;
        circle.append(ToFloat(
            {centerWorld.X + radius * math::Cos(angle), centerWorld.Y, centerWorld.Z + radius * math::Sin(angle)}));
    }
    inoutLines.append(circle);
}

/// Append an arrow whose head lies in the horizontal plane; a zero displacement draws nothing.
void AppendArrow(const math::Vector3d& startWorld,
                 const math::Vector3d& displacement,
                 QList<QList<math::Vector3>>& inoutLines)
{
    if (displacement == math::Vector3d{})
    {
        return;
    }
    const math::Vector3d tip = startWorld + displacement;
    const math::Vector3d neck = tip - displacement * ARROW_HEAD_FRACTION;
    const float64 width = ARROW_HEAD_FRACTION * ARROW_HEAD_SLOPE;
    const math::Vector3d side{-displacement.Z * width, 0, displacement.X * width};
    inoutLines.append({ToFloat(startWorld), ToFloat(tip)});
    inoutLines.append({ToFloat(neck + side), ToFloat(tip), ToFloat(neck - side)});
}

QString FormatVector(const math::Vector3d& value)
{
    constexpr int DECIMALS = 2;
    return QStringLiteral("(%1, %2, %3)")
        .arg(value.X, 0, 'f', DECIMALS)
        .arg(value.Y, 0, 'f', DECIMALS)
        .arg(value.Z, 0, 'f', DECIMALS);
}

/// Step a fresh simulation through every tick before the preview, as Play does without overrides.
bool TryAdvanceTo(uint64 tick, weather::WeatherSimulation& inoutSimulation)
{
    foundation::StaticArray<weather::WeatherEvent, weather::MAX_WEATHER_EVENTS_PER_TICK> events{};
    for (uint64 i = 0; i < tick; ++i)
    {
        usize eventCount = 0;
        if (inoutSimulation.TryAdvance(1, {events.GetData(), events.GetSize()}, eventCount) !=
            weather::WeatherSimulationStatus::Success)
        {
            return false;
        }
    }
    return true;
}
} // namespace

graphics::renderer::FoliageWindDescription MakeFoliageWind(const weather::WindSnapshot& snapshot,
                                                           float32 timeSeconds) noexcept
{
    namespace rr = graphics::renderer;
    rr::FoliageWindDescription result;
    result.Tick = snapshot.Tick;
    result.TimeSeconds = math::IsFinite(timeSeconds) == true ? timeSeconds : 0.0F;
    result.OriginWorld = snapshot.OriginWorld;
    result.GroundHeightMetres = snapshot.GroundHeightMetres;
    result.CloudHeightMetres = snapshot.CloudHeightMetres;
    result.MaximumSpeedMetresPerSecond = snapshot.MaximumSpeedMetresPerSecond;
    result.GustStrength = snapshot.GustStrength;
    result.GustPhaseTurns = snapshot.GustPhaseTurns;
    result.GustWaveXTurnsPerMetre = snapshot.GustWaveXTurnsPerMetre;
    result.GustWaveZTurnsPerMetre = snapshot.GustWaveZTurnsPerMetre;

    bool hasWind = false;
    const auto hasVelocity = [](const math::Vector3& velocity) noexcept {
        return velocity.X != 0.0F || velocity.Y != 0.0F || velocity.Z != 0.0F;
    };
    const auto copyLayer = [&](const weather::WindSnapshotLayer& source) noexcept {
        hasWind = hasWind == true || hasVelocity(source.GroundWindWorld) == true ||
                  hasVelocity(source.CloudWindWorld) == true;
        return rr::FoliageWindLayer
        {
            .GroundWindWorld = source.GroundWindWorld,
            .CloudWindWorld = source.CloudWindWorld,
            .MinimumX = source.MinimumX,
            .MinimumZ = source.MinimumZ,
            .MaximumX = source.MaximumX,
            .MaximumZ = source.MaximumZ,
            .FeatherMetres = source.FeatherMetres,
            .Weight = source.Weight,
            .IsUnbounded = source.IsUnbounded,
            .HasGroundWind = source.HasGroundWind,
            .HasCloudWind = source.HasCloudWind,
        };
    };
    for (const weather::WindSnapshotLayer& layer : snapshot.ClimateLayers)
    {
        if (result.ClimateLayers.TryAdd(copyLayer(layer)) == false)
        {
            break;
        }
    }
    for (const weather::WindSnapshotLayer& layer : snapshot.OverrideLayers)
    {
        if (result.OverrideLayers.TryAdd(copyLayer(layer)) == false)
        {
            break;
        }
    }
    for (const weather::WindSnapshotSource& source : snapshot.Sources)
    {
        const rr::FoliageWindSourceKind kind = source.Kind == format::WindSourceKind::Radial
                                                   ? rr::FoliageWindSourceKind::Radial
                                                   : rr::FoliageWindSourceKind::Directional;
        hasWind =
            hasWind == true || (kind == rr::FoliageWindSourceKind::Radial ? source.RadialSpeedMetresPerSecond != 0.0F
                                                                          : hasVelocity(source.VelocityWorld) == true);
        const rr::FoliageWindSource converted
        {
            .Kind = kind,
            .Center = source.Center,
            .RadiusMetres = source.RadiusMetres,
            .FalloffMetres = source.FalloffMetres,
            .VelocityWorld = source.VelocityWorld,
            .RadialSpeedMetresPerSecond = source.RadialSpeedMetresPerSecond,
        };
        if (result.Sources.TryAdd(converted) == false)
        {
            break;
        }
    }
    result.Mode = hasWind == true && result.MaximumSpeedMetresPerSecond > 0.0F ? rr::FoliageWindMode::Active
                                                                               : rr::FoliageWindMode::Calm;
    return result;
}

WorldWindPreview PreviewWorldWind(const weather::Climate& climate, uint64 tick, const math::Vector3d& positionWorld)
{
    WorldWindPreview preview;
    constexpr float64 CODES_PER_METRE = format::LENGTH_CODES_PER_METRE;
    for (const format::WindSourceRecord& source : climate.GetWindSources())
    {
        const math::Vector3d centerWorld{static_cast<float64>(source.CenterX) / CODES_PER_METRE,
                                         static_cast<float64>(source.CenterY) / CODES_PER_METRE,
                                         static_cast<float64>(source.CenterZ) / CODES_PER_METRE};
        AppendCircle(centerWorld, static_cast<float64>(source.Radius) / CODES_PER_METRE, preview.LinesWorld);
        if (source.Falloff < source.Radius)
        {
            AppendCircle(centerWorld,
                         static_cast<float64>(source.Radius - source.Falloff) / CODES_PER_METRE,
                         preview.LinesWorld);
        }
    }
    weather::WeatherSimulation simulation;
    weather::WindSample sample;
    if (weather::WeatherSimulation::TryMount(climate, TICKS_PER_SECOND, 0, simulation) !=
            weather::WeatherSimulationStatus::Success ||
        simulation.TryPreviewWind(weather::WeatherPreviewMode::Authored, tick, positionWorld, sample) !=
            weather::WeatherSimulationStatus::Success)
    {
        return preview;
    }
    const math::Vector3d windWorld = weather::ConvertWindVelocity(sample.Velocity);
    AppendArrow(positionWorld, windWorld, preview.LinesWorld);
    const float64 windSpeed = math::Length(windWorld);
    const float32 horizontalSpeed =
        static_cast<float32>(math::Sqrt(windWorld.X * windWorld.X + windWorld.Z * windWorld.Z));
    preview.Text = QStringLiteral("Wind at height %1 m: %2 m/s (speed %3 m/s)%4\n"
                                  "Climate %5, gust %6, %7 source(s) %8 m/s\n")
                       .arg(positionWorld.Y, 0, 'f', 1)
                       .arg(FormatVector(windWorld))
                       .arg(windSpeed, 0, 'f', 2)
                       .arg(sample.IsCapped == true ? QStringLiteral(", held at the speed cap") : QString(),
                            FormatVector(weather::ConvertWindVelocity(sample.Mean)),
                            FormatVector(weather::ConvertWindVelocity(sample.Gust)))
                       .arg(sample.SourceCount)
                       .arg(FormatVector(weather::ConvertWindVelocity(sample.Sources)));
    if (windSpeed <= 0)
    {
        preview.Text += QStringLiteral("Foliage wind: calm (rest pose, 0.00 m max bend; trunks anchored)\n");
    }
    else
    {
        constexpr int DECIMALS = 2;
        const WorldFoliageAssets& assets = GetWorldFoliageAssets();
        QStringList bounds;
        for (const WorldFoliageSpecies& species : GetWorldFoliageSpecies())
        {
            float32 maximumBend = 0;
            bool hasAnchoredPart = false;
            for (const WorldFoliagePart& part : assets.Parts)
            {
                if (part.SpeciesKey != species.Key)
                {
                    continue;
                }
                if (part.Wind.IsAnchored == true)
                {
                    hasAnchoredPart = true;
                }
                else
                {
                    const float32 mainBend = math::Min(horizontalSpeed * part.Wind.MainBendMetresPerMetrePerSecond,
                                                       part.Wind.MaximumMainBendMetres);
                    const float32 detailBend = part.Wind.MaximumDetailBendMetres;
                    maximumBend = math::Max(maximumBend, mainBend + detailBend);
                }
            }
            bounds.append(hasAnchoredPart == true ? QStringLiteral("%1 <= %2 m (trunk anchored)")
                                                        .arg(species.Name)
                                                        .arg(static_cast<float64>(maximumBend), 0, 'f', DECIMALS)
                                                  : QStringLiteral("%1 <= %2 m")
                                                        .arg(species.Name)
                                                        .arg(static_cast<float64>(maximumBend), 0, 'f', DECIMALS));
        }
        preview.Text += QStringLiteral("Foliage deformation bounds: %1\n").arg(bounds.join(QStringLiteral(", ")));
    }
    if (tick > MAX_CLOUD_TRACER_TICKS)
    {
        preview.Text += QStringLiteral("Cloud movement is shown up to %1 ticks. Choose an earlier preview time to see "
                                       "it.")
                            .arg(MAX_CLOUD_TRACER_TICKS);
        return preview;
    }
    if (TryAdvanceTo(tick, simulation) == false)
    {
        return preview;
    }
    const math::Vector3d displacementWorld = simulation.GetCloudDisplacementWorld();
    preview.Text += QStringLiteral("Clouds moved %1 m since Play started").arg(FormatVector(displacementWorld));
    const float64 cloudHeight = static_cast<float64>(climate.GetWindProfile().CloudHeight) / CODES_PER_METRE;
    AppendArrow({positionWorld.X, cloudHeight, positionWorld.Z}, displacementWorld, preview.LinesWorld);
    return preview;
}
} // namespace ludus::editor
