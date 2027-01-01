#include "internal/render_graph_atmosphere.h"

#include "../shaders/renderer_atmosphere_layout.h"
#include "internal/camera_inverse.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/lighting_layout.h>
#include <ludus/graphics/renderer/renderer.hpp>

#include <new>

#if defined(LUDUS_RENDERER_ATMOSPHERE_SHADERS)
#    include "renderer_atmosphere_cloud_shadow.h"
#    include "renderer_atmosphere_deferred.h"
#    include "renderer_atmosphere_display.h"
#    include "renderer_atmosphere_environment.h"
#    include "renderer_atmosphere_environment_probe.h"
#    include "renderer_atmosphere_multiple.h"
#    include "renderer_atmosphere_sky.h"
#    include "renderer_atmosphere_sky_directions.h"
#    include "renderer_atmosphere_sky_visibility.h"
#    include "renderer_atmosphere_transmittance.h"
#    include "renderer_atmosphere_voxel_cloud_copy.h"
#endif
#include "renderer_atmosphere_display_slots.h"

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
constexpr float64 METRES_PER_KILOMETRE = LUDUS_ATMOSPHERE_METRES_PER_KILOMETRE;
constexpr float64 GROUND_RADIUS_METRES = LUDUS_ATMOSPHERE_GROUND_KILOMETRES * METRES_PER_KILOMETRE;

// Work in a local frame whose origin is the anchor. Rationalizing r - R
// retains the sign of centimetre-scale altitude at the Earth's surface.
bool TryResolveObserver(const AtmosphereDescription& atmosphere,
                        math::Vector3 eyeWorld,
                        float64& outAltitudeMetres,
                        math::Vector3& outUpWorld) noexcept
{
    const math::Vector3d anchorUpWorld{static_cast<float64>(atmosphere.SurfaceUpWorld.X),
                                       static_cast<float64>(atmosphere.SurfaceUpWorld.Y),
                                       static_cast<float64>(atmosphere.SurfaceUpWorld.Z)};
    const float64 upLength = math::Length(anchorUpWorld);
    if (math::IsFinite(upLength) == false || upLength <= 0 || math::IsFinite(eyeWorld) == false ||
        math::IsFinite(atmosphere.SurfaceAnchorWorld) == false)
    {
        return false;
    }
    const math::Vector3d unitUpWorld = anchorUpWorld * (1 / upLength);
    const math::Vector3d offsetWorld{
        static_cast<float64>(eyeWorld.X) - static_cast<float64>(atmosphere.SurfaceAnchorWorld.X),
        static_cast<float64>(eyeWorld.Y) - static_cast<float64>(atmosphere.SurfaceAnchorWorld.Y),
        static_cast<float64>(eyeWorld.Z) - static_cast<float64>(atmosphere.SurfaceAnchorWorld.Z),
    };
    const math::Vector3d radiusWorld = unitUpWorld * GROUND_RADIUS_METRES + offsetWorld;
    const float64 radius = math::Length(radiusWorld);
    if (radius <= 0 || math::IsFinite(radius) == false)
    {
        return false;
    }
    const float64 altitude =
        (math::Dot(offsetWorld, offsetWorld) + 2 * GROUND_RADIUS_METRES * math::Dot(offsetWorld, unitUpWorld)) /
        (radius + GROUND_RADIUS_METRES);
    const math::Vector3d upWorld = radiusWorld * (1 / radius);
    outUpWorld = {static_cast<float32>(upWorld.X), static_cast<float32>(upWorld.Y), static_cast<float32>(upWorld.Z)};
    outAltitudeMetres = altitude;
    return true;
}
} // namespace

bool TryGetAtmosphereAltitude(const AtmosphereDescription& atmosphere,
                              math::Vector3 eyeWorld,
                              float64& outAltitudeMetres) noexcept
{
    math::Vector3 upWorld;
    return TryResolveObserver(atmosphere, eyeWorld, outAltitudeMetres, upWorld);
}

float64 GetAtmosphereTopAltitude() noexcept
{
    return LUDUS_ATMOSPHERE_HEIGHT_KILOMETRES * METRES_PER_KILOMETRE;
}

float64 GetAtmosphereMaximumViewAltitude(const AtmosphereDescription& atmosphere, bool isOrthographic) noexcept
{
    return atmosphere.Celestial.IsEnabled == true && isOrthographic == false
               ? CelestialBackgroundDescription::MAXIMUM_ORBITAL_ALTITUDE_METRES
               : GetAtmosphereTopAltitude();
}

