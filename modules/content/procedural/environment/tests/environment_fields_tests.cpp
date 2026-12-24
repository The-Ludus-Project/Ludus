// Regression tests for environment generation slice EG0:
// - Per-channel contract metadata (units, space, extent, revision, spacing,
//   interpolation, neighborhood and missing-input policy)
// - Static long-term climate normals and strict exclusion of live weather ticks
//   and overrides from static cache keys
// - Plane, ridge, flat and drainage divide across two tiles at two sample
//   spacings, verifying aspect direction, undefined aspect and exact seam parity
// - Incremental vs clean parity after a local edit and a watershed change,
//   identifying every invalidated field
// - Missing required source diagnostics reported by field, rule and source name

#include <ludus/content/procedural/environment/environment_fields.h>

#include <ludus/content/weather/climate_cook.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/weather_simulation.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace
{
using namespace ludus::content::procedural;
namespace math = ludus::foundation::math;
namespace terrain = ludus::content::terrain;
namespace weather_cook = ludus::content::weather;
namespace weather_format = ludus::content::weather_format;
namespace weather_sim = ludus::gameplay::weather;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;

constexpr uint32 TILE_CELLS = 8;
constexpr uint32 DOMAIN_TILES_X = 2;
constexpr uint32 DOMAIN_CELLS_X = DOMAIN_TILES_X * TILE_CELLS;
constexpr uint32 DOMAIN_CELLS_Z = TILE_CELLS;
constexpr uint32 DOMAIN_COLUMNS = DOMAIN_CELLS_X + 1;
constexpr uint32 DOMAIN_ROWS = DOMAIN_CELLS_Z + 1;

[[nodiscard]] EnvironmentIdentifier MakeId(std::string_view text)
{
    EnvironmentIdentifier identifier;
    REQUIRE(identifier.TryAssign(text) == ludus::foundation::StringStatus::Ok);
    return identifier;
}

template <typename SurfaceFunction>
[[nodiscard]] Array<float32> BuildElevationGrid(const terrain::TerrainFieldGrid& grid,
                                                terrain::TerrainSampleAddress originSample,
                                                const SurfaceFunction& surface)
{
    Array<float32> elevations;
    REQUIRE(elevations.TryResize(terrain::GetTerrainSampleCount(grid)) == true);
    for (uint32 row = 0; row < grid.Rows; ++row)
    {
        for (uint32 column = 0; column < grid.Columns; ++column)
        {
            const float64 worldX = static_cast<float64>(originSample.X + static_cast<int64>(column)) *
                                   static_cast<float64>(grid.SpacingXMetres);
            const float64 worldZ = static_cast<float64>(originSample.Z + static_cast<int64>(row)) *
                                   static_cast<float64>(grid.SpacingZMetres);
            elevations[(static_cast<usize>(row) * grid.Columns) + column] = surface(worldX, worldZ);
        }
    }
    return elevations;
}

struct TestClimateSpec
{
    uint32 ClimateRevision = 1;
    float64 ValleyTemperatureCelsius = 5.0;
    bool HasWind = false;
};

[[nodiscard]] Array<uint8> CookTestClimateBlob(const TestClimateSpec& spec)
{
    const StaticArray<weather_cook::WeatherPresetSource, 3> presets = {
        weather_cook::WeatherPresetSource
        {
            .Id = 1,
            .Revision = 1,
            .TemperatureCelsius = 10.0,
            .RelativeHumidity = 0.4,
            .GroundWindWorld = {2.0, 0.0, -1.0},
            .CloudWindWorld = {4.0, 0.0, 0.0},
            .CloudCoverage = 0.2,
            .CloudType = 0.5,
            .CloudDensityScale = 1.0,
            .FogExtinctionPerMetre = 0.0,
            .FogScaleHeightMetres = 100.0,
            .PrecipitationMillimetresPerHour = 0.0,
        },
        weather_cook::WeatherPresetSource
        {
            .Id = 2,
            .Revision = 1,
            .TemperatureCelsius = 22.0,
            .RelativeHumidity = 0.8,
            .GroundWindWorld = {6.0, 0.0, 3.0},
            .CloudWindWorld = {4.0, 0.0, 0.0},
            .CloudCoverage = 0.6,
            .CloudType = 0.5,
            .CloudDensityScale = 1.0,
            .FogExtinctionPerMetre = 0.0,
            .FogScaleHeightMetres = 100.0,
            .PrecipitationMillimetresPerHour = 12.0,
        },
        weather_cook::WeatherPresetSource
        {
            .Id = 3,
            .Revision = 1,
            .TemperatureCelsius = spec.ValleyTemperatureCelsius,
            .RelativeHumidity = 0.9,
            .GroundWindWorld = {1.0, 0.0, 2.0},
            .CloudWindWorld = {2.0, 0.0, 0.0},
            .CloudCoverage = 0.8,
            .CloudType = 0.2,
            .CloudDensityScale = 1.0,
            .FogExtinctionPerMetre = 0.001,
            .FogScaleHeightMetres = 200.0,
            .PrecipitationMillimetresPerHour = 20.0,
        },
    };
    // Default schedule: hold preset 1 for 60 ticks, blend 60 ticks to preset 2, hold preset 2 for 60, blend 60 back.
    // Exact cycle average of presets 1 and 2 is the midpoint: T = 16 C, RH = 0.6, precip = 6 mm/h, clouds = 0.4.
    const StaticArray<weather_cook::WeatherScheduleEntrySource, 2> defaultEntries = {
        weather_cook::WeatherScheduleEntrySource{ .PresetId = 1, .HoldTicks = 60, .BlendTicks = 60 },
        weather_cook::WeatherScheduleEntrySource{ .PresetId = 2, .HoldTicks = 60, .BlendTicks = 60 },
    };
    const StaticArray<weather_cook::WeatherScheduleEntrySource, 1> valleyEntries = {
        weather_cook::WeatherScheduleEntrySource{ .PresetId = 3, .HoldTicks = 120, .BlendTicks = 0 },
    };
    const StaticArray<weather_cook::WeatherScheduleSource, 2> schedules = {
        weather_cook::WeatherScheduleSource{ .Id = 10, .Entries = defaultEntries, .LoopStartEntry = 0 },
        weather_cook::WeatherScheduleSource{ .Id = 20, .Entries = valleyEntries, .LoopStartEntry = 0 },
    };
    const StaticArray<weather_cook::WeatherRegionSource, 1> regions = {
        weather_cook::WeatherRegionSource
        {
            .Id = 100,
            .Priority = 1,
            .ScheduleId = 20,
            .BoundsWorld = { .MinimumX = -50.0, .MinimumZ = -50.0, .MaximumX = 50.0, .MaximumZ = 50.0 },
            .FeatherMetres = 20.0,
        },
    };
    const StaticArray<weather_cook::WindSourceDescription, 1> windSources = {
        weather_cook::WindSourceDescription
        {
            .Id = 1,
            .RadiusMetres = 30,
            .FalloffMetres = 10,
            .VelocityWorld = {9, 0, 0},
        },
    };
    const weather_cook::ClimateWindDescription wind
    {
        .CloudHeightMetres = 1000,
        .MaximumSpeedMetresPerSecond = 40,
        .Gust = { .Strength = 0.5, .DirectionX = 1, .TravelSpeedMetresPerSecond = 10, .WavelengthMetres = 100 },
        .Sources = windSources,
    };
    const weather_cook::ClimateSource source
    {
        .Id = 7,
        .Revision = spec.ClimateRevision,
        .TicksPerSecond = 60,
        .DomainWorld = { .MinimumX = -500.0, .MinimumZ = -500.0, .MaximumX = 500.0, .MaximumZ = 500.0 },
        .DefaultScheduleId = 10,
        .Presets = presets,
        .Schedules = schedules,
        .Regions = regions,
        .WindOrNull = spec.HasWind == true ? &wind : nullptr,
    };
    Array<uint8> blob;
    const weather_cook::ClimateCookResult result = weather_cook::TryCookClimate(source, blob);
    REQUIRE(result.Status == weather_cook::ClimateCookStatus::Success);
    return blob;
}

struct GridBoundsSpec
{
    terrain::TerrainSampleAddress OriginSample{};
    uint32 Columns = 0;
    uint32 Rows = 0;
};

/// Assert that two field sets covering the same grid have bit-for-bit identical values, descriptors and digests.
void CheckFieldSetsIdentical(const EnvironmentFieldSet& left,
                             const EnvironmentFieldSet& right,
                             const GridBoundsSpec& bounds)
{
    CHECK(left.GetStaticCacheKey() == right.GetStaticCacheKey());
    for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
    {
        const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
        CHECK(left.GetChannelDigest(channel) == right.GetChannelDigest(channel));
        CHECK(left.GetDescriptor(channel).IsBound == right.GetDescriptor(channel).IsBound);
    }
    for (uint32 row = 0; row < bounds.Rows; ++row)
    {
        for (uint32 column = 0; column < bounds.Columns; ++column)
        {
            const terrain::TerrainSampleAddress address{
                bounds.OriginSample.X + static_cast<int64>(column),
                bounds.OriginSample.Z + static_cast<int64>(row),
            };
            for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
            {
                const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
                if (IsEnvironmentClimateChannel(channel) == true || left.GetDescriptor(channel).IsBound == false)
                {
                    continue;
                }
                if (channel == EnvironmentFieldChannel::Aspect)
                {
                    EnvironmentAspectSample leftAspect;
                    EnvironmentAspectSample rightAspect;
                    REQUIRE(left.TryReadGridSampleAspect(address, leftAspect) == EnvironmentFieldStatus::Success);
                    REQUIRE(right.TryReadGridSampleAspect(address, rightAspect) == EnvironmentFieldStatus::Success);
                    CHECK(leftAspect.IsDefined == rightAspect.IsDefined);
                    CHECK(leftAspect.Radians == rightAspect.Radians);
                }
                else if (channel == EnvironmentFieldChannel::DrainageFlowDirection)
                {
                    EnvironmentFlowSample leftFlow;
                    EnvironmentFlowSample rightFlow;
                    REQUIRE(left.TryReadGridSampleFlowDirection(address, leftFlow) == EnvironmentFieldStatus::Success);
                    REQUIRE(right.TryReadGridSampleFlowDirection(address, rightFlow) ==
                            EnvironmentFieldStatus::Success);
                    CHECK(leftFlow.Direction == rightFlow.Direction);
                }
                else
                {
                    EnvironmentScalarSample leftSample;
                    EnvironmentScalarSample rightSample;
                    REQUIRE(left.TryReadGridSampleScalar(channel, address, leftSample) ==
                            EnvironmentFieldStatus::Success);
                    REQUIRE(right.TryReadGridSampleScalar(channel, address, rightSample) ==
                            EnvironmentFieldStatus::Success);
                    CHECK(leftSample.Value == rightSample.Value);
                }
            }
        }
    }
}

struct SeamCheckSpec
{
    terrain::TerrainSampleAddress OriginSample{};
    int64 SeamGlobalX = 0;
    uint32 Rows = 0;
    float32 SpacingXMetres = 1.0F;
    float32 SpacingZMetres = 1.0F;
};

/// Assert that Tile 0, Tile 1 and the full-domain field set produce identical samples along their shared seam.
void CheckSeamParity(const EnvironmentFieldSet& fullDomain,
                     const EnvironmentFieldSet& tileZero,
                     const EnvironmentFieldSet& tileOne,
                     const SeamCheckSpec& spec)
{
    const float64 seamWorldX = static_cast<float64>(spec.SeamGlobalX) * static_cast<float64>(spec.SpacingXMetres);
    for (uint32 row = 0; row < spec.Rows; ++row)
    {
        const terrain::TerrainSampleAddress seamSample{
            spec.SeamGlobalX,
            spec.OriginSample.Z + static_cast<int64>(row),
        };
        const float64 sampleWorldZ = static_cast<float64>(seamSample.Z) * static_cast<float64>(spec.SpacingZMetres);

        // Exact grid-sample checks along the shared seam.
        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
            if (IsEnvironmentClimateChannel(channel) == true)
            {
                EnvironmentScalarSample fullClimate;
                EnvironmentScalarSample tileZeroClimate;
                EnvironmentScalarSample tileOneClimate;
                REQUIRE(fullDomain.TrySampleScalar(channel, seamWorldX, sampleWorldZ, fullClimate) ==
                        EnvironmentFieldStatus::Success);
                REQUIRE(tileZero.TrySampleScalar(channel, seamWorldX, sampleWorldZ, tileZeroClimate) ==
                        EnvironmentFieldStatus::Success);
                REQUIRE(tileOne.TrySampleScalar(channel, seamWorldX, sampleWorldZ, tileOneClimate) ==
                        EnvironmentFieldStatus::Success);
                CHECK(tileZeroClimate.Value == fullClimate.Value);
                CHECK(tileOneClimate.Value == fullClimate.Value);
                continue;
            }
            if (channel == EnvironmentFieldChannel::Aspect)
            {
                EnvironmentAspectSample fullAspect;
                EnvironmentAspectSample tileZeroAspect;
                EnvironmentAspectSample tileOneAspect;
                REQUIRE(fullDomain.TryReadGridSampleAspect(seamSample, fullAspect) == EnvironmentFieldStatus::Success);
                REQUIRE(tileZero.TryReadGridSampleAspect(seamSample, tileZeroAspect) ==
                        EnvironmentFieldStatus::Success);
                REQUIRE(tileOne.TryReadGridSampleAspect(seamSample, tileOneAspect) == EnvironmentFieldStatus::Success);
                CHECK(tileZeroAspect.IsDefined == fullAspect.IsDefined);
                CHECK(tileOneAspect.IsDefined == fullAspect.IsDefined);
                CHECK(tileZeroAspect.Radians == fullAspect.Radians);
                CHECK(tileOneAspect.Radians == fullAspect.Radians);
            }
            else if (channel == EnvironmentFieldChannel::DrainageFlowDirection)
            {
                EnvironmentFlowSample fullFlow;
                EnvironmentFlowSample tileZeroFlow;
                EnvironmentFlowSample tileOneFlow;
                REQUIRE(fullDomain.TryReadGridSampleFlowDirection(seamSample, fullFlow) ==
                        EnvironmentFieldStatus::Success);
                REQUIRE(tileZero.TryReadGridSampleFlowDirection(seamSample, tileZeroFlow) ==
                        EnvironmentFieldStatus::Success);
                REQUIRE(tileOne.TryReadGridSampleFlowDirection(seamSample, tileOneFlow) ==
                        EnvironmentFieldStatus::Success);
                CHECK(tileZeroFlow.Direction == fullFlow.Direction);
                CHECK(tileOneFlow.Direction == fullFlow.Direction);
            }
            else
            {
                EnvironmentScalarSample fullSample;
                EnvironmentScalarSample tileZeroSample;
                EnvironmentScalarSample tileOneSample;
                REQUIRE(fullDomain.TryReadGridSampleScalar(channel, seamSample, fullSample) ==
                        EnvironmentFieldStatus::Success);
                REQUIRE(tileZero.TryReadGridSampleScalar(channel, seamSample, tileZeroSample) ==
                        EnvironmentFieldStatus::Success);
                REQUIRE(tileOne.TryReadGridSampleScalar(channel, seamSample, tileOneSample) ==
                        EnvironmentFieldStatus::Success);
                CHECK(tileZeroSample.Value == fullSample.Value);
                CHECK(tileOneSample.Value == fullSample.Value);
            }
        }

        // Continuous interpolated mid-edge queries right on the shared seam.
        if (row + 1 < spec.Rows)
        {
            const float64 midWorldZ = sampleWorldZ + (0.37 * static_cast<float64>(spec.SpacingZMetres));
            EnvironmentScalarSample fullElevation;
            EnvironmentScalarSample tileZeroElevation;
            EnvironmentScalarSample tileOneElevation;
            REQUIRE(
                fullDomain.TrySampleScalar(EnvironmentFieldChannel::Elevation, seamWorldX, midWorldZ, fullElevation) ==
                EnvironmentFieldStatus::Success);
            REQUIRE(tileZero.TrySampleScalar(EnvironmentFieldChannel::Elevation,
                                             seamWorldX,
                                             midWorldZ,
                                             tileZeroElevation) == EnvironmentFieldStatus::Success);
            REQUIRE(
                tileOne.TrySampleScalar(EnvironmentFieldChannel::Elevation, seamWorldX, midWorldZ, tileOneElevation) ==
                EnvironmentFieldStatus::Success);
            CHECK(tileZeroElevation.Value == fullElevation.Value);
            CHECK(tileOneElevation.Value == fullElevation.Value);

            EnvironmentScalarSample fullSlope;
            EnvironmentScalarSample tileZeroSlope;
            EnvironmentScalarSample tileOneSlope;
            REQUIRE(fullDomain.TrySampleScalar(EnvironmentFieldChannel::Slope, seamWorldX, midWorldZ, fullSlope) ==
                    EnvironmentFieldStatus::Success);
            REQUIRE(tileZero.TrySampleScalar(EnvironmentFieldChannel::Slope, seamWorldX, midWorldZ, tileZeroSlope) ==
                    EnvironmentFieldStatus::Success);
            REQUIRE(tileOne.TrySampleScalar(EnvironmentFieldChannel::Slope, seamWorldX, midWorldZ, tileOneSlope) ==
                    EnvironmentFieldStatus::Success);
            CHECK(tileZeroSlope.Value == fullSlope.Value);
            CHECK(tileOneSlope.Value == fullSlope.Value);

            EnvironmentAspectSample fullAspect;
            EnvironmentAspectSample tileZeroAspect;
            EnvironmentAspectSample tileOneAspect;
            REQUIRE(fullDomain.TrySampleAspect(seamWorldX, midWorldZ, fullAspect) == EnvironmentFieldStatus::Success);
            REQUIRE(tileZero.TrySampleAspect(seamWorldX, midWorldZ, tileZeroAspect) == EnvironmentFieldStatus::Success);
            REQUIRE(tileOne.TrySampleAspect(seamWorldX, midWorldZ, tileOneAspect) == EnvironmentFieldStatus::Success);
            CHECK(tileZeroAspect.IsDefined == fullAspect.IsDefined);
            CHECK(tileOneAspect.IsDefined == fullAspect.IsDefined);
            CHECK(tileZeroAspect.Radians == fullAspect.Radians);
            CHECK(tileOneAspect.Radians == fullAspect.Radians);

            EnvironmentFlowSample fullFlow;
            EnvironmentFlowSample tileZeroFlow;
            EnvironmentFlowSample tileOneFlow;
            REQUIRE(fullDomain.TrySampleFlowDirection(seamWorldX, midWorldZ, fullFlow) ==
                    EnvironmentFieldStatus::Success);
            REQUIRE(tileZero.TrySampleFlowDirection(seamWorldX, midWorldZ, tileZeroFlow) ==
                    EnvironmentFieldStatus::Success);
            REQUIRE(tileOne.TrySampleFlowDirection(seamWorldX, midWorldZ, tileOneFlow) ==
                    EnvironmentFieldStatus::Success);
            CHECK(tileZeroFlow.Direction == fullFlow.Direction);
            CHECK(tileOneFlow.Direction == fullFlow.Direction);
        }
    }
}
} // namespace

