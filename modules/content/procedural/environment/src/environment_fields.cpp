// Implementation of environment generation slice EG0: versioned spatial field
// sampling contract over Ludus::ContentTerrain and static long-term climate
// normals from Ludus::WeatherFormat. See environment_fields.h for contracts.

#include <ludus/content/procedural/environment/environment_fields.h>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <bit>
#include <span>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;
using foundation::FixedArray;
using foundation::StaticArray;
using terrain::TerrainAspectSample;
using terrain::TerrainCurvatureSample;
using terrain::TerrainDrainageSummary;
using terrain::TerrainFieldGrid;
using terrain::TerrainFieldStatus;
using terrain::TerrainFlowDirection;
using terrain::TerrainLocalReliefSample;
using terrain::TerrainSampleAddress;
using terrain::TerrainSampleRegion;
using weather_format::ClimateHeaderRecord;
using weather_format::ClimateRecordsView;
using weather_format::WeatherBoundsWorld;
using weather_format::WeatherByteReader;
using weather_format::WeatherChannel;
using weather_format::WeatherFormatStatus;
using weather_format::WeatherPresetRecord;
using weather_format::WeatherRegionRecord;
using weather_format::WeatherScheduleEntryRecord;
using weather_format::WeatherScheduleRecord;
using weather_format::WindProfileRecord;
using weather_format::WindSourceRecord;

constexpr std::string_view DEFAULT_TERRAIN_SOURCE_NAME = "terrain.heightfield";
constexpr std::string_view DEFAULT_CLIMATE_SOURCE_NAME = "climate.long_term_normals";
constexpr uint32 SLOPE_HALO_SAMPLES = 1;
constexpr uint32 ASPECT_HALO_SAMPLES = 1;
/// Central 3x3 interior stencil has radius 1; one-sided second difference at a domain border reads 2 samples inward.
constexpr uint32 CURVATURE_HALO_SAMPLES = 2;
constexpr uint32 DRAINAGE_LOCAL_HALO_SAMPLES = 1;
constexpr usize CELL_CORNER_COUNT = 4;
constexpr float64 ASPECT_FLAT_VECTOR_THRESHOLD = 1.0e-6;
constexpr float64 HALF_CELL = 0.5;
constexpr float64 MILLIMETRES_PER_METRE = static_cast<float64>(weather_format::LENGTH_CODES_PER_METRE);
constexpr float64 MILLIDEGREES_PER_CELSIUS = static_cast<float64>(weather_format::TEMPERATURE_CODES_PER_DEGREE);
constexpr float64 FRACTION_CODES_PER_UNIT = static_cast<float64>(weather_format::FRACTION_ONE);
constexpr float64 PRECIPITATION_CODES_PER_UNIT =
    static_cast<float64>(weather_format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR);
constexpr float64 MIN_TEMPERATURE_CELSIUS =
    static_cast<float64>(weather_format::MIN_TEMPERATURE_CODE) / MILLIDEGREES_PER_CELSIUS;
constexpr float64 MAX_TEMPERATURE_CELSIUS =
    static_cast<float64>(weather_format::MAX_TEMPERATURE_CODE) / MILLIDEGREES_PER_CELSIUS;
constexpr float64 MAX_PRECIPITATION_MM_PER_HOUR =
    static_cast<float64>(weather_format::MAX_PRECIPITATION_CODE) / PRECIPITATION_CODES_PER_UNIT;
constexpr float64 MAX_WIND_SPEED_METRES_PER_SECOND =
    static_cast<float64>(weather_format::MAX_WIND_COMPONENT_CODE) / MILLIMETRES_PER_METRE;

constexpr uint8 CHANNEL_DIGEST_DOMAIN_TAG = 1;
constexpr uint8 CACHE_KEY_DOMAIN_TAG = 2;
constexpr uint8 CLIMATE_NORMALS_DOMAIN_TAG = 3;
constexpr uint8 TERRAIN_ELEVATION_DOMAIN_TAG = 4;

struct AxisHalo final
{
    uint32 X = 0;
    uint32 Z = 0;
};

struct ValidatedHalos final
{
    AxisHalo Relief{};
    AxisHalo Exposure{};
};

struct GridRectangle final
{
    uint32 StartX = 0;
    uint32 StartZ = 0;
    uint32 Width = 0;
    uint32 Height = 0;
};

struct WindowCopyLayout final
{
    uint32 WindowColumns = 0;
    uint32 SourceOffsetX = 0;
    uint32 SourceOffsetZ = 0;
    uint32 DestinationOffsetX = 0;
    uint32 DestinationOffsetZ = 0;
    uint32 Width = 0;
    uint32 Height = 0;
    uint32 DestinationColumns = 0;
};

struct WorldPositionMillimetres final
{
    float64 X = 0.0;
    float64 Z = 0.0;
};

struct WorldPositionMetres final
{
    float64 X = 0.0;
    float64 Z = 0.0;
};

struct ContinuousCellLocation final
{
    uint32 CellX = 0;
    uint32 CellZ = 0;
    float64 FractionX = 0.0;
    float64 FractionZ = 0.0;
};

struct LocalChannelRegionRequest final
{
    uint32 TileOffsetX = 0;
    uint32 TileOffsetZ = 0;
    uint32 DestinationColumns = 0;
    GridRectangle Target{};
    AxisHalo Halo{};
    EnvironmentFieldChannel Channel = EnvironmentFieldChannel::Elevation;
};

[[nodiscard]] constexpr usize ToChannelIndex(EnvironmentFieldChannel channel) noexcept
{
    return static_cast<usize>(channel);
}

[[nodiscard]] constexpr bool IsValidChannel(EnvironmentFieldChannel channel) noexcept
{
    return ToChannelIndex(channel) < ENVIRONMENT_FIELD_CHANNEL_COUNT;
}

[[nodiscard]] EnvironmentIdentifier MakeIdentifier(std::string_view text) noexcept
{
    EnvironmentIdentifier result;
    const foundation::StringStatus status = result.TryAssign(text);
    LUDUS_ASSERT(status == foundation::StringStatus::Ok);
    (void)status;
    return result;
}

[[nodiscard]] bool TryAssignIdentifier(std::string_view text, EnvironmentIdentifier& outIdentifier) noexcept
{
    EnvironmentIdentifier candidate;
    if (candidate.TryAssign(text) != foundation::StringStatus::Ok)
    {
        return false;
    }
    outIdentifier = candidate;
    return true;
}

[[nodiscard]] EnvironmentFieldStatus MapTerrainFieldStatus(TerrainFieldStatus status) noexcept
{
    switch (status)
    {
        case TerrainFieldStatus::Success:
            return EnvironmentFieldStatus::Success;
        case TerrainFieldStatus::InvalidGrid:
            return EnvironmentFieldStatus::InvalidGrid;
        case TerrainFieldStatus::InvalidStorage:
            return EnvironmentFieldStatus::InvalidStorage;
        case TerrainFieldStatus::NonFiniteInput:
            return EnvironmentFieldStatus::NonFiniteInput;
        case TerrainFieldStatus::InvalidArgument:
            return EnvironmentFieldStatus::InvalidArgument;
        case TerrainFieldStatus::AllocationFailed:
            return EnvironmentFieldStatus::AllocationFailed;
    }
    return EnvironmentFieldStatus::InvalidArgument;
}

[[nodiscard]] float32 CanonicalizeZeroFloat32(float32 value) noexcept
{
    return value == 0 ? 0 : value;
}

[[nodiscard]] float64 CanonicalizeZeroFloat64(float64 value) noexcept
{
    return value == 0.0 ? 0.0 : value;
}

void WriteFloat32(GenerationByteWriter& inoutWriter, float32 value) noexcept
{
    inoutWriter.WriteUInt32(std::bit_cast<uint32>(CanonicalizeZeroFloat32(value)));
}

void WriteFloat64(GenerationByteWriter& inoutWriter, float64 value) noexcept
{
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(CanonicalizeZeroFloat64(value)));
}

void WriteInt64(GenerationByteWriter& inoutWriter, int64 value) noexcept
{
    inoutWriter.WriteUInt64(static_cast<uint64>(value));
}

void WriteString(GenerationByteWriter& inoutWriter, std::string_view text) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(text.size()));
    for (const char character : text)
    {
        inoutWriter.WriteUInt8(static_cast<uint8>(character));
    }
}

void WriteClimateChannelNormals(GenerationByteWriter& inoutWriter,
                                const EnvironmentClimateChannelNormals& normals) noexcept
{
    WriteFloat32(inoutWriter, normals.TemperatureCelsius);
    WriteFloat32(inoutWriter, normals.RelativeHumidity);
    WriteFloat32(inoutWriter, normals.PrecipitationMillimetresPerHour);
    WriteFloat32(inoutWriter, normals.CloudCoverage);
    WriteFloat32(inoutWriter, normals.GroundWindXMetresPerSecond);
    WriteFloat32(inoutWriter, normals.GroundWindZMetresPerSecond);
}

void WriteWeatherBounds(GenerationByteWriter& inoutWriter, const WeatherBoundsWorld& bounds) noexcept
{
    WriteInt64(inoutWriter, bounds.MinimumX);
    WriteInt64(inoutWriter, bounds.MinimumZ);
    WriteInt64(inoutWriter, bounds.MaximumX);
    WriteInt64(inoutWriter, bounds.MaximumZ);
}

[[nodiscard]] bool AreClimateChannelNormalsValid(const EnvironmentClimateChannelNormals& normals) noexcept
{
    if (math::IsFinite(normals.TemperatureCelsius) == false || math::IsFinite(normals.RelativeHumidity) == false ||
        math::IsFinite(normals.PrecipitationMillimetresPerHour) == false ||
        math::IsFinite(normals.CloudCoverage) == false || math::IsFinite(normals.GroundWindXMetresPerSecond) == false ||
        math::IsFinite(normals.GroundWindZMetresPerSecond) == false)
    {
        return false;
    }
    const float64 temperature = static_cast<float64>(normals.TemperatureCelsius);
    const float64 humidity = static_cast<float64>(normals.RelativeHumidity);
    const float64 precipitation = static_cast<float64>(normals.PrecipitationMillimetresPerHour);
    const float64 clouds = static_cast<float64>(normals.CloudCoverage);
    const float64 windX = static_cast<float64>(normals.GroundWindXMetresPerSecond);
    const float64 windZ = static_cast<float64>(normals.GroundWindZMetresPerSecond);
    return temperature >= MIN_TEMPERATURE_CELSIUS && temperature <= MAX_TEMPERATURE_CELSIUS && humidity >= 0.0 &&
           humidity <= 1.0 && precipitation >= 0.0 && precipitation <= MAX_PRECIPITATION_MM_PER_HOUR && clouds >= 0.0 &&
           clouds <= 1.0 && math::Abs(windX) <= MAX_WIND_SPEED_METRES_PER_SECOND &&
           math::Abs(windZ) <= MAX_WIND_SPEED_METRES_PER_SECOND;
}

[[nodiscard]] bool IsClimateRegionBefore(const EnvironmentClimateRegionNormals& left,
                                         const EnvironmentClimateRegionNormals& right) noexcept
{
    return left.Priority != right.Priority ? left.Priority > right.Priority : left.RegionId < right.RegionId;
}

[[nodiscard]] bool TryComputeClimateNormalsDigest(const EnvironmentClimateNormals& normals,
                                                  GenerationDigest& outDigest) noexcept
{
    GenerationByteWriter writer;
    writer.WriteUInt8(CLIMATE_NORMALS_DOMAIN_TAG);
    writer.WriteUInt32(ENVIRONMENT_FIELDS_CONTRACT_VERSION);
    writer.WriteUInt32(normals.ClimateId);
    writer.WriteUInt64(normals.SourceRevision);
    writer.WriteUInt32(normals.ReferenceSeasonId);
    WriteString(writer, normals.SourceName.GetView());
    WriteWeatherBounds(writer, normals.DomainWorld);
    WriteClimateChannelNormals(writer, normals.DefaultNormals);
    writer.WriteUInt32(static_cast<uint32>(normals.Regions.GetSize()));
    for (usize index = 0; index < normals.Regions.GetSize(); ++index)
    {
        const EnvironmentClimateRegionNormals& region = normals.Regions[index];
        writer.WriteUInt32(region.RegionId);
        writer.WriteInt32(region.Priority);
        WriteWeatherBounds(writer, region.BoundsWorld);
        writer.WriteUInt32(region.FeatherMillimetres);
        WriteClimateChannelNormals(writer, region.Normals);
    }
    if (writer.HasFailed() == true)
    {
        return false;
    }
    outDigest = writer.ComputeDigest();
    return true;
}

[[nodiscard]] EnvironmentFieldUnits GetChannelUnits(EnvironmentFieldChannel channel) noexcept
{
    switch (channel)
    {
        case EnvironmentFieldChannel::Elevation:
        case EnvironmentFieldChannel::LocalRelief:
        case EnvironmentFieldChannel::LocalReliefSpan:
        case EnvironmentFieldChannel::DrainageFilledElevation:
            return EnvironmentFieldUnits::Metres;
        case EnvironmentFieldChannel::Slope:
            return EnvironmentFieldUnits::RiseOverRun;
        case EnvironmentFieldChannel::Aspect:
            return EnvironmentFieldUnits::RadiansClockwiseFromNorth;
        case EnvironmentFieldChannel::MeanCurvature:
        case EnvironmentFieldChannel::ProfileCurvature:
        case EnvironmentFieldChannel::TangentialCurvature:
            return EnvironmentFieldUnits::InverseMetres;
        case EnvironmentFieldChannel::Exposure:
        case EnvironmentFieldChannel::Wetness:
        case EnvironmentFieldChannel::ClimateHumidityNormal:
        case EnvironmentFieldChannel::ClimateCloudCoverageNormal:
            return EnvironmentFieldUnits::UnitFraction;
        case EnvironmentFieldChannel::DrainageAccumulation:
            return EnvironmentFieldUnits::SampleCount;
        case EnvironmentFieldChannel::DrainageFlowDirection:
            return EnvironmentFieldUnits::CategoricalFlowDirection;
        case EnvironmentFieldChannel::ClimateTemperatureNormal:
            return EnvironmentFieldUnits::DegreesCelsius;
        case EnvironmentFieldChannel::ClimatePrecipitationNormal:
            return EnvironmentFieldUnits::MillimetresPerHour;
        case EnvironmentFieldChannel::ClimateWindXNormal:
        case EnvironmentFieldChannel::ClimateWindZNormal:
            return EnvironmentFieldUnits::MetresPerSecond;
    }
    return EnvironmentFieldUnits::Metres;
}

[[nodiscard]] EnvironmentFieldSpace GetChannelSpace(EnvironmentFieldChannel channel) noexcept
{
    return IsEnvironmentClimateChannel(channel) == true ? EnvironmentFieldSpace::WorldPlanar
                                                        : EnvironmentFieldSpace::TerrainWorldPlanar;
}

[[nodiscard]] EnvironmentFieldInterpolation GetChannelInterpolation(EnvironmentFieldChannel channel) noexcept
{
    if (IsEnvironmentClimateChannel(channel) == true)
    {
        return EnvironmentFieldInterpolation::ClimateRegionSmoothstep;
    }
    switch (channel)
    {
        case EnvironmentFieldChannel::Elevation:
            return EnvironmentFieldInterpolation::PiecewisePlanarSurface;
        case EnvironmentFieldChannel::Aspect:
            return EnvironmentFieldInterpolation::CircularBilinearWithFlatGuard;
        case EnvironmentFieldChannel::DrainageFlowDirection:
            return EnvironmentFieldInterpolation::NearestCategorical;
        case EnvironmentFieldChannel::LocalRelief:
        case EnvironmentFieldChannel::LocalReliefSpan:
        case EnvironmentFieldChannel::Slope:
        case EnvironmentFieldChannel::MeanCurvature:
        case EnvironmentFieldChannel::ProfileCurvature:
        case EnvironmentFieldChannel::TangentialCurvature:
        case EnvironmentFieldChannel::Exposure:
        case EnvironmentFieldChannel::DrainageFilledElevation:
        case EnvironmentFieldChannel::DrainageAccumulation:
        case EnvironmentFieldChannel::Wetness:
            return EnvironmentFieldInterpolation::Bilinear;
        case EnvironmentFieldChannel::ClimateTemperatureNormal:
        case EnvironmentFieldChannel::ClimateHumidityNormal:
        case EnvironmentFieldChannel::ClimatePrecipitationNormal:
        case EnvironmentFieldChannel::ClimateCloudCoverageNormal:
        case EnvironmentFieldChannel::ClimateWindXNormal:
        case EnvironmentFieldChannel::ClimateWindZNormal:
            return EnvironmentFieldInterpolation::ClimateRegionSmoothstep;
    }
    return EnvironmentFieldInterpolation::Bilinear;
}