namespace internal
{
using Status = rhi::RasterStatus;
bool TryGetAtmosphereObserver(const AtmosphereDescription& atmosphere,
                              math::Vector3 eyeWorld,
                              float64& outAltitudeMetres,
                              math::Vector3& outUpWorld) noexcept
{
    return TryResolveObserver(atmosphere, eyeWorld, outAltitudeMetres, outUpWorld);
}
namespace
{
constexpr usize CLIP_ROWS = 4;
constexpr usize VERTEX_COUNT = 4;
constexpr usize INDEX_COUNT = 6;
constexpr uint32 SKY_WIDTH = LUDUS_ATMOSPHERE_SKY_WIDTH;
constexpr uint32 SKY_HEIGHT = 2 * LUDUS_ATMOSPHERE_SKY_HALF_HEIGHT;
// The four table and display recipes share renderer_atmosphere.lusl, so its declaration order gives every one
// of them this slot table.
namespace atmosphere_slots = ludus::shaders::renderer_atmosphere_display::slots;
constexpr uint32 UNIFORM_SLOT = atmosphere_slots::ATMOSPHERE_VIEW;
constexpr uint32 TRANSMITTANCE_SLOT = atmosphere_slots::ATMOSPHERE_TRANSMITTANCE;
constexpr uint32 SKY_SLOT = atmosphere_slots::ATMOSPHERE_SKY;
constexpr uint32 MULTIPLE_SLOT = atmosphere_slots::ATMOSPHERE_MULTIPLE;
constexpr usize TABLE_BINDING_COUNT = 3;
constexpr usize DISPLAY_BINDING_COUNT = 4;
constexpr usize MULTIPLE_BINDING_COUNT = 1;
constexpr usize CLOUD_SHADOW_BINDING_COUNT = 1;
constexpr uint32 VOXEL_CLOUD_SOURCE_SLOT = atmosphere_slots::VOXEL_CLOUD_SOURCE;
constexpr uint32 CLOUD_SHADOW_SIZE = LUDUS_CLOUD_SHADOW_MAP_SIZE;
constexpr uint32 CLOUD_SHADOW_ROW = LUDUS_CLOUD_SHADOW_MAP_ROW;
constexpr uint32 VOXEL_CLOUD_ATLAS_ROW = LUDUS_VOXEL_CLOUD_ATLAS_ROW;
static_assert(CLOUD_SHADOW_ROW >= LUDUS_ATMOSPHERE_TRANSMITTANCE_HEIGHT);
static_assert(VOXEL_CLOUD_ATLAS_ROW == CLOUD_SHADOW_ROW + CLOUD_SHADOW_SIZE);
#if defined(LUDUS_RENDERER_ATMOSPHERE_SHADERS)
// The transmittance table's texture holds the table, then the cloud shadow map below it, then the voxel cloud atlas
// (RecordTables).
constexpr uint32 TRANSMITTANCE_TEXTURE_WIDTH =
    LUDUS_ATMOSPHERE_TRANSMITTANCE_WIDTH > CLOUD_SHADOW_SIZE ? LUDUS_ATMOSPHERE_TRANSMITTANCE_WIDTH : CLOUD_SHADOW_SIZE;
constexpr uint32 TRANSMITTANCE_TEXTURE_HEIGHT = VOXEL_CLOUD_ATLAS_ROW + VOXEL_CLOUD_ATLAS_HEIGHT;
static_assert(VOXEL_CLOUD_ATLAS_WIDTH <= TRANSMITTANCE_TEXTURE_WIDTH);
#endif

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
#if defined(LUDUS_RENDERER_TEST_READBACK) && defined(LUDUS_RENDERER_ATMOSPHERE_SHADERS)
bool hasAtmosphereShadersForTesting = false;
AtmosphereTableShaders atmosphereShadersForTesting{};
#endif
#if defined(LUDUS_RENDERER_TEST_READBACK)
bool shouldFailEnvironmentForTesting = false;
#endif
} // namespace

#if defined(LUDUS_RENDERER_TEST_READBACK)
void SetAtmosphereTableShadersForTesting([[maybe_unused]] const AtmosphereTableShaders* shadersOrNull) noexcept
{
    // Without offline shader tools the renderer builds no atmosphere programs, so there is nothing to override.
#    if defined(LUDUS_RENDERER_ATMOSPHERE_SHADERS)
    hasAtmosphereShadersForTesting = shadersOrNull != nullptr;
    atmosphereShadersForTesting = shadersOrNull != nullptr ? *shadersOrNull : AtmosphereTableShaders{};
#    endif
}
void SetAtmosphereEnvironmentFailureForTesting(bool shouldFail) noexcept
{
    shouldFailEnvironmentForTesting = shouldFail;
}
#endif

// The shaders read the layer as this many float4 rows (renderer_cloud_layer.slang).
static_assert(CloudWeatherMap::SIDE == LUDUS_CLOUD_MAP_SIDE);
static_assert(CloudWeatherMap::CELL_COUNT == LUDUS_CLOUD_MAP_CELLS);
static_assert(sizeof(CloudLayerUniform) == LUDUS_CLOUD_LAYER_UNIFORM_ROWS * sizeof(math::Vector4));
static_assert(CloudLayerWeather::NOISE_PERIOD_CELLS == LUDUS_CLOUD_WEATHER_NOISE_PERIOD);
// The shaders wrap lattice cells with a mask, so every octave's period is a power of two.
static_assert((CloudLayerWeather::NOISE_PERIOD_CELLS & (CloudLayerWeather::NOISE_PERIOD_CELLS - 1)) == 0);
static_assert(sizeof(AuroraLayerUniform) == LUDUS_AURORA_LAYER_UNIFORM_ROWS * sizeof(math::Vector4));
static_assert(sizeof(VoxelCloudUniform) == LUDUS_VOXEL_CLOUD_UNIFORM_ROWS * sizeof(math::Vector4));

struct AtmosphereViewUniform final
{
    StaticArray<math::Vector4, CLIP_ROWS> ClipToEyeRows{};
    math::Vector4 RadialUpWorld{};
    math::Vector4 DirectionToSunWorld{};
    math::Vector4 SolarIlluminance{};
    math::Vector4 CameraForwardWorld{};
    math::Vector4 Lighting{};
    math::Vector4 MoonDirectionWorld{};
    math::Vector4 LunarRadiance{};
    math::Vector4 DirectionToSunAtMoonWorld{};
    math::Vector4 Celestial{};
    math::Vector4 Output{};
    math::Vector4 GalacticNorthWorld{};
    math::Vector4 GalacticCenterWorld{};
    StaticArray<math::Vector4, ATMOSPHERE_PLANET_CAPACITY> PlanetDirectionsWorld{};
    StaticArray<math::Vector4, ATMOSPHERE_PLANET_CAPACITY> PlanetIlluminance{};
    CloudLayerUniform CloudLayer{};
    AuroraLayerUniform AuroraLayer{};
    VoxelCloudUniform VoxelCloud{};
};

namespace
{
bool TryMakePerspectiveRayTransform(const ViewDescription& camera, math::Matrix4& outClipToEye) noexcept
{
    // Only the linear clip X, Y and W rows determine perspective sky rays, including off-axis shifts.
    // Rebasing a rounded translation leaves a residual that changes with pitch and moves the horizon
    // when divided by a small near distance. Replace translation and depth before inversion at any altitude.
    math::Matrix4 directionToClip = camera.WorldToClip;
    for (usize column = 0; column < CLIP_ROWS; ++column)
    {
        directionToClip.Columns[column].Z = 0;
    }
    constexpr usize TRANSLATION_COLUMN = CLIP_ROWS - 1;
    directionToClip.Columns[TRANSLATION_COLUMN] = {0, 0, 1, 0};
    return math::TryInverse(directionToClip, outClipToEye) == math::MathStatus::Success;
}

/// A disabled two-region fixture is always valid; an enabled one needs a nonzero normal and nonnegative regions.
bool IsCloudLayerTestFieldValid(const CloudLayerTestField& field) noexcept
{
    if (field.IsEnabled == false)
    {
        return true;
    }
    math::Vector3 normalLocal;
    if (math::IsFinite(field.SplitOffsetMetres) == false ||
        math::TryNormalize(field.SplitNormalLocal, normalLocal) != math::MathStatus::Success)
    {
        return false;
    }
    for (const CloudLayerTestRegion& region : field.Regions)
    {
        const math::Vector3& source = region.SourceRadiance;
        if (math::IsFinite(region.ExtinctionPerMetre) == false || region.ExtinctionPerMetre < 0 ||
            math::IsFinite(source) == false || source.X < 0 || source.Y < 0 || source.Z < 0)
        {
            return false;
        }
    }
    return true;
}

/// A disabled weather map is always valid; an enabled one needs fractions in [0, 1], an admitted feature size, a
/// finite displacement and no two-region fixture.
bool IsCloudLayerWeatherValid(const CloudLayerDescription& clouds) noexcept
{
    const CloudLayerWeather& weather = clouds.Weather;
    if (weather.IsEnabled == false)
    {
        return true;
    }
    const auto isFraction = [](float32 value) noexcept {
        return math::IsFinite(value) == true && value >= 0 && value <= 1;
    };
    if (weather.Map.IsEnabled == true)
    {
        for (const CloudWeatherCell& cell : weather.Map.Cells)
        {
            if (isFraction(cell.Coverage) == false || isFraction(cell.Type) == false ||
                math::IsFinite(cell.Density) == false || cell.Density < 0 ||
                math::IsFinite(cell.Density * clouds.ExtinctionPerMetre) == false)
            {
                return false;
            }
        }
    }
    return clouds.TestField.IsEnabled == false && isFraction(weather.Erosion) == true &&
           isFraction(weather.Coverage) == true && isFraction(weather.Type) == true &&
           math::IsFinite(weather.FeatureSizeMetres) == true &&
           weather.FeatureSizeMetres >= CloudLayerWeather::MINIMUM_FEATURE_SIZE_METRES &&
           weather.FeatureSizeMetres <= CloudLayerDescription::MAX_SIZE_METRES &&
           math::IsFinite(weather.DisplacementXMetres) == true && math::IsFinite(weather.DisplacementZMetres) == true;
}

/// The weather map's offset in lattice cells along one axis, reduced in binary64 to [0, NOISE_PERIOD_CELLS) so the
/// shaders see a small offset however far the wind has carried the map.
float32 ReduceCloudWeatherOffset(float64 displacementMetres, float32 featureSizeMetres) noexcept
{
    constexpr float64 PERIOD = CloudLayerWeather::NOISE_PERIOD_CELLS;
    const float64 cells = displacementMetres / static_cast<float64>(featureSizeMetres);
    const float64 reduced = cells - math::Floor(cells / PERIOD) * PERIOD;
    // Rounding can land exactly on the period, which is the same map as zero.
    return reduced < PERIOD ? static_cast<float32>(reduced) : 0.0F;
}

float32 GetCoverageThreshold(float64 coverage) noexcept
{
    constexpr float64 EDGE = LUDUS_CLOUD_WEATHER_COVERAGE_EDGE;
    return static_cast<float32>(1 - coverage * (1 + EDGE));
}

/// Camera and light rays use the same grid. Keep a single peak extinction for the adaptive step budget and
/// normalize local densities to it. Diffuse lighting and air shade keep their low-frequency mean cover.
bool TryPackCloudLayerWeather(const AtmosphereDescription& atmosphere, CloudLayerUniform& inoutUniform) noexcept
{
    const CloudLayerDescription& clouds = atmosphere.Clouds;
    const CloudLayerWeather& weather = clouds.Weather;
    if (weather.IsEnabled == false)
    {
        return true;
    }
    inoutUniform.Weather = {GetCoverageThreshold(static_cast<float64>(weather.Coverage)),
                            weather.Type,
                            ReduceCloudWeatherOffset(weather.DisplacementXMetres, weather.FeatureSizeMetres),
                            ReduceCloudWeatherOffset(weather.DisplacementZMetres, weather.FeatureSizeMetres)};
    inoutUniform.Phase.W = 1 / weather.FeatureSizeMetres;
    inoutUniform.Detail = {weather.Erosion, clouds.Validation.ShouldEvaluateAllDetail == true ? 1.0F : 0.0F, 0, 0};
    const CloudWeatherMap& map = weather.Map;
    if (map.IsEnabled == false)
    {
        return true;
    }
    if (math::IsFinite(map.CenterWorld) == false || math::IsFinite(map.SpacingMetres) == false ||
        map.SpacingMetres.X <= 0 || map.SpacingMetres.Y <= 0)
    {
        return false;
    }
    const math::Vector3 anchorWorld = atmosphere.SurfaceAnchorWorld;
    const math::Vector4 transform{static_cast<float32>(map.CenterWorld.X - static_cast<float64>(anchorWorld.X)),
                                  static_cast<float32>(map.CenterWorld.Y - static_cast<float64>(anchorWorld.Z)),
                                  static_cast<float32>(1 / map.SpacingMetres.X),
                                  static_cast<float32>(1 / map.SpacingMetres.Y)};
    if (math::IsFinite(transform) == false || transform.Z <= 0 || transform.W <= 0)
    {
        return false;
    }
    inoutUniform.MapTransform = transform;
    float32 peakDensity = 0;
    float64 coverageSum = 0;
    for (const CloudWeatherCell& cell : map.Cells)
    {
        peakDensity = math::Max(peakDensity, cell.Density);
        coverageSum += static_cast<float64>(cell.Coverage);
    }
    inoutUniform.Weather.X = GetCoverageThreshold(coverageSum / static_cast<float64>(CloudWeatherMap::CELL_COUNT));
    inoutUniform.Medium.Z = peakDensity * clouds.ExtinctionPerMetre;
    inoutUniform.Medium.W = inoutUniform.Medium.Z * clouds.SingleScatteringAlbedo;
    for (usize index = 0; index < CloudWeatherMap::CELL_COUNT; ++index)
    {
        const CloudWeatherCell& cell = map.Cells[index];
        inoutUniform.MapCells[index] = {GetCoverageThreshold(static_cast<float64>(cell.Coverage)),
                                        cell.Type,
                                        peakDensity > 0 ? cell.Density / peakDensity : 0,
                                        0};
    }
    return true;
}

// A validation march can select the weather layer's largest adaptive step count.
static_assert(LUDUS_CLOUD_WEATHER_MAXIMUM_STEPS == CloudLayerValidation::MAXIMUM_VIEW_STEPS);

bool IsCloudLayerValidationValid(const CloudLayerDescription& clouds) noexcept
{
    const CloudLayerValidation& validation = clouds.Validation;
    const math::Vector3& sky = validation.ConstantSkyRadiance;
    const float32 topMetres = clouds.BaseHeightMetres + clouds.ThicknessMetres;
    const bool hasSmoothSupport = clouds.TestField.IsEnabled == false && clouds.Weather.IsEnabled == false &&
                                  topMetres > clouds.BaseHeightMetres && clouds.SizeXMetres * 0.5F > 0 &&
                                  clouds.SizeZMetres * 0.5F > 0;
    return validation.ViewSteps <= CloudLayerValidation::MAXIMUM_VIEW_STEPS &&
           (validation.ShouldUseSmoothDensity == false || hasSmoothSupport == true) && math::IsFinite(sky) == true &&
           sky.X >= 0 && sky.Y >= 0 && sky.Z >= 0 && math::IsFinite(validation.AtmosphereSkyStrength) == true &&
           validation.AtmosphereSkyStrength >= 0 && validation.AtmosphereSkyStrength <= 1;
}

bool IsCloudLayerValid(const CloudLayerDescription& clouds) noexcept
{
    const auto isNonnegative = [](float32 value) noexcept { return math::IsFinite(value) == true && value >= 0; };
    // A weather layer follows the planet's curvature, so it may reach past the flat slab's limit to the horizon.
    const float32 maximumSize = clouds.Weather.IsEnabled == true ? CloudLayerWeather::MAX_LAYER_SIZE_METRES
                                                                 : CloudLayerDescription::MAX_SIZE_METRES;
    const auto isSize = [maximumSize](float32 value) noexcept {
        return math::IsFinite(value) == true && value > 0 && value <= maximumSize;
    };
    const float64 top = static_cast<float64>(clouds.BaseHeightMetres) + static_cast<float64>(clouds.ThicknessMetres);
    return isNonnegative(clouds.BaseHeightMetres) == true && math::IsFinite(clouds.ThicknessMetres) == true &&
           clouds.ThicknessMetres > 0 && top < GetAtmosphereTopAltitude() && isSize(clouds.SizeXMetres) == true &&
           isSize(clouds.SizeZMetres) == true && isNonnegative(clouds.EdgeFadeMetres) == true &&
           isNonnegative(clouds.Density) == true && isNonnegative(clouds.ExtinctionPerMetre) == true &&
           isNonnegative(clouds.SingleScatteringAlbedo) == true && clouds.SingleScatteringAlbedo <= 1 &&
           math::IsFinite(clouds.PhaseAsymmetry) == true &&
           math::Abs(clouds.PhaseAsymmetry) <= CloudLayerDescription::MAX_PHASE_ASYMMETRY &&
           math::IsFinite(clouds.AxisXWorld) == true && IsCloudLayerTestFieldValid(clouds.TestField) == true &&
           IsCloudLayerWeatherValid(clouds) == true && IsCloudLayerValidationValid(clouds) == true;
}

/// Write a validated two-region fixture's rows and flag; a disabled field leaves them zero.
void PackCloudLayerTestField(const CloudLayerTestField& field,
                             float32 density,
                             CloudLayerUniform& inoutUniform) noexcept
{
    math::Vector3 normalLocal;
    if (field.IsEnabled == false ||
        math::TryNormalize(field.SplitNormalLocal, normalLocal) != math::MathStatus::Success)
    {
        return;
    }
    inoutUniform.TestSplit = {normalLocal.X, normalLocal.Y, normalLocal.Z, field.SplitOffsetMetres};
    for (usize i = 0; i < CloudLayerTestField::REGION_COUNT; ++i)
    {
        const CloudLayerTestRegion& region = field.Regions[i];
        inoutUniform.TestRegions[i] = {region.SourceRadiance.X,
                                       region.SourceRadiance.Y,
                                       region.SourceRadiance.Z,
                                       density * region.ExtinctionPerMetre};
    }
    inoutUniform.Phase.Y = 1;
}

bool TryPackNightSky(const CelestialBackgroundDescription& celestial, AtmosphereViewUniform& inoutUniform) noexcept
{
    if (math::IsFinite(celestial.MilkyWayRadiance) == false || celestial.MilkyWayRadiance < 0)
    {
        return false;
    }
    if (celestial.MilkyWayRadiance > 0)
    {
        math::Vector3 northWorld;
        math::Vector3 centerWorld;
        math::Vector3 tangentWorld;
        if (math::TryNormalize(celestial.GalacticNorthWorld, northWorld) != math::MathStatus::Success ||
            math::TryNormalize(celestial.GalacticCenterWorld, centerWorld) != math::MathStatus::Success ||
            math::TryNormalize(math::Cross(northWorld, centerWorld), tangentWorld) != math::MathStatus::Success)
        {
            return false;
        }
        centerWorld = math::Cross(tangentWorld, northWorld);
        inoutUniform.GalacticNorthWorld = {northWorld.X, northWorld.Y, northWorld.Z, celestial.MilkyWayRadiance};
        inoutUniform.GalacticCenterWorld = {centerWorld.X, centerWorld.Y, centerWorld.Z, 0};
    }
    usize count = 0;
    for (const PlanetBackgroundDescription& planet : celestial.Planets)
    {
        const math::Vector3 illuminance = planet.Illuminance;
        if (math::IsFinite(illuminance) == false || illuminance.X < 0 || illuminance.Y < 0 || illuminance.Z < 0)
        {
            return false;
        }
        if (illuminance.X == 0 && illuminance.Y == 0 && illuminance.Z == 0)
        {
            continue;
        }
        math::Vector3 directionWorld;
        if (math::TryNormalize(planet.DirectionWorld, directionWorld) != math::MathStatus::Success)
        {
            return false;
        }
        inoutUniform.PlanetDirectionsWorld[count] = {directionWorld.X, directionWorld.Y, directionWorld.Z, 0};
        inoutUniform.PlanetIlluminance[count] = {illuminance.X, illuminance.Y, illuminance.Z, 0};
        ++count;
    }
    inoutUniform.Celestial.W = static_cast<float32>(count);
    return true;
}

bool TryPackCelestial(const CelestialBackgroundDescription& celestial, AtmosphereViewUniform& inoutUniform) noexcept
{
    if (celestial.IsEnabled == false)
    {
        return true;
    }
    const float32 starRadiance = celestial.StarRadiance;
    const float32 moonRadius = celestial.LunarAngularRadiusRadians;
    if (math::IsFinite(starRadiance) == false || starRadiance < 0 || math::IsFinite(moonRadius) == false ||
        moonRadius < 0 || moonRadius >= math::kHalfPiF || TryPackNightSky(celestial, inoutUniform) == false)
    {
        return false;
    }
    inoutUniform.Celestial.Y = starRadiance;
    if (moonRadius == 0)
    {
        return true;
    }
    const math::Vector3 radiance = celestial.LunarPeakRadiance;
    math::Vector3 directionWorld;
    const float32 sine = math::Sin(moonRadius);
    if (math::TryNormalize(celestial.DirectionToMoonWorld, directionWorld) != math::MathStatus::Success ||
        math::IsFinite(radiance) == false || radiance.X < 0 || radiance.Y < 0 || radiance.Z < 0 || sine <= 0)
    {
        return false;
    }
    if (celestial.DirectionToSunAtMoonWorld != math::Vector3{})
    {
        math::Vector3 directionToSunAtMoonWorld;
        if (math::TryNormalize(celestial.DirectionToSunAtMoonWorld, directionToSunAtMoonWorld) !=
            math::MathStatus::Success)
        {
            return false;
        }
        inoutUniform.DirectionToSunAtMoonWorld = {directionToSunAtMoonWorld.X,
                                                  directionToSunAtMoonWorld.Y,
                                                  directionToSunAtMoonWorld.Z,
                                                  1};
    }
    inoutUniform.MoonDirectionWorld = {directionWorld.X, directionWorld.Y, directionWorld.Z, sine};
    inoutUniform.LunarRadiance = {radiance.X, radiance.Y, radiance.Z, 2 * math::Sin(moonRadius * 0.5F)};
    return true;
}
} // namespace

bool TryResolveAtmosphereMoon(const AtmosphereDescription& atmosphere, math::Vector3& outMoonWorld) noexcept
{
    if (atmosphere.MoonSourceId == 0)
    {
        outMoonWorld = {};
        return true;
    }
    const math::Vector3 illuminance = atmosphere.LunarIlluminance;
    math::Vector3 moonWorld;
    if (atmosphere.MoonSourceId == atmosphere.SunSourceId || math::IsFinite(illuminance) == false ||
        illuminance.X < 0 || illuminance.Y < 0 || illuminance.Z < 0 ||
        math::TryNormalize(atmosphere.Celestial.DirectionToMoonWorld, moonWorld) != math::MathStatus::Success)
    {
        return false;
    }
    outMoonWorld = moonWorld;
    return true;
}

namespace
{
bool IsFogBoxValid(const FogBox& box) noexcept
{
    const math::Vector3 size = box.HalfSizeWorld;
    return math::IsFinite(box.CenterWorld) == true && math::IsFinite(size) == true &&
           ((size.X == 0 && size.Y == 0 && size.Z == 0) || (size.X > 0 && size.Y > 0 && size.Z > 0));
}

bool TryPackFog(const FogDescription& fog, math::Vector3 eyeWorld, CloudLayerUniform& inoutUniform) noexcept
{
    const math::Vector3 intensity = fog.LightIntensity;
    if (math::IsFinite(fog.MinimumLocalStepMetres) == false || fog.MinimumLocalStepMetres < 0 ||
        math::IsFinite(fog.HeightExtinctionPerMetre) == false || fog.HeightExtinctionPerMetre < 0 ||
        math::IsFinite(fog.LocalExtinctionPerMetre) == false || fog.LocalExtinctionPerMetre < 0 ||
        math::IsFinite(fog.ScaleHeightMetres) == false || fog.ScaleHeightMetres <= 0 ||
        math::IsFinite(fog.Albedo) == false || fog.Albedo < 0 || fog.Albedo > 1 ||
        math::IsFinite(fog.LightRangeMetres) == false || fog.LightRangeMetres < 0 ||
        math::IsFinite(fog.LightPositionWorld) == false || math::IsFinite(intensity) == false || intensity.X < 0 ||
        intensity.Y < 0 || intensity.Z < 0 || IsFogBoxValid(fog.Volume) == false ||
        IsFogBoxValid(fog.Shelter) == false || IsFogBoxValid(fog.Blocker) == false ||
        IsFogBoxValid(fog.SecondBlocker) == false ||
        (fog.LocalExtinctionPerMetre > 0 && fog.Volume.HalfSizeWorld.X == 0))
    {
        return false;
    }
    const auto pack = [](math::Vector3 value, float32 scalar = 0) noexcept {
        return math::Vector4{value.X, value.Y, value.Z, scalar};
    };
    inoutUniform.FogMedium = {fog.HeightExtinctionPerMetre,
                              fog.ScaleHeightMetres,
                              fog.LocalExtinctionPerMetre,
                              fog.Albedo};
    inoutUniform.FogCenterWorld = pack(fog.Volume.CenterWorld - eyeWorld);
    inoutUniform.FogHalfSizeWorld = pack(fog.Volume.HalfSizeWorld, fog.MinimumLocalStepMetres);
    inoutUniform.ShelterCenterWorld = pack(fog.Shelter.CenterWorld - eyeWorld);
    inoutUniform.ShelterHalfSizeWorld = pack(fog.Shelter.HalfSizeWorld);
    inoutUniform.BlockerCenterWorld = pack(fog.Blocker.CenterWorld - eyeWorld);
    inoutUniform.BlockerHalfSizeWorld = pack(fog.Blocker.HalfSizeWorld);
    inoutUniform.SecondBlockerCenterWorld = pack(fog.SecondBlocker.CenterWorld - eyeWorld);
    inoutUniform.SecondBlockerHalfSizeWorld = pack(fog.SecondBlocker.HalfSizeWorld);
    inoutUniform.FogLightWorld = pack(fog.LightPositionWorld - eyeWorld, fog.LightRangeMetres);
    inoutUniform.FogLightIntensity = pack(intensity);
    return true;
}
} // namespace

bool TryPackCloudLayer(const AtmosphereDescription& atmosphere,
                       const ViewDescription& camera,
                       CloudLayerUniform& outUniform) noexcept
{
    const CloudLayerDescription& clouds = atmosphere.Clouds;
    CloudLayerUniform uniform;
    const FogDescription& fog = atmosphere.Fog;
    if ((fog.HeightExtinctionPerMetre != 0 || fog.LocalExtinctionPerMetre != 0) &&
        TryPackFog(fog, camera.CameraPosition, uniform) == false)
    {
        return false;
    }
    if (clouds.IsEnabled == false && atmosphere.MoonSourceId == 0)
    {
        outUniform = uniform;
        return true;
    }
    math::Vector3 sunWorld;
    math::Vector3 moonWorld;
    float64 altitudeMetres = 0;
    math::Vector3 radialUpWorld;
    if (math::TryNormalize(atmosphere.DirectionToSunWorld, sunWorld) != math::MathStatus::Success ||
        TryResolveAtmosphereMoon(atmosphere, moonWorld) == false ||
        TryResolveObserver(atmosphere, camera.CameraPosition, altitudeMetres, radialUpWorld) == false)
    {
        return false;
    }
    // The air and clouds share these two rows even without a cloud layer. A Moon below the camera's
    // horizon can still light high samples, so only the Sun's elevation gates the second light.
    const float64 radiusRatio = GROUND_RADIUS_METRES / (GROUND_RADIUS_METRES + altitudeMetres);
    const float64 horizonCosine = -math::Sqrt(math::Max(1 - radiusRatio * radiusRatio, 0.0));
    const bool isNight = static_cast<float64>(math::Dot(sunWorld, radialUpWorld)) < horizonCosine;
    const math::Vector3 lunarIlluminance = atmosphere.LunarIlluminance;
    const bool hasLunarIlluminance = lunarIlluminance.X > 0 || lunarIlluminance.Y > 0 || lunarIlluminance.Z > 0;
    const bool shouldLightMoon = atmosphere.MoonSourceId != 0 && hasLunarIlluminance == true && isNight == true;
    if (shouldLightMoon == true)
    {
        uniform.MoonWorld = {moonWorld.X, moonWorld.Y, moonWorld.Z, 1};
        uniform.LunarIlluminance = {lunarIlluminance.X, lunarIlluminance.Y, lunarIlluminance.Z, 0};
    }
    if (clouds.IsEnabled == false)
    {
        outUniform = uniform;
        return true;
    }
    const CloudLayerUniform withoutClouds = uniform;
    math::Vector3 upWorld;
    if (IsCloudLayerValid(clouds) == false ||
        math::TryNormalize(atmosphere.SurfaceUpWorld, upWorld) != math::MathStatus::Success)
    {
        return false;
    }
    math::Vector3 axisXWorld;
    if (math::TryNormalize(clouds.AxisXWorld - upWorld * math::Dot(clouds.AxisXWorld, upWorld), axisXWorld) !=
        math::MathStatus::Success)
    {
        return false;
    }
    const math::Vector3 axisZWorld = math::Cross(axisXWorld, upWorld);
    const auto toDouble = [](math::Vector3 value) noexcept {
        return math::Vector3d{static_cast<float64>(value.X),
                              static_cast<float64>(value.Y),
                              static_cast<float64>(value.Z)};
    };
    const math::Vector3d offsetWorld = toDouble(camera.CameraPosition) - toDouble(atmosphere.SurfaceAnchorWorld);
    const float32 halfSizeX = clouds.SizeXMetres * 0.5F;
    const float32 halfSizeZ = clouds.SizeZMetres * 0.5F;
    const float32 extinction = clouds.Density * clouds.ExtinctionPerMetre;
    uniform.AxisXWorld = {axisXWorld.X, axisXWorld.Y, axisXWorld.Z, 1};
    uniform.UpWorld = {upWorld.X, upWorld.Y, upWorld.Z, clouds.BaseHeightMetres};
    uniform.AxisZWorld = {axisZWorld.X, axisZWorld.Y, axisZWorld.Z, clouds.BaseHeightMetres + clouds.ThicknessMetres};
    uniform.CameraLocal = {static_cast<float32>(math::Dot(offsetWorld, toDouble(axisXWorld))),
                           static_cast<float32>(math::Dot(offsetWorld, toDouble(upWorld))),
                           static_cast<float32>(math::Dot(offsetWorld, toDouble(axisZWorld))),
                           math::Min(clouds.EdgeFadeMetres, math::Min(halfSizeX, halfSizeZ))};
    uniform.Medium = {halfSizeX, halfSizeZ, extinction, extinction * clouds.SingleScatteringAlbedo};
    uniform.Phase = {clouds.PhaseAsymmetry, 0, clouds.SingleScatteringAlbedo, 0};
    PackCloudLayerTestField(clouds.TestField, clouds.Density, uniform);
    if (TryPackCloudLayerWeather(atmosphere, uniform) == false)
    {
        return false;
    }
    const bool isEmptyWeather = clouds.Weather.IsEnabled == true && (uniform.Weather.X >= 1 || uniform.Medium.Z == 0);
    if (camera.OrthographicCamera == true || altitudeMetres < 0 || altitudeMetres > GetAtmosphereTopAltitude() ||
        isEmptyWeather == true)
    {
        // Validate before omitting a layer, preserving clear-air lunar inputs for every pass.
        outUniform = withoutClouds;
        return true;
    }
    const CloudLayerValidation& validation = clouds.Validation;
    uniform.Validation = {static_cast<float32>(validation.ViewSteps),
                          validation.ShouldUseSmoothDensity == true ? 1.0F : 0.0F,
                          validation.ShouldSkipEmptySpace == true ? 1.0F : 0.0F,
                          validation.ShouldUseSingleScatteringOnly == true ? 1.0F : 0.0F};
    uniform.IncidentSky = {validation.ConstantSkyRadiance.X,
                           validation.ConstantSkyRadiance.Y,
                           validation.ConstantSkyRadiance.Z,
                           validation.AtmosphereSkyStrength};
    const bool shouldFollowMoon = atmosphere.MoonSourceId != 0 && isNight == true &&
                                  static_cast<float64>(math::Dot(moonWorld, radialUpWorld)) >= horizonCosine;
    const math::Vector3 shadowWorld = shouldFollowMoon == true ? moonWorld : sunWorld;
    uniform.ShadowWorld = {shadowWorld.X, shadowWorld.Y, shadowWorld.Z, shouldFollowMoon == true ? 1.0F : 0.0F};
    if (math::IsFinite(uniform.Medium) == false || math::IsFinite(uniform.CameraLocal) == false ||
        math::IsFinite(uniform.TestRegions[0]) == false || math::IsFinite(uniform.TestRegions[1]) == false ||
        math::IsFinite(uniform.Weather) == false)
    {
        return false;
    }
    outUniform = uniform;
    return true;
}

bool TryPackVoxelCloud(const AtmosphereDescription& atmosphere,
                       const ViewDescription& camera,
                       VoxelCloudUniform& outUniform) noexcept
{
    const VoxelCloudDescription& cloud = atmosphere.VoxelCloud;
    if (cloud.IsEnabled == false)
    {
        outUniform = {};
        return true;
    }
    const float32 voxelMetres = cloud.VoxelMetres;
    const float32 halfHeightMetres = 0.5F * static_cast<float32>(VOXEL_CLOUD_COUNT_Y) * voxelMetres;
    const bool isValid = cloud.Fixture == VoxelCloudFixture::Cumulus &&
                         (cloud.March == VoxelCloudMarch::FullStep || cloud.March == VoxelCloudMarch::DistanceField) &&
                         math::IsFinite(cloud.CenterLocal) == true && math::IsFinite(voxelMetres) == true &&
                         voxelMetres >= VoxelCloudDescription::MINIMUM_VOXEL_METRES &&
                         voxelMetres <= VoxelCloudDescription::MAXIMUM_VOXEL_METRES &&
                         math::IsFinite(cloud.StepMetres) == true &&
                         cloud.StepMetres >= VoxelCloudDescription::MINIMUM_STEP_VOXELS * voxelMetres &&
                         math::IsFinite(cloud.ExtinctionPerMetre) == true && cloud.ExtinctionPerMetre >= 0 &&
                         math::IsFinite(cloud.SingleScatteringAlbedo) == true && cloud.SingleScatteringAlbedo >= 0 &&
                         cloud.SingleScatteringAlbedo <= 1 && math::IsFinite(cloud.PhaseAsymmetry) == true &&
                         math::Abs(cloud.PhaseAsymmetry) <= VoxelCloudDescription::MAXIMUM_PHASE_ASYMMETRY &&
                         cloud.CenterLocal.Y - halfHeightMetres >= 0 &&
                         static_cast<float64>(cloud.CenterLocal.Y + halfHeightMetres) <= GetAtmosphereTopAltitude();
    math::Vector3 upWorld;
    if (isValid == false || math::TryNormalize(atmosphere.SurfaceUpWorld, upWorld) != math::MathStatus::Success)
    {
        return false;
    }
    math::Vector3 axisXWorld;
    if (math::TryNormalize(cloud.AxisXWorld - upWorld * math::Dot(cloud.AxisXWorld, upWorld), axisXWorld) !=
        math::MathStatus::Success)
    {
        return false;
    }
    float64 altitudeMetres = 0;
    math::Vector3 radialUpWorld;
    if (TryResolveObserver(atmosphere, camera.CameraPosition, altitudeMetres, radialUpWorld) == false)
    {
        return false;
    }
    if (cloud.ExtinctionPerMetre == 0 || camera.OrthographicCamera == true || altitudeMetres < 0 ||
        altitudeMetres > GetAtmosphereTopAltitude())
    {
        outUniform = {};
        return true;
    }
    const math::Vector3 axisZWorld = math::Cross(axisXWorld, upWorld);
    const auto toDouble = [](math::Vector3 value) noexcept {
        return math::Vector3d{static_cast<float64>(value.X),
                              static_cast<float64>(value.Y),
                              static_cast<float64>(value.Z)};
    };
    // The eye in the frame relative to the box's minimum corner, in binary64 until the subtraction.
    const math::Vector3d offsetWorld = toDouble(camera.CameraPosition) - toDouble(atmosphere.SurfaceAnchorWorld);
    const math::Vector3d centerLocal = toDouble(cloud.CenterLocal);
    const math::Vector3d halfSizeLocal = math::Vector3d{static_cast<float64>(VOXEL_CLOUD_COUNT_X),
                                                        static_cast<float64>(VOXEL_CLOUD_COUNT_Y),
                                                        static_cast<float64>(VOXEL_CLOUD_COUNT_Z)} *
                                         (0.5 * static_cast<float64>(voxelMetres));
    const math::Vector3d eyeLocal{math::Dot(offsetWorld, toDouble(axisXWorld)),
                                  math::Dot(offsetWorld, toDouble(upWorld)),
                                  math::Dot(offsetWorld, toDouble(axisZWorld))};
    const math::Vector3d eyeFromCorner = eyeLocal - (centerLocal - halfSizeLocal);
    VoxelCloudUniform uniform;
    uniform.AxisXWorld = {axisXWorld.X, axisXWorld.Y, axisXWorld.Z, 1};
    uniform.UpWorld = {upWorld.X, upWorld.Y, upWorld.Z, voxelMetres};
    uniform.AxisZWorld = {axisZWorld.X, axisZWorld.Y, axisZWorld.Z, cloud.StepMetres};
    uniform.CameraLocal = {static_cast<float32>(eyeFromCorner.X),
                           static_cast<float32>(eyeFromCorner.Y),
                           static_cast<float32>(eyeFromCorner.Z),
                           cloud.March == VoxelCloudMarch::DistanceField ? 1.0F : 0.0F};
    uniform.Medium = {cloud.ExtinctionPerMetre,
                      cloud.SingleScatteringAlbedo,
                      cloud.PhaseAsymmetry,
                      static_cast<float32>(centerLocal.Y - eyeLocal.Y)};
    if (math::IsFinite(uniform.CameraLocal) == false || math::IsFinite(uniform.Medium) == false)
    {
        return false;
    }
    outUniform = uniform;
    return true;
}

bool TryPackAuroraLayer(const AtmosphereDescription& atmosphere,
                        bool isOrthographic,
                        bool isOrbital,
                        AuroraLayerUniform& outUniform) noexcept
{
    const AuroraLayerDescription& aurora = atmosphere.Aurora;
    if (aurora.IsEnabled == false || aurora.EmissionPerMetre == 0)
    {
        outUniform = {};
        return true;
    }
    math::Vector3 upWorld;
    if (math::IsFinite(aurora.EmissionPerMetre) == false || aurora.EmissionPerMetre < 0 ||
        aurora.EmissionPerMetre > AuroraLayerDescription::MAXIMUM_EMISSION_PER_METRE ||
        math::IsFinite(aurora.TimeSeconds) == false || aurora.TimeSeconds < 0 ||
        aurora.TimeSeconds > AuroraLayerDescription::LOOP_SECONDS ||
        math::TryNormalize(atmosphere.SurfaceUpWorld, upWorld) != math::MathStatus::Success)
    {
        return false;
    }
    math::Vector3 axisXWorld;
    if (math::TryNormalize(aurora.AxisXWorld - upWorld * math::Dot(aurora.AxisXWorld, upWorld), axisXWorld) !=
        math::MathStatus::Success)
    {
        return false;
    }
    if (isOrthographic == true || isOrbital == true)
    {
        outUniform = {};
        return true;
    }
    const math::Vector3 axisZWorld = math::Cross(axisXWorld, upWorld);
    const float32 phase = aurora.TimeSeconds == AuroraLayerDescription::LOOP_SECONDS
                              ? 0
                              : (aurora.TimeSeconds / AuroraLayerDescription::LOOP_SECONDS) * (2 * math::kPiF);
    outUniform =
    {
        .AxisXWorld = {axisXWorld.X, axisXWorld.Y, axisXWorld.Z, aurora.EmissionPerMetre},
        .AxisZWorld = {axisZWorld.X, axisZWorld.Y, axisZWorld.Z, phase},
    };
    return true;
}

/// The inputs of the sky-view table's cloud shade (renderer_cloud_layer.slang, PrepareAtmosphereCloudShade): whether
/// the layer is drawn, its extinction, base and top, then its phase asymmetry, coverage threshold and both lights'
/// cosines to the layer's up. Wind displacement does not change the shade, so a moving map keeps its table. Only a
/// weather layer shades the air; without one the key is zero, so every clear view shares its tables.
struct SkyCloudShadeKey final
{
    math::Vector4 Layer{};
    math::Vector4 Lighting{};