TEST_CASE("EG0 declares complete per-channel contract metadata for terrain and climate channels",
          "[procedural][environment][eg0]")
{
    const terrain::TerrainFieldGrid grid
    {
        .Columns = DOMAIN_COLUMNS,
        .Rows = DOMAIN_ROWS,
        .SpacingXMetres = 2.0F,
        .SpacingZMetres = 2.0F,
    };
    const terrain::TerrainSampleAddress originSample{-static_cast<int64>(TILE_CELLS), 0};
    const Array<float32> elevations =
        BuildElevationGrid(grid, originSample, [](float64 x, float64) { return static_cast<float32>(0.25 * x); });
    const Array<uint8> climateBlob = CookTestClimateBlob({ .ClimateRevision = 4, .ValleyTemperatureCelsius = 6.0 });
    EnvironmentClimateNormals climateNormals;
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(climateBlob.AsView(), 2, "climate.alpine", climateNormals) ==
            EnvironmentFieldStatus::Success);

    const EnvironmentTerrainSource terrainSource
    {
        .SourceRevision = 9,
        .SourceAssetId = 42,
        .SourceName = MakeId("terrain.lagazuoi_crop"),
        .Grid = grid,
        .DomainOriginSample = originSample,
        .WorldOriginXMetres = 0.0,
        .WorldOriginZMetres = 0.0,
        .ElevationMetres = elevations.AsView(),
        .ShouldComputeDrainage = true,
    };
    EnvironmentFieldParameters parameters = EnvironmentFieldParameters::MakeDefault();
    parameters.ReferenceSeasonId = 2;
    parameters.LocalRelief.RadiusMetres = 6.0F;
    parameters.Exposure.HorizonSearchDistanceMetres = 4.0F;

    const EnvironmentFieldBuildInput buildInput
    {
        .TerrainOrNull = &terrainSource,
        .ClimateNormalsOrNull = &climateNormals,
        .Parameters = parameters,
    };
    EnvironmentFieldSet fieldSet;
    REQUIRE(TryBuildEnvironmentFieldSet(buildInput, fieldSet) == EnvironmentFieldStatus::Success);
    CHECK(fieldSet.IsEmpty() == false);
    CHECK(fieldSet.HasTerrain() == true);
    CHECK(fieldSet.HasDrainage() == true);
    CHECK(fieldSet.HasClimateNormals() == true);

    for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
    {
        const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
        const EnvironmentFieldDescriptor& descriptor = fieldSet.GetDescriptor(channel);
        CHECK(descriptor.ContractVersion == ENVIRONMENT_FIELDS_CONTRACT_VERSION);
        CHECK(descriptor.Channel == channel);
        CHECK(descriptor.IsBound == true);
        CHECK(descriptor.SourceRevision > 0);
        CHECK(descriptor.SourceName.IsEmpty() == false);
        CHECK(descriptor.Extent.MaximumXMetres > descriptor.Extent.MinimumXMetres);
        CHECK(descriptor.Extent.MaximumZMetres > descriptor.Extent.MinimumZMetres);
        CHECK(GetEnvironmentFieldChannelName(channel).empty() == false);
    }

    const EnvironmentFieldDescriptor& elevationDescriptor = fieldSet.GetDescriptor(EnvironmentFieldChannel::Elevation);
    CHECK(elevationDescriptor.Units == EnvironmentFieldUnits::Metres);
    CHECK(elevationDescriptor.Space == EnvironmentFieldSpace::TerrainWorldPlanar);
    CHECK(elevationDescriptor.SpacingXMetres == 2.0F);
    CHECK(elevationDescriptor.SpacingZMetres == 2.0F);
    CHECK(elevationDescriptor.Interpolation == EnvironmentFieldInterpolation::PiecewisePlanarSurface);
    CHECK(elevationDescriptor.Neighborhood.Support == EnvironmentFieldSupportKind::Point);
    CHECK(elevationDescriptor.Neighborhood.HaloSamplesX == 0);
    CHECK(elevationDescriptor.SourceRevision == 9);
    CHECK(elevationDescriptor.SourceAssetId == 42);
    CHECK(elevationDescriptor.SourceName.GetView() == "terrain.lagazuoi_crop");
    CHECK(elevationDescriptor.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::Required);
    CHECK(elevationDescriptor.Extent.MinimumXMetres == Catch::Approx(-16.0));
    CHECK(elevationDescriptor.Extent.MaximumXMetres == Catch::Approx(16.0));

    const EnvironmentFieldDescriptor& aspectDescriptor = fieldSet.GetDescriptor(EnvironmentFieldChannel::Aspect);
    CHECK(aspectDescriptor.Units == EnvironmentFieldUnits::RadiansClockwiseFromNorth);
    CHECK(aspectDescriptor.Interpolation == EnvironmentFieldInterpolation::CircularBilinearWithFlatGuard);
    CHECK(aspectDescriptor.Neighborhood.Support == EnvironmentFieldSupportKind::LocalStencil);
    CHECK(aspectDescriptor.Neighborhood.HaloSamplesX == 1);

    const EnvironmentFieldDescriptor& curvatureDescriptor =
        fieldSet.GetDescriptor(EnvironmentFieldChannel::MeanCurvature);
    CHECK(curvatureDescriptor.Units == EnvironmentFieldUnits::InverseMetres);
    CHECK(curvatureDescriptor.Neighborhood.Support == EnvironmentFieldSupportKind::LocalStencil);
    CHECK(curvatureDescriptor.Neighborhood.HaloSamplesX == 2);

    const EnvironmentFieldDescriptor& reliefDescriptor = fieldSet.GetDescriptor(EnvironmentFieldChannel::LocalRelief);
    CHECK(reliefDescriptor.Units == EnvironmentFieldUnits::Metres);
    CHECK(reliefDescriptor.Neighborhood.Support == EnvironmentFieldSupportKind::LocalStencil);
    CHECK(reliefDescriptor.Neighborhood.HaloSamplesX == 3);
    CHECK(reliefDescriptor.Neighborhood.SupportRadiusMetres == 6.0F);

    const EnvironmentFieldDescriptor& exposureDescriptor = fieldSet.GetDescriptor(EnvironmentFieldChannel::Exposure);
    CHECK(exposureDescriptor.Units == EnvironmentFieldUnits::UnitFraction);
    CHECK(exposureDescriptor.Neighborhood.HaloSamplesX == 2);
    CHECK(exposureDescriptor.Neighborhood.SupportRadiusMetres == 4.0F);

    const EnvironmentFieldDescriptor& flowDescriptor =
        fieldSet.GetDescriptor(EnvironmentFieldChannel::DrainageFlowDirection);
    CHECK(flowDescriptor.Units == EnvironmentFieldUnits::CategoricalFlowDirection);
    CHECK(flowDescriptor.Interpolation == EnvironmentFieldInterpolation::NearestCategorical);
    CHECK(flowDescriptor.Neighborhood.Support == EnvironmentFieldSupportKind::WholeDrainageDomain);

    const EnvironmentFieldDescriptor& climateDescriptor =
        fieldSet.GetDescriptor(EnvironmentFieldChannel::ClimateTemperatureNormal);
    CHECK(climateDescriptor.Units == EnvironmentFieldUnits::DegreesCelsius);
    CHECK(climateDescriptor.Space == EnvironmentFieldSpace::WorldPlanar);
    CHECK(climateDescriptor.Interpolation == EnvironmentFieldInterpolation::ClimateRegionSmoothstep);
    CHECK(climateDescriptor.Neighborhood.Support == EnvironmentFieldSupportKind::RegionalBounds);
    CHECK(climateDescriptor.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::OptionalNeutral);
    CHECK(climateDescriptor.SourceRevision == 4);
    CHECK(climateDescriptor.SourceName.GetView() == "climate.alpine");
}