[[nodiscard]] EnvironmentFieldMissingPolicy GetDefaultMissingPolicy(EnvironmentFieldChannel channel) noexcept
{
    switch (channel)
    {
        case EnvironmentFieldChannel::ClimateTemperatureNormal:
            return
            {
                .Kind = EnvironmentFieldMissingPolicyKind::OptionalNeutral,
                .NeutralValue = DEFAULT_ENVIRONMENT_CLIMATE_TEMPERATURE_NEUTRAL_CELSIUS,
            };
        case EnvironmentFieldChannel::ClimateHumidityNormal:
            return
            {
                .Kind = EnvironmentFieldMissingPolicyKind::OptionalNeutral,
                .NeutralValue = DEFAULT_ENVIRONMENT_CLIMATE_HUMIDITY_NEUTRAL,
            };
        case EnvironmentFieldChannel::ClimatePrecipitationNormal:
            return
            {
                .Kind = EnvironmentFieldMissingPolicyKind::OptionalNeutral,
                .NeutralValue = DEFAULT_ENVIRONMENT_CLIMATE_PRECIPITATION_NEUTRAL_MM_PER_HOUR,
            };
        case EnvironmentFieldChannel::ClimateCloudCoverageNormal:
            return
            {
                .Kind = EnvironmentFieldMissingPolicyKind::OptionalNeutral,
                .NeutralValue = DEFAULT_ENVIRONMENT_CLIMATE_CLOUD_COVERAGE_NEUTRAL,
            };
        case EnvironmentFieldChannel::ClimateWindXNormal:
        case EnvironmentFieldChannel::ClimateWindZNormal:
            return
            {
                .Kind = EnvironmentFieldMissingPolicyKind::OptionalNeutral,
                .NeutralValue = DEFAULT_ENVIRONMENT_CLIMATE_WIND_NEUTRAL_METRES_PER_SECOND,
            };
        case EnvironmentFieldChannel::Elevation:
        case EnvironmentFieldChannel::LocalRelief:
        case EnvironmentFieldChannel::LocalReliefSpan:
        case EnvironmentFieldChannel::Slope:
        case EnvironmentFieldChannel::Aspect:
        case EnvironmentFieldChannel::MeanCurvature:
        case EnvironmentFieldChannel::ProfileCurvature:
        case EnvironmentFieldChannel::TangentialCurvature:
        case EnvironmentFieldChannel::Exposure:
        case EnvironmentFieldChannel::DrainageFilledElevation:
        case EnvironmentFieldChannel::DrainageFlowDirection:
        case EnvironmentFieldChannel::DrainageAccumulation:
        case EnvironmentFieldChannel::Wetness:
            return { .Kind = EnvironmentFieldMissingPolicyKind::Required, .NeutralValue = 0 };
    }
    return { .Kind = EnvironmentFieldMissingPolicyKind::Required, .NeutralValue = 0 };
}

[[nodiscard]] EnvironmentFieldDescriptor MakeDefaultDescriptor(EnvironmentFieldChannel channel) noexcept
{
    EnvironmentFieldDescriptor descriptor;
    descriptor.ContractVersion = ENVIRONMENT_FIELDS_CONTRACT_VERSION;
    descriptor.Channel = channel;
    descriptor.Units = GetChannelUnits(channel);
    descriptor.Space = GetChannelSpace(channel);
    descriptor.Interpolation = GetChannelInterpolation(channel);
    descriptor.MissingPolicy = GetDefaultMissingPolicy(channel);
    descriptor.SourceName = IsEnvironmentClimateChannel(channel) == true ? MakeIdentifier(DEFAULT_CLIMATE_SOURCE_NAME)
                                                                         : MakeIdentifier(DEFAULT_TERRAIN_SOURCE_NAME);
    if (IsEnvironmentClimateChannel(channel) == true)
    {
        descriptor.Neighborhood.Support = EnvironmentFieldSupportKind::RegionalBounds;
    }
    else if (IsEnvironmentDrainageChannel(channel) == true)
    {
        descriptor.Neighborhood.Support = EnvironmentFieldSupportKind::WholeDrainageDomain;
    }
    else if (channel == EnvironmentFieldChannel::Elevation)
    {
        descriptor.Neighborhood.Support = EnvironmentFieldSupportKind::Point;
    }
    else
    {
        descriptor.Neighborhood.Support = EnvironmentFieldSupportKind::LocalStencil;
    }
    return descriptor;
}