    [[nodiscard]] bool operator==(const SkyCloudShadeKey& other) const noexcept
    {
        return Layer == other.Layer && Lighting == other.Lighting;
    }
};

namespace
{
SkyCloudShadeKey GetSkyCloudShadeKey(const AtmosphereViewUniform& uniform) noexcept
{
    const CloudLayerUniform& cloud = uniform.CloudLayer;
    if (cloud.AxisXWorld.W <= 0 || cloud.Phase.W <= 0)
    {
        return {};
    }
    const math::Vector3 upWorld{cloud.UpWorld.X, cloud.UpWorld.Y, cloud.UpWorld.Z};
    const math::Vector3 sunWorld{uniform.DirectionToSunWorld.X,
                                 uniform.DirectionToSunWorld.Y,
                                 uniform.DirectionToSunWorld.Z};
    const math::Vector3 moonWorld{cloud.MoonWorld.X, cloud.MoonWorld.Y, cloud.MoonWorld.Z};
    return
    {
        .Layer = {cloud.AxisXWorld.W, cloud.Medium.Z, cloud.UpWorld.W, cloud.AxisZWorld.W},
        .Lighting = {cloud.Phase.X, cloud.Weather.X, math::Dot(upWorld, moonWorld), math::Dot(upWorld, sunWorld)},
    };
}
} // namespace

struct AtmosphereSkyTable final
{
    rhi::TextureHandle Texture{};
    rhi::TextureViewHandle View{};
    AtmosphereSkyTable* NextOrNull = nullptr;
    float32 Altitude = 0;
    float32 SolarZenithCosine = 0;
    float32 LunarZenithCosine = 0;
    bool HasMoon = false;
    /// The cloud layer's shade on the table's air (GetSkyCloudShadeKey): zero without a weather layer.
    SkyCloudShadeKey CloudShade{};
    usize References = 1;
    bool HasView = false;
    bool HasMultiple = false;
};

/// Key rows that come from the view; the last, its format, is constant.
constexpr usize ATMOSPHERE_ENVIRONMENT_KEY_INPUT_ROWS = 8;
static_assert(sizeof(AtmosphereEnvironmentKey) == (ATMOSPHERE_ENVIRONMENT_KEY_INPUT_ROWS + 1) * sizeof(math::Vector4));

/// One generation of the shared lighting environment, shared by every live view whose key it matches.
struct AtmosphereEnvironmentGeneration final
{
    rhi::TextureHandle Texture{};
    rhi::TextureViewHandle View{};
    AtmosphereEnvironmentGeneration* NextOrNull = nullptr;
    AtmosphereEnvironmentKey Key{};
    uint64 Identity = 0;
    usize References = 1;
    bool HasView = false;
};

bool TryMakeAtmosphereEnvironmentKey(const AtmosphereEnvironmentInputs& inputs,
                                     AtmosphereEnvironmentKey& outKey) noexcept
{
    const math::Vector4& sunWorld = inputs.SunWorld;
    const math::Vector4& illuminance = inputs.Illuminance;
    const CloudLayerUniform& cloud = inputs.Cloud;
    AtmosphereEnvironmentKey key;
    key.RadialUpWorld = inputs.RadialUpWorld;
    key.SunWorld = {sunWorld.X, sunWorld.Y, sunWorld.Z, 0};
    key.Illuminance = {illuminance.X, illuminance.Y, illuminance.Z, 0};
    key.MoonWorld = cloud.MoonWorld;
    key.LunarIlluminance = cloud.LunarIlluminance;
    // PrepareCloudLayerEnvironment reads only these rows of a drawn layer. The camera enters through its height
    // (GetCloudLayerAltitude), clamped to the layer: the spans above and below it depend on nothing else.
    if (cloud.AxisXWorld.W > 0)
    {
        const bool hasWeather = cloud.Phase.W > 0;
        constexpr float64 DIAMETER_PER_RADIUS = 2;
        const float32 curvature =
            hasWeather == true ? static_cast<float32>(1 / (DIAMETER_PER_RADIUS * GROUND_RADIUS_METRES)) : 0.0F;
        const math::Vector4& camera = cloud.CameraLocal;
        const float32 height = camera.Y + curvature * (camera.X * camera.X + camera.Z * camera.Z);
        key.CloudUpWorld = cloud.UpWorld;
        key.CloudMedium = {cloud.AxisZWorld.W,
                           cloud.Medium.Z,
                           cloud.Phase.X,
                           math::Clamp(height, cloud.UpWorld.W, math::Max(cloud.UpWorld.W, cloud.AxisZWorld.W))};
        key.CloudCover = {hasWeather == true ? cloud.Weather.X : 0.0F, hasWeather == true ? 1.0F : 0.0F, 1, 0};
    }
    key.Format = {static_cast<float32>(LUDUS_ATMOSPHERE_ENVIRONMENT_WIDTH),
                  static_cast<float32>(LUDUS_ATMOSPHERE_ENVIRONMENT_HEIGHT),
                  static_cast<float32>(LUDUS_ATMOSPHERE_ENVIRONMENT_VERSION),
                  1};
    const StaticArray<math::Vector4, ATMOSPHERE_ENVIRONMENT_KEY_INPUT_ROWS> rows{{key.RadialUpWorld,
                                                                                  key.SunWorld,
                                                                                  key.Illuminance,
                                                                                  key.MoonWorld,
                                                                                  key.LunarIlluminance,
                                                                                  key.CloudUpWorld,
                                                                                  key.CloudMedium,
                                                                                  key.CloudCover}};
    for (const math::Vector4& row : rows)
    {
        if (math::IsFinite(row) == false)
        {
            return false;
        }
    }
    outKey = key;
    return true;
}

const AtmosphereEnvironmentCounters& RenderGraphAtmosphereProgram::GetEnvironmentCounters() const noexcept
{
    return mEnvironmentCounters;
}

Status RenderGraphAtmosphereProgram::acquireEnvironment(const AtmosphereEnvironmentKey& key,
                                                        AtmosphereEnvironmentGeneration*& outGenerationOrNull) noexcept
{
    for (AtmosphereEnvironmentGeneration* generationOrNull = mEnvironmentsOrNull; generationOrNull != nullptr;
         generationOrNull = generationOrNull->NextOrNull)
    {
        if (generationOrNull->Key == key)
        {
            ++generationOrNull->References;
            ++mEnvironmentCounters.Hits;
            outGenerationOrNull = generationOrNull;
            return Status::Ready;
        }
    }
#if defined(LUDUS_RENDERER_TEST_READBACK)
    if (shouldFailEnvironmentForTesting == true)
    {
        ++mEnvironmentCounters.Failures;
        return Status::OutOfMemory;
    }
#endif
    AtmosphereEnvironmentGeneration* generationOrNull = new (std::nothrow) AtmosphereEnvironmentGeneration;
    if (generationOrNull == nullptr)
    {
        ++mEnvironmentCounters.Failures;
        return Status::OutOfMemory;
    }
    const Status status = rhi::CreateTexture(
        mDevice,
        {LUDUS_ATMOSPHERE_ENVIRONMENT_WIDTH, LUDUS_ATMOSPHERE_ENVIRONMENT_HEIGHT, rhi::RasterFormat::Rgba16Float, true},
        {},
        generationOrNull->Texture);
    if (IsAccepted(status) == false)
    {
        delete generationOrNull;
        ++mEnvironmentCounters.Failures;
        return status;
    }
    generationOrNull->Key = key;
    generationOrNull->Identity = mNextEnvironmentGeneration++;
    generationOrNull->NextOrNull = mEnvironmentsOrNull;
    mEnvironmentsOrNull = generationOrNull;
    ++mEnvironmentCounters.Builds;
    ++mEnvironmentCounters.LiveGenerations;
    mEnvironmentCounters.PeakGenerations =
        math::Max(mEnvironmentCounters.PeakGenerations, mEnvironmentCounters.LiveGenerations);
    outGenerationOrNull = generationOrNull;
    return status;
}

void RenderGraphAtmosphereProgram::releaseEnvironment(AtmosphereEnvironmentGeneration& inoutGeneration) noexcept
{
    if (--inoutGeneration.References != 0)
    {
        return;
    }
    AtmosphereEnvironmentGeneration** link = &mEnvironmentsOrNull;
    while (*link != &inoutGeneration)
    {
        link = &(*link)->NextOrNull;
    }
    *link = inoutGeneration.NextOrNull;
    // Submitted frames that sample the generation keep its record alive until they complete.
    static_cast<void>(rhi::Destroy(mDevice, inoutGeneration.View));
    static_cast<void>(rhi::Destroy(mDevice, inoutGeneration.Texture));
    delete &inoutGeneration;
    --mEnvironmentCounters.LiveGenerations;
    ++mEnvironmentCounters.Retirements;
}

RenderGraphAtmosphereProgram::~RenderGraphAtmosphereProgram() noexcept
{
    for (PassResources& pass : mPasses)
    {
        static_cast<void>(rhi::Destroy(mDevice, pass.Pipeline));
        static_cast<void>(rhi::Destroy(mDevice, pass.Layout));
        static_cast<void>(rhi::Destroy(mDevice, pass.Shader));
    }
    static_cast<void>(rhi::Destroy(mDevice, mVoxelCloudSourceView));
    static_cast<void>(rhi::Destroy(mDevice, mVoxelCloudSource));
    static_cast<void>(rhi::Destroy(mDevice, mMultipleBindings));
    static_cast<void>(rhi::Destroy(mDevice, mMultipleView));
    static_cast<void>(rhi::Destroy(mDevice, mMultiple));
    static_cast<void>(rhi::Destroy(mDevice, mTransmittanceBindings));
    static_cast<void>(rhi::Destroy(mDevice, mTransmittanceView));
    static_cast<void>(rhi::Destroy(mDevice, mTransmittance));
    static_cast<void>(rhi::Destroy(mDevice, mVertex));
}

Status
RenderGraphAtmosphereProgram::InitializeSurface([[maybe_unused]] rhi::DeviceHandle device,
                                                [[maybe_unused]] const rhi::RasterShaderDescription& surface) noexcept
{
#if defined(LUDUS_RENDERER_ATMOSPHERE_SHADERS)
#    if defined(LUDUS_RENDERER_TEST_READBACK)
    if (hasAtmosphereShadersForTesting == true)
    {
        return Status::Ready;
    }
#    endif
    // The cooker wraps the callback in renderer_atmosphere_deferred. Reuse its reflected bindings, including
    // the sky visibility texture and the longer view block, without holding on to the package's shader bytes.
    mDevice = device;
    rhi::RasterShaderDescription description = shaders::renderer_atmosphere_deferred::Fragment();
    description.Artifact = surface.Artifact;
    description.ShouldPrepareAsynchronously = surface.ShouldPrepareAsynchronously;
    PassResources& pass = mPasses[static_cast<usize>(Stage::Surface)];
    const Status status = rhi::CreateRasterShader(device, description, pass.Shader);
    mHasProjectSurface = IsAccepted(status);
    return status;
#else
    // Minimal builds can draw ordinary deferred views. Prepare still rejects Atmosphere requests.
    return Status::Ready;
#endif
}
Status RenderGraphAtmosphereProgram::GetSurfaceStatus() const noexcept
{
    return mHasProjectSurface == true ? rhi::GetStatus(mDevice, mPasses[static_cast<usize>(Stage::Surface)].Shader)
                                      : Status::Ready;
}
bool RenderGraphAtmosphereProgram::HasProjectSurface() const noexcept
{
    return mHasProjectSurface;
}

Status RenderGraphAtmosphereProgram::Prepare(rhi::DeviceHandle device) noexcept
{
    if (mPhase == Phase::Empty)
    {
#if defined(LUDUS_RENDERER_ATMOSPHERE_SHADERS)
        mDevice = device;
        StaticArray<rhi::RasterShaderDescription, static_cast<usize>(Stage::Count)> descriptions{
            {shaders::renderer_atmosphere_transmittance::Fragment(),
             shaders::renderer_atmosphere_multiple::Fragment(),
             shaders::renderer_atmosphere_sky::Fragment(),
             shaders::renderer_atmosphere_display::Fragment(),
             shaders::renderer_atmosphere_deferred::Fragment(),
             shaders::renderer_atmosphere_sky_directions::Fragment(),
             shaders::renderer_atmosphere_sky_visibility::Fragment(),
             shaders::renderer_atmosphere_environment::Fragment(),
             shaders::renderer_atmosphere_environment_probe::Fragment(),
             shaders::renderer_atmosphere_cloud_shadow::Fragment(),
             shaders::renderer_atmosphere_voxel_cloud_copy::Fragment()}};
        rhi::RasterShaderDescription vertex = shaders::renderer_atmosphere_transmittance::Vertex();
#    if defined(LUDUS_RENDERER_TEST_READBACK)
        if (hasAtmosphereShadersForTesting == true)
        {
            vertex = atmosphereShadersForTesting.Vertex;
            descriptions[static_cast<usize>(Stage::Transmittance)] = atmosphereShadersForTesting.Transmittance;
            descriptions[static_cast<usize>(Stage::Multiple)] = atmosphereShadersForTesting.Multiple;
            descriptions[static_cast<usize>(Stage::Sky)] = atmosphereShadersForTesting.Sky;
            descriptions[static_cast<usize>(Stage::Display)] = atmosphereShadersForTesting.Display;
            descriptions[static_cast<usize>(Stage::Surface)] = atmosphereShadersForTesting.Surface;
            // A fragment reflects at least its uniform; an empty override keeps the built-in cloud shadow program.
            if (atmosphereShadersForTesting.CloudShadow.Bindings.GetSize() > 0)
            {
                descriptions[static_cast<usize>(Stage::CloudShadow)] = atmosphereShadersForTesting.CloudShadow;
            }
        }
#    endif
        Status status = rhi::CreateRasterShader(device, vertex, mVertex);
        for (usize index = 0; index < mPasses.GetSize() && IsAccepted(status) == true; ++index)
        {
            PassResources& pass = mPasses[index];
            const rhi::RasterShaderDescription& description = descriptions[index];
            pass.Bindings = description.Bindings;
            if (index != static_cast<usize>(Stage::Surface) || mHasProjectSurface == false)
            {
                status = rhi::CreateRasterShader(device, description, pass.Shader);
            }
            if (IsAccepted(status) == true)
            {
                status = rhi::CreateBindingLayout(device, description.Bindings, pass.Layout);
            }
        }
        if (IsAccepted(status) == true)
        {
            status = rhi::CreateTexture(
                device,
                {TRANSMITTANCE_TEXTURE_WIDTH, TRANSMITTANCE_TEXTURE_HEIGHT, rhi::RasterFormat::Rgba16Float, true},
                {},
                mTransmittance);
        }
        if (IsAccepted(status) == true)
        {
            constexpr uint32 MULTIPLE_SIZE = LUDUS_ATMOSPHERE_MULTIPLE_SIZE;
            status = rhi::CreateTexture(device,
                                        {MULTIPLE_SIZE, MULTIPLE_SIZE, rhi::RasterFormat::Rgba16Float, true},
                                        {},
                                        mMultiple);
        }

        mPhase = IsAccepted(status) == true ? Phase::Dependencies : Phase::Failed;
        mStatus = status;
#else
        static_cast<void>(device);
        mPhase = Phase::Failed;
        mStatus = Status::Unsupported;
#endif
    }
    if (mPhase == Phase::Ready || mPhase == Phase::Failed)
    {
        return mStatus;
    }
    mStatus = pollDependencies();
    if (IsAccepted(mStatus) == false)
    {
        mPhase = Phase::Failed;
    }
    return mStatus;
}

Status RenderGraphAtmosphereProgram::pollDependencies() noexcept
{
    if (mPhase == Phase::Dependencies)
    {
        Status status = rhi::GetStatus(mDevice, mVertex);
        if (status == Status::Ready)
        {
            status = rhi::GetStatus(mDevice, mTransmittance);
        }
        if (status == Status::Ready)
        {
            status = rhi::GetStatus(mDevice, mMultiple);
        }
        for (const PassResources& pass : mPasses)
        {
            if (status == Status::Ready)
            {
                status = rhi::GetStatus(mDevice, pass.Shader);
            }
            if (status == Status::Ready)
            {
                status = rhi::GetStatus(mDevice, pass.Layout);
            }
        }
        if (status != Status::Ready)
        {
            return status;
        }
        status = rhi::CreateTextureView(mDevice, mTransmittance, {}, mTransmittanceView);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        status = rhi::CreateBindingSet(mDevice,
                                       mPasses[static_cast<usize>(Stage::Transmittance)].Layout,
                                       {},
                                       mTransmittanceBindings);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        status = rhi::CreateTextureView(mDevice, mMultiple, {}, mMultipleView);
        if (IsAccepted(status) == false)
        {
            return status;
        }

        mPhase = Phase::TableViews;
    }
    if (mPhase == Phase::TableViews)
    {
        // WebGPU validates texture views asynchronously. Binding a pending view would discard the scene.
        Status status = rhi::GetStatus(mDevice, mTransmittanceView);
        if (status == Status::Ready)
        {
            status = rhi::GetStatus(mDevice, mMultipleView);
        }
        if (status != Status::Ready)
        {
            return status;
        }
        const rhi::RasterBindingResource transmittance{ .Binding = TRANSMITTANCE_SLOT, .Texture = mTransmittanceView };
        status = rhi::CreateBindingSet(mDevice,
                                       mPasses[static_cast<usize>(Stage::Multiple)].Layout,
                                       {&transmittance, MULTIPLE_BINDING_COUNT},
                                       mMultipleBindings);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        const StaticArray<rhi::RasterVertexStream, 1> streams{{{sizeof(math::Vector4), false}}};
        const StaticArray<rhi::RasterVertexAttribute, 1> attributes{{{0, 0, 0, rhi::RasterVertexFormat::Float4}}};
        for (usize index = 0; index < mPasses.GetSize(); ++index)
        {
            PassResources& pass = mPasses[index];
            rhi::RasterPipelineDescription description{mVertex,
                                                       pass.Shader,
                                                       pass.Layout,
                                                       {streams.GetData(), streams.GetSize()},
                                                       {attributes.GetData(), attributes.GetSize()}};
            const Stage stage = static_cast<Stage>(index);
            // The sky lighting and environment passes draw RGBA16F, like the tables; the probe writes float bytes.
            description.Target = stage == Stage::Display || stage == Stage::Surface || stage == Stage::EnvironmentProbe
                                     ? rhi::RasterTarget::Rgba8Unorm
                                     : rhi::RasterTarget::Rgba16Float;
            // The surface resolve copies covered G-buffer depth into the graph output, as the ordinary resolve does.
            description.Depth = stage == Stage::Surface;
            description.DepthCompare = rhi::RasterDepthCompare::Always;
            status = rhi::CreateRasterPipeline(mDevice, description, pass.Pipeline);
            if (IsAccepted(status) == false)
            {
                return status;
            }
        }
        mPhase = Phase::Pipelines;
    }
    Status status = rhi::GetStatus(mDevice, mTransmittanceBindings);
    if (status == Status::Ready)
    {
        status = rhi::GetStatus(mDevice, mMultipleBindings);
    }
    for (const PassResources& pass : mPasses)
    {
        if (status == Status::Ready)
        {
            status = rhi::GetStatus(mDevice, pass.Pipeline);
        }
    }
    if (status == Status::Ready)
    {
        mPhase = Phase::Ready;
    }
    return status;
}

Status RenderGraphAtmosphereProgram::prepareVoxelCloudSource() noexcept
{
    if (mHasVoxelCloudSource == false)
    {
        Array<uint8> bytes;
        if (bytes.TryResize(VOXEL_CLOUD_ATLAS_BYTES) == false)
        {
            return Status::OutOfMemory;
        }
        if (TryEncodeVoxelCloudAtlas(VoxelCloudFixture::Cumulus, {bytes.GetData(), bytes.GetSize()}) == false)
        {
            return Status::OutOfMemory;
        }
        const Status status =
            rhi::CreateTexture(mDevice,
                               {VOXEL_CLOUD_ATLAS_WIDTH, VOXEL_CLOUD_ATLAS_HEIGHT, rhi::RasterFormat::Rgba16Float},
                               {{bytes.GetData(), bytes.GetSize()}, VOXEL_CLOUD_ATLAS_ROW_BYTES},
                               mVoxelCloudSource);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        mHasVoxelCloudSource = true;
    }
    if (mHasVoxelCloudSourceView == false)
    {
        Status status = rhi::GetStatus(mDevice, mVoxelCloudSource);
        if (status != Status::Ready)
        {
            return status;
        }
        status = rhi::CreateTextureView(mDevice, mVoxelCloudSource, {}, mVoxelCloudSourceView);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        mHasVoxelCloudSourceView = true;
    }
    return rhi::GetStatus(mDevice, mVoxelCloudSourceView);
}

Status RenderGraphAtmosphereProgram::draw(Stage stage,
                                          rhi::BindingSetHandle bindings,
                                          const rhi::RasterVertexSlice& vertices,
                                          rhi::BufferHandle indices) const noexcept
{
    return rhi::DrawIndexed(mDevice,
                            {mPasses[static_cast<usize>(stage)].Pipeline,
                             bindings,
                             {&vertices, 1},
                             indices,
                             0,
                             INDEX_COUNT,
                             VERTEX_COUNT,
                             1});
}

Status RenderGraphAtmosphereProgram::acquireSky(const AtmosphereViewUniform& uniform,
                                                AtmosphereSkyTable*& outTableOrNull) noexcept
{
    const SkyCloudShadeKey cloudShade = GetSkyCloudShadeKey(uniform);
    const bool hasMoon = uniform.CloudLayer.MoonWorld.W > 0;
    for (AtmosphereSkyTable* tableOrNull = mSkyTablesOrNull; tableOrNull != nullptr;
         tableOrNull = tableOrNull->NextOrNull)
    {
        if (tableOrNull->Altitude == uniform.RadialUpWorld.W &&
            tableOrNull->SolarZenithCosine == uniform.DirectionToSunWorld.W && tableOrNull->HasMoon == hasMoon &&
            tableOrNull->LunarZenithCosine == uniform.Lighting.Y &&
            tableOrNull->HasMultiple == (uniform.Lighting.X > 0) && tableOrNull->CloudShade == cloudShade)
        {
            ++tableOrNull->References;
            outTableOrNull = tableOrNull;
            return Status::Ready;
        }
    }
    AtmosphereSkyTable* tableOrNull = new (std::nothrow) AtmosphereSkyTable;
    if (tableOrNull == nullptr)
    {
        return Status::OutOfMemory;
    }
    const Status status = rhi::CreateTexture(
        mDevice,
        {SKY_WIDTH, hasMoon == true ? 2 * SKY_HEIGHT : SKY_HEIGHT, rhi::RasterFormat::Rgba16Float, true},
        {},
        tableOrNull->Texture);
    if (IsAccepted(status) == false)
    {
        delete tableOrNull;
        return status;
    }
    tableOrNull->Altitude = uniform.RadialUpWorld.W;
    tableOrNull->SolarZenithCosine = uniform.DirectionToSunWorld.W;
    tableOrNull->HasMoon = hasMoon;
    tableOrNull->LunarZenithCosine = uniform.Lighting.Y;
    tableOrNull->CloudShade = cloudShade;
    tableOrNull->HasMultiple = uniform.Lighting.X > 0;
    tableOrNull->NextOrNull = mSkyTablesOrNull;
    mSkyTablesOrNull = tableOrNull;
    outTableOrNull = tableOrNull;
    return status;
}

void RenderGraphAtmosphereProgram::releaseSky(AtmosphereSkyTable& inoutTable) noexcept
{
    if (--inoutTable.References != 0)
    {
        return;
    }
    AtmosphereSkyTable** link = &mSkyTablesOrNull;
    while (*link != &inoutTable)
    {
        link = &(*link)->NextOrNull;
    }
    *link = inoutTable.NextOrNull;
    static_cast<void>(rhi::Destroy(mDevice, inoutTable.View));
    static_cast<void>(rhi::Destroy(mDevice, inoutTable.Texture));
    delete &inoutTable;
}

RenderGraphAtmosphereView::~RenderGraphAtmosphereView() noexcept
{
    if (mProgramOrNull != nullptr)
    {
        const rhi::DeviceHandle device = mProgramOrNull->mDevice;
        static_cast<void>(rhi::Destroy(device, mVoxelCloudCopyBindings));
        static_cast<void>(rhi::Destroy(device, mCloudShadowBindings));
        static_cast<void>(rhi::Destroy(device, mDisplayBindings));
        static_cast<void>(rhi::Destroy(device, mSkyBindings));
        static_cast<void>(rhi::Destroy(device, mUniform));
        if (mEnvironmentOrNull != nullptr)
        {
            mProgramOrNull->releaseEnvironment(*mEnvironmentOrNull);
        }
        if (mSkyOrNull != nullptr)
        {
            mProgramOrNull->releaseSky(*mSkyOrNull);
        }
    }
}

Status RenderGraphAtmosphereView::Prepare(RenderGraphAtmosphereProgram& inoutProgram,
                                          rhi::DeviceHandle device,
                                          const ViewDescription& camera,
                                          uint32 width,
                                          uint32 height,
                                          float32 exposure,
                                          uint32 curve) noexcept
{
    using Stage = RenderGraphAtmosphereProgram::Stage;
    const AtmosphereDescription& atmosphere = camera.Atmosphere;
    if (atmosphere.IsEnabled == false)
    {
        return Status::Ready;
    }
    if (mHasUniform == false)
    {
        float64 altitudeMetres = 0;
        math::Vector3 upWorld;
        math::Vector3 sunWorld;
        const math::Vector3 illuminance = atmosphere.SolarIlluminance;
        const float32 radius = atmosphere.SolarAngularRadiusRadians;
        if (TryResolveObserver(atmosphere, camera.CameraPosition, altitudeMetres, upWorld) == false ||
            math::TryNormalize(atmosphere.DirectionToSunWorld, sunWorld) != math::MathStatus::Success ||
            math::IsFinite(illuminance) == false || illuminance.X < 0 || illuminance.Y < 0 || illuminance.Z < 0 ||
            math::IsFinite(radius) == false || radius <= 0 || radius >= math::kHalfPiF)
        {
            return Status::InvalidDescription;
        }
        if (altitudeMetres < 0 ||
            altitudeMetres > GetAtmosphereMaximumViewAltitude(atmosphere, camera.OrthographicCamera))
        {
            return Status::Ready;
        }
        AtmosphereViewUniform uniform;
        uniform.Celestial.X = static_cast<float32>(altitudeMetres / METRES_PER_KILOMETRE);
        if (TryPackCelestial(atmosphere.Celestial, uniform) == false)
        {
            return Status::InvalidDescription;
        }
        mIsOrbital = altitudeMetres > GetAtmosphereTopAltitude();
        uniform.Celestial.Z = mIsOrbital == true ? 1.0F : 0.0F;
        const Status prepared = inoutProgram.Prepare(device);
        if (prepared != Status::Ready)
        {
            return prepared;
        }
        math::Matrix4 clipToEye;
        // A perspective-flagged view whose WorldToClip has no perspective divide, such as the default identity,
        // leaves no invertible direction rows. Its rays are parallel, so it uses the full clip-to-eye inverse.
        const bool hasRayTransform =
            (camera.OrthographicCamera == false && TryMakePerspectiveRayTransform(camera, clipToEye) == true) ||
            TryMakeCameraClipToEye(camera, clipToEye) == true;
        if (hasRayTransform == false)
        {
            return Status::InvalidDescription;
        }
        const math::Matrix4 rows = math::Transpose(clipToEye);
        for (usize row = 0; row < CLIP_ROWS; ++row)
        {
            uniform.ClipToEyeRows[row] = rows.Columns[row];
        }
        uniform.RadialUpWorld = {
            upWorld.X,
            upWorld.Y,
            upWorld.Z,
            static_cast<float32>(math::Min(altitudeMetres, GetAtmosphereTopAltitude()) / METRES_PER_KILOMETRE)};
        uniform.DirectionToSunWorld = {sunWorld.X,
                                       sunWorld.Y,
                                       sunWorld.Z,
                                       mIsOrbital == true ? 0.0F
                                                          : math::Clamp(math::Dot(upWorld, sunWorld), -1.0F, 1.0F)};
        uniform.SolarIlluminance = {illuminance.X, illuminance.Y, illuminance.Z, 2 * math::Sin(radius * 0.5F)};
        math::Vector3 forwardWorld{};
        if (camera.OrthographicCamera == true &&
            math::TryNormalize(camera.CameraForward, forwardWorld) != math::MathStatus::Success)
        {
            return Status::InvalidDescription;
        }
        const float32 sine = math::Sin(radius);
        const float32 diskScale = 1 / (math::kPiF * sine * sine);
        if (math::IsFinite(diskScale) == false)
        {
            return Status::InvalidDescription;
        }
        uniform.CameraForwardWorld = {forwardWorld.X, forwardWorld.Y, forwardWorld.Z, diskScale};
        uniform.Lighting.X = atmosphere.ShouldLightScene == true ? 1.0F : 0.0F;
        // Orbital views draw the shell from outside, where the flat slab is not defined.
        if (TryPackCloudLayer(atmosphere, camera, uniform.CloudLayer) == false ||
            TryPackAuroraLayer(atmosphere, camera.OrthographicCamera, mIsOrbital, uniform.AuroraLayer) == false ||
            TryPackVoxelCloud(atmosphere, camera, uniform.VoxelCloud) == false)
        {
            return Status::InvalidDescription;
        }
        const math::Vector4& moon = uniform.CloudLayer.MoonWorld;
        uniform.Lighting.Y = math::Clamp(math::Dot(upWorld, math::Vector3{moon.X, moon.Y, moon.Z}), -1.0F, 1.0F);
        uniform.Output = {static_cast<float32>(width),
                          static_cast<float32>(height),
                          exposure,
                          static_cast<float32>(curve)};
        mProgramOrNull = &inoutProgram;
        mHasCloudLayer = uniform.CloudLayer.AxisXWorld.W > 0;
        mHasVoxelCloud = uniform.VoxelCloud.AxisXWorld.W > 0;
        Status status = inoutProgram.acquireSky(uniform, mSkyOrNull);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Uniform, sizeof(uniform)},
                                   {reinterpret_cast<const uint8*>(&uniform), sizeof(uniform)},
                                   mUniform);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        mHasUniform = true;
    }
    Status status = rhi::GetStatus(device, mUniform);
    if (status != Status::Ready)
    {
        return status;
    }
    AtmosphereSkyTable& sky = *mSkyOrNull;
    if (sky.HasView == false)
    {
        status = rhi::GetStatus(device, sky.Texture);
        if (status != Status::Ready)
        {
            return status;
        }
        status = rhi::CreateTextureView(device, sky.Texture, {}, sky.View);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        sky.HasView = true;
    }
    status = rhi::GetStatus(device, sky.View);
    if (status != Status::Ready)
    {
        return status;
    }
    StaticArray<rhi::RasterBindingResource, TABLE_BINDING_COUNT> resources{
        {{ .Binding = UNIFORM_SLOT, .Buffer = mUniform, .Size = sizeof(AtmosphereViewUniform) },
         { .Binding = TRANSMITTANCE_SLOT, .Texture = inoutProgram.mTransmittanceView },
         {
             .Binding = MULTIPLE_SLOT,
             .Texture = sky.HasMultiple == true ? inoutProgram.mMultipleView : inoutProgram.mTransmittanceView,
         }}};
    if (mHasSkyBindings == false)
    {
        status = rhi::CreateBindingSet(device,
                                       inoutProgram.mPasses[static_cast<usize>(Stage::Sky)].Layout,
                                       {resources.GetData(), resources.GetSize()},
                                       mSkyBindings);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        mHasSkyBindings = true;
    }
    if (mHasCloudLayer == true && mHasCloudShadowBindings == false)
    {
        // The cloud shadow map reads only the view uniform's cloud layer and Sun.
        status = rhi::CreateBindingSet(device,
                                       inoutProgram.mPasses[static_cast<usize>(Stage::CloudShadow)].Layout,
                                       {resources.GetData(), CLOUD_SHADOW_BINDING_COUNT},
                                       mCloudShadowBindings);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        mHasCloudShadowBindings = true;
    }
    if (mHasVoxelCloud == true && mHasVoxelCloudCopyBindings == false)
    {
        status = inoutProgram.prepareVoxelCloudSource();
        if (status != Status::Ready)
        {
            return status;
        }
        // The atlas copy reads only the uploaded source.
        const rhi::RasterBindingResource source
        {
            .Binding = VOXEL_CLOUD_SOURCE_SLOT,
            .Texture = inoutProgram.mVoxelCloudSourceView,
        };
        status = rhi::CreateBindingSet(device,
                                       inoutProgram.mPasses[static_cast<usize>(Stage::VoxelCloudCopy)].Layout,
                                       {&source, 1},
                                       mVoxelCloudCopyBindings);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        mHasVoxelCloudCopyBindings = true;
    }
    if (mHasDisplayBindings == false)
    {
        const StaticArray<rhi::RasterBindingResource, DISPLAY_BINDING_COUNT> displayResources{
            {resources[0],
             resources[1],
             {
                 .Binding = SKY_SLOT,
                 .Texture = mIsOrbital == true ? inoutProgram.mTransmittanceView : sky.View,
             },
             resources[2]}};
        status = rhi::CreateBindingSet(device,
                                       inoutProgram.mPasses[static_cast<usize>(Stage::Display)].Layout,
                                       {displayResources.GetData(), displayResources.GetSize()},
                                       mDisplayBindings);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        mHasDisplayBindings = true;
    }
    status = rhi::GetStatus(device, mSkyBindings);
    if (status == Status::Ready && mHasCloudShadowBindings == true)
    {
        status = rhi::GetStatus(device, mCloudShadowBindings);
    }
    if (status == Status::Ready && mHasVoxelCloudCopyBindings == true)
    {
        status = rhi::GetStatus(device, mVoxelCloudCopyBindings);
    }
    return status == Status::Ready ? rhi::GetStatus(device, mDisplayBindings) : status;
}