TEST_CASE("EG0 maps lattice addresses to World positions and back", "[procedural][environment][eg0]")
{
    const terrain::TerrainFieldGrid grid{ .Columns = 9, .Rows = 5, .SpacingXMetres = 2.0F, .SpacingZMetres = 4.0F };
    const Array<float32> elevations(terrain::GetTerrainSampleCount(grid), 12.0F);
    const EnvironmentTerrainSource source
    {
        .SourceRevision = 1,
        .Grid = grid,
        .DomainOriginSample = {-4, -2},
        .WorldOriginXMetres = 100.0,
        .WorldOriginZMetres = -50.0,
        .ElevationMetres = elevations.AsView(),
        .ShouldComputeDrainage = false,
    };
    EnvironmentFieldSet tile;
    REQUIRE(TryBuildEnvironmentTileFieldSet({ .TerrainOrNull = &source },
                                            { .TileOriginSample = {-2, -1}, .TileCellsX = 4, .TileCellsZ = 2 },
                                            tile) == EnvironmentFieldStatus::Success);
    CHECK(tile.GetGridRegion().Minimum.X == -2);
    CHECK(tile.GetGridRegion().Maximum.Z == 1);
    CHECK(tile.GetDomainRegion().Minimum.Z == -2);
    CHECK(tile.GetDomainRegion().Maximum.X == 4);

    float64 worldX = 0;
    float64 worldZ = 0;
    // Positions cover the whole domain, also outside the tile.
    REQUIRE(tile.TryGetSampleWorldPosition({-4, 2}, worldX, worldZ) == EnvironmentFieldStatus::Success);
    CHECK(worldX == 92.0);
    CHECK(worldZ == -42.0);
    CHECK(tile.TryGetSampleWorldPosition({5, 0}, worldX, worldZ) == EnvironmentFieldStatus::OutsideDomain);
    CHECK(worldX == 92.0);

    terrain::TerrainSampleAddress sample{};
    REQUIRE(tile.TryFindNearestGridSample(97.2, -51.9, sample) == EnvironmentFieldStatus::Success);
    CHECK(sample.X == -1);
    CHECK(sample.Z == 0);
    CHECK(tile.TryFindNearestGridSample(92.0, -50.0, sample) == EnvironmentFieldStatus::OutsideDomain);
    CHECK(tile.TryFindNearestGridSample(std::numeric_limits<float64>::infinity(), 0.0, sample) ==
          EnvironmentFieldStatus::NonFiniteInput);
    CHECK(sample.X == -1);
    const EnvironmentFieldSet empty;
    CHECK(empty.TryFindNearestGridSample(0.0, 0.0, sample) == EnvironmentFieldStatus::MissingRequiredSource);
}