[[nodiscard]] bool ValidateMissingPolicies(
    const StaticArray<EnvironmentFieldMissingPolicy, ENVIRONMENT_FIELD_CHANNEL_COUNT>& policies) noexcept
{
    for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
    {
        if (math::IsFinite(policies[index].NeutralValue) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] EnvironmentFieldStatus ValidateParameters(const TerrainFieldGrid& grid,
                                                        const EnvironmentFieldParameters& parameters,
                                                        ValidatedHalos& outHalos) noexcept
{
    if (ValidateMissingPolicies(parameters.MissingPolicies) == false)
    {
        return EnvironmentFieldStatus::NonFiniteInput;
    }
    if (math::IsFinite(parameters.Aspect.MinimumSlope) == false ||
        math::IsFinite(parameters.Curvature.MinimumSlope) == false ||
        math::IsFinite(parameters.Wetness.MinimumIndex) == false ||
        math::IsFinite(parameters.Wetness.MaximumIndex) == false ||
        math::IsFinite(parameters.Wetness.MinimumSlope) == false)
    {
        return EnvironmentFieldStatus::NonFiniteInput;
    }
    if (parameters.Aspect.MinimumSlope < 0 || parameters.Curvature.MinimumSlope < 0 ||
        parameters.Wetness.MaximumIndex <= parameters.Wetness.MinimumIndex || parameters.Wetness.MinimumSlope <= 0)
    {
        return EnvironmentFieldStatus::InvalidArgument;
    }
    ValidatedHalos halos;
    const TerrainFieldStatus reliefStatus =
        terrain::TryGetTerrainLocalReliefHaloSamples(grid, parameters.LocalRelief, halos.Relief.X, halos.Relief.Z);
    if (reliefStatus != TerrainFieldStatus::Success)
    {
        return MapTerrainFieldStatus(reliefStatus);
    }
    const TerrainFieldStatus exposureStatus =
        terrain::TryGetTerrainExposureHaloSamples(grid, parameters.Exposure, halos.Exposure.X, halos.Exposure.Z);
    if (exposureStatus != TerrainFieldStatus::Success)
    {
        return MapTerrainFieldStatus(exposureStatus);
    }
    outHalos = halos;
    return EnvironmentFieldStatus::Success;
}

[[nodiscard]] EnvironmentFieldStatus ValidateTerrainSource(const EnvironmentTerrainSource& source) noexcept
{
    if (source.SourceRevision == 0)
    {
        return EnvironmentFieldStatus::InvalidArgument;
    }
    if (terrain::IsTerrainFieldGridValid(source.Grid) == false)
    {
        return EnvironmentFieldStatus::InvalidGrid;
    }
    if (math::IsFinite(source.WorldOriginXMetres) == false || math::IsFinite(source.WorldOriginZMetres) == false)
    {
        return EnvironmentFieldStatus::NonFiniteInput;
    }
    int64 maximumX = 0;
    int64 maximumZ = 0;
    if (foundation::TryAdd(source.DomainOriginSample.X, static_cast<int64>(source.Grid.Columns - 1), maximumX) ==
            false ||
        foundation::TryAdd(source.DomainOriginSample.Z, static_cast<int64>(source.Grid.Rows - 1), maximumZ) == false)
    {
        return EnvironmentFieldStatus::InvalidArgument;
    }
    const usize samples = terrain::GetTerrainSampleCount(source.Grid);
    if (source.ElevationMetres.IsValid() == false || source.ElevationMetres.GetSize() != samples)
    {
        return EnvironmentFieldStatus::InvalidStorage;
    }
    for (usize index = 0; index < samples; ++index)
    {
        if (math::IsFinite(source.ElevationMetres[index]) == false)
        {
            return EnvironmentFieldStatus::NonFiniteInput;
        }
    }
    return EnvironmentFieldStatus::Success;
}

[[nodiscard]] EnvironmentFieldStatus ValidateClimateNormals(const EnvironmentClimateNormals& normals) noexcept
{
    if (normals.ClimateId == 0 || normals.SourceRevision == 0 ||
        weather_format::IsWeatherBoundsValid(normals.DomainWorld) == false ||
        AreClimateChannelNormalsValid(normals.DefaultNormals) == false)
    {
        return EnvironmentFieldStatus::InvalidClimate;
    }
    for (usize index = 0; index < normals.Regions.GetSize(); ++index)
    {
        const EnvironmentClimateRegionNormals& region = normals.Regions[index];
        if (region.RegionId == 0 || weather_format::IsWeatherBoundsValid(region.BoundsWorld) == false ||
            weather_format::IsWeatherBoundsContained(region.BoundsWorld, normals.DomainWorld) == false ||
            AreClimateChannelNormalsValid(region.Normals) == false)
        {
            return EnvironmentFieldStatus::InvalidClimate;
        }
        if (index > 0)
        {
            const EnvironmentClimateRegionNormals& previous = normals.Regions[index - 1];
            if (IsClimateRegionBefore(previous, region) == false)
            {
                return EnvironmentFieldStatus::InvalidClimate;
            }
        }
        for (usize earlier = 0; earlier < index; ++earlier)
        {
            if (normals.Regions[earlier].RegionId == region.RegionId)
            {
                return EnvironmentFieldStatus::InvalidClimate;
            }
        }
    }
    GenerationDigest expectedDigest;
    if (TryComputeClimateNormalsDigest(normals, expectedDigest) == false)
    {
        return EnvironmentFieldStatus::AllocationFailed;
    }
    if (normals.SourceDigest != expectedDigest)
    {
        return EnvironmentFieldStatus::InvalidClimate;
    }
    return EnvironmentFieldStatus::Success;
}

[[nodiscard]] bool TryComputeTerrainElevationDigest(const EnvironmentTerrainSource& source,
                                                    GenerationDigest& outDigest) noexcept
{
    GenerationByteWriter writer;
    writer.WriteUInt8(TERRAIN_ELEVATION_DOMAIN_TAG);
    writer.WriteUInt32(ENVIRONMENT_FIELDS_CONTRACT_VERSION);
    writer.WriteUInt32(source.Grid.Columns);
    writer.WriteUInt32(source.Grid.Rows);
    WriteFloat32(writer, source.Grid.SpacingXMetres);
    WriteFloat32(writer, source.Grid.SpacingZMetres);
    WriteInt64(writer, source.DomainOriginSample.X);
    WriteInt64(writer, source.DomainOriginSample.Z);
    WriteFloat64(writer, source.WorldOriginXMetres);
    WriteFloat64(writer, source.WorldOriginZMetres);
    for (usize index = 0; index < source.ElevationMetres.GetSize(); ++index)
    {
        WriteFloat32(writer, source.ElevationMetres[index]);
    }
    if (writer.HasFailed() == true)
    {
        return false;
    }
    outDigest = writer.ComputeDigest();
    return true;
}

void WriteDescriptorToWriter(GenerationByteWriter& inoutWriter, const EnvironmentFieldDescriptor& descriptor) noexcept
{
    inoutWriter.WriteUInt32(descriptor.ContractVersion);
    inoutWriter.WriteUInt8(static_cast<uint8>(descriptor.Channel));
    inoutWriter.WriteUInt8(static_cast<uint8>(descriptor.Units));
    inoutWriter.WriteUInt8(static_cast<uint8>(descriptor.Space));
    WriteInt64(inoutWriter, descriptor.Extent.OriginSample.X);
    WriteInt64(inoutWriter, descriptor.Extent.OriginSample.Z);
    inoutWriter.WriteUInt32(descriptor.Extent.Columns);
    inoutWriter.WriteUInt32(descriptor.Extent.Rows);
    WriteFloat64(inoutWriter, descriptor.Extent.MinimumXMetres);
    WriteFloat64(inoutWriter, descriptor.Extent.MinimumZMetres);
    WriteFloat64(inoutWriter, descriptor.Extent.MaximumXMetres);
    WriteFloat64(inoutWriter, descriptor.Extent.MaximumZMetres);
    inoutWriter.WriteUInt64(descriptor.SourceRevision);
    inoutWriter.WriteUInt32(descriptor.SourceAssetId);
    inoutWriter.WriteDigest(descriptor.SourceDigest);
    WriteString(inoutWriter, descriptor.SourceName.GetView());
    WriteFloat32(inoutWriter, descriptor.SpacingXMetres);
    WriteFloat32(inoutWriter, descriptor.SpacingZMetres);
    inoutWriter.WriteUInt8(static_cast<uint8>(descriptor.Interpolation));
    inoutWriter.WriteUInt8(static_cast<uint8>(descriptor.Neighborhood.Support));
    inoutWriter.WriteUInt32(descriptor.Neighborhood.HaloSamplesX);
    inoutWriter.WriteUInt32(descriptor.Neighborhood.HaloSamplesZ);
    WriteFloat32(inoutWriter, descriptor.Neighborhood.SupportRadiusMetres);
    inoutWriter.WriteUInt8(static_cast<uint8>(descriptor.MissingPolicy.Kind));
    WriteFloat32(inoutWriter, descriptor.MissingPolicy.NeutralValue);
    inoutWriter.WriteUInt8(descriptor.IsBound == true ? 1 : 0);
}

void WriteParametersToWriter(GenerationByteWriter& inoutWriter, const EnvironmentFieldParameters& parameters) noexcept
{
    inoutWriter.WriteUInt32(terrain::TERRAIN_FIELDS_LAYOUT_VERSION);
    inoutWriter.WriteUInt32(terrain::TERRAIN_ATTRIBUTES_LAYOUT_VERSION);
    inoutWriter.WriteUInt32(parameters.ReferenceSeasonId);
    WriteFloat32(inoutWriter, parameters.Aspect.MinimumSlope);
    WriteFloat32(inoutWriter, parameters.Curvature.MinimumSlope);
    WriteFloat32(inoutWriter, parameters.LocalRelief.RadiusMetres);
    WriteFloat32(inoutWriter, parameters.Exposure.AzimuthRadians);
    WriteFloat32(inoutWriter, parameters.Exposure.ElevationRadians);
    WriteFloat32(inoutWriter, parameters.Exposure.HorizonSearchDistanceMetres);
    WriteFloat32(inoutWriter, parameters.Wetness.MinimumIndex);
    WriteFloat32(inoutWriter, parameters.Wetness.MaximumIndex);
    WriteFloat32(inoutWriter, parameters.Wetness.MinimumSlope);
}

/// Extract a rectangular sub-window from a row-major source elevation grid into outWindow.
[[nodiscard]] bool TryExtractElevationWindow(const TerrainFieldGrid& sourceGrid,
                                             BorrowedView<const float32> sourceElevation,
                                             GridRectangle window,
                                             Array<float32>& outWindow) noexcept
{
    const usize count = static_cast<usize>(window.Width) * window.Height;
    if (outWindow.TryResize(count) == false)
    {
        return false;
    }
    for (uint32 row = 0; row < window.Height; ++row)
    {
        const usize sourceRowStart = (static_cast<usize>(window.StartZ + row) * sourceGrid.Columns) + window.StartX;
        const usize destinationRowStart = static_cast<usize>(row) * window.Width;
        for (uint32 column = 0; column < window.Width; ++column)
        {
            outWindow[destinationRowStart + column] = sourceElevation[sourceRowStart + column];
        }
    }
    return true;
}

/// Copy a sub-rectangle out of a computed window into a destination grid of DestinationColumns width.
template <typename SourceType, typename ElementType>
void CopyWindowRectangle(BorrowedView<SourceType> windowData,
                         const WindowCopyLayout& layout,
                         Array<ElementType>& inoutDestination) noexcept
{
    for (uint32 row = 0; row < layout.Height; ++row)
    {
        const usize sourceStart =
            (static_cast<usize>(layout.SourceOffsetZ + row) * layout.WindowColumns) + layout.SourceOffsetX;
        const usize destinationStart =
            (static_cast<usize>(layout.DestinationOffsetZ + row) * layout.DestinationColumns) +
            layout.DestinationOffsetX;
        for (uint32 column = 0; column < layout.Width; ++column)
        {
            inoutDestination[destinationStart + column] = windowData[sourceStart + column];
        }
    }
}

/// Compute feathered coverage in [0, 1] matching WeatherFormat / GameplayWeather's inward smoothstep.
[[nodiscard]] float64 EvaluateRegionCoverage(const WeatherBoundsWorld& bounds,
                                             uint32 featherMillimetres,
                                             WorldPositionMillimetres position) noexcept
{
    const float64 minimumX = static_cast<float64>(bounds.MinimumX);
    const float64 minimumZ = static_cast<float64>(bounds.MinimumZ);
    const float64 maximumX = static_cast<float64>(bounds.MaximumX);
    const float64 maximumZ = static_cast<float64>(bounds.MaximumZ);
    if (position.X < minimumX || position.X > maximumX || position.Z < minimumZ || position.Z > maximumZ)
    {
        return 0.0;
    }
    if (featherMillimetres == 0)
    {
        return 1.0;
    }
    const float64 distanceX = math::Min(position.X - minimumX, maximumX - position.X);
    const float64 distanceZ = math::Min(position.Z - minimumZ, maximumZ - position.Z);
    const float64 distance = math::Min(distanceX, distanceZ);
    if (distance <= 0.0)
    {
        return 0.0;
    }
    const float64 feather = static_cast<float64>(featherMillimetres);
    if (distance >= feather)
    {
        return 1.0;
    }
    return math::SmoothStep01(distance / feather);
}

[[nodiscard]] float32 ReadClimateChannelValue(const EnvironmentClimateChannelNormals& normals,
                                              EnvironmentFieldChannel channel) noexcept
{
    switch (channel)
    {
        case EnvironmentFieldChannel::ClimateTemperatureNormal:
            return normals.TemperatureCelsius;
        case EnvironmentFieldChannel::ClimateHumidityNormal:
            return normals.RelativeHumidity;
        case EnvironmentFieldChannel::ClimatePrecipitationNormal:
            return normals.PrecipitationMillimetresPerHour;
        case EnvironmentFieldChannel::ClimateCloudCoverageNormal:
            return normals.CloudCoverage;
        case EnvironmentFieldChannel::ClimateWindXNormal:
            return normals.GroundWindXMetresPerSecond;
        case EnvironmentFieldChannel::ClimateWindZNormal:
            return normals.GroundWindZMetresPerSecond;
        case EnvironmentFieldChannel::Elevation:
        case EnvironmentFieldChannel::LocalRelief:
        case EnvironmentFieldChannel::LocalReliefSpan:
        case EnvironmentFieldChannel::Slope:
        case EnvironmentFieldChannel::Aspect:
        case EnvironmentFieldChannel::MeanCurvature:
        case EnvironmentFieldChannel::ProfileCurvature:
        case EnvironmentFieldChannel::TangentialCurvature:
        case EnvironmentFieldChannel::Exposure:
        case EnvironmentFieldChannel::DrainageFilledElevation:
        case EnvironmentFieldChannel::DrainageFlowDirection:
        case EnvironmentFieldChannel::DrainageAccumulation:
        case EnvironmentFieldChannel::Wetness:
            return 0;
    }
    return 0;
}

[[nodiscard]] EnvironmentFieldStatus SampleClimateNormalsChannel(const EnvironmentClimateNormals& normals,
                                                                 EnvironmentFieldChannel channel,
                                                                 WorldPositionMetres positionWorld,
                                                                 float32& outValue) noexcept
{
    const WorldPositionMillimetres positionMillimetres
    {
        .X = positionWorld.X * MILLIMETRES_PER_METRE,
        .Z = positionWorld.Z * MILLIMETRES_PER_METRE,
    };
    if (math::IsFinite(positionMillimetres.X) == false || math::IsFinite(positionMillimetres.Z) == false)
    {
        return EnvironmentFieldStatus::NonFiniteInput;
    }
    if (positionMillimetres.X < static_cast<float64>(normals.DomainWorld.MinimumX) ||
        positionMillimetres.X > static_cast<float64>(normals.DomainWorld.MaximumX) ||
        positionMillimetres.Z < static_cast<float64>(normals.DomainWorld.MinimumZ) ||
        positionMillimetres.Z > static_cast<float64>(normals.DomainWorld.MaximumZ))
    {
        return EnvironmentFieldStatus::OutsideDomain;
    }

    float64 remainingWeight = 1.0;
    float64 weightedSum = 0.0;
    for (usize index = 0; index < normals.Regions.GetSize(); ++index)
    {
        const EnvironmentClimateRegionNormals& region = normals.Regions[index];
        const float64 coverage =
            EvaluateRegionCoverage(region.BoundsWorld, region.FeatherMillimetres, positionMillimetres);
        if (coverage <= 0.0)
        {
            continue;
        }
        const float64 claimed = remainingWeight * coverage;
        weightedSum += claimed * static_cast<float64>(ReadClimateChannelValue(region.Normals, channel));
        remainingWeight -= claimed;
        if (remainingWeight <= 0.0)
        {
            remainingWeight = 0.0;
            break;
        }
    }
    weightedSum += remainingWeight * static_cast<float64>(ReadClimateChannelValue(normals.DefaultNormals, channel));
    outValue = static_cast<float32>(weightedSum);
    return EnvironmentFieldStatus::Success;
}

[[nodiscard]] EnvironmentClimateChannelNormals
ComputeScheduleCycleNormals(BorrowedView<const WeatherPresetRecord> presets,
                            BorrowedView<const WeatherScheduleEntryRecord> entries,
                            const WeatherScheduleRecord& schedule) noexcept
{
    float64 totalTicks = 0.0;
    float64 temperatureSum = 0.0;
    float64 humiditySum = 0.0;
    float64 precipitationSum = 0.0;
    float64 cloudCoverageSum = 0.0;
    float64 windXSum = 0.0;
    float64 windZSum = 0.0;

    const uint32 loopStart = schedule.LoopStartEntry;
    const uint32 loopCount = schedule.EntryCount - loopStart;
    for (uint32 offset = 0; offset < loopCount; ++offset)
    {
        const WeatherScheduleEntryRecord& entry = entries[schedule.FirstEntry + loopStart + offset];
        const uint32 nextOffset = (offset + 1) % loopCount;
        const WeatherScheduleEntryRecord& nextEntry = entries[schedule.FirstEntry + loopStart + nextOffset];
        const WeatherPresetRecord& heldPreset = presets[entry.PresetIndex];
        const WeatherPresetRecord& nextPreset = presets[nextEntry.PresetIndex];

        const float64 holdTicks = static_cast<float64>(entry.HoldTicks);
        const float64 blendTicks = static_cast<float64>(entry.BlendTicks);
        const float64 heldWeight = holdTicks + (0.5 * blendTicks);
        const float64 nextWeight = 0.5 * blendTicks;
        totalTicks += holdTicks + blendTicks;

        const auto accumulate = [&](const WeatherPresetRecord& preset, float64 weight) noexcept {
            temperatureSum += weight * (static_cast<float64>(preset.Channels.Get(WeatherChannel::Temperature)) /
                                        MILLIDEGREES_PER_CELSIUS);
            humiditySum += weight * (static_cast<float64>(preset.Channels.Get(WeatherChannel::RelativeHumidity)) /
                                     FRACTION_CODES_PER_UNIT);
            precipitationSum += weight * (static_cast<float64>(preset.Channels.Get(WeatherChannel::Precipitation)) /
                                          PRECIPITATION_CODES_PER_UNIT);
            cloudCoverageSum += weight * (static_cast<float64>(preset.Channels.Get(WeatherChannel::CloudCoverage)) /
                                          FRACTION_CODES_PER_UNIT);
            windXSum += weight * (static_cast<float64>(preset.Channels.Get(WeatherChannel::GroundWindX)) /
                                  MILLIMETRES_PER_METRE);
            windZSum += weight * (static_cast<float64>(preset.Channels.Get(WeatherChannel::GroundWindZ)) /
                                  MILLIMETRES_PER_METRE);
        };
        accumulate(heldPreset, heldWeight);
        if (nextWeight > 0.0)
        {
            accumulate(nextPreset, nextWeight);
        }
    }

    EnvironmentClimateChannelNormals normals;
    if (totalTicks > 0.0)
    {
        normals.TemperatureCelsius = static_cast<float32>(temperatureSum / totalTicks);
        normals.RelativeHumidity = static_cast<float32>(math::Clamp(humiditySum / totalTicks, 0.0, 1.0));
        normals.PrecipitationMillimetresPerHour = static_cast<float32>(math::Max(precipitationSum / totalTicks, 0.0));
        normals.CloudCoverage = static_cast<float32>(math::Clamp(cloudCoverageSum / totalTicks, 0.0, 1.0));
        normals.GroundWindXMetresPerSecond = static_cast<float32>(windXSum / totalTicks);
        normals.GroundWindZMetresPerSecond = static_cast<float32>(windZSum / totalTicks);
    }
    return normals;
}

[[nodiscard]] bool AreDescriptorsEqual(const EnvironmentFieldDescriptor& left,
                                       const EnvironmentFieldDescriptor& right) noexcept
{
    return left.ContractVersion == right.ContractVersion && left.Channel == right.Channel &&
           left.Units == right.Units && left.Space == right.Space &&
           left.Extent.OriginSample.X == right.Extent.OriginSample.X &&
           left.Extent.OriginSample.Z == right.Extent.OriginSample.Z && left.Extent.Columns == right.Extent.Columns &&
           left.Extent.Rows == right.Extent.Rows && left.Extent.MinimumXMetres == right.Extent.MinimumXMetres &&
           left.Extent.MinimumZMetres == right.Extent.MinimumZMetres &&
           left.Extent.MaximumXMetres == right.Extent.MaximumXMetres &&
           left.Extent.MaximumZMetres == right.Extent.MaximumZMetres && left.SourceRevision == right.SourceRevision &&
           left.SourceAssetId == right.SourceAssetId && left.SourceDigest == right.SourceDigest &&
           left.SourceName.GetView() == right.SourceName.GetView() && left.SpacingXMetres == right.SpacingXMetres &&
           left.SpacingZMetres == right.SpacingZMetres && left.Interpolation == right.Interpolation &&
           left.Neighborhood.Support == right.Neighborhood.Support &&
           left.Neighborhood.HaloSamplesX == right.Neighborhood.HaloSamplesX &&
           left.Neighborhood.HaloSamplesZ == right.Neighborhood.HaloSamplesZ &&
           left.Neighborhood.SupportRadiusMetres == right.Neighborhood.SupportRadiusMetres &&
           left.MissingPolicy.Kind == right.MissingPolicy.Kind &&
           left.MissingPolicy.NeutralValue == right.MissingPolicy.NeutralValue && left.IsBound == right.IsBound;
}

[[nodiscard]] bool AreAspectParametersEqual(const terrain::TerrainAspectParameters& left,
                                            const terrain::TerrainAspectParameters& right) noexcept
{
    return left.MinimumSlope == right.MinimumSlope;
}

[[nodiscard]] bool AreCurvatureParametersEqual(const terrain::TerrainCurvatureParameters& left,
                                               const terrain::TerrainCurvatureParameters& right) noexcept
{
    return left.MinimumSlope == right.MinimumSlope;
}

[[nodiscard]] bool AreLocalReliefParametersEqual(const terrain::TerrainLocalReliefParameters& left,
                                                 const terrain::TerrainLocalReliefParameters& right) noexcept
{
    return left.RadiusMetres == right.RadiusMetres;
}

[[nodiscard]] bool AreExposureParametersEqual(const terrain::TerrainExposureParameters& left,
                                              const terrain::TerrainExposureParameters& right) noexcept
{
    return left.AzimuthRadians == right.AzimuthRadians && left.ElevationRadians == right.ElevationRadians &&
           left.HorizonSearchDistanceMetres == right.HorizonSearchDistanceMetres;
}

[[nodiscard]] bool AreWetnessParametersEqual(const terrain::TerrainWetnessParameters& left,
                                             const terrain::TerrainWetnessParameters& right) noexcept
{
    return left.MinimumIndex == right.MinimumIndex && left.MaximumIndex == right.MaximumIndex &&
           left.MinimumSlope == right.MinimumSlope;
}

void RecordChangedSample(TerrainSampleAddress address,
                         bool& inoutHasDirtyRegion,
                         TerrainSampleRegion& inoutDirtyRegion,
                         usize& inoutChangedCount) noexcept
{
    if (inoutHasDirtyRegion == false)
    {
        inoutHasDirtyRegion = true;
        inoutDirtyRegion.Minimum = address;
        inoutDirtyRegion.Maximum = address;
    }
    else
    {
        inoutDirtyRegion.Minimum.X = math::Min(inoutDirtyRegion.Minimum.X, address.X);
        inoutDirtyRegion.Minimum.Z = math::Min(inoutDirtyRegion.Minimum.Z, address.Z);
        inoutDirtyRegion.Maximum.X = math::Max(inoutDirtyRegion.Maximum.X, address.X);
        inoutDirtyRegion.Maximum.Z = math::Max(inoutDirtyRegion.Maximum.Z, address.Z);
    }
    ++inoutChangedCount;
}

[[nodiscard]] bool
IsInsideExpandedRegion(TerrainSampleAddress sample, TerrainSampleRegion region, int64 haloX, int64 haloZ) noexcept
{
    const int64 minimumX = region.Minimum.X - haloX;
    const int64 maximumX = region.Maximum.X + haloX;
    const int64 minimumZ = region.Minimum.Z - haloZ;
    const int64 maximumZ = region.Maximum.Z + haloZ;
    return sample.X >= minimumX && sample.X <= maximumX && sample.Z >= minimumZ && sample.Z <= maximumZ;
}
} // namespace

struct EnvironmentFieldSetAccess final
{
    static void ResetDescriptors(EnvironmentFieldSet& inoutFieldSet,
                                 const EnvironmentFieldParameters& parameters) noexcept
    {
        inoutFieldSet.mParameters = parameters;
        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
            inoutFieldSet.mDescriptors[index] = MakeDefaultDescriptor(channel);
            inoutFieldSet.mDescriptors[index].MissingPolicy = parameters.MissingPolicies[index];
            inoutFieldSet.mChannelDigests[index] = {};
        }
        inoutFieldSet.mStaticCacheKey = {};
        inoutFieldSet.mHasClimateNormals = false;
        inoutFieldSet.mClimateNormals = {};
    }

    static void ConfigureTerrainDescriptors(EnvironmentFieldSet& inoutFieldSet,
                                            const EnvironmentTerrainSource& source,
                                            TerrainSampleAddress originSample,
                                            const TerrainFieldGrid& storageGrid,
                                            const GenerationDigest& sourceDigest,
                                            const ValidatedHalos& halos) noexcept
    {
        const EnvironmentIdentifier sourceName =
            source.SourceName.IsEmpty() == true ? MakeIdentifier(DEFAULT_TERRAIN_SOURCE_NAME) : source.SourceName;
        const float64 spacingX = static_cast<float64>(storageGrid.SpacingXMetres);
        const float64 spacingZ = static_cast<float64>(storageGrid.SpacingZMetres);
        EnvironmentFieldExtent extent;
        extent.OriginSample = originSample;
        extent.Columns = storageGrid.Columns;
        extent.Rows = storageGrid.Rows;
        extent.MinimumXMetres = source.WorldOriginXMetres + (static_cast<float64>(originSample.X) * spacingX);
        extent.MinimumZMetres = source.WorldOriginZMetres + (static_cast<float64>(originSample.Z) * spacingZ);
        extent.MaximumXMetres =
            source.WorldOriginXMetres +
            (static_cast<float64>(originSample.X + static_cast<int64>(storageGrid.Columns - 1)) * spacingX);
        extent.MaximumZMetres =
            source.WorldOriginZMetres +
            (static_cast<float64>(originSample.Z + static_cast<int64>(storageGrid.Rows - 1)) * spacingZ);

        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
            if (IsEnvironmentClimateChannel(channel) == true)
            {
                continue;
            }
            EnvironmentFieldDescriptor& descriptor = inoutFieldSet.mDescriptors[index];
            descriptor.Extent = extent;
            descriptor.SpacingXMetres = storageGrid.SpacingXMetres;
            descriptor.SpacingZMetres = storageGrid.SpacingZMetres;
            descriptor.SourceName = sourceName;
            const bool isBound = IsEnvironmentDrainageChannel(channel) == true ? source.ShouldComputeDrainage : true;
            descriptor.IsBound = isBound;
            if (isBound == true)
            {
                descriptor.SourceRevision = source.SourceRevision;
                descriptor.SourceAssetId = source.SourceAssetId;
                descriptor.SourceDigest = sourceDigest;
            }
            switch (channel)
            {
                case EnvironmentFieldChannel::Elevation:
                    descriptor.Neighborhood =
                    {
                        .Support = EnvironmentFieldSupportKind::Point,
                        .HaloSamplesX = 0,
                        .HaloSamplesZ = 0,
                        .SupportRadiusMetres = 0,
                    };
                    break;
                case EnvironmentFieldChannel::LocalRelief:
                case EnvironmentFieldChannel::LocalReliefSpan:
                    descriptor.Neighborhood =
                    {
                        .Support = EnvironmentFieldSupportKind::LocalStencil,
                        .HaloSamplesX = halos.Relief.X,
                        .HaloSamplesZ = halos.Relief.Z,
                        .SupportRadiusMetres = inoutFieldSet.mParameters.LocalRelief.RadiusMetres,
                    };
                    break;
                case EnvironmentFieldChannel::Slope:
                    descriptor.Neighborhood =
                    {
                        .Support = EnvironmentFieldSupportKind::LocalStencil,
                        .HaloSamplesX = SLOPE_HALO_SAMPLES,
                        .HaloSamplesZ = SLOPE_HALO_SAMPLES,
                        .SupportRadiusMetres = 0,
                    };
                    break;
                case EnvironmentFieldChannel::Aspect:
                    descriptor.Neighborhood =
                    {
                        .Support = EnvironmentFieldSupportKind::LocalStencil,
                        .HaloSamplesX = ASPECT_HALO_SAMPLES,
                        .HaloSamplesZ = ASPECT_HALO_SAMPLES,
                        .SupportRadiusMetres = 0,
                    };
                    break;
                case EnvironmentFieldChannel::MeanCurvature:
                case EnvironmentFieldChannel::ProfileCurvature:
                case EnvironmentFieldChannel::TangentialCurvature:
                    descriptor.Neighborhood =
                    {
                        .Support = EnvironmentFieldSupportKind::LocalStencil,
                        .HaloSamplesX = CURVATURE_HALO_SAMPLES,
                        .HaloSamplesZ = CURVATURE_HALO_SAMPLES,
                        .SupportRadiusMetres = 0,
                    };
                    break;
                case EnvironmentFieldChannel::Exposure:
                    descriptor.Neighborhood =
                    {
                        .Support = EnvironmentFieldSupportKind::LocalStencil,
                        .HaloSamplesX = halos.Exposure.X,
                        .HaloSamplesZ = halos.Exposure.Z,
                        .SupportRadiusMetres = inoutFieldSet.mParameters.Exposure.HorizonSearchDistanceMetres,
                    };
                    break;
                case EnvironmentFieldChannel::DrainageFilledElevation:
                case EnvironmentFieldChannel::DrainageFlowDirection:
                case EnvironmentFieldChannel::DrainageAccumulation:
                case EnvironmentFieldChannel::Wetness:
                    descriptor.Neighborhood =
                    {
                        .Support = EnvironmentFieldSupportKind::WholeDrainageDomain,
                        .HaloSamplesX = 0,
                        .HaloSamplesZ = 0,
                        .SupportRadiusMetres = 0,
                    };
                    break;
                case EnvironmentFieldChannel::ClimateTemperatureNormal:
                case EnvironmentFieldChannel::ClimateHumidityNormal:
                case EnvironmentFieldChannel::ClimatePrecipitationNormal:
                case EnvironmentFieldChannel::ClimateCloudCoverageNormal:
                case EnvironmentFieldChannel::ClimateWindXNormal:
                case EnvironmentFieldChannel::ClimateWindZNormal:
                    break;
            }
        }
    }

    static void ConfigureClimateDescriptors(EnvironmentFieldSet& inoutFieldSet,
                                            const EnvironmentClimateNormals& normals) noexcept
    {
        inoutFieldSet.mHasClimateNormals = true;
        inoutFieldSet.mClimateNormals = normals;
        EnvironmentFieldExtent extent;
        extent.MinimumXMetres = static_cast<float64>(normals.DomainWorld.MinimumX) / MILLIMETRES_PER_METRE;
        extent.MinimumZMetres = static_cast<float64>(normals.DomainWorld.MinimumZ) / MILLIMETRES_PER_METRE;
        extent.MaximumXMetres = static_cast<float64>(normals.DomainWorld.MaximumX) / MILLIMETRES_PER_METRE;
        extent.MaximumZMetres = static_cast<float64>(normals.DomainWorld.MaximumZ) / MILLIMETRES_PER_METRE;

        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
            if (IsEnvironmentClimateChannel(channel) == false)
            {
                continue;
            }
            EnvironmentFieldDescriptor& descriptor = inoutFieldSet.mDescriptors[index];
            descriptor.Extent = extent;
            descriptor.SourceRevision = normals.SourceRevision;
            descriptor.SourceAssetId = normals.ClimateId;
            descriptor.SourceDigest = normals.SourceDigest;
            descriptor.SourceName =
                normals.SourceName.IsEmpty() == true ? MakeIdentifier(DEFAULT_CLIMATE_SOURCE_NAME) : normals.SourceName;
            descriptor.SpacingXMetres = 0;
            descriptor.SpacingZMetres = 0;
            descriptor.Neighborhood =
            {
                .Support = EnvironmentFieldSupportKind::RegionalBounds,
                .HaloSamplesX = 0,
                .HaloSamplesZ = 0,
                .SupportRadiusMetres = 0,
            };
            descriptor.IsBound = true;
        }
    }

    [[nodiscard]] static bool TryComputeDigests(EnvironmentFieldSet& inoutFieldSet) noexcept
    {
        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
            const EnvironmentFieldDescriptor& descriptor = inoutFieldSet.mDescriptors[index];
            if (descriptor.IsBound == false)
            {
                inoutFieldSet.mChannelDigests[index] = {};
                continue;
            }
            GenerationByteWriter writer;
            writer.WriteUInt8(CHANNEL_DIGEST_DOMAIN_TAG);
            WriteDescriptorToWriter(writer, descriptor);
            switch (channel)
            {
                case EnvironmentFieldChannel::Elevation:
                    for (usize sample = 0; sample < inoutFieldSet.mElevationMetres.GetSize(); ++sample)
                    {
                        WriteFloat32(writer, inoutFieldSet.mElevationMetres[sample]);
                    }
                    break;
                case EnvironmentFieldChannel::LocalRelief:
                    for (usize sample = 0; sample < inoutFieldSet.mLocalReliefMetres.GetSize(); ++sample)
                    {
                        WriteFloat32(writer, inoutFieldSet.mLocalReliefMetres[sample]);
                    }
                    break;
                case EnvironmentFieldChannel::LocalReliefSpan:
                    for (usize sample = 0; sample < inoutFieldSet.mLocalReliefSpanMetres.GetSize(); ++sample)
                    {
                        WriteFloat32(writer, inoutFieldSet.mLocalReliefSpanMetres[sample]);
                    }
                    break;
                case EnvironmentFieldChannel::Slope:
                    for (usize sample = 0; sample < inoutFieldSet.mSlope.GetSize(); ++sample)
                    {
                        WriteFloat32(writer, inoutFieldSet.mSlope[sample]);
                    }
                    break;
                case EnvironmentFieldChannel::Aspect:
                    for (usize sample = 0; sample < inoutFieldSet.mAspect.GetSize(); ++sample)
                    {
                        const TerrainAspectSample& entry = inoutFieldSet.mAspect[sample];
                        writer.WriteUInt8(entry.IsDefined == true ? 1 : 0);
                        WriteFloat32(writer, entry.IsDefined == true ? entry.Radians : 0.0F);
                    }
                    break;
                case EnvironmentFieldChannel::MeanCurvature:
                    for (usize sample = 0; sample < inoutFieldSet.mCurvature.GetSize(); ++sample)
                    {
                        WriteFloat32(writer, inoutFieldSet.mCurvature[sample].MeanPerMetre);
                    }
                    break;
                case EnvironmentFieldChannel::ProfileCurvature:
                    for (usize sample = 0; sample < inoutFieldSet.mCurvature.GetSize(); ++sample)
                    {
                        WriteFloat32(writer, inoutFieldSet.mCurvature[sample].ProfilePerMetre);
                    }
                    break;
                case EnvironmentFieldChannel::TangentialCurvature:
                    for (usize sample = 0; sample < inoutFieldSet.mCurvature.GetSize(); ++sample)
                    {
                        WriteFloat32(writer, inoutFieldSet.mCurvature[sample].TangentialPerMetre);
                    }
                    break;
                case EnvironmentFieldChannel::Exposure:
                    for (usize sample = 0; sample < inoutFieldSet.mExposure.GetSize(); ++sample)
                    {
                        WriteFloat32(writer, inoutFieldSet.mExposure[sample]);
                    }
                    break;
                case EnvironmentFieldChannel::DrainageFilledElevation:
                    for (usize sample = 0; sample < inoutFieldSet.mDrainageFilledElevationMetres.GetSize(); ++sample)
                    {
                        WriteFloat32(writer, inoutFieldSet.mDrainageFilledElevationMetres[sample]);
                    }
                    break;
                case EnvironmentFieldChannel::DrainageFlowDirection:
                    for (usize sample = 0; sample < inoutFieldSet.mDrainageFlowDirection.GetSize(); ++sample)
                    {
                        writer.WriteUInt8(static_cast<uint8>(inoutFieldSet.mDrainageFlowDirection[sample]));
                    }
                    break;
                case EnvironmentFieldChannel::DrainageAccumulation:
                    for (usize sample = 0; sample < inoutFieldSet.mDrainageAccumulation.GetSize(); ++sample)
                    {
                        writer.WriteUInt32(inoutFieldSet.mDrainageAccumulation[sample]);
                    }
                    break;
                case EnvironmentFieldChannel::Wetness:
                    for (usize sample = 0; sample < inoutFieldSet.mWetness.GetSize(); ++sample)
                    {
                        WriteFloat32(writer, inoutFieldSet.mWetness[sample]);
                    }
                    break;
                case EnvironmentFieldChannel::ClimateTemperatureNormal:
                case EnvironmentFieldChannel::ClimateHumidityNormal:
                case EnvironmentFieldChannel::ClimatePrecipitationNormal:
                case EnvironmentFieldChannel::ClimateCloudCoverageNormal:
                case EnvironmentFieldChannel::ClimateWindXNormal:
                case EnvironmentFieldChannel::ClimateWindZNormal: {
                    const EnvironmentClimateNormals& climate = inoutFieldSet.mClimateNormals;
                    WriteWeatherBounds(writer, climate.DomainWorld);
                    WriteFloat32(writer, ReadClimateChannelValue(climate.DefaultNormals, channel));
                    writer.WriteUInt32(static_cast<uint32>(climate.Regions.GetSize()));
                    for (usize regionIndex = 0; regionIndex < climate.Regions.GetSize(); ++regionIndex)
                    {
                        const EnvironmentClimateRegionNormals& region = climate.Regions[regionIndex];
                        writer.WriteUInt32(region.RegionId);
                        writer.WriteInt32(region.Priority);
                        WriteWeatherBounds(writer, region.BoundsWorld);
                        writer.WriteUInt32(region.FeatherMillimetres);
                        WriteFloat32(writer, ReadClimateChannelValue(region.Normals, channel));
                    }
                    break;
                }
            }
            if (writer.HasFailed() == true)
            {
                return false;
            }
            inoutFieldSet.mChannelDigests[index] = writer.ComputeDigest();
        }

        GenerationByteWriter keyWriter;
        keyWriter.WriteUInt8(CACHE_KEY_DOMAIN_TAG);
        keyWriter.WriteUInt32(ENVIRONMENT_FIELDS_CONTRACT_VERSION);
        WriteParametersToWriter(keyWriter, inoutFieldSet.mParameters);
        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            WriteDescriptorToWriter(keyWriter, inoutFieldSet.mDescriptors[index]);
            keyWriter.WriteDigest(inoutFieldSet.mChannelDigests[index]);
        }
        if (keyWriter.HasFailed() == true)
        {
            return false;
        }
        inoutFieldSet.mStaticCacheKey = keyWriter.ComputeDigest();
        return true;
    }

    /// Evaluate a single local-stencil channel over request.Target of storageGrid (located at request.TileOffsetX/Z
    /// inside source.Grid), reading required halo neighbors from source.
    [[nodiscard]] static EnvironmentFieldStatus
    TryComputeLocalChannelRegion(const EnvironmentTerrainSource& source,
                                 const EnvironmentFieldParameters& parameters,
                                 const LocalChannelRegionRequest& request,
                                 EnvironmentFieldSet& inoutFieldSet) noexcept
    {
        const uint32 domainTargetStartX = request.TileOffsetX + request.Target.StartX;
        const uint32 domainTargetStartZ = request.TileOffsetZ + request.Target.StartZ;
        const uint32 domainTargetEndX = domainTargetStartX + request.Target.Width - 1;
        const uint32 domainTargetEndZ = domainTargetStartZ + request.Target.Height - 1;

        const uint32 windowStartX = domainTargetStartX > request.Halo.X ? domainTargetStartX - request.Halo.X : 0;
        const uint32 windowStartZ = domainTargetStartZ > request.Halo.Z ? domainTargetStartZ - request.Halo.Z : 0;
        const uint32 windowEndX = math::Min(domainTargetEndX + request.Halo.X, source.Grid.Columns - 1);
        const uint32 windowEndZ = math::Min(domainTargetEndZ + request.Halo.Z, source.Grid.Rows - 1);
        const uint32 windowColumns = windowEndX - windowStartX + 1;
        const uint32 windowRows = windowEndZ - windowStartZ + 1;

        TerrainFieldGrid windowGrid;
        windowGrid.Columns = windowColumns;
        windowGrid.Rows = windowRows;
        windowGrid.SpacingXMetres = source.Grid.SpacingXMetres;
        windowGrid.SpacingZMetres = source.Grid.SpacingZMetres;

        Array<float32> windowElevation;
        if (TryExtractElevationWindow(
                source.Grid,
                source.ElevationMetres,
                { .StartX = windowStartX, .StartZ = windowStartZ, .Width = windowColumns, .Height = windowRows },
                windowElevation) == false)
        {
            return EnvironmentFieldStatus::AllocationFailed;
        }

        const WindowCopyLayout copyLayout
        {
            .WindowColumns = windowColumns,
            .SourceOffsetX = domainTargetStartX - windowStartX,
            .SourceOffsetZ = domainTargetStartZ - windowStartZ,
            .DestinationOffsetX = request.Target.StartX,
            .DestinationOffsetZ = request.Target.StartZ,
            .Width = request.Target.Width,
            .Height = request.Target.Height,
            .DestinationColumns = request.DestinationColumns,
        };
        const usize windowSamples = terrain::GetTerrainSampleCount(windowGrid);

        if (request.Channel == EnvironmentFieldChannel::Slope)
        {
            Array<float32> windowSlope;
            if (windowSlope.TryResize(windowSamples) == false)
            {
                return EnvironmentFieldStatus::AllocationFailed;
            }
            const TerrainFieldStatus status =
                terrain::TryComputeTerrainSlope(windowGrid, windowElevation.AsView(), windowSlope.AsView());
            if (status != TerrainFieldStatus::Success)
            {
                return MapTerrainFieldStatus(status);
            }
            CopyWindowRectangle(windowSlope.AsView(), copyLayout, inoutFieldSet.mSlope);
            return EnvironmentFieldStatus::Success;
        }

        if (request.Channel == EnvironmentFieldChannel::Aspect)
        {
            Array<TerrainAspectSample> windowAspect;
            if (windowAspect.TryResize(windowSamples) == false)
            {
                return EnvironmentFieldStatus::AllocationFailed;
            }
            const TerrainFieldStatus status = terrain::TryComputeTerrainAspect(windowGrid,
                                                                               windowElevation.AsView(),
                                                                               parameters.Aspect,
                                                                               windowAspect.AsView());
            if (status != TerrainFieldStatus::Success)
            {
                return MapTerrainFieldStatus(status);
            }
            CopyWindowRectangle(windowAspect.AsView(), copyLayout, inoutFieldSet.mAspect);
            return EnvironmentFieldStatus::Success;
        }

        if (request.Channel == EnvironmentFieldChannel::MeanCurvature)
        {
            Array<TerrainCurvatureSample> windowCurvature;
            if (windowCurvature.TryResize(windowSamples) == false)
            {
                return EnvironmentFieldStatus::AllocationFailed;
            }
            const TerrainFieldStatus status = terrain::TryComputeTerrainCurvature(windowGrid,
                                                                                  windowElevation.AsView(),
                                                                                  parameters.Curvature,
                                                                                  windowCurvature.AsView());
            if (status != TerrainFieldStatus::Success)
            {
                return MapTerrainFieldStatus(status);
            }
            CopyWindowRectangle(windowCurvature.AsView(), copyLayout, inoutFieldSet.mCurvature);
            return EnvironmentFieldStatus::Success;
        }

        if (request.Channel == EnvironmentFieldChannel::LocalRelief)
        {
            Array<TerrainLocalReliefSample> windowRelief;
            if (windowRelief.TryResize(windowSamples) == false)
            {
                return EnvironmentFieldStatus::AllocationFailed;
            }
            const TerrainFieldStatus status = terrain::TryComputeTerrainLocalRelief(windowGrid,
                                                                                    windowElevation.AsView(),
                                                                                    parameters.LocalRelief,
                                                                                    windowRelief.AsView());
            if (status != TerrainFieldStatus::Success)
            {
                return MapTerrainFieldStatus(status);
            }
            for (uint32 row = 0; row < copyLayout.Height; ++row)
            {
                const usize sourceStart =
                    (static_cast<usize>(copyLayout.SourceOffsetZ + row) * copyLayout.WindowColumns) +
                    copyLayout.SourceOffsetX;
                const usize destinationStart =
                    (static_cast<usize>(copyLayout.DestinationOffsetZ + row) * copyLayout.DestinationColumns) +
                    copyLayout.DestinationOffsetX;
                for (uint32 column = 0; column < copyLayout.Width; ++column)
                {
                    const TerrainLocalReliefSample& sample = windowRelief[sourceStart + column];
                    inoutFieldSet.mLocalReliefMetres[destinationStart + column] = sample.RelativeElevationMetres;
                    inoutFieldSet.mLocalReliefSpanMetres[destinationStart + column] = sample.ElevationSpanMetres;
                }
            }
            return EnvironmentFieldStatus::Success;
        }

        if (request.Channel == EnvironmentFieldChannel::Exposure)
        {
            Array<float32> windowExposure;
            if (windowExposure.TryResize(windowSamples) == false)
            {
                return EnvironmentFieldStatus::AllocationFailed;
            }
            const TerrainFieldStatus status = terrain::TryComputeTerrainExposure(windowGrid,
                                                                                 windowElevation.AsView(),
                                                                                 parameters.Exposure,
                                                                                 windowExposure.AsView());
            if (status != TerrainFieldStatus::Success)
            {
                return MapTerrainFieldStatus(status);
            }
            CopyWindowRectangle(windowExposure.AsView(), copyLayout, inoutFieldSet.mExposure);
            return EnvironmentFieldStatus::Success;
        }

        return EnvironmentFieldStatus::InvalidArgument;
    }

    [[nodiscard]] static EnvironmentFieldStatus
    TryComputeDrainageAndWetness(const EnvironmentTerrainSource& source,
                                 const EnvironmentFieldParameters& parameters,
                                 AxisHalo tileOffset,
                                 const TerrainFieldGrid& storageGrid,
                                 EnvironmentFieldSet& inoutFieldSet) noexcept
    {
        const usize domainSamples = terrain::GetTerrainSampleCount(source.Grid);
        Array<float32> domainFilled;
        Array<TerrainFlowDirection> domainDirection;
        Array<uint32> domainAccumulation;
        Array<float32> domainSlope;
        Array<float32> domainWetness;
        if (domainFilled.TryResize(domainSamples) == false || domainDirection.TryResize(domainSamples) == false ||
            domainAccumulation.TryResize(domainSamples) == false || domainSlope.TryResize(domainSamples) == false ||
            domainWetness.TryResize(domainSamples) == false)
        {
            return EnvironmentFieldStatus::AllocationFailed;
        }

        TerrainDrainageSummary summary;
        const TerrainFieldStatus drainageStatus = terrain::TryComputeTerrainDrainage(source.Grid,
                                                                                     source.ElevationMetres,
                                                                                     domainFilled.AsView(),
                                                                                     domainDirection.AsView(),
                                                                                     domainAccumulation.AsView(),
                                                                                     summary);
        if (drainageStatus != TerrainFieldStatus::Success)
        {
            return MapTerrainFieldStatus(drainageStatus);
        }
        const TerrainFieldStatus slopeStatus =
            terrain::TryComputeTerrainSlope(source.Grid, source.ElevationMetres, domainSlope.AsView());
        if (slopeStatus != TerrainFieldStatus::Success)
        {
            return MapTerrainFieldStatus(slopeStatus);
        }
        const TerrainFieldStatus wetnessStatus = terrain::TryComputeTerrainWetness(source.Grid,
                                                                                   domainSlope.AsView(),
                                                                                   domainAccumulation.AsView(),
                                                                                   parameters.Wetness,
                                                                                   domainWetness.AsView());
        if (wetnessStatus != TerrainFieldStatus::Success)
        {
            return MapTerrainFieldStatus(wetnessStatus);
        }

        const usize storageSamples = terrain::GetTerrainSampleCount(storageGrid);
        if (inoutFieldSet.mDrainageFilledElevationMetres.TryResize(storageSamples) == false ||
            inoutFieldSet.mDrainageFlowDirection.TryResize(storageSamples) == false ||
            inoutFieldSet.mDrainageAccumulation.TryResize(storageSamples) == false ||
            inoutFieldSet.mWetness.TryResize(storageSamples) == false)
        {
            return EnvironmentFieldStatus::AllocationFailed;
        }

        const WindowCopyLayout copyLayout
        {
            .WindowColumns = source.Grid.Columns,
            .SourceOffsetX = tileOffset.X,
            .SourceOffsetZ = tileOffset.Z,
            .DestinationOffsetX = 0,
            .DestinationOffsetZ = 0,
            .Width = storageGrid.Columns,
            .Height = storageGrid.Rows,
            .DestinationColumns = storageGrid.Columns,
        };
        CopyWindowRectangle(domainFilled.AsView(), copyLayout, inoutFieldSet.mDrainageFilledElevationMetres);
        CopyWindowRectangle(domainDirection.AsView(), copyLayout, inoutFieldSet.mDrainageFlowDirection);
        CopyWindowRectangle(domainAccumulation.AsView(), copyLayout, inoutFieldSet.mDrainageAccumulation);
        CopyWindowRectangle(domainWetness.AsView(), copyLayout, inoutFieldSet.mWetness);
        inoutFieldSet.mDrainageSummary = summary;
        return EnvironmentFieldStatus::Success;
    }

    [[nodiscard]] static EnvironmentFieldStatus TryBuildInternal(const EnvironmentFieldBuildInput& input,
                                                                 const EnvironmentTileSelection* tileOrNull,
                                                                 EnvironmentFieldSet& outFieldSet) noexcept
    {
        if (ValidateMissingPolicies(input.Parameters.MissingPolicies) == false)
        {
            return EnvironmentFieldStatus::NonFiniteInput;
        }

        EnvironmentFieldSet candidate;
        ResetDescriptors(candidate, input.Parameters);

        if (input.ClimateNormalsOrNull != nullptr)
        {
            const EnvironmentFieldStatus climateStatus = ValidateClimateNormals(*input.ClimateNormalsOrNull);
            if (climateStatus != EnvironmentFieldStatus::Success)
            {
                return climateStatus;
            }
            ConfigureClimateDescriptors(candidate, *input.ClimateNormalsOrNull);
        }

        if (input.TerrainOrNull != nullptr)
        {
            const EnvironmentTerrainSource& terrainSource = *input.TerrainOrNull;
            const EnvironmentFieldStatus sourceStatus = ValidateTerrainSource(terrainSource);
            if (sourceStatus != EnvironmentFieldStatus::Success)
            {
                return sourceStatus;
            }

            ValidatedHalos halos;
            const EnvironmentFieldStatus parameterStatus =
                ValidateParameters(terrainSource.Grid, input.Parameters, halos);
            if (parameterStatus != EnvironmentFieldStatus::Success)
            {
                return parameterStatus;
            }

            AxisHalo tileOffset{};
            TerrainFieldGrid storageGrid = terrainSource.Grid;
            TerrainSampleAddress originSample = terrainSource.DomainOriginSample;
            bool isTileSubset = false;
            if (tileOrNull != nullptr)
            {
                if (tileOrNull->TileCellsX == 0 || tileOrNull->TileCellsZ == 0)
                {
                    return EnvironmentFieldStatus::InvalidArgument;
                }
                const int64 offsetX = tileOrNull->TileOriginSample.X - terrainSource.DomainOriginSample.X;
                const int64 offsetZ = tileOrNull->TileOriginSample.Z - terrainSource.DomainOriginSample.Z;
                const int64 tileColumns = static_cast<int64>(tileOrNull->TileCellsX) + 1;
                const int64 tileRows = static_cast<int64>(tileOrNull->TileCellsZ) + 1;
                if (offsetX < 0 || offsetZ < 0 ||
                    (offsetX + tileColumns) > static_cast<int64>(terrainSource.Grid.Columns) ||
                    (offsetZ + tileRows) > static_cast<int64>(terrainSource.Grid.Rows))
                {
                    return EnvironmentFieldStatus::OutsideDomain;
                }
                tileOffset.X = static_cast<uint32>(offsetX);
                tileOffset.Z = static_cast<uint32>(offsetZ);
                storageGrid.Columns = static_cast<uint32>(tileColumns);
                storageGrid.Rows = static_cast<uint32>(tileRows);
                originSample = tileOrNull->TileOriginSample;
                isTileSubset = true;
            }

            GenerationDigest sourceDigest;
            if (TryComputeTerrainElevationDigest(terrainSource, sourceDigest) == false)
            {
                return EnvironmentFieldStatus::AllocationFailed;
            }

            candidate.mGrid = storageGrid;
            candidate.mOriginSample = originSample;
            candidate.mDomainOriginSample = terrainSource.DomainOriginSample;
            candidate.mDomainGrid = terrainSource.Grid;
            candidate.mWorldOriginXMetres = terrainSource.WorldOriginXMetres;
            candidate.mWorldOriginZMetres = terrainSource.WorldOriginZMetres;
            candidate.mIsTileSubset = isTileSubset;

            const usize storageSamples = terrain::GetTerrainSampleCount(storageGrid);
            if (candidate.mElevationMetres.TryResize(storageSamples) == false ||
                candidate.mLocalReliefMetres.TryResize(storageSamples) == false ||
                candidate.mLocalReliefSpanMetres.TryResize(storageSamples) == false ||
                candidate.mSlope.TryResize(storageSamples) == false ||
                candidate.mAspect.TryResize(storageSamples) == false ||
                candidate.mCurvature.TryResize(storageSamples) == false ||
                candidate.mExposure.TryResize(storageSamples) == false)
            {
                return EnvironmentFieldStatus::AllocationFailed;
            }

            CopyWindowRectangle(terrainSource.ElevationMetres,
                                {
                                    .WindowColumns = terrainSource.Grid.Columns,
                                    .SourceOffsetX = tileOffset.X,
                                    .SourceOffsetZ = tileOffset.Z,
                                    .DestinationOffsetX = 0,
                                    .DestinationOffsetZ = 0,
                                    .Width = storageGrid.Columns,
                                    .Height = storageGrid.Rows,
                                    .DestinationColumns = storageGrid.Columns,
                                },
                                candidate.mElevationMetres);

            const GridRectangle fullTarget
            {
                .StartX = 0,
                .StartZ = 0,
                .Width = storageGrid.Columns,
                .Height = storageGrid.Rows,
            };
            const auto runFullLocal = [&](EnvironmentFieldChannel channel, AxisHalo halo) noexcept {
                return TryComputeLocalChannelRegion(terrainSource,
                                                    input.Parameters,
                                                    {
                                                        .TileOffsetX = tileOffset.X,
                                                        .TileOffsetZ = tileOffset.Z,
                                                        .DestinationColumns = storageGrid.Columns,
                                                        .Target = fullTarget,
                                                        .Halo = halo,
                                                        .Channel = channel,
                                                    },
                                                    candidate);
            };

            const EnvironmentFieldStatus slopeStatus =
                runFullLocal(EnvironmentFieldChannel::Slope, { .X = SLOPE_HALO_SAMPLES, .Z = SLOPE_HALO_SAMPLES });
            if (slopeStatus != EnvironmentFieldStatus::Success)
            {
                return slopeStatus;
            }

            const EnvironmentFieldStatus aspectStatus =
                runFullLocal(EnvironmentFieldChannel::Aspect, { .X = ASPECT_HALO_SAMPLES, .Z = ASPECT_HALO_SAMPLES });
            if (aspectStatus != EnvironmentFieldStatus::Success)
            {
                return aspectStatus;
            }

            const EnvironmentFieldStatus curvatureStatus =
                runFullLocal(EnvironmentFieldChannel::MeanCurvature,
                             { .X = CURVATURE_HALO_SAMPLES, .Z = CURVATURE_HALO_SAMPLES });
            if (curvatureStatus != EnvironmentFieldStatus::Success)
            {
                return curvatureStatus;
            }

            const EnvironmentFieldStatus reliefStatus =
                runFullLocal(EnvironmentFieldChannel::LocalRelief, halos.Relief);
            if (reliefStatus != EnvironmentFieldStatus::Success)
            {
                return reliefStatus;
            }

            const EnvironmentFieldStatus exposureStatus =
                runFullLocal(EnvironmentFieldChannel::Exposure, halos.Exposure);
            if (exposureStatus != EnvironmentFieldStatus::Success)
            {
                return exposureStatus;
            }

            if (terrainSource.ShouldComputeDrainage == true)
            {
                const EnvironmentFieldStatus drainageStatus =
                    TryComputeDrainageAndWetness(terrainSource, input.Parameters, tileOffset, storageGrid, candidate);
                if (drainageStatus != EnvironmentFieldStatus::Success)
                {
                    return drainageStatus;
                }
            }

            ConfigureTerrainDescriptors(candidate, terrainSource, originSample, storageGrid, sourceDigest, halos);
        }
        else if (tileOrNull != nullptr)
        {
            return EnvironmentFieldStatus::MissingRequiredSource;
        }

        if (TryComputeDigests(candidate) == false)
        {
            return EnvironmentFieldStatus::AllocationFailed;
        }
        outFieldSet = foundation::Move(candidate);
        return EnvironmentFieldStatus::Success;
    }

    [[nodiscard]] static EnvironmentFieldStatus TryUpdateInternal(const EnvironmentFieldSet& baseFieldSet,
                                                                  const EnvironmentFieldBuildInput& updatedInput,
                                                                  TerrainSampleRegion editedRegion,
                                                                  EnvironmentFieldSet& outUpdatedFieldSet,
                                                                  EnvironmentInvalidationReport& outReport) noexcept
    {
        if (editedRegion.Maximum.X < editedRegion.Minimum.X || editedRegion.Maximum.Z < editedRegion.Minimum.Z)
        {
            return EnvironmentFieldStatus::InvalidArgument;
        }
        if (baseFieldSet.HasTerrain() == false || updatedInput.TerrainOrNull == nullptr)
        {
            return EnvironmentFieldStatus::IncompatibleUpdate;
        }
        const EnvironmentTerrainSource& updatedTerrain = *updatedInput.TerrainOrNull;
        const EnvironmentFieldStatus sourceStatus = ValidateTerrainSource(updatedTerrain);
        if (sourceStatus != EnvironmentFieldStatus::Success)
        {
            return sourceStatus;
        }
        if (baseFieldSet.mDomainGrid.Columns != updatedTerrain.Grid.Columns ||
            baseFieldSet.mDomainGrid.Rows != updatedTerrain.Grid.Rows ||
            baseFieldSet.mDomainGrid.SpacingXMetres != updatedTerrain.Grid.SpacingXMetres ||
            baseFieldSet.mDomainGrid.SpacingZMetres != updatedTerrain.Grid.SpacingZMetres ||
            baseFieldSet.mDomainOriginSample.X != updatedTerrain.DomainOriginSample.X ||
            baseFieldSet.mDomainOriginSample.Z != updatedTerrain.DomainOriginSample.Z ||
            baseFieldSet.mWorldOriginXMetres != updatedTerrain.WorldOriginXMetres ||
            baseFieldSet.mWorldOriginZMetres != updatedTerrain.WorldOriginZMetres)
        {
            return EnvironmentFieldStatus::IncompatibleUpdate;
        }

        ValidatedHalos halos;
        const EnvironmentFieldStatus parameterStatus =
            ValidateParameters(updatedTerrain.Grid, updatedInput.Parameters, halos);
        if (parameterStatus != EnvironmentFieldStatus::Success)
        {
            return parameterStatus;
        }

        EnvironmentFieldSet candidate;
        ResetDescriptors(candidate, updatedInput.Parameters);

        if (updatedInput.ClimateNormalsOrNull != nullptr)
        {
            const EnvironmentFieldStatus climateStatus = ValidateClimateNormals(*updatedInput.ClimateNormalsOrNull);
            if (climateStatus != EnvironmentFieldStatus::Success)
            {
                return climateStatus;
            }
            ConfigureClimateDescriptors(candidate, *updatedInput.ClimateNormalsOrNull);
        }

        GenerationDigest updatedSourceDigest;
        if (TryComputeTerrainElevationDigest(updatedTerrain, updatedSourceDigest) == false)
        {
            return EnvironmentFieldStatus::AllocationFailed;
        }

        const AxisHalo tileOffset
        {
            .X = static_cast<uint32>(baseFieldSet.mOriginSample.X - updatedTerrain.DomainOriginSample.X),
            .Z = static_cast<uint32>(baseFieldSet.mOriginSample.Z - updatedTerrain.DomainOriginSample.Z),
        };
        const TerrainFieldGrid storageGrid = baseFieldSet.mGrid;
        const usize storageSamples = terrain::GetTerrainSampleCount(storageGrid);

        candidate.mGrid = storageGrid;
        candidate.mOriginSample = baseFieldSet.mOriginSample;
        candidate.mDomainOriginSample = updatedTerrain.DomainOriginSample;
        candidate.mDomainGrid = updatedTerrain.Grid;
        candidate.mWorldOriginXMetres = updatedTerrain.WorldOriginXMetres;
        candidate.mWorldOriginZMetres = updatedTerrain.WorldOriginZMetres;
        candidate.mIsTileSubset = baseFieldSet.mIsTileSubset;

        // Copy baseline buffers for local channels, then recompute only the dirty rectangle expanded by each channel's
        // halo.
        if (candidate.mElevationMetres.TryAddRange(baseFieldSet.mElevationMetres.AsView()) == false ||
            candidate.mLocalReliefMetres.TryAddRange(baseFieldSet.mLocalReliefMetres.AsView()) == false ||
            candidate.mLocalReliefSpanMetres.TryAddRange(baseFieldSet.mLocalReliefSpanMetres.AsView()) == false ||
            candidate.mSlope.TryAddRange(baseFieldSet.mSlope.AsView()) == false ||
            candidate.mAspect.TryAddRange(baseFieldSet.mAspect.AsView()) == false ||
            candidate.mCurvature.TryAddRange(baseFieldSet.mCurvature.AsView()) == false ||
            candidate.mExposure.TryAddRange(baseFieldSet.mExposure.AsView()) == false)
        {
            return EnvironmentFieldStatus::AllocationFailed;
        }
        LUDUS_ASSERT(candidate.mElevationMetres.GetSize() == storageSamples);
        (void)storageSamples;

        const int64 storageMinimumX = candidate.mOriginSample.X;
        const int64 storageMinimumZ = candidate.mOriginSample.Z;
        const int64 storageMaximumX = storageMinimumX + static_cast<int64>(storageGrid.Columns - 1);
        const int64 storageMaximumZ = storageMinimumZ + static_cast<int64>(storageGrid.Rows - 1);

        const auto tryComputeDirtyRectangle =
            [&](AxisHalo halo, bool shouldRecomputeAll, GridRectangle& outRectangle) noexcept -> bool {
            if (shouldRecomputeAll == true)
            {
                outRectangle = { .StartX = 0, .StartZ = 0, .Width = storageGrid.Columns, .Height = storageGrid.Rows };
                return true;
            }
            const int64 expandedMinimumX = editedRegion.Minimum.X - static_cast<int64>(halo.X);
            const int64 expandedMinimumZ = editedRegion.Minimum.Z - static_cast<int64>(halo.Z);
            const int64 expandedMaximumX = editedRegion.Maximum.X + static_cast<int64>(halo.X);
            const int64 expandedMaximumZ = editedRegion.Maximum.Z + static_cast<int64>(halo.Z);
            const int64 clampedMinimumX = math::Max(expandedMinimumX, storageMinimumX);
            const int64 clampedMinimumZ = math::Max(expandedMinimumZ, storageMinimumZ);
            const int64 clampedMaximumX = math::Min(expandedMaximumX, storageMaximumX);
            const int64 clampedMaximumZ = math::Min(expandedMaximumZ, storageMaximumZ);
            if (clampedMinimumX > clampedMaximumX || clampedMinimumZ > clampedMaximumZ)
            {
                return false;
            }
            outRectangle =
            {
                .StartX = static_cast<uint32>(clampedMinimumX - storageMinimumX),
                .StartZ = static_cast<uint32>(clampedMinimumZ - storageMinimumZ),
                .Width = static_cast<uint32>(clampedMaximumX - clampedMinimumX + 1),
                .Height = static_cast<uint32>(clampedMaximumZ - clampedMinimumZ + 1),
            };
            return true;
        };

        const auto tryUpdateLocal = [&](EnvironmentFieldChannel channel,
                                        AxisHalo halo,
                                        bool shouldRecomputeAll) noexcept -> EnvironmentFieldStatus {
            GridRectangle dirty;
            if (tryComputeDirtyRectangle(halo, shouldRecomputeAll, dirty) == false)
            {
                return EnvironmentFieldStatus::Success;
            }
            return TryComputeLocalChannelRegion(updatedTerrain,
                                                updatedInput.Parameters,
                                                {
                                                    .TileOffsetX = tileOffset.X,
                                                    .TileOffsetZ = tileOffset.Z,
                                                    .DestinationColumns = storageGrid.Columns,
                                                    .Target = dirty,
                                                    .Halo = halo,
                                                    .Channel = channel,
                                                },
                                                candidate);
        };

        // Elevation (0 halo)
        {
            GridRectangle dirty;
            if (tryComputeDirtyRectangle({ .X = 0, .Z = 0 }, false, dirty) == true)
            {
                CopyWindowRectangle(updatedTerrain.ElevationMetres,
                                    {
                                        .WindowColumns = updatedTerrain.Grid.Columns,
                                        .SourceOffsetX = tileOffset.X + dirty.StartX,
                                        .SourceOffsetZ = tileOffset.Z + dirty.StartZ,
                                        .DestinationOffsetX = dirty.StartX,
                                        .DestinationOffsetZ = dirty.StartZ,
                                        .Width = dirty.Width,
                                        .Height = dirty.Height,
                                        .DestinationColumns = storageGrid.Columns,
                                    },
                                    candidate.mElevationMetres);
            }
        }

        const EnvironmentFieldStatus slopeStatus =
            tryUpdateLocal(EnvironmentFieldChannel::Slope, { .X = SLOPE_HALO_SAMPLES, .Z = SLOPE_HALO_SAMPLES }, false);
        if (slopeStatus != EnvironmentFieldStatus::Success)
        {
            return slopeStatus;
        }

        const bool isAspectParameterChanged =
            AreAspectParametersEqual(baseFieldSet.mParameters.Aspect, updatedInput.Parameters.Aspect) == false;
        const EnvironmentFieldStatus aspectStatus = tryUpdateLocal(EnvironmentFieldChannel::Aspect,
                                                                   {
                                                                       .X = ASPECT_HALO_SAMPLES,
                                                                       .Z = ASPECT_HALO_SAMPLES,
                                                                   },
                                                                   isAspectParameterChanged);
        if (aspectStatus != EnvironmentFieldStatus::Success)
        {
            return aspectStatus;
        }

        const bool isCurvatureParameterChanged =
            AreCurvatureParametersEqual(baseFieldSet.mParameters.Curvature, updatedInput.Parameters.Curvature) == false;
        const EnvironmentFieldStatus curvatureStatus =
            tryUpdateLocal(EnvironmentFieldChannel::MeanCurvature,
                           { .X = CURVATURE_HALO_SAMPLES, .Z = CURVATURE_HALO_SAMPLES },
                           isCurvatureParameterChanged);
        if (curvatureStatus != EnvironmentFieldStatus::Success)
        {
            return curvatureStatus;
        }

        const bool isReliefParameterChanged =
            AreLocalReliefParametersEqual(baseFieldSet.mParameters.LocalRelief, updatedInput.Parameters.LocalRelief) ==
            false;
        const EnvironmentFieldStatus reliefStatus =
            tryUpdateLocal(EnvironmentFieldChannel::LocalRelief, halos.Relief, isReliefParameterChanged);
        if (reliefStatus != EnvironmentFieldStatus::Success)
        {
            return reliefStatus;
        }

        const bool isExposureParameterChanged =
            AreExposureParametersEqual(baseFieldSet.mParameters.Exposure, updatedInput.Parameters.Exposure) == false;
        const EnvironmentFieldStatus exposureStatus =
            tryUpdateLocal(EnvironmentFieldChannel::Exposure, halos.Exposure, isExposureParameterChanged);
        if (exposureStatus != EnvironmentFieldStatus::Success)
        {
            return exposureStatus;
        }

        // Drainage and wetness (whole-domain recompute when enabled)
        if (updatedTerrain.ShouldComputeDrainage == true)
        {
            const EnvironmentFieldStatus drainageStatus = TryComputeDrainageAndWetness(updatedTerrain,
                                                                                       updatedInput.Parameters,
                                                                                       tileOffset,
                                                                                       storageGrid,
                                                                                       candidate);
            if (drainageStatus != EnvironmentFieldStatus::Success)
            {
                return drainageStatus;
            }
        }

        ConfigureTerrainDescriptors(candidate,
                                    updatedTerrain,
                                    candidate.mOriginSample,
                                    storageGrid,
                                    updatedSourceDigest,
                                    halos);

        if (TryComputeDigests(candidate) == false)
        {
            return EnvironmentFieldStatus::AllocationFailed;
        }

        // Build exact per-channel invalidation report.
        EnvironmentInvalidationReport report;
        report.PreviousCacheKey = baseFieldSet.mStaticCacheKey;
        report.NewCacheKey = candidate.mStaticCacheKey;

        for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
        {
            const EnvironmentFieldChannel channel = static_cast<EnvironmentFieldChannel>(index);
            EnvironmentChannelInvalidation& entry = report.Channels[index];
            entry.Channel = channel;
            entry.PreviousDigest = baseFieldSet.mChannelDigests[index];
            entry.NewDigest = candidate.mChannelDigests[index];

            const EnvironmentFieldDescriptor& baseDescriptor = baseFieldSet.mDescriptors[index];
            const EnvironmentFieldDescriptor& newDescriptor = candidate.mDescriptors[index];

            if (baseDescriptor.IsBound != newDescriptor.IsBound)
            {
                entry.IsInvalidated = true;
                entry.Reason = EnvironmentInvalidationReason::BindingChanged;
                ++report.InvalidatedChannelCount;
                continue;
            }

            if (newDescriptor.IsBound == false)
            {
                entry.IsInvalidated = false;
                entry.Reason = EnvironmentInvalidationReason::None;
                continue;
            }

            if (IsEnvironmentClimateChannel(channel) == true)
            {
                if (entry.PreviousDigest != entry.NewDigest ||
                    AreDescriptorsEqual(baseDescriptor, newDescriptor) == false)
                {
                    entry.IsInvalidated = true;
                    entry.Reason = EnvironmentInvalidationReason::SourceChanged;
                    ++report.InvalidatedChannelCount;
                }
                continue;
            }

            // Compare grid samples to find the exact changed count and dirty rectangle.
            bool hasOutsideLocalHaloChange = false;
            for (uint32 row = 0; row < storageGrid.Rows; ++row)
            {
                for (uint32 column = 0; column < storageGrid.Columns; ++column)
                {
                    const usize sampleIndex = (static_cast<usize>(row) * storageGrid.Columns) + column;
                    bool isDifferent = false;
                    switch (channel)
                    {
                        case EnvironmentFieldChannel::Elevation:
                            isDifferent =
                                baseFieldSet.mElevationMetres[sampleIndex] != candidate.mElevationMetres[sampleIndex];
                            break;
                        case EnvironmentFieldChannel::LocalRelief:
                            isDifferent = baseFieldSet.mLocalReliefMetres[sampleIndex] !=
                                          candidate.mLocalReliefMetres[sampleIndex];
                            break;
                        case EnvironmentFieldChannel::LocalReliefSpan:
                            isDifferent = baseFieldSet.mLocalReliefSpanMetres[sampleIndex] !=
                                          candidate.mLocalReliefSpanMetres[sampleIndex];
                            break;
                        case EnvironmentFieldChannel::Slope:
                            isDifferent = baseFieldSet.mSlope[sampleIndex] != candidate.mSlope[sampleIndex];
                            break;
                        case EnvironmentFieldChannel::Aspect:
                            isDifferent =
                                baseFieldSet.mAspect[sampleIndex].IsDefined !=
                                    candidate.mAspect[sampleIndex].IsDefined ||
                                (baseFieldSet.mAspect[sampleIndex].IsDefined == true &&
                                 baseFieldSet.mAspect[sampleIndex].Radians != candidate.mAspect[sampleIndex].Radians);
                            break;
                        case EnvironmentFieldChannel::MeanCurvature:
                            isDifferent = baseFieldSet.mCurvature[sampleIndex].MeanPerMetre !=
                                          candidate.mCurvature[sampleIndex].MeanPerMetre;
                            break;
                        case EnvironmentFieldChannel::ProfileCurvature:
                            isDifferent = baseFieldSet.mCurvature[sampleIndex].ProfilePerMetre !=
                                          candidate.mCurvature[sampleIndex].ProfilePerMetre;
                            break;
                        case EnvironmentFieldChannel::TangentialCurvature:
                            isDifferent = baseFieldSet.mCurvature[sampleIndex].TangentialPerMetre !=
                                          candidate.mCurvature[sampleIndex].TangentialPerMetre;
                            break;
                        case EnvironmentFieldChannel::Exposure:
                            isDifferent = baseFieldSet.mExposure[sampleIndex] != candidate.mExposure[sampleIndex];
                            break;
                        case EnvironmentFieldChannel::DrainageFilledElevation:
                            isDifferent = baseFieldSet.mDrainageFilledElevationMetres[sampleIndex] !=
                                          candidate.mDrainageFilledElevationMetres[sampleIndex];
                            break;
                        case EnvironmentFieldChannel::DrainageFlowDirection:
                            isDifferent = baseFieldSet.mDrainageFlowDirection[sampleIndex] !=
                                          candidate.mDrainageFlowDirection[sampleIndex];
                            break;
                        case EnvironmentFieldChannel::DrainageAccumulation:
                            isDifferent = baseFieldSet.mDrainageAccumulation[sampleIndex] !=
                                          candidate.mDrainageAccumulation[sampleIndex];
                            break;
                        case EnvironmentFieldChannel::Wetness:
                            isDifferent = baseFieldSet.mWetness[sampleIndex] != candidate.mWetness[sampleIndex];
                            break;
                        case EnvironmentFieldChannel::ClimateTemperatureNormal:
                        case EnvironmentFieldChannel::ClimateHumidityNormal:
                        case EnvironmentFieldChannel::ClimatePrecipitationNormal:
                        case EnvironmentFieldChannel::ClimateCloudCoverageNormal:
                        case EnvironmentFieldChannel::ClimateWindXNormal:
                        case EnvironmentFieldChannel::ClimateWindZNormal:
                            break;
                    }
                    if (isDifferent == true)
                    {
                        const TerrainSampleAddress address{
                            candidate.mOriginSample.X + static_cast<int64>(column),
                            candidate.mOriginSample.Z + static_cast<int64>(row),
                        };
                        RecordChangedSample(address, entry.HasDirtyRegion, entry.DirtyRegion, entry.ChangedSampleCount);
                        if (IsEnvironmentDrainageChannel(channel) == true &&
                            IsInsideExpandedRegion(address,
                                                   editedRegion,
                                                   static_cast<int64>(DRAINAGE_LOCAL_HALO_SAMPLES),
                                                   static_cast<int64>(DRAINAGE_LOCAL_HALO_SAMPLES)) == false)
                        {
                            hasOutsideLocalHaloChange = true;
                        }
                    }
                }
            }

            bool isParameterChanged = false;
            if (channel == EnvironmentFieldChannel::Aspect)
            {
                isParameterChanged =
                    AreAspectParametersEqual(baseFieldSet.mParameters.Aspect, updatedInput.Parameters.Aspect) == false;
            }
            else if (channel == EnvironmentFieldChannel::MeanCurvature ||
                     channel == EnvironmentFieldChannel::ProfileCurvature ||
                     channel == EnvironmentFieldChannel::TangentialCurvature)
            {
                isParameterChanged = AreCurvatureParametersEqual(baseFieldSet.mParameters.Curvature,
                                                                 updatedInput.Parameters.Curvature) == false;
            }
            else if (channel == EnvironmentFieldChannel::LocalRelief ||
                     channel == EnvironmentFieldChannel::LocalReliefSpan)
            {
                isParameterChanged = AreLocalReliefParametersEqual(baseFieldSet.mParameters.LocalRelief,
                                                                   updatedInput.Parameters.LocalRelief) == false;
            }
            else if (channel == EnvironmentFieldChannel::Exposure)
            {
                isParameterChanged = AreExposureParametersEqual(baseFieldSet.mParameters.Exposure,
                                                                updatedInput.Parameters.Exposure) == false;
            }
            else if (channel == EnvironmentFieldChannel::Wetness)
            {
                isParameterChanged = AreWetnessParametersEqual(baseFieldSet.mParameters.Wetness,
                                                               updatedInput.Parameters.Wetness) == false;
            }

            if (hasOutsideLocalHaloChange == true)
            {
                entry.IsInvalidated = true;
                entry.Reason = EnvironmentInvalidationReason::WatershedChange;
                report.HasWatershedChange = true;
                ++report.InvalidatedChannelCount;
            }
            else if (isParameterChanged == true)
            {
                entry.IsInvalidated = true;
                entry.Reason = EnvironmentInvalidationReason::ParameterChanged;
                ++report.InvalidatedChannelCount;
            }
            else if (entry.ChangedSampleCount > 0)
            {
                entry.IsInvalidated = true;
                entry.Reason = EnvironmentInvalidationReason::LocalEdit;
                ++report.InvalidatedChannelCount;
            }
        }

        outUpdatedFieldSet = foundation::Move(candidate);
        outReport = report;
        return EnvironmentFieldStatus::Success;
    }

    [[nodiscard]] static EnvironmentFieldStatus TryLocateContinuous(const EnvironmentFieldSet& fieldSet,
                                                                    WorldPositionMetres positionWorld,
                                                                    ContinuousCellLocation& outLocation) noexcept
    {
        if (math::IsFinite(positionWorld.X) == false || math::IsFinite(positionWorld.Z) == false)
        {
            return EnvironmentFieldStatus::NonFiniteInput;
        }
        const EnvironmentFieldExtent& extent =
            fieldSet.mDescriptors[ToChannelIndex(EnvironmentFieldChannel::Elevation)].Extent;
        if (positionWorld.X < extent.MinimumXMetres || positionWorld.X > extent.MaximumXMetres ||
            positionWorld.Z < extent.MinimumZMetres || positionWorld.Z > extent.MaximumZMetres)
        {
            return EnvironmentFieldStatus::OutsideDomain;
        }
        const float64 spacingX = static_cast<float64>(fieldSet.mGrid.SpacingXMetres);
        const float64 spacingZ = static_cast<float64>(fieldSet.mGrid.SpacingZMetres);
        const float64 localX = math::Clamp((positionWorld.X - extent.MinimumXMetres) / spacingX,
                                           0.0,
                                           static_cast<float64>(fieldSet.mGrid.Columns - 1));
        const float64 localZ = math::Clamp((positionWorld.Z - extent.MinimumZMetres) / spacingZ,
                                           0.0,
                                           static_cast<float64>(fieldSet.mGrid.Rows - 1));
        const uint32 lastCellX = fieldSet.mGrid.Columns - 2;
        const uint32 lastCellZ = fieldSet.mGrid.Rows - 2;
        const uint32 floorX = static_cast<uint32>(math::Floor(localX));
        const uint32 floorZ = static_cast<uint32>(math::Floor(localZ));
        outLocation.CellX = math::Min(floorX, lastCellX);
        outLocation.CellZ = math::Min(floorZ, lastCellZ);
        outLocation.FractionX = math::Clamp(localX - static_cast<float64>(outLocation.CellX), 0.0, 1.0);
        outLocation.FractionZ = math::Clamp(localZ - static_cast<float64>(outLocation.CellZ), 0.0, 1.0);
        return EnvironmentFieldStatus::Success;
    }

    /// Inclusive region of a grid whose sample (0, 0) is originSample.
    [[nodiscard]] static TerrainSampleRegion GetRegion(TerrainSampleAddress originSample,
                                                       const TerrainFieldGrid& grid) noexcept
    {
        return
        {
            .Minimum = originSample,
            .Maximum =
            {
                .X = originSample.X + static_cast<int64>(grid.Columns) - 1,
                .Z = originSample.Z + static_cast<int64>(grid.Rows) - 1,
            },
        };
    }

    [[nodiscard]] static EnvironmentFieldStatus TryLocateGridSample(const EnvironmentFieldSet& fieldSet,
                                                                    TerrainSampleAddress globalSample,
                                                                    usize& outSampleIndex) noexcept
    {
        const int64 localX = globalSample.X - fieldSet.mOriginSample.X;
        const int64 localZ = globalSample.Z - fieldSet.mOriginSample.Z;
        if (localX < 0 || localZ < 0 || localX >= static_cast<int64>(fieldSet.mGrid.Columns) ||
            localZ >= static_cast<int64>(fieldSet.mGrid.Rows))
        {
            return EnvironmentFieldStatus::OutsideDomain;
        }
        outSampleIndex = (static_cast<usize>(localZ) * fieldSet.mGrid.Columns) + static_cast<usize>(localX);
        return EnvironmentFieldStatus::Success;
    }

    [[nodiscard]] static float64
    ReadScalarAtIndex(const EnvironmentFieldSet& fieldSet, EnvironmentFieldChannel channel, usize index) noexcept
    {
        switch (channel)
        {
            case EnvironmentFieldChannel::Elevation:
                return static_cast<float64>(fieldSet.mElevationMetres[index]);
            case EnvironmentFieldChannel::LocalRelief:
                return static_cast<float64>(fieldSet.mLocalReliefMetres[index]);
            case EnvironmentFieldChannel::LocalReliefSpan:
                return static_cast<float64>(fieldSet.mLocalReliefSpanMetres[index]);
            case EnvironmentFieldChannel::Slope:
                return static_cast<float64>(fieldSet.mSlope[index]);
            case EnvironmentFieldChannel::MeanCurvature:
                return static_cast<float64>(fieldSet.mCurvature[index].MeanPerMetre);
            case EnvironmentFieldChannel::ProfileCurvature:
                return static_cast<float64>(fieldSet.mCurvature[index].ProfilePerMetre);
            case EnvironmentFieldChannel::TangentialCurvature:
                return static_cast<float64>(fieldSet.mCurvature[index].TangentialPerMetre);
            case EnvironmentFieldChannel::Exposure:
                return static_cast<float64>(fieldSet.mExposure[index]);
            case EnvironmentFieldChannel::DrainageFilledElevation:
                return static_cast<float64>(fieldSet.mDrainageFilledElevationMetres[index]);
            case EnvironmentFieldChannel::DrainageAccumulation:
                return static_cast<float64>(fieldSet.mDrainageAccumulation[index]);
            case EnvironmentFieldChannel::Wetness:
                return static_cast<float64>(fieldSet.mWetness[index]);
            case EnvironmentFieldChannel::Aspect:
            case EnvironmentFieldChannel::DrainageFlowDirection:
            case EnvironmentFieldChannel::ClimateTemperatureNormal:
            case EnvironmentFieldChannel::ClimateHumidityNormal:
            case EnvironmentFieldChannel::ClimatePrecipitationNormal:
            case EnvironmentFieldChannel::ClimateCloudCoverageNormal:
            case EnvironmentFieldChannel::ClimateWindXNormal:
            case EnvironmentFieldChannel::ClimateWindZNormal:
                return 0.0;
        }
        return 0.0;
    }
};