bool RenderGraphAtmosphereView::TryGetLightingResources(AtmosphereLightingResources& outResources) const noexcept
{
    using Stage = RenderGraphAtmosphereProgram::Stage;
    if (mSkyOrNull == nullptr || mSkyOrNull->HasMultiple == false || mIsOrbital == true)
    {
        return false;
    }
    const RenderGraphAtmosphereProgram& program = *mProgramOrNull;
    const RenderGraphAtmosphereProgram::PassResources& pass = program.mPasses[static_cast<usize>(Stage::Surface)];
    const RenderGraphAtmosphereProgram::PassResources& skyDirections =
        program.mPasses[static_cast<usize>(Stage::SkyDirections)];
    const RenderGraphAtmosphereProgram::PassResources& skyVisibility =
        program.mPasses[static_cast<usize>(Stage::SkyVisibility)];
    const RenderGraphAtmosphereProgram::PassResources& environment =
        program.mPasses[static_cast<usize>(Stage::Environment)];
    const RenderGraphAtmosphereProgram::PassResources& probe =
        program.mPasses[static_cast<usize>(Stage::EnvironmentProbe)];
    outResources =
    {
        .Layout = pass.Layout,
        .Pipeline = pass.Pipeline,
        .Bindings = pass.Bindings,
        .SkyDirectionsLayout = skyDirections.Layout,
        .SkyDirectionsPipeline = skyDirections.Pipeline,
        .SkyDirectionsBindings = {skyDirections.Bindings.data(), skyDirections.Bindings.size()},
        .SkyVisibilityLayout = skyVisibility.Layout,
        .SkyVisibilityPipeline = skyVisibility.Pipeline,
        .SkyVisibilityBindings = {skyVisibility.Bindings.data(), skyVisibility.Bindings.size()},
        .EnvironmentLayout = environment.Layout,
        .EnvironmentPipeline = environment.Pipeline,
        .EnvironmentBindings = {environment.Bindings.data(), environment.Bindings.size()},
        .EnvironmentProbeLayout = probe.Layout,
        .EnvironmentProbePipeline = probe.Pipeline,
        .EnvironmentProbeBindings = {probe.Bindings.data(), probe.Bindings.size()},
        .Transmittance = program.mTransmittanceView,
        .Multiple = program.mMultipleView,
        .Sky = mSkyOrNull->View,
    };
    return true;
}