TEST_CASE("EG0 excludes live weather ticks and runtime overrides from static climate normals and cache keys",
          "[procedural][environment][eg0]")
{
    const terrain::TerrainFieldGrid grid{ .Columns = 5, .Rows = 5, .SpacingXMetres = 2.0F, .SpacingZMetres = 2.0F };
    const Array<float32> elevations(terrain::GetTerrainSampleCount(grid), 12.0F);
    const EnvironmentTerrainSource terrainSource
    {
        .SourceRevision = 1,
        .SourceName = MakeId("terrain.control"),
        .Grid = grid,
        .DomainOriginSample = {0, 0},
        .ElevationMetres = elevations.AsView(),
        .ShouldComputeDrainage = true,
    };

    const Array<uint8> climateBlob = CookTestClimateBlob({ .ClimateRevision = 1, .ValleyTemperatureCelsius = 4.0 });
    EnvironmentClimateNormals normalsBeforeTicks;
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(climateBlob.AsView(), 1, "climate.region", normalsBeforeTicks) ==
            EnvironmentFieldStatus::Success);

    EnvironmentFieldSet fieldsBeforeTicks;
    REQUIRE(TryBuildEnvironmentFieldSet(
                {
                    .TerrainOrNull = &terrainSource,
                    .ClimateNormalsOrNull = &normalsBeforeTicks,
                    .Parameters = EnvironmentFieldParameters::MakeDefault(),
                },
                fieldsBeforeTicks) == EnvironmentFieldStatus::Success);

    // Check analytic loop-cycle averages outside the valley region and inside the valley region.
    EnvironmentScalarSample defaultTemp;
    REQUIRE(fieldsBeforeTicks.TrySampleScalar(EnvironmentFieldChannel::ClimateTemperatureNormal,
                                              200.0,
                                              200.0,
                                              defaultTemp) == EnvironmentFieldStatus::Success);
    CHECK(defaultTemp.IsNeutralFallback == false);
    CHECK(defaultTemp.Value == Catch::Approx(16.0F).margin(1.0e-4F));

    EnvironmentScalarSample valleyTemp;
    REQUIRE(
        fieldsBeforeTicks.TrySampleScalar(EnvironmentFieldChannel::ClimateTemperatureNormal, 0.0, 0.0, valleyTemp) ==
        EnvironmentFieldStatus::Success);
    CHECK(valleyTemp.Value == Catch::Approx(4.0F).margin(1.0e-4F));

    // At the midpoint of the 20 m feather (x = 40 m -> 10 m inside edge 50 m), smoothstep(0.5) == 0.5.
    EnvironmentScalarSample featherTemp;
    REQUIRE(
        fieldsBeforeTicks.TrySampleScalar(EnvironmentFieldChannel::ClimateTemperatureNormal, 40.0, 0.0, featherTemp) ==
        EnvironmentFieldStatus::Success);
    CHECK(featherTemp.Value == Catch::Approx(10.0F).margin(1.0e-4F));

    // Advance a live GameplayWeather simulation across ticks and apply a strong override; live weather changes
    // while EG0 static climate normals and cache keys stay completely unchanged.
    weather_sim::Climate runtimeClimate;
    REQUIRE(weather_sim::TryLoadClimate(climateBlob.AsView(), runtimeClimate) ==
            weather_format::WeatherFormatStatus::Success);
    weather_sim::WeatherSimulation simulation;
    REQUIRE(weather_sim::WeatherSimulation::TryMount(runtimeClimate, 60, 12345, simulation) ==
            weather_sim::WeatherSimulationStatus::Success);

    weather_sim::WeatherSample sampleAtTickZero;
    REQUIRE(simulation.TrySample(200.0, 200.0, sampleAtTickZero) == weather_sim::WeatherSimulationStatus::Success);
    const weather_sim::WeatherOverrideCommand stormOverride
    {
        .Action = weather_sim::WeatherOverrideAction::Begin,
        .OverrideId = 1,
        .ApplyTick = 1,
        .Priority = 10,
        .PresetId = 3,
        .ChannelGroups = weather_format::ALL_WEATHER_CHANNEL_GROUPS,
        .IsGlobal = true,
        .BlendInTicks = 1,
        .HoldTicks = 500,
        .BlendOutTicks = 10,
    };
    REQUIRE(simulation.TrySubmit(stormOverride) == weather_sim::WeatherSimulationStatus::Success);
    StaticArray<weather_sim::WeatherEvent, weather_sim::MAX_WEATHER_EVENTS_PER_TICK> events{};
    usize eventCount = 0;
    for (uint32 tick = 0; tick < 180; ++tick)
    {
        REQUIRE(simulation.TryAdvance(1, events, eventCount) == weather_sim::WeatherSimulationStatus::Success);
    }
    weather_sim::WeatherSample sampleAtTick180;
    REQUIRE(simulation.TrySample(200.0, 200.0, sampleAtTick180) == weather_sim::WeatherSimulationStatus::Success);
    REQUIRE(sampleAtTick180.Channels.Get(weather_format::WeatherChannel::Temperature) !=
            sampleAtTickZero.Channels.Get(weather_format::WeatherChannel::Temperature));

    // Rebuilding EG0 from the same static climate blob produces identical digests and cache key.
    EnvironmentClimateNormals normalsAfterTicks;
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(climateBlob.AsView(), 1, "climate.region", normalsAfterTicks) ==
            EnvironmentFieldStatus::Success);
    EnvironmentFieldSet fieldsAfterTicks;
    REQUIRE(TryBuildEnvironmentFieldSet(
                {
                    .TerrainOrNull = &terrainSource,
                    .ClimateNormalsOrNull = &normalsAfterTicks,
                    .Parameters = EnvironmentFieldParameters::MakeDefault(),
                },
                fieldsAfterTicks) == EnvironmentFieldStatus::Success);
    CHECK(normalsAfterTicks.SourceDigest == normalsBeforeTicks.SourceDigest);
    CHECK(fieldsAfterTicks.GetStaticCacheKey() == fieldsBeforeTicks.GetStaticCacheKey());
    CHECK(fieldsAfterTicks.GetChannelDigest(EnvironmentFieldChannel::ClimateTemperatureNormal) ==
          fieldsBeforeTicks.GetChannelDigest(EnvironmentFieldChannel::ClimateTemperatureNormal));

    // Changing the static climate normal itself (or static season ID) MUST change the static cache key.
    const Array<uint8> warmerBlob = CookTestClimateBlob({ .ClimateRevision = 2, .ValleyTemperatureCelsius = 9.0 });
    EnvironmentClimateNormals warmerNormals;
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(warmerBlob.AsView(), 1, "climate.region", warmerNormals) ==
            EnvironmentFieldStatus::Success);
    EnvironmentFieldSet warmerFields;
    REQUIRE(TryBuildEnvironmentFieldSet(
                {
                    .TerrainOrNull = &terrainSource,
                    .ClimateNormalsOrNull = &warmerNormals,
                    .Parameters = EnvironmentFieldParameters::MakeDefault(),
                },
                warmerFields) == EnvironmentFieldStatus::Success);
    CHECK(warmerFields.GetStaticCacheKey() != fieldsBeforeTicks.GetStaticCacheKey());
    CHECK(warmerFields.GetChannelDigest(EnvironmentFieldChannel::ClimateTemperatureNormal) !=
          fieldsBeforeTicks.GetChannelDigest(EnvironmentFieldChannel::ClimateTemperatureNormal));
}

TEST_CASE("A climate with gusts and wind sources has the climate normals of the same climate without them",
          "[procedural][environment][wind]")
{
    EnvironmentClimateNormals calm;
    EnvironmentClimateNormals windy;
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(CookTestClimateBlob({}).AsView(), 1, "climate.region", calm) ==
            EnvironmentFieldStatus::Success);
    const Array<uint8> windyBlob = CookTestClimateBlob({ .HasWind = true });
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(windyBlob.AsView(), 1, "climate.region", windy) ==
            EnvironmentFieldStatus::Success);
    CHECK(calm.SourceDigest == windy.SourceDigest);
    CHECK(TryBuildEnvironmentClimateNormalsFromBlob({windyBlob.GetData(), windyBlob.GetSize() - 1},
                                                    1,
                                                    "climate.region",
                                                    windy) == EnvironmentFieldStatus::InvalidClimate);
}