EnvironmentFieldUnits GetEnvironmentFieldChannelUnits(EnvironmentFieldChannel channel) noexcept
{
    return GetChannelUnits(channel);
}

std::string_view GetEnvironmentFieldChannelName(EnvironmentFieldChannel channel) noexcept
{
    switch (channel)
    {
        case EnvironmentFieldChannel::Elevation:
            return "terrain.elevation";
        case EnvironmentFieldChannel::LocalRelief:
            return "terrain.local_relief";
        case EnvironmentFieldChannel::LocalReliefSpan:
            return "terrain.local_relief_span";
        case EnvironmentFieldChannel::Slope:
            return "terrain.slope";
        case EnvironmentFieldChannel::Aspect:
            return "terrain.aspect";
        case EnvironmentFieldChannel::MeanCurvature:
            return "terrain.curvature_mean";
        case EnvironmentFieldChannel::ProfileCurvature:
            return "terrain.curvature_profile";
        case EnvironmentFieldChannel::TangentialCurvature:
            return "terrain.curvature_tangential";
        case EnvironmentFieldChannel::Exposure:
            return "terrain.exposure";
        case EnvironmentFieldChannel::DrainageFilledElevation:
            return "terrain.drainage_filled_elevation";
        case EnvironmentFieldChannel::DrainageFlowDirection:
            return "terrain.drainage_flow_direction";
        case EnvironmentFieldChannel::DrainageAccumulation:
            return "terrain.drainage_accumulation";
        case EnvironmentFieldChannel::Wetness:
            return "terrain.wetness";
        case EnvironmentFieldChannel::ClimateTemperatureNormal:
            return "climate.temperature_normal";
        case EnvironmentFieldChannel::ClimateHumidityNormal:
            return "climate.humidity_normal";
        case EnvironmentFieldChannel::ClimatePrecipitationNormal:
            return "climate.precipitation_normal";
        case EnvironmentFieldChannel::ClimateCloudCoverageNormal:
            return "climate.cloud_coverage_normal";
        case EnvironmentFieldChannel::ClimateWindXNormal:
            return "climate.wind_x_normal";
        case EnvironmentFieldChannel::ClimateWindZNormal:
            return "climate.wind_z_normal";
    }
    return "unknown";
}