Status RenderGraphAtmosphereView::PrepareEnvironment(const AtmosphereEnvironmentKey& key) noexcept
{
    if (mProgramOrNull == nullptr || mSkyOrNull == nullptr)
    {
        return Status::InvalidState;
    }
    RenderGraphAtmosphereProgram& program = *mProgramOrNull;
    if (mHasEnvironmentRequest == false)
    {
        mHasEnvironmentRequest = true;
        // A failed generation is counted by the program; the view keeps the per-pixel evaluator.
        static_cast<void>(program.acquireEnvironment(key, mEnvironmentOrNull));
    }
    if (mEnvironmentOrNull == nullptr)
    {
        return Status::Ready;
    }
    AtmosphereEnvironmentGeneration& generation = *mEnvironmentOrNull;
    if (generation.HasView == false)
    {
        Status status = rhi::GetStatus(program.mDevice, generation.Texture);
        if (status != Status::Ready)
        {
            return status;
        }
        status = rhi::CreateTextureView(program.mDevice, generation.Texture, {}, generation.View);
        if (IsAccepted(status) == false)
        {
            return status;
        }
        generation.HasView = true;
    }
    return rhi::GetStatus(program.mDevice, generation.View);
}

bool RenderGraphAtmosphereView::TryGetEnvironment(AtmosphereEnvironmentTarget& outTarget) const noexcept
{
    if (mEnvironmentOrNull == nullptr || mEnvironmentOrNull->HasView == false)
    {
        return false;
    }
    const AtmosphereEnvironmentGeneration& generation = *mEnvironmentOrNull;
    rhi::RasterTextureState state;
    if (rhi::GetTextureState(mProgramOrNull->mDevice, generation.Texture, state) != Status::Ready)
    {
        return false;
    }
    outTarget =
    {
        .Texture = generation.Texture,
        .View = generation.View,
        .Generation = generation.Identity,
        .IsPublished = state.ColorDefined,
    };
    return true;
}