TEST_CASE("EG0 verifies plane, ridge, flat and drainage divide across two tiles at two sample spacings",
          "[procedural][environment][eg0]")
{
    const StaticArray<float32, 2> spacings = {1.0F, 4.0F};
    const terrain::TerrainSampleAddress originSample{-static_cast<int64>(TILE_CELLS), 0};
    const int64 seamGlobalX = 0;
    const EnvironmentTileSelection tileZeroSelection
    {
        .TileOriginSample = originSample,
        .TileCellsX = TILE_CELLS,
        .TileCellsZ = TILE_CELLS,
    };
    const EnvironmentTileSelection tileOneSelection
    {
        .TileOriginSample = {seamGlobalX, 0},
        .TileCellsX = TILE_CELLS,
        .TileCellsZ = TILE_CELLS,
    };

    const Array<uint8> climateBlob = CookTestClimateBlob({ .ClimateRevision = 1, .ValleyTemperatureCelsius = 5.0 });
    EnvironmentClimateNormals climateNormals;
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(climateBlob.AsView(), 0, "climate.test", climateNormals) ==
            EnvironmentFieldStatus::Success);

    for (const float32 spacing : spacings)
    {
        const terrain::TerrainFieldGrid grid
        {
            .Columns = DOMAIN_COLUMNS,
            .Rows = DOMAIN_ROWS,
            .SpacingXMetres = spacing,
            .SpacingZMetres = spacing,
        };
        EnvironmentFieldParameters parameters = EnvironmentFieldParameters::MakeDefault();
        parameters.LocalRelief.RadiusMetres = 2.0F * spacing;
        parameters.Exposure.AzimuthRadians = math::kPiF;
        parameters.Exposure.ElevationRadians = math::kHalfPiF * 0.5F;
        parameters.Exposure.HorizonSearchDistanceMetres = 0.0F;

        // 1. Tilted plane descending toward South-East (dh/dx = -0.3, dh/dz = -0.4 -> slope = 0.5).
        DYNAMIC_SECTION("Plane at spacing " << spacing)
        {
            const Array<float32> plane = BuildElevationGrid(grid, originSample, [](float64 x, float64 z) {
                return static_cast<float32>(40.0 - (0.3 * x) - (0.4 * z));
            });
            const EnvironmentTerrainSource source
            {
                .SourceRevision = 1,
                .SourceName = MakeId("terrain.plane"),
                .Grid = grid,
                .DomainOriginSample = originSample,
                .ElevationMetres = plane.AsView(),
                .ShouldComputeDrainage = true,
            };
            const EnvironmentFieldBuildInput input
            {
                .TerrainOrNull = &source,
                .ClimateNormalsOrNull = &climateNormals,
                .Parameters = parameters,
            };
            EnvironmentFieldSet fullDomain;
            EnvironmentFieldSet tileZero;
            EnvironmentFieldSet tileOne;
            REQUIRE(TryBuildEnvironmentFieldSet(input, fullDomain) == EnvironmentFieldStatus::Success);
            REQUIRE(TryBuildEnvironmentTileFieldSet(input, tileZeroSelection, tileZero) ==
                    EnvironmentFieldStatus::Success);
            REQUIRE(TryBuildEnvironmentTileFieldSet(input, tileOneSelection, tileOne) ==
                    EnvironmentFieldStatus::Success);

            const SeamCheckSpec seamSpec
            {
                .OriginSample = originSample,
                .SeamGlobalX = seamGlobalX,
                .Rows = DOMAIN_ROWS,
                .SpacingXMetres = spacing,
                .SpacingZMetres = spacing,
            };
            CheckSeamParity(fullDomain, tileZero, tileOne, seamSpec);

            // Verify independent analytical values right on the seam.
            const terrain::TerrainSampleAddress seamMiddle{seamGlobalX, 4};
            EnvironmentScalarSample slope;
            REQUIRE(tileZero.TryReadGridSampleScalar(EnvironmentFieldChannel::Slope, seamMiddle, slope) ==
                    EnvironmentFieldStatus::Success);
            CHECK(slope.Value == Catch::Approx(0.5F).margin(1.0e-4F));

            EnvironmentAspectSample aspect;
            REQUIRE(tileOne.TryReadGridSampleAspect(seamMiddle, aspect) == EnvironmentFieldStatus::Success);
            REQUIRE(aspect.IsDefined == true);
            const float64 expectedAspect = math::Atan2(0.3, -0.4);
            CHECK(static_cast<float64>(aspect.Radians) == Catch::Approx(expectedAspect).margin(1.0e-4));

            EnvironmentScalarSample meanCurvature;
            REQUIRE(tileZero.TryReadGridSampleScalar(EnvironmentFieldChannel::MeanCurvature,
                                                     seamMiddle,
                                                     meanCurvature) == EnvironmentFieldStatus::Success);
            CHECK(meanCurvature.Value == Catch::Approx(0.0F).margin(1.0e-5F));

            EnvironmentScalarSample localRelief;
            REQUIRE(tileOne.TryReadGridSampleScalar(EnvironmentFieldChannel::LocalRelief, seamMiddle, localRelief) ==
                    EnvironmentFieldStatus::Success);
            CHECK(localRelief.Value == Catch::Approx(0.0F).margin(1.0e-4F));

            // Analytical exposure dot(normal, southSun).
            const float64 normalLength = math::Sqrt(1.0 + (0.3 * 0.3) + (0.4 * 0.4));
            const float64 sunComponent = math::Sin(math::kHalfPi * 0.5);
            const float64 expectedExposure =
                ((1.0 / normalLength) * sunComponent) + ((0.4 / normalLength) * sunComponent);
            EnvironmentScalarSample exposure;
            REQUIRE(tileZero.TryReadGridSampleScalar(EnvironmentFieldChannel::Exposure, seamMiddle, exposure) ==
                    EnvironmentFieldStatus::Success);
            CHECK(static_cast<float64>(exposure.Value) == Catch::Approx(expectedExposure).margin(1.0e-4));
        }

        // 2. Parabolic ridge whose crest sits directly along the tile seam x = 0.
        DYNAMIC_SECTION("Ridge at spacing " << spacing)
        {
            constexpr float64 RIDGE_COEFFICIENT = 0.015;
            const Array<float32> ridge = BuildElevationGrid(grid, originSample, [](float64 x, float64) {
                return static_cast<float32>(60.0 - (RIDGE_COEFFICIENT * x * x));
            });
            const EnvironmentTerrainSource source
            {
                .SourceRevision = 2,
                .SourceName = MakeId("terrain.ridge"),
                .Grid = grid,
                .DomainOriginSample = originSample,
                .ElevationMetres = ridge.AsView(),
                .ShouldComputeDrainage = true,
            };
            const EnvironmentFieldBuildInput input
            {
                .TerrainOrNull = &source,
                .ClimateNormalsOrNull = &climateNormals,
                .Parameters = parameters,
            };
            EnvironmentFieldSet fullDomain;
            EnvironmentFieldSet tileZero;
            EnvironmentFieldSet tileOne;
            REQUIRE(TryBuildEnvironmentFieldSet(input, fullDomain) == EnvironmentFieldStatus::Success);
            REQUIRE(TryBuildEnvironmentTileFieldSet(input, tileZeroSelection, tileZero) ==
                    EnvironmentFieldStatus::Success);
            REQUIRE(TryBuildEnvironmentTileFieldSet(input, tileOneSelection, tileOne) ==
                    EnvironmentFieldStatus::Success);

            const SeamCheckSpec seamSpec
            {
                .OriginSample = originSample,
                .SeamGlobalX = seamGlobalX,
                .Rows = DOMAIN_ROWS,
                .SpacingXMetres = spacing,
                .SpacingZMetres = spacing,
            };
            CheckSeamParity(fullDomain, tileZero, tileOne, seamSpec);

            // At the exact ridge crest (x = 0): slope = 0, aspect is undefined, curvature = +RIDGE_COEFFICIENT,
            // and local relief is positive.
            const terrain::TerrainSampleAddress crest{seamGlobalX, 4};
            EnvironmentAspectSample crestAspect;
            REQUIRE(tileZero.TryReadGridSampleAspect(crest, crestAspect) == EnvironmentFieldStatus::Success);
            CHECK(crestAspect.IsDefined == false);
            CHECK(crestAspect.Radians == 0.0F);

            EnvironmentScalarSample crestCurvature;
            REQUIRE(tileOne.TryReadGridSampleScalar(EnvironmentFieldChannel::MeanCurvature, crest, crestCurvature) ==
                    EnvironmentFieldStatus::Success);
            CHECK(static_cast<float64>(crestCurvature.Value) == Catch::Approx(RIDGE_COEFFICIENT).margin(1.0e-4));

            EnvironmentScalarSample crestRelief;
            REQUIRE(tileZero.TryReadGridSampleScalar(EnvironmentFieldChannel::LocalRelief, crest, crestRelief) ==
                    EnvironmentFieldStatus::Success);
            CHECK(crestRelief.Value > 0.0F);

            // Opposite flanks face West (3*pi/2) on Tile 0 and East (pi/2) on Tile 1.
            EnvironmentAspectSample westFlank;
            EnvironmentAspectSample eastFlank;
            REQUIRE(tileZero.TryReadGridSampleAspect({-3, 4}, westFlank) == EnvironmentFieldStatus::Success);
            REQUIRE(tileOne.TryReadGridSampleAspect({3, 4}, eastFlank) == EnvironmentFieldStatus::Success);
            REQUIRE(westFlank.IsDefined == true);
            REQUIRE(eastFlank.IsDefined == true);
            CHECK(static_cast<float64>(westFlank.Radians) == Catch::Approx(1.5 * math::kPi).margin(1.0e-4));
            CHECK(static_cast<float64>(eastFlank.Radians) == Catch::Approx(math::kHalfPi).margin(1.0e-4));
        }

        // 3. Flat surface across both tiles: aspect is explicitly undefined everywhere.
        DYNAMIC_SECTION("Flat at spacing " << spacing)
        {
            const Array<float32> flat(terrain::GetTerrainSampleCount(grid), 25.0F);
            const EnvironmentTerrainSource source
            {
                .SourceRevision = 3,
                .SourceName = MakeId("terrain.flat"),
                .Grid = grid,
                .DomainOriginSample = originSample,
                .ElevationMetres = flat.AsView(),
                .ShouldComputeDrainage = true,
            };
            const EnvironmentFieldBuildInput input
            {
                .TerrainOrNull = &source,
                .ClimateNormalsOrNull = &climateNormals,
                .Parameters = parameters,
            };
            EnvironmentFieldSet fullDomain;
            EnvironmentFieldSet tileZero;
            EnvironmentFieldSet tileOne;
            REQUIRE(TryBuildEnvironmentFieldSet(input, fullDomain) == EnvironmentFieldStatus::Success);
            REQUIRE(TryBuildEnvironmentTileFieldSet(input, tileZeroSelection, tileZero) ==
                    EnvironmentFieldStatus::Success);
            REQUIRE(TryBuildEnvironmentTileFieldSet(input, tileOneSelection, tileOne) ==
                    EnvironmentFieldStatus::Success);

            const SeamCheckSpec seamSpec
            {
                .OriginSample = originSample,
                .SeamGlobalX = seamGlobalX,
                .Rows = DOMAIN_ROWS,
                .SpacingXMetres = spacing,
                .SpacingZMetres = spacing,
            };
            CheckSeamParity(fullDomain, tileZero, tileOne, seamSpec);

            EnvironmentAspectSample continuousAspect;
            REQUIRE(tileZero.TrySampleAspect(-2.3 * static_cast<float64>(spacing),
                                             3.4 * static_cast<float64>(spacing),
                                             continuousAspect) == EnvironmentFieldStatus::Success);
            CHECK(continuousAspect.IsDefined == false);
            CHECK(continuousAspect.Radians == 0.0F);

            EnvironmentScalarSample flatExposure;
            REQUIRE(tileOne.TryReadGridSampleScalar(EnvironmentFieldChannel::Exposure, {3, 4}, flatExposure) ==
                    EnvironmentFieldStatus::Success);
            CHECK(static_cast<float64>(flatExposure.Value) ==
                  Catch::Approx(math::Sin(math::kHalfPi * 0.5)).margin(1.0e-4));
        }

        // 4. Drainage divide: ridge at x = -1 separates a western basin (draining to -X) from an eastern
        //    basin (draining across the seam x = 0 toward +X).
        DYNAMIC_SECTION("Drainage divide at spacing " << spacing)
        {
            const float64 divideXMetres = -1.0 * static_cast<float64>(spacing);
            const float64 valleyZMetres = 4.0 * static_cast<float64>(spacing);
            const Array<float32> divideSurface = BuildElevationGrid(grid, originSample, [&](float64 x, float64 z) {
                const float64 distanceFromDivide = math::Abs(x - divideXMetres);
                const float64 channelCrossSlope = 0.05 * math::Abs(z - valleyZMetres);
                return static_cast<float32>(50.0 - (0.3 * distanceFromDivide) + channelCrossSlope);
            });
            const EnvironmentTerrainSource source
            {
                .SourceRevision = 4,
                .SourceName = MakeId("terrain.divide"),
                .Grid = grid,
                .DomainOriginSample = originSample,
                .ElevationMetres = divideSurface.AsView(),
                .ShouldComputeDrainage = true,
            };
            const EnvironmentFieldBuildInput input
            {
                .TerrainOrNull = &source,
                .ClimateNormalsOrNull = &climateNormals,
                .Parameters = parameters,
            };
            EnvironmentFieldSet fullDomain;
            EnvironmentFieldSet tileZero;
            EnvironmentFieldSet tileOne;
            REQUIRE(TryBuildEnvironmentFieldSet(input, fullDomain) == EnvironmentFieldStatus::Success);
            REQUIRE(TryBuildEnvironmentTileFieldSet(input, tileZeroSelection, tileZero) ==
                    EnvironmentFieldStatus::Success);
            REQUIRE(TryBuildEnvironmentTileFieldSet(input, tileOneSelection, tileOne) ==
                    EnvironmentFieldStatus::Success);

            const SeamCheckSpec seamSpec
            {
                .OriginSample = originSample,
                .SeamGlobalX = seamGlobalX,
                .Rows = DOMAIN_ROWS,
                .SpacingXMetres = spacing,
                .SpacingZMetres = spacing,
            };
            CheckSeamParity(fullDomain, tileZero, tileOne, seamSpec);
            CHECK(fullDomain.GetDrainageSummary().OutletAccumulation == terrain::GetTerrainSampleCount(grid));

            // West of the divide drains toward -X; East of the divide (including the seam x = 0) drains toward +X.
            EnvironmentFlowSample westFlow;
            EnvironmentFlowSample eastFlow;
            REQUIRE(tileZero.TryReadGridSampleFlowDirection({-3, 4}, westFlow) == EnvironmentFieldStatus::Success);
            REQUIRE(tileOne.TryReadGridSampleFlowDirection({0, 4}, eastFlow) == EnvironmentFieldStatus::Success);
            CHECK(westFlow.Direction == terrain::TerrainFlowDirection::NegativeX);
            CHECK(eastFlow.Direction == terrain::TerrainFlowDirection::PositiveX);

            // Accumulation grows downstream across the tile seam (x = 0 -> x = 7 along row 4).
            EnvironmentScalarSample seamAccumulation;
            EnvironmentScalarSample outletAccumulation;
            REQUIRE(tileOne.TryReadGridSampleScalar(EnvironmentFieldChannel::DrainageAccumulation,
                                                    {0, 4},
                                                    seamAccumulation) == EnvironmentFieldStatus::Success);
            REQUIRE(tileOne.TryReadGridSampleScalar(EnvironmentFieldChannel::DrainageAccumulation,
                                                    {7, 4},
                                                    outletAccumulation) == EnvironmentFieldStatus::Success);
            CHECK(outletAccumulation.Value > seamAccumulation.Value);
        }
    }
}