EnvironmentFieldParameters EnvironmentFieldParameters::MakeDefault() noexcept
{
    EnvironmentFieldParameters parameters;
    for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
    {
        parameters.MissingPolicies[index] = GetDefaultMissingPolicy(static_cast<EnvironmentFieldChannel>(index));
    }
    return parameters;
}

EnvironmentFieldStatus TryBuildEnvironmentClimateNormalsFromBlob(BorrowedView<const uint8> climateBlobBytes,
                                                                 uint32 referenceSeasonId,
                                                                 std::string_view sourceName,
                                                                 EnvironmentClimateNormals& outNormals) noexcept
{
    if (climateBlobBytes.IsValid() == false ||
        climateBlobBytes.GetSize() < weather_format::CLIMATE_HEADER_RECORD_BYTES ||
        climateBlobBytes.GetSize() > weather_format::MAX_CLIMATE_BYTES)
    {
        return EnvironmentFieldStatus::InvalidClimate;
    }

    WeatherByteReader reader
    {
        .Bytes = std::span<const uint8>(climateBlobBytes.GetDataOrNull(), climateBlobBytes.GetSize()),
        .Offset = 0,
        .HasFailed = false,
    };
    const ClimateHeaderRecord header = weather_format::ReadClimateHeader(reader);
    if (reader.HasFailed == true || weather_format::HasClimateMagic(header) == false ||
        weather_format::IsClimateVersionSupported(header.FormatVersion) == false ||
        header.PresetCount > weather_format::MAX_WEATHER_PRESETS ||
        header.ScheduleCount > weather_format::MAX_WEATHER_SCHEDULES ||
        header.ScheduleEntryCount > weather_format::MAX_WEATHER_SCHEDULE_ENTRIES ||
        header.RegionCount > weather_format::MAX_WEATHER_REGIONS ||
        header.WindSourceCount > weather_format::MAX_WIND_SOURCES)
    {
        return EnvironmentFieldStatus::InvalidClimate;
    }

    FixedArray<WeatherPresetRecord, weather_format::MAX_WEATHER_PRESETS> presets;
    FixedArray<WeatherScheduleRecord, weather_format::MAX_WEATHER_SCHEDULES> schedules;
    FixedArray<WeatherScheduleEntryRecord, weather_format::MAX_WEATHER_SCHEDULE_ENTRIES> entries;
    FixedArray<WeatherRegionRecord, weather_format::MAX_WEATHER_REGIONS> regions;

    for (uint32 index = 0; index < header.PresetCount; ++index)
    {
        if (presets.TryAdd(weather_format::ReadWeatherPreset(reader)) == false)
        {
            return EnvironmentFieldStatus::InvalidClimate;
        }
    }
    for (uint32 index = 0; index < header.ScheduleCount; ++index)
    {
        if (schedules.TryAdd(weather_format::ReadWeatherSchedule(reader)) == false)
        {
            return EnvironmentFieldStatus::InvalidClimate;
        }
    }
    for (uint32 index = 0; index < header.ScheduleEntryCount; ++index)
    {
        if (entries.TryAdd(weather_format::ReadWeatherScheduleEntry(reader)) == false)
        {
            return EnvironmentFieldStatus::InvalidClimate;
        }
    }
    for (uint32 index = 0; index < header.RegionCount; ++index)
    {
        if (regions.TryAdd(weather_format::ReadWeatherRegion(reader)) == false)
        {
            return EnvironmentFieldStatus::InvalidClimate;
        }
    }
    // The normals average the authored ground wind. The gust averages zero and sources are local, so the wind records
    // are validated with the climate and add nothing here.
    const bool hasWind = weather_format::HasWindRecords(header.FormatVersion);
    WindProfileRecord windProfile;
    FixedArray<WindSourceRecord, weather_format::MAX_WIND_SOURCES> windSources;
    if (hasWind == true)
    {
        windProfile = weather_format::ReadWindProfile(reader);
        for (uint32 index = 0; index < header.WindSourceCount; ++index)
        {
            if (windSources.TryAdd(weather_format::ReadWindSource(reader)) == false)
            {
                return EnvironmentFieldStatus::InvalidClimate;
            }
        }
    }
    if (reader.HasFailed == true || reader.GetRemaining() != 0)
    {
        return EnvironmentFieldStatus::InvalidClimate;
    }

    const ClimateRecordsView records
    {
        .HeaderOrNull = &header,
        .Presets = std::span<const WeatherPresetRecord>(presets.GetData(), presets.GetSize()),
        .Schedules = std::span<const WeatherScheduleRecord>(schedules.GetData(), schedules.GetSize()),
        .Entries = std::span<const WeatherScheduleEntryRecord>(entries.GetData(), entries.GetSize()),
        .Regions = std::span<const WeatherRegionRecord>(regions.GetData(), regions.GetSize()),
        .WindProfileOrNull = hasWind == true ? &windProfile : nullptr,
        .WindSources = std::span<const WindSourceRecord>(windSources.GetData(), windSources.GetSize()),
    };
    if (weather_format::ValidateClimateRecords(records) != WeatherFormatStatus::Success)
    {
        return EnvironmentFieldStatus::InvalidClimate;
    }

    EnvironmentClimateNormals candidate;
    candidate.ClimateId = header.ClimateId;
    candidate.SourceRevision = header.ClimateRevision;
    candidate.ReferenceSeasonId = referenceSeasonId;
    const std::string_view chosenName = sourceName.empty() == true ? DEFAULT_CLIMATE_SOURCE_NAME : sourceName;
    if (TryAssignIdentifier(chosenName, candidate.SourceName) == false)
    {
        return EnvironmentFieldStatus::InvalidArgument;
    }
    candidate.DomainWorld = header.DomainWorld;
    candidate.DefaultNormals =
        ComputeScheduleCycleNormals(presets.AsView(), entries.AsView(), schedules[header.DefaultScheduleIndex]);
    for (usize index = 0; index < regions.GetSize(); ++index)
    {
        const WeatherRegionRecord& regionRecord = regions[index];
        EnvironmentClimateRegionNormals regionNormals;
        regionNormals.RegionId = regionRecord.Id;
        regionNormals.Priority = regionRecord.Priority;
        regionNormals.BoundsWorld = regionRecord.BoundsWorld;
        regionNormals.FeatherMillimetres = regionRecord.FeatherMillimetres;
        regionNormals.Normals =
            ComputeScheduleCycleNormals(presets.AsView(), entries.AsView(), schedules[regionRecord.ScheduleIndex]);
        if (candidate.Regions.TryAdd(regionNormals) == false)
        {
            return EnvironmentFieldStatus::InvalidClimate;
        }
    }

    if (TryComputeClimateNormalsDigest(candidate, candidate.SourceDigest) == false)
    {
        return EnvironmentFieldStatus::AllocationFailed;
    }
    outNormals = foundation::Move(candidate);
    return EnvironmentFieldStatus::Success;
}