void RenderGraphAtmosphereView::NoteEnvironmentDrawn() noexcept
{
    if (mProgramOrNull != nullptr && mEnvironmentOrNull != nullptr)
    {
        ++mProgramOrNull->mEnvironmentCounters.Draws;
    }
}

Status RenderGraphAtmosphereView::RecordTables(const rhi::RasterVertexSlice& vertices,
                                               rhi::BufferHandle indices) const noexcept
{
    using Stage = RenderGraphAtmosphereProgram::Stage;
    if (mSkyOrNull == nullptr)
    {
        return Status::Ready;
    }
    const RenderGraphAtmosphereProgram& program = *mProgramOrNull;
    // A cancelled frame never makes an undefined table reusable. RHI publishes
    // ColorDefined with the accepted queue submission and retains its dependencies.
    const auto drawTable = [&program, &vertices, indices](Stage stage,
                                                          rhi::TextureHandle texture,
                                                          rhi::BindingSetHandle bindings) noexcept {
        rhi::RasterTextureState state;
        Status status = rhi::GetTextureState(program.mDevice, texture, state);
        if (status != Status::Ready || state.ColorDefined == true)
        {
            return status;
        }
        rhi::RasterPassDescription pass;
        pass.Color = texture;
        pass.DepthLoad = rhi::RasterLoad::Discard;
        if (stage == Stage::Transmittance)
        {
            // The table fills its own rows; the cloud shadow map below them is drawn by the views.
            pass.UseViewport = true;
            pass.Viewport = {0, 0, LUDUS_ATMOSPHERE_TRANSMITTANCE_WIDTH, LUDUS_ATMOSPHERE_TRANSMITTANCE_HEIGHT};
        }
        status = rhi::BeginRasterPass(program.mDevice, pass);
        return status == Status::Ready ? program.draw(stage, bindings, vertices, indices) : status;
    };
    Status status = drawTable(Stage::Transmittance, program.mTransmittance, program.mTransmittanceBindings);
    if (status == Status::Ready && mSkyOrNull->HasMultiple == true)
    {
        status = drawTable(Stage::Multiple, program.mMultiple, program.mMultipleBindings);
    }
    if (status == Status::Ready && mIsOrbital == false)
    {
        status = drawTable(Stage::Sky, mSkyOrNull->Texture, mSkyBindings);
    }
    if (status == Status::Ready && mHasVoxelCloud == true)
    {
        // The transmittance table's first draw clears the whole texture, so the atlas is copied again every frame
        // before the sky and the resolve read it. The copy keeps the other rows.
        rhi::RasterPassDescription copy;
        copy.Color = program.mTransmittance;
        copy.ColorLoad = rhi::RasterLoad::Load;
        copy.DepthLoad = rhi::RasterLoad::Discard;
        copy.UseViewport = true;
        copy.Viewport = {0, VOXEL_CLOUD_ATLAS_ROW, VOXEL_CLOUD_ATLAS_WIDTH, VOXEL_CLOUD_ATLAS_HEIGHT};
        status = rhi::BeginRasterPass(program.mDevice, copy);
        if (status == Status::Ready)
        {
            status = program.draw(Stage::VoxelCloudCopy, mVoxelCloudCopyBindings, vertices, indices);
        }
    }
    if (status != Status::Ready || mHasCloudLayer == false)
    {
        return status;
    }
    // The cloud shadow map follows the wind and the camera, so it is drawn again every frame, before the resolve reads
    // it: it has no history to age and no earlier generation to admit. It keeps the table's rows and fills its own.
    rhi::RasterPassDescription cloudShadow;
    cloudShadow.Color = program.mTransmittance;
    cloudShadow.ColorLoad = rhi::RasterLoad::Load;
    cloudShadow.DepthLoad = rhi::RasterLoad::Discard;
    cloudShadow.UseViewport = true;
    cloudShadow.Viewport = {0, CLOUD_SHADOW_ROW, CLOUD_SHADOW_SIZE, CLOUD_SHADOW_SIZE};
    status = rhi::BeginRasterPass(program.mDevice, cloudShadow);
    return status == Status::Ready ? program.draw(Stage::CloudShadow, mCloudShadowBindings, vertices, indices) : status;
}

Status RenderGraphAtmosphereView::RecordSky(const rhi::RasterVertexSlice& vertices,
                                            rhi::BufferHandle indices) const noexcept
{
    using Stage = RenderGraphAtmosphereProgram::Stage;
    return mSkyOrNull == nullptr ? Status::Ready
                                 : mProgramOrNull->draw(Stage::Display, mDisplayBindings, vertices, indices);
}
} // namespace internal
} // namespace ludus::graphics::renderer