TEST_CASE("EG0 matches clean builds after local edits and watershed changes and reports every invalidated field",
          "[procedural][environment][eg0]")
{
    const terrain::TerrainFieldGrid grid
    {
        .Columns = DOMAIN_COLUMNS,
        .Rows = DOMAIN_ROWS,
        .SpacingXMetres = 2.0F,
        .SpacingZMetres = 2.0F,
    };
    const terrain::TerrainSampleAddress originSample{0, 0};
    const EnvironmentTileSelection tileZeroSelection
    {
        .TileOriginSample = {0, 0},
        .TileCellsX = TILE_CELLS,
        .TileCellsZ = TILE_CELLS,
    };

    // Two-valley basin enclosed by raised outer rims on North, West and East, with two South outlets at (4, 8) and
    // (12, 8) separated by a divide ridge along column 8 with a low saddle sill at (8, 3):
    // - Initially, West basin drains south to (4, 8) and East basin drains south to (12, 8).
    // - Stamping a dam across the East valley at row 4 ponds the upper East valley until it spills westward over
    //   the saddle at (8, 3) into the West valley (column 4, inside Tile 0).
    const Array<float32> baseElevations = BuildElevationGrid(grid, originSample, [&](float64 x, float64 z) {
        const float64 col = x / 2.0;
        const float64 row = z / 2.0;
        const bool isOuterRim = (row == 0.0) || (col == 0.0) || (col == static_cast<float64>(DOMAIN_COLUMNS - 1));
        if (isOuterRim == true)
        {
            return 45.0F;
        }
        const float64 westDist = math::Abs(col - 4.0);
        const float64 eastDist = math::Abs(col - 12.0);
        const float64 valleyFloor = math::Min(westDist, eastDist);
        const float64 southSlope = 20.0 - (0.8 * row);
        float64 height = southSlope + (0.6 * valleyFloor);
        if (math::Abs(col - 8.0) < 0.5)
        {
            // Divide crest along column 8, with a low saddle pass at row 3.
            height = (math::Abs(row - 3.0) < 0.5) ? 21.5 : 30.0;
        }
        return static_cast<float32>(height);
    });

    const Array<uint8> climateBlob = CookTestClimateBlob({ .ClimateRevision = 1, .ValleyTemperatureCelsius = 5.0 });
    EnvironmentClimateNormals climateNormals;
    REQUIRE(TryBuildEnvironmentClimateNormalsFromBlob(climateBlob.AsView(), 0, "climate.static", climateNormals) ==
            EnvironmentFieldStatus::Success);

    EnvironmentFieldParameters parameters = EnvironmentFieldParameters::MakeDefault();
    parameters.LocalRelief.RadiusMetres = 2.0F;

    const EnvironmentTerrainSource baseSource
    {
        .SourceRevision = 1,
        .SourceName = MakeId("terrain.watershed"),
        .Grid = grid,
        .DomainOriginSample = originSample,
        .ElevationMetres = baseElevations.AsView(),
        .ShouldComputeDrainage = true,
    };
    const EnvironmentFieldBuildInput baseInput
    {
        .TerrainOrNull = &baseSource,
        .ClimateNormalsOrNull = &climateNormals,
        .Parameters = parameters,
    };
    EnvironmentFieldSet baseFull;
    EnvironmentFieldSet baseTileZero;
    REQUIRE(TryBuildEnvironmentFieldSet(baseInput, baseFull) == EnvironmentFieldStatus::Success);
    REQUIRE(TryBuildEnvironmentTileFieldSet(baseInput, tileZeroSelection, baseTileZero) ==
            EnvironmentFieldStatus::Success);

    // Case A: Local edit on an interior hillslope sample (14, 6) — small height tweak that does not move the watershed.
    {
        Array<float32> localEdited = baseElevations;
        localEdited[(6U * grid.Columns) + 14U] += 0.25F;
        const terrain::TerrainSampleRegion localRegion{ .Minimum = {14, 6}, .Maximum = {14, 6} };
        const EnvironmentTerrainSource editedSource
        {
            .SourceRevision = 2,
            .SourceName = MakeId("terrain.watershed"),
            .Grid = grid,
            .DomainOriginSample = originSample,
            .ElevationMetres = localEdited.AsView(),
            .ShouldComputeDrainage = true,
        };
        const EnvironmentFieldBuildInput editedInput
        {
            .TerrainOrNull = &editedSource,
            .ClimateNormalsOrNull = &climateNormals,
            .Parameters = parameters,
        };

        EnvironmentFieldSet cleanFull;
        EnvironmentFieldSet incrementalFull;
        EnvironmentInvalidationReport report;
        REQUIRE(TryBuildEnvironmentFieldSet(editedInput, cleanFull) == EnvironmentFieldStatus::Success);
        REQUIRE(TryUpdateEnvironmentFieldSet(baseFull, editedInput, localRegion, incrementalFull, report) ==
                EnvironmentFieldStatus::Success);

        CheckFieldSetsIdentical(incrementalFull,
                                cleanFull,
                                { .OriginSample = originSample, .Columns = grid.Columns, .Rows = grid.Rows });
        CHECK(report.HasWatershedChange == false);
        CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::Elevation)].IsInvalidated == true);
        CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::Elevation)].Reason ==
              EnvironmentInvalidationReason::LocalEdit);
        CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::Elevation)].ChangedSampleCount == 1);
        CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::Slope)].IsInvalidated == true);
        CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::Aspect)].IsInvalidated == true);
        CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::MeanCurvature)].IsInvalidated == true);
        CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::LocalRelief)].IsInvalidated == true);
        CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::Exposure)].IsInvalidated == true);
        // Unchanged climate channels are never invalidated by a terrain height edit.
        CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::ClimateTemperatureNormal)].IsInvalidated ==
              false);
        CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::ClimateTemperatureNormal)].Reason ==
              EnvironmentInvalidationReason::None);
    }

    // Case B: Watershed change — stamp a tall dam across the East valley (columns 10..15, row 4), forcing the upper
    // East basin to pond and spill westward across the saddle at (8, 3) into the West valley (column 4, inside Tile 0).
    {
        Array<float32> dammed = baseElevations;
        for (uint32 column = 9; column <= 15; ++column)
        {
            dammed[(4U * grid.Columns) + column] += 20.0F;
        }
        const terrain::TerrainSampleRegion damRegion{ .Minimum = {9, 4}, .Maximum = {15, 4} };
        const EnvironmentTerrainSource damSource
        {
            .SourceRevision = 3,
            .SourceName = MakeId("terrain.watershed"),
            .Grid = grid,
            .DomainOriginSample = originSample,
            .ElevationMetres = dammed.AsView(),
            .ShouldComputeDrainage = true,
        };
        const EnvironmentFieldBuildInput damInput
        {
            .TerrainOrNull = &damSource,
            .ClimateNormalsOrNull = &climateNormals,
            .Parameters = parameters,
        };

        // Full-domain incremental vs clean.
        EnvironmentFieldSet cleanFull;
        EnvironmentFieldSet incrementalFull;
        EnvironmentInvalidationReport fullReport;
        REQUIRE(TryBuildEnvironmentFieldSet(damInput, cleanFull) == EnvironmentFieldStatus::Success);
        REQUIRE(TryUpdateEnvironmentFieldSet(baseFull, damInput, damRegion, incrementalFull, fullReport) ==
                EnvironmentFieldStatus::Success);

        CheckFieldSetsIdentical(incrementalFull,
                                cleanFull,
                                { .OriginSample = originSample, .Columns = grid.Columns, .Rows = grid.Rows });
        CHECK(fullReport.HasWatershedChange == true);
        CHECK(fullReport.Channels[static_cast<usize>(EnvironmentFieldChannel::DrainageAccumulation)].IsInvalidated ==
              true);
        CHECK(fullReport.Channels[static_cast<usize>(EnvironmentFieldChannel::DrainageAccumulation)].Reason ==
              EnvironmentInvalidationReason::WatershedChange);
        CHECK(fullReport.Channels[static_cast<usize>(EnvironmentFieldChannel::DrainageAccumulation)].HasDirtyRegion ==
              true);
        CHECK(fullReport.Channels[static_cast<usize>(EnvironmentFieldChannel::DrainageAccumulation)]
                  .DirtyRegion.Minimum.X < damRegion.Minimum.X - 1);
        CHECK(fullReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Wetness)].IsInvalidated == true);
        CHECK(fullReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Wetness)].Reason ==
              EnvironmentInvalidationReason::WatershedChange);
        CHECK(
            fullReport.Channels[static_cast<usize>(EnvironmentFieldChannel::ClimateTemperatureNormal)].IsInvalidated ==
            false);

        // Tile 0 (columns 0..8) is NOT touched by the dam at columns 9..15:
        // - Elevation (halo 0) is not invalidated.
        // - Slope (halo 1) is invalidated only at the seam sample (8, 4) whose +X neighbor is column 9.
        // - Drainage and wetness are invalidated across the West basin by the watershed diversion.
        EnvironmentFieldSet cleanTileZero;
        EnvironmentFieldSet incrementalTileZero;
        EnvironmentInvalidationReport tileZeroReport;
        REQUIRE(TryBuildEnvironmentTileFieldSet(damInput, tileZeroSelection, cleanTileZero) ==
                EnvironmentFieldStatus::Success);
        REQUIRE(TryUpdateEnvironmentFieldSet(baseTileZero, damInput, damRegion, incrementalTileZero, tileZeroReport) ==
                EnvironmentFieldStatus::Success);

        CheckFieldSetsIdentical(incrementalTileZero,
                                cleanTileZero,
                                { .OriginSample = {0, 0}, .Columns = TILE_CELLS + 1, .Rows = TILE_CELLS + 1 });
        CHECK(tileZeroReport.HasWatershedChange == true);
        CHECK(tileZeroReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Elevation)].IsInvalidated == false);
        CHECK(tileZeroReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Slope)].IsInvalidated == true);
        CHECK(tileZeroReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Slope)].Reason ==
              EnvironmentInvalidationReason::LocalEdit);
        CHECK(tileZeroReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Slope)].ChangedSampleCount == 1);
        CHECK(
            tileZeroReport.Channels[static_cast<usize>(EnvironmentFieldChannel::DrainageAccumulation)].IsInvalidated ==
            true);
        CHECK(tileZeroReport.Channels[static_cast<usize>(EnvironmentFieldChannel::DrainageAccumulation)].Reason ==
              EnvironmentInvalidationReason::WatershedChange);
        CHECK(tileZeroReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Wetness)].IsInvalidated == true);
        CHECK(tileZeroReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Wetness)].Reason ==
              EnvironmentInvalidationReason::WatershedChange);

        // A tile fully beyond every local stencil halo (columns 0..6) has zero local-channel invalidations,
        // yet its drainage and wetness are still invalidated by the watershed change.
        const EnvironmentTileSelection distantWestTile
        {
            .TileOriginSample = {0, 0},
            .TileCellsX = 6,
            .TileCellsZ = TILE_CELLS,
        };
        EnvironmentFieldSet baseDistant;
        EnvironmentFieldSet cleanDistant;
        EnvironmentFieldSet incrementalDistant;
        EnvironmentInvalidationReport distantReport;
        REQUIRE(TryBuildEnvironmentTileFieldSet(baseInput, distantWestTile, baseDistant) ==
                EnvironmentFieldStatus::Success);
        REQUIRE(TryBuildEnvironmentTileFieldSet(damInput, distantWestTile, cleanDistant) ==
                EnvironmentFieldStatus::Success);
        REQUIRE(TryUpdateEnvironmentFieldSet(baseDistant, damInput, damRegion, incrementalDistant, distantReport) ==
                EnvironmentFieldStatus::Success);
        CheckFieldSetsIdentical(incrementalDistant,
                                cleanDistant,
                                { .OriginSample = {0, 0}, .Columns = 7, .Rows = TILE_CELLS + 1 });
        CHECK(distantReport.HasWatershedChange == true);
        CHECK(distantReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Elevation)].IsInvalidated == false);
        CHECK(distantReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Slope)].IsInvalidated == false);
        CHECK(distantReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Aspect)].IsInvalidated == false);
        CHECK(distantReport.Channels[static_cast<usize>(EnvironmentFieldChannel::MeanCurvature)].IsInvalidated ==
              false);
        CHECK(distantReport.Channels[static_cast<usize>(EnvironmentFieldChannel::LocalRelief)].IsInvalidated == false);
        CHECK(distantReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Exposure)].IsInvalidated == false);
        CHECK(distantReport.Channels[static_cast<usize>(EnvironmentFieldChannel::DrainageAccumulation)].IsInvalidated ==
              true);
        CHECK(distantReport.Channels[static_cast<usize>(EnvironmentFieldChannel::DrainageAccumulation)].Reason ==
              EnvironmentInvalidationReason::WatershedChange);
        CHECK(distantReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Wetness)].IsInvalidated == true);
        CHECK(distantReport.Channels[static_cast<usize>(EnvironmentFieldChannel::Wetness)].Reason ==
              EnvironmentInvalidationReason::WatershedChange);
    }
}