EnvironmentFieldStatus TryFinalizeEnvironmentClimateNormals(EnvironmentClimateNormals& inoutNormals) noexcept
{
    EnvironmentClimateNormals candidate = inoutNormals;
    if (candidate.ClimateId == 0 || candidate.SourceRevision == 0 ||
        weather_format::IsWeatherBoundsValid(candidate.DomainWorld) == false)
    {
        return EnvironmentFieldStatus::InvalidClimate;
    }
    if (AreClimateChannelNormalsValid(candidate.DefaultNormals) == false)
    {
        return EnvironmentFieldStatus::InvalidClimate;
    }
    if (candidate.SourceName.IsEmpty() == true)
    {
        candidate.SourceName = MakeIdentifier(DEFAULT_CLIMATE_SOURCE_NAME);
    }
    for (usize index = 0; index < candidate.Regions.GetSize(); ++index)
    {
        const EnvironmentClimateRegionNormals& region = candidate.Regions[index];
        if (region.RegionId == 0 || weather_format::IsWeatherBoundsValid(region.BoundsWorld) == false ||
            weather_format::IsWeatherBoundsContained(region.BoundsWorld, candidate.DomainWorld) == false ||
            AreClimateChannelNormalsValid(region.Normals) == false)
        {
            return EnvironmentFieldStatus::InvalidClimate;
        }
        for (usize earlier = 0; earlier < index; ++earlier)
        {
            if (candidate.Regions[earlier].RegionId == region.RegionId)
            {
                return EnvironmentFieldStatus::InvalidClimate;
            }
        }
    }

    // Insertion sort regions into canonical resolution order (at most MAX_ENVIRONMENT_CLIMATE_REGIONS = 8).
    for (usize index = 1; index < candidate.Regions.GetSize(); ++index)
    {
        const EnvironmentClimateRegionNormals value = candidate.Regions[index];
        usize position = index;
        while (position > 0 && IsClimateRegionBefore(value, candidate.Regions[position - 1]) == true)
        {
            candidate.Regions[position] = candidate.Regions[position - 1];
            --position;
        }
        candidate.Regions[position] = value;
    }

    if (TryComputeClimateNormalsDigest(candidate, candidate.SourceDigest) == false)
    {
        return EnvironmentFieldStatus::AllocationFailed;
    }
    inoutNormals = foundation::Move(candidate);
    return EnvironmentFieldStatus::Success;
}

EnvironmentFieldSet::EnvironmentFieldSet() noexcept
{
    EnvironmentFieldSetAccess::ResetDescriptors(*this, EnvironmentFieldParameters::MakeDefault());
}

bool EnvironmentFieldSet::IsEmpty() const noexcept
{
    for (usize index = 0; index < ENVIRONMENT_FIELD_CHANNEL_COUNT; ++index)
    {
        if (mDescriptors[index].IsBound == true)
        {
            return false;
        }
    }
    return true;
}

terrain::TerrainSampleRegion EnvironmentFieldSet::GetGridRegion() const noexcept
{
    return EnvironmentFieldSetAccess::GetRegion(mOriginSample, mGrid);
}

terrain::TerrainSampleRegion EnvironmentFieldSet::GetDomainRegion() const noexcept
{
    return EnvironmentFieldSetAccess::GetRegion(mDomainOriginSample, mDomainGrid);
}

EnvironmentFieldStatus EnvironmentFieldSet::TryGetSampleWorldPosition(
    TerrainSampleAddress globalSample,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): X precedes Z, as in every position.
    float64& outWorldXMetres,
    float64& outWorldZMetres) const noexcept
{
    if (HasTerrain() == false)
    {
        return EnvironmentFieldStatus::MissingRequiredSource;
    }
    const TerrainSampleRegion domain = GetDomainRegion();
    if (globalSample.X < domain.Minimum.X || globalSample.X > domain.Maximum.X || globalSample.Z < domain.Minimum.Z ||
        globalSample.Z > domain.Maximum.Z)
    {
        return EnvironmentFieldStatus::OutsideDomain;
    }
    outWorldXMetres =
        mWorldOriginXMetres + (static_cast<float64>(globalSample.X) * static_cast<float64>(mGrid.SpacingXMetres));
    outWorldZMetres =
        mWorldOriginZMetres + (static_cast<float64>(globalSample.Z) * static_cast<float64>(mGrid.SpacingZMetres));
    return EnvironmentFieldStatus::Success;
}

EnvironmentFieldStatus EnvironmentFieldSet::TryFindNearestGridSample(float64 worldXMetres,
                                                                     float64 worldZMetres,
                                                                     TerrainSampleAddress& outSample) const noexcept
{
    if (math::IsFinite(worldXMetres) == false || math::IsFinite(worldZMetres) == false)
    {
        return EnvironmentFieldStatus::NonFiniteInput;
    }
    if (HasTerrain() == false)
    {
        return EnvironmentFieldStatus::MissingRequiredSource;
    }
    const TerrainSampleRegion region = GetGridRegion();
    const float64 sampleX = (worldXMetres - mWorldOriginXMetres) / static_cast<float64>(mGrid.SpacingXMetres);
    const float64 sampleZ = (worldZMetres - mWorldOriginZMetres) / static_cast<float64>(mGrid.SpacingZMetres);
    if (sampleX < static_cast<float64>(region.Minimum.X) || sampleX > static_cast<float64>(region.Maximum.X) ||
        sampleZ < static_cast<float64>(region.Minimum.Z) || sampleZ > static_cast<float64>(region.Maximum.Z))
    {
        return EnvironmentFieldStatus::OutsideDomain;
    }
    outSample =
    {
        .X = static_cast<int64>(math::Floor(sampleX + 0.5)),
        .Z = static_cast<int64>(math::Floor(sampleZ + 0.5)),
    };
    return EnvironmentFieldStatus::Success;
}