TEST_CASE("EG0 reports missing required sources by field, rule and source name and applies optional neutral values",
          "[procedural][environment][eg0]")
{
    const terrain::TerrainFieldGrid grid{ .Columns = 5, .Rows = 5, .SpacingXMetres = 2.0F, .SpacingZMetres = 2.0F };
    const Array<float32> elevations(terrain::GetTerrainSampleCount(grid), 10.0F);
    const EnvironmentTerrainSource terrainWithoutDrainage
    {
        .SourceRevision = 1,
        .SourceName = MakeId("terrain.height_only"),
        .Grid = grid,
        .DomainOriginSample = {0, 0},
        .ElevationMetres = elevations.AsView(),
        .ShouldComputeDrainage = false,
    };

    EnvironmentFieldSet fieldSet;
    REQUIRE(TryBuildEnvironmentFieldSet(
                {
                    .TerrainOrNull = &terrainWithoutDrainage,
                    .ClimateNormalsOrNull = nullptr,
                    .Parameters = EnvironmentFieldParameters::MakeDefault(),
                },
                fieldSet) == EnvironmentFieldStatus::Success);
    CHECK(fieldSet.HasTerrain() == true);
    CHECK(fieldSet.HasDrainage() == false);
    CHECK(fieldSet.HasClimateNormals() == false);

    const StaticArray<EnvironmentFieldRequirement, 4> requirements = {
        EnvironmentFieldRequirement
        {
            .Channel = EnvironmentFieldChannel::Slope,
            .RuleName = MakeId("cliff_rule"),
            .ExpectedSourceName = MakeId("terrain.height_only"),
            .MissingPolicy = { .Kind = EnvironmentFieldMissingPolicyKind::Required, .NeutralValue = 0.0F },
        },
        EnvironmentFieldRequirement
        {
            .Channel = EnvironmentFieldChannel::ClimateTemperatureNormal,
            .RuleName = MakeId("alpine_treeline"),
            .ExpectedSourceName = MakeId("climate.alpine_normals"),
            .MissingPolicy = { .Kind = EnvironmentFieldMissingPolicyKind::Required, .NeutralValue = 0.0F },
        },
        EnvironmentFieldRequirement
        {
            .Channel = EnvironmentFieldChannel::DrainageAccumulation,
            .RuleName = MakeId("riparian_corridor"),
            .ExpectedSourceName = MakeId("terrain.source_drainage"),
            .MissingPolicy = { .Kind = EnvironmentFieldMissingPolicyKind::Required, .NeutralValue = 0.0F },
        },
        EnvironmentFieldRequirement
        {
            .Channel = EnvironmentFieldChannel::ClimateWindXNormal,
            .RuleName = MakeId("wind_flagging"),
            .ExpectedSourceName = MakeId("climate.wind_normals"),
            .MissingPolicy = { .Kind = EnvironmentFieldMissingPolicyKind::OptionalNeutral, .NeutralValue = 2.5F },
        },
    };

    Array<EnvironmentMissingSourceDiagnostic> missing;
    CHECK(ValidateEnvironmentFieldRequirements(fieldSet, requirements, missing) ==
          EnvironmentFieldStatus::MissingRequiredSource);
    REQUIRE(missing.GetSize() == 2);
    CHECK(missing[0].Channel == EnvironmentFieldChannel::ClimateTemperatureNormal);
    CHECK(missing[0].FieldName.GetView() == "climate.temperature_normal");
    CHECK(missing[0].RuleName.GetView() == "alpine_treeline");
    CHECK(missing[0].ExpectedSourceName.GetView() == "climate.alpine_normals");

    CHECK(missing[1].Channel == EnvironmentFieldChannel::DrainageAccumulation);
    CHECK(missing[1].FieldName.GetView() == "terrain.drainage_accumulation");
    CHECK(missing[1].RuleName.GetView() == "riparian_corridor");
    CHECK(missing[1].ExpectedSourceName.GetView() == "terrain.source_drainage");

    // Rule-aware sampling returns MissingRequiredSource with diagnostic for unbound required channel.
    EnvironmentScalarSample sample{ .Value = 99.0F, .IsNeutralFallback = false };
    EnvironmentMissingSourceDiagnostic diagnostic;
    CHECK(fieldSet.TrySampleScalarForRule(requirements[1], 2.0, 2.0, sample, diagnostic) ==
          EnvironmentFieldStatus::MissingRequiredSource);
    CHECK(sample.Value == 99.0F);
    CHECK(diagnostic.FieldName.GetView() == "climate.temperature_normal");
    CHECK(diagnostic.RuleName.GetView() == "alpine_treeline");
    CHECK(diagnostic.ExpectedSourceName.GetView() == "climate.alpine_normals");

    // Optional channel with OptionalNeutral policy returns the declared neutral fallback.
    CHECK(fieldSet.TrySampleScalarForRule(requirements[3], 2.0, 2.0, sample, diagnostic) ==
          EnvironmentFieldStatus::Success);
    CHECK(sample.Value == 2.5F);
    CHECK(sample.IsNeutralFallback == true);

    // Direct TrySampleScalar on optional climate channel uses the descriptor's declared default neutral value.
    EnvironmentScalarSample defaultHumidity;
    REQUIRE(fieldSet.TrySampleScalar(EnvironmentFieldChannel::ClimateHumidityNormal, 2.0, 2.0, defaultHumidity) ==
            EnvironmentFieldStatus::Success);
    CHECK(defaultHumidity.Value == DEFAULT_ENVIRONMENT_CLIMATE_HUMIDITY_NEUTRAL);
    CHECK(defaultHumidity.IsNeutralFallback == true);
}