EnvironmentFieldStatus EnvironmentFieldSet::TrySampleScalar(EnvironmentFieldChannel channel,
                                                            float64 worldXMetres,
                                                            float64 worldZMetres,
                                                            EnvironmentScalarSample& outSample) const noexcept
{
    if (IsValidChannel(channel) == false || channel == EnvironmentFieldChannel::Aspect ||
        channel == EnvironmentFieldChannel::DrainageFlowDirection)
    {
        return EnvironmentFieldStatus::InvalidArgument;
    }
    if (math::IsFinite(worldXMetres) == false || math::IsFinite(worldZMetres) == false)
    {
        return EnvironmentFieldStatus::NonFiniteInput;
    }
    const EnvironmentFieldDescriptor& descriptor = mDescriptors[ToChannelIndex(channel)];
    if (descriptor.IsBound == false)
    {
        if (descriptor.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::OptionalNeutral)
        {
            outSample = { .Value = descriptor.MissingPolicy.NeutralValue, .IsNeutralFallback = true };
            return EnvironmentFieldStatus::Success;
        }
        return EnvironmentFieldStatus::MissingRequiredSource;
    }

    if (IsEnvironmentClimateChannel(channel) == true)
    {
        float32 value = 0;
        const EnvironmentFieldStatus status =
            SampleClimateNormalsChannel(mClimateNormals, channel, { .X = worldXMetres, .Z = worldZMetres }, value);
        if (status != EnvironmentFieldStatus::Success)
        {
            return status;
        }
        outSample = { .Value = value, .IsNeutralFallback = false };
        return EnvironmentFieldStatus::Success;
    }

    ContinuousCellLocation location;
    const EnvironmentFieldStatus locateStatus =
        EnvironmentFieldSetAccess::TryLocateContinuous(*this, { .X = worldXMetres, .Z = worldZMetres }, location);
    if (locateStatus != EnvironmentFieldStatus::Success)
    {
        return locateStatus;
    }

    const usize columns = mGrid.Columns;
    const usize index00 = (static_cast<usize>(location.CellZ) * columns) + location.CellX;
    const usize index10 = index00 + 1;
    const usize index01 = index00 + columns;
    const usize index11 = index01 + 1;

    const float64 v00 = EnvironmentFieldSetAccess::ReadScalarAtIndex(*this, channel, index00);
    const float64 v10 = EnvironmentFieldSetAccess::ReadScalarAtIndex(*this, channel, index10);
    const float64 v01 = EnvironmentFieldSetAccess::ReadScalarAtIndex(*this, channel, index01);
    const float64 v11 = EnvironmentFieldSetAccess::ReadScalarAtIndex(*this, channel, index11);

    float64 interpolated = 0.0;
    if (channel == EnvironmentFieldChannel::Elevation)
    {
        // Canonical piecewise planar surface on the fixed (0,0)-(1,1) diagonal, matching TrySampleTerrainTile.
        if (location.FractionX >= location.FractionZ)
        {
            interpolated = v00 + (location.FractionX * (v10 - v00)) + (location.FractionZ * (v11 - v10));
        }
        else
        {
            interpolated = v00 + (location.FractionX * (v11 - v01)) + (location.FractionZ * (v01 - v00));
        }
    }
    else
    {
        const float64 top = math::Lerp(v00, v10, location.FractionX);
        const float64 bottom = math::Lerp(v01, v11, location.FractionX);
        interpolated = math::Lerp(top, bottom, location.FractionZ);
    }

    outSample = { .Value = static_cast<float32>(interpolated), .IsNeutralFallback = false };
    return EnvironmentFieldStatus::Success;
}

EnvironmentFieldStatus
EnvironmentFieldSet::TrySampleScalarForRule(const EnvironmentFieldRequirement& requirement,
                                            float64 worldXMetres,
                                            float64 worldZMetres,
                                            EnvironmentScalarSample& outSample,
                                            EnvironmentMissingSourceDiagnostic& outDiagnostic) const noexcept
{
    if (IsValidChannel(requirement.Channel) == false || requirement.Channel == EnvironmentFieldChannel::Aspect ||
        requirement.Channel == EnvironmentFieldChannel::DrainageFlowDirection)
    {
        return EnvironmentFieldStatus::InvalidArgument;
    }
    if (math::IsFinite(requirement.MissingPolicy.NeutralValue) == false || math::IsFinite(worldXMetres) == false ||
        math::IsFinite(worldZMetres) == false)
    {
        return EnvironmentFieldStatus::NonFiniteInput;
    }
    const EnvironmentFieldDescriptor& descriptor = mDescriptors[ToChannelIndex(requirement.Channel)];
    if (descriptor.IsBound == false)
    {
        if (requirement.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::OptionalNeutral)
        {
            outSample = { .Value = requirement.MissingPolicy.NeutralValue, .IsNeutralFallback = true };
            outDiagnostic = {};
            return EnvironmentFieldStatus::Success;
        }
        outDiagnostic.Channel = requirement.Channel;
        outDiagnostic.FieldName = MakeIdentifier(GetEnvironmentFieldChannelName(requirement.Channel));
        outDiagnostic.RuleName = requirement.RuleName;
        outDiagnostic.ExpectedSourceName =
            requirement.ExpectedSourceName.IsEmpty() == true ? descriptor.SourceName : requirement.ExpectedSourceName;
        return EnvironmentFieldStatus::MissingRequiredSource;
    }
    const EnvironmentFieldStatus status = TrySampleScalar(requirement.Channel, worldXMetres, worldZMetres, outSample);
    if (status == EnvironmentFieldStatus::Success)
    {
        outDiagnostic = {};
    }
    return status;
}

EnvironmentFieldStatus EnvironmentFieldSet::TrySampleAspect(float64 worldXMetres,
                                                            float64 worldZMetres,
                                                            EnvironmentAspectSample& outSample) const noexcept
{
    if (math::IsFinite(worldXMetres) == false || math::IsFinite(worldZMetres) == false)
    {
        return EnvironmentFieldStatus::NonFiniteInput;
    }
    const EnvironmentFieldDescriptor& descriptor = mDescriptors[ToChannelIndex(EnvironmentFieldChannel::Aspect)];
    if (descriptor.IsBound == false)
    {
        if (descriptor.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::OptionalNeutral)
        {
            outSample = { .Radians = 0, .IsDefined = false, .IsNeutralFallback = true };
            return EnvironmentFieldStatus::Success;
        }
        return EnvironmentFieldStatus::MissingRequiredSource;
    }

    ContinuousCellLocation location;
    const EnvironmentFieldStatus locateStatus =
        EnvironmentFieldSetAccess::TryLocateContinuous(*this, { .X = worldXMetres, .Z = worldZMetres }, location);
    if (locateStatus != EnvironmentFieldStatus::Success)
    {
        return locateStatus;
    }

    const usize columns = mGrid.Columns;
    const usize index00 = (static_cast<usize>(location.CellZ) * columns) + location.CellX;
    const StaticArray<usize, CELL_CORNER_COUNT> cornerIndices = {
        index00,
        index00 + 1,
        index00 + columns,
        index00 + columns + 1,
    };
    const StaticArray<float64, CELL_CORNER_COUNT> cornerWeights = {
        (1.0 - location.FractionX) * (1.0 - location.FractionZ),
        location.FractionX * (1.0 - location.FractionZ),
        (1.0 - location.FractionX) * location.FractionZ,
        location.FractionX * location.FractionZ,
    };

    float64 eastSum = 0.0;
    float64 northSum = 0.0;
    for (usize corner = 0; corner < cornerIndices.GetSize(); ++corner)
    {
        if (cornerWeights[corner] <= 0.0)
        {
            continue;
        }
        const TerrainAspectSample& cornerAspect = mAspect[cornerIndices[corner]];
        if (cornerAspect.IsDefined == false)
        {
            outSample = { .Radians = 0, .IsDefined = false, .IsNeutralFallback = false };
            return EnvironmentFieldStatus::Success;
        }
        const float64 angle = static_cast<float64>(cornerAspect.Radians);
        eastSum += cornerWeights[corner] * math::Sin(angle);
        northSum += cornerWeights[corner] * math::Cos(angle);
    }

    const float64 resultantLength = math::Sqrt((eastSum * eastSum) + (northSum * northSum));
    if (resultantLength <= ASPECT_FLAT_VECTOR_THRESHOLD)
    {
        outSample = { .Radians = 0, .IsDefined = false, .IsNeutralFallback = false };
        return EnvironmentFieldStatus::Success;
    }

    float64 radians = math::Atan2(eastSum, northSum);
    if (radians < 0.0)
    {
        radians += math::kTau;
    }
    if (radians >= math::kTau || radians == 0.0)
    {
        radians = 0.0;
    }
    float32 narrowed = static_cast<float32>(radians);
    if (narrowed >= math::kTauF || narrowed == 0)
    {
        narrowed = 0;
    }
    outSample = { .Radians = narrowed, .IsDefined = true, .IsNeutralFallback = false };
    return EnvironmentFieldStatus::Success;
}

EnvironmentFieldStatus EnvironmentFieldSet::TrySampleFlowDirection(float64 worldXMetres,
                                                                   float64 worldZMetres,
                                                                   EnvironmentFlowSample& outSample) const noexcept
{
    if (math::IsFinite(worldXMetres) == false || math::IsFinite(worldZMetres) == false)
    {
        return EnvironmentFieldStatus::NonFiniteInput;
    }
    const EnvironmentFieldDescriptor& descriptor =
        mDescriptors[ToChannelIndex(EnvironmentFieldChannel::DrainageFlowDirection)];
    if (descriptor.IsBound == false)
    {
        if (descriptor.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::OptionalNeutral)
        {
            outSample = { .Direction = TerrainFlowDirection::Outlet, .IsNeutralFallback = true };
            return EnvironmentFieldStatus::Success;
        }
        return EnvironmentFieldStatus::MissingRequiredSource;
    }

    ContinuousCellLocation location;
    const EnvironmentFieldStatus locateStatus =
        EnvironmentFieldSetAccess::TryLocateContinuous(*this, { .X = worldXMetres, .Z = worldZMetres }, location);
    if (locateStatus != EnvironmentFieldStatus::Success)
    {
        return locateStatus;
    }

    const uint32 nearestX = location.FractionX >= HALF_CELL ? location.CellX + 1 : location.CellX;
    const uint32 nearestZ = location.FractionZ >= HALF_CELL ? location.CellZ + 1 : location.CellZ;
    const usize sampleIndex = (static_cast<usize>(nearestZ) * mGrid.Columns) + nearestX;
    outSample = { .Direction = mDrainageFlowDirection[sampleIndex], .IsNeutralFallback = false };
    return EnvironmentFieldStatus::Success;
}

EnvironmentFieldStatus EnvironmentFieldSet::TryReadGridSampleScalar(EnvironmentFieldChannel channel,
                                                                    TerrainSampleAddress globalSample,
                                                                    EnvironmentScalarSample& outSample) const noexcept
{
    if (IsValidChannel(channel) == false || IsEnvironmentClimateChannel(channel) == true ||
        channel == EnvironmentFieldChannel::Aspect || channel == EnvironmentFieldChannel::DrainageFlowDirection)
    {
        return EnvironmentFieldStatus::InvalidArgument;
    }
    const EnvironmentFieldDescriptor& descriptor = mDescriptors[ToChannelIndex(channel)];
    if (descriptor.IsBound == false)
    {
        if (descriptor.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::OptionalNeutral)
        {
            outSample = { .Value = descriptor.MissingPolicy.NeutralValue, .IsNeutralFallback = true };
            return EnvironmentFieldStatus::Success;
        }
        return EnvironmentFieldStatus::MissingRequiredSource;
    }
    usize sampleIndex = 0;
    const EnvironmentFieldStatus locateStatus =
        EnvironmentFieldSetAccess::TryLocateGridSample(*this, globalSample, sampleIndex);
    if (locateStatus != EnvironmentFieldStatus::Success)
    {
        return locateStatus;
    }
    outSample =
    {
        .Value = static_cast<float32>(EnvironmentFieldSetAccess::ReadScalarAtIndex(*this, channel, sampleIndex)),
        .IsNeutralFallback = false,
    };
    return EnvironmentFieldStatus::Success;
}

EnvironmentFieldStatus EnvironmentFieldSet::TryReadGridSampleAspect(TerrainSampleAddress globalSample,
                                                                    EnvironmentAspectSample& outSample) const noexcept
{
    const EnvironmentFieldDescriptor& descriptor = mDescriptors[ToChannelIndex(EnvironmentFieldChannel::Aspect)];
    if (descriptor.IsBound == false)
    {
        if (descriptor.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::OptionalNeutral)
        {
            outSample = { .Radians = 0, .IsDefined = false, .IsNeutralFallback = true };
            return EnvironmentFieldStatus::Success;
        }
        return EnvironmentFieldStatus::MissingRequiredSource;
    }
    usize sampleIndex = 0;
    const EnvironmentFieldStatus locateStatus =
        EnvironmentFieldSetAccess::TryLocateGridSample(*this, globalSample, sampleIndex);
    if (locateStatus != EnvironmentFieldStatus::Success)
    {
        return locateStatus;
    }
    const TerrainAspectSample& entry = mAspect[sampleIndex];
    outSample = { .Radians = entry.Radians, .IsDefined = entry.IsDefined, .IsNeutralFallback = false };
    return EnvironmentFieldStatus::Success;
}

EnvironmentFieldStatus
EnvironmentFieldSet::TryReadGridSampleFlowDirection(TerrainSampleAddress globalSample,
                                                    EnvironmentFlowSample& outSample) const noexcept
{
    const EnvironmentFieldDescriptor& descriptor =
        mDescriptors[ToChannelIndex(EnvironmentFieldChannel::DrainageFlowDirection)];
    if (descriptor.IsBound == false)
    {
        if (descriptor.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::OptionalNeutral)
        {
            outSample = { .Direction = TerrainFlowDirection::Outlet, .IsNeutralFallback = true };
            return EnvironmentFieldStatus::Success;
        }
        return EnvironmentFieldStatus::MissingRequiredSource;
    }
    usize sampleIndex = 0;
    const EnvironmentFieldStatus locateStatus =
        EnvironmentFieldSetAccess::TryLocateGridSample(*this, globalSample, sampleIndex);
    if (locateStatus != EnvironmentFieldStatus::Success)
    {
        return locateStatus;
    }
    outSample = { .Direction = mDrainageFlowDirection[sampleIndex], .IsNeutralFallback = false };
    return EnvironmentFieldStatus::Success;
}

EnvironmentFieldStatus TryBuildEnvironmentFieldSet(const EnvironmentFieldBuildInput& input,
                                                   EnvironmentFieldSet& outFieldSet) noexcept
{
    return EnvironmentFieldSetAccess::TryBuildInternal(input, nullptr, outFieldSet);
}

EnvironmentFieldStatus TryBuildEnvironmentTileFieldSet(const EnvironmentFieldBuildInput& input,
                                                       const EnvironmentTileSelection& tile,
                                                       EnvironmentFieldSet& outFieldSet) noexcept
{
    return EnvironmentFieldSetAccess::TryBuildInternal(input, &tile, outFieldSet);
}

EnvironmentFieldStatus TryUpdateEnvironmentFieldSet(const EnvironmentFieldSet& baseFieldSet,
                                                    const EnvironmentFieldBuildInput& updatedInput,
                                                    TerrainSampleRegion editedRegion,
                                                    EnvironmentFieldSet& outUpdatedFieldSet,
                                                    EnvironmentInvalidationReport& outReport) noexcept
{
    return EnvironmentFieldSetAccess::TryUpdateInternal(baseFieldSet,
                                                        updatedInput,
                                                        editedRegion,
                                                        outUpdatedFieldSet,
                                                        outReport);
}

EnvironmentFieldStatus
ValidateEnvironmentFieldRequirements(const EnvironmentFieldSet& fieldSet,
                                     BorrowedView<const EnvironmentFieldRequirement> requirements,
                                     Array<EnvironmentMissingSourceDiagnostic>& outMissing) noexcept
{
    if (requirements.IsValid() == false)
    {
        return EnvironmentFieldStatus::InvalidArgument;
    }
    Array<EnvironmentMissingSourceDiagnostic> missing;
    for (usize index = 0; index < requirements.GetSize(); ++index)
    {
        const EnvironmentFieldRequirement& requirement = requirements[index];
        if (IsValidChannel(requirement.Channel) == false)
        {
            return EnvironmentFieldStatus::InvalidArgument;
        }
        if (math::IsFinite(requirement.MissingPolicy.NeutralValue) == false)
        {
            return EnvironmentFieldStatus::NonFiniteInput;
        }
        const EnvironmentFieldDescriptor& descriptor = fieldSet.GetDescriptor(requirement.Channel);
        if (descriptor.IsBound == false &&
            requirement.MissingPolicy.Kind == EnvironmentFieldMissingPolicyKind::Required)
        {
            EnvironmentMissingSourceDiagnostic diagnostic;
            diagnostic.Channel = requirement.Channel;
            diagnostic.FieldName = MakeIdentifier(GetEnvironmentFieldChannelName(requirement.Channel));
            diagnostic.RuleName = requirement.RuleName;
            diagnostic.ExpectedSourceName = requirement.ExpectedSourceName.IsEmpty() == true
                                                ? descriptor.SourceName
                                                : requirement.ExpectedSourceName;
            if (missing.TryAdd(diagnostic) == false)
            {
                return EnvironmentFieldStatus::AllocationFailed;
            }
        }
    }
    outMissing = foundation::Move(missing);
    return outMissing.IsEmpty() == true ? EnvironmentFieldStatus::Success
                                        : EnvironmentFieldStatus::MissingRequiredSource;
}
} // namespace ludus::content::procedural