TEST_CASE(
    "EG0 handles authored climate normals, parameter/binding invalidation, opposing aspect and failure preservation",
    "[procedural][environment][eg0]")
{
    // Directly authored climate normals: regions supplied out of order are canonicalized by priority then ID.
    EnvironmentClimateNormals authored;
    authored.ClimateId = 11;
    authored.SourceRevision = 2;
    authored.ReferenceSeasonId = 3;
    authored.SourceName = MakeId("climate.authored");
    REQUIRE(weather_format::TryQuantizeWeatherBounds(-100.0, -100.0, 100.0, 100.0, authored.DomainWorld) == true);
    authored.DefaultNormals.TemperatureCelsius = 20.0F;

    EnvironmentClimateRegionNormals lowPriority;
    lowPriority.RegionId = 2;
    lowPriority.Priority = 1;
    REQUIRE(weather_format::TryQuantizeWeatherBounds(-50.0, -50.0, 50.0, 50.0, lowPriority.BoundsWorld) == true);
    lowPriority.FeatherMillimetres = 0;
    lowPriority.Normals.TemperatureCelsius = 12.0F;

    EnvironmentClimateRegionNormals highPriority;
    highPriority.RegionId = 5;
    highPriority.Priority = 4;
    REQUIRE(weather_format::TryQuantizeWeatherBounds(-20.0, -20.0, 20.0, 20.0, highPriority.BoundsWorld) == true);
    highPriority.FeatherMillimetres = 0;
    highPriority.Normals.TemperatureCelsius = 2.0F;

    REQUIRE(authored.Regions.TryAdd(lowPriority) == true);
    REQUIRE(authored.Regions.TryAdd(highPriority) == true);
    REQUIRE(TryFinalizeEnvironmentClimateNormals(authored) == EnvironmentFieldStatus::Success);
    REQUIRE(authored.Regions[0].RegionId == 5);
    REQUIRE(authored.Regions[1].RegionId == 2);

    // Duplicate region ID is rejected and preserves input.
    EnvironmentClimateNormals duplicate = authored;
    EnvironmentClimateRegionNormals duplicateRegion = lowPriority;
    duplicateRegion.RegionId = 5;
    REQUIRE(duplicate.Regions.TryAdd(duplicateRegion) == true);
    CHECK(TryFinalizeEnvironmentClimateNormals(duplicate) == EnvironmentFieldStatus::InvalidClimate);

    // Parameter change invalidates only Exposure (ParameterChanged); binding climate invalidates climate
    // (BindingChanged).
    const terrain::TerrainFieldGrid grid{ .Columns = 5, .Rows = 5, .SpacingXMetres = 2.0F, .SpacingZMetres = 2.0F };
    const Array<float32> ramp =
        BuildElevationGrid(grid, {0, 0}, [](float64 x, float64) { return static_cast<float32>(10.0 - (0.5 * x)); });
    const EnvironmentTerrainSource terrainSource
    {
        .SourceRevision = 1,
        .SourceName = MakeId("terrain.ramp"),
        .Grid = grid,
        .DomainOriginSample = {0, 0},
        .ElevationMetres = ramp.AsView(),
        .ShouldComputeDrainage = true,
    };

    EnvironmentFieldSet baseFieldSet;
    REQUIRE(TryBuildEnvironmentFieldSet(
                {
                    .TerrainOrNull = &terrainSource,
                    .ClimateNormalsOrNull = nullptr,
                    .Parameters = EnvironmentFieldParameters::MakeDefault(),
                },
                baseFieldSet) == EnvironmentFieldStatus::Success);

    EnvironmentFieldParameters rotatedSun = EnvironmentFieldParameters::MakeDefault();
    rotatedSun.Exposure.AzimuthRadians = 0.0F;
    EnvironmentFieldSet updated;
    EnvironmentInvalidationReport report;
    const terrain::TerrainSampleRegion noEditRegion{ .Minimum = {0, 0}, .Maximum = {0, 0} };
    REQUIRE(TryUpdateEnvironmentFieldSet(baseFieldSet,
                                         {
                                             .TerrainOrNull = &terrainSource,
                                             .ClimateNormalsOrNull = &authored,
                                             .Parameters = rotatedSun,
                                         },
                                         noEditRegion,
                                         updated,
                                         report) == EnvironmentFieldStatus::Success);
    CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::Exposure)].IsInvalidated == true);
    CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::Exposure)].Reason ==
          EnvironmentInvalidationReason::ParameterChanged);
    CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::Slope)].IsInvalidated == false);
    CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::ClimateTemperatureNormal)].IsInvalidated == true);
    CHECK(report.Channels[static_cast<usize>(EnvironmentFieldChannel::ClimateTemperatureNormal)].Reason ==
          EnvironmentInvalidationReason::BindingChanged);

    // High-priority region wins inside [-20, 20].
    EnvironmentScalarSample centerTemp;
    REQUIRE(updated.TrySampleScalar(EnvironmentFieldChannel::ClimateTemperatureNormal, 0.0, 0.0, centerTemp) ==
            EnvironmentFieldStatus::Success);
    CHECK(centerTemp.Value == Catch::Approx(2.0F).margin(1.0e-4F));

    // Opposing slopes at two adjacent columns cancel in circular aspect interpolation (IsDefined == false at midpoint).
    const terrain::TerrainFieldGrid opposingGrid
    {
        .Columns = 4,
        .Rows = 3,
        .SpacingXMetres = 1.0F,
        .SpacingZMetres = 1.0F,
    };
    // Column 0 = 0, Column 1 = 1 (faces West: -X), Column 2 = 1 (faces East: +X), Column 3 = 0.
    const Array<float32> opposingElevation{
        0.0F,
        1.0F,
        1.0F,
        0.0F,
        0.0F,
        1.0F,
        1.0F,
        0.0F,
        0.0F,
        1.0F,
        1.0F,
        0.0F,
    };
    const EnvironmentTerrainSource opposingSource
    {
        .SourceRevision = 1,
        .SourceName = MakeId("terrain.opposing"),
        .Grid = opposingGrid,
        .DomainOriginSample = {0, 0},
        .ElevationMetres = opposingElevation.AsView(),
        .ShouldComputeDrainage = false,
    };
    EnvironmentFieldParameters opposingParameters = EnvironmentFieldParameters::MakeDefault();
    opposingParameters.LocalRelief.RadiusMetres = 1.0F;
    EnvironmentFieldSet opposingFieldSet;
    REQUIRE(TryBuildEnvironmentFieldSet(
                {
                    .TerrainOrNull = &opposingSource,
                    .ClimateNormalsOrNull = nullptr,
                    .Parameters = opposingParameters,
                },
                opposingFieldSet) == EnvironmentFieldStatus::Success);
    EnvironmentAspectSample midpointAspect;
    REQUIRE(opposingFieldSet.TrySampleAspect(1.5, 1.0, midpointAspect) == EnvironmentFieldStatus::Success);
    CHECK(midpointAspect.IsDefined == false);
    CHECK(midpointAspect.Radians == 0.0F);

    // Outside-domain query preserves output.
    EnvironmentScalarSample preserved{ .Value = 77.0F, .IsNeutralFallback = false };
    CHECK(opposingFieldSet.TrySampleScalar(EnvironmentFieldChannel::Elevation, 100.0, 1.0, preserved) ==
          EnvironmentFieldStatus::OutsideDomain);
    CHECK(preserved.Value == 77.0F);
}
