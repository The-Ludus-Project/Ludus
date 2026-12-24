#pragma once

// Environment generation slice EG0: versioned spatial sampling contract binding
// Ludus::ContentTerrain fields (elevation, local relief, slope, aspect,
// curvature, reference exposure, source drainage and wetness) and optional
// static long-term climate normals (Ludus::WeatherFormat) for generation recipes.
//
// Live weather ticks, weather event ordinals and runtime overrides are excluded
// from this contract and its static cache keys by construction. Every channel
// declares its units, coordinate space, extent, source revision/digest, spacing,
// interpolation, neighborhood support and missing-input policy. Contracts:
// docs/architecture/environment-generation.md#inputs-and-ownership and
// docs/architecture/open-world.md#generation-and-overrides.

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/content/weather_format/weather_format.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

namespace ludus::content::procedural
{
using foundation::core::float32;
using foundation::core::float64;
using foundation::core::int32;
using foundation::core::int64;
using foundation::core::uint32;
using foundation::core::uint64;
using foundation::core::uint8;
using foundation::core::usize;

/// Version of the EG0 spatial field sampling contract, channel semantics and static cache-key encoding.
inline constexpr uint32 ENVIRONMENT_FIELDS_CONTRACT_VERSION = 1;
/// Maximum byte length of a field source or rule identifier in EG0 descriptors and diagnostics.
inline constexpr usize MAX_ENVIRONMENT_IDENTIFIER_BYTES = 64;
/// Fixed-capacity identifier string used for channel source names and rule names without heap allocation.
using EnvironmentIdentifier = foundation::StaticString<MAX_ENVIRONMENT_IDENTIFIER_BYTES>;
/// Maximum static climate regions supported in one long-term climate normal binding; owned by WeatherFormat.
inline constexpr usize MAX_ENVIRONMENT_CLIMATE_REGIONS = weather_format::MAX_WEATHER_REGIONS;

/// Default neutral temperature used for optional climate temperature when no climate source is bound, in Celsius.
inline constexpr float32 DEFAULT_ENVIRONMENT_CLIMATE_TEMPERATURE_NEUTRAL_CELSIUS = 15;
/// Default neutral relative humidity used when no climate source is bound, in [0, 1].
inline constexpr float32 DEFAULT_ENVIRONMENT_CLIMATE_HUMIDITY_NEUTRAL = 0.5F;
/// Default neutral precipitation rate used when no climate source is bound, in mm/h.
inline constexpr float32 DEFAULT_ENVIRONMENT_CLIMATE_PRECIPITATION_NEUTRAL_MM_PER_HOUR = 0;
/// Default neutral horizontal cloud coverage used when no climate source is bound, in [0, 1].
inline constexpr float32 DEFAULT_ENVIRONMENT_CLIMATE_CLOUD_COVERAGE_NEUTRAL = 0;
/// Default neutral ground wind component used when no climate source is bound, in m/s.
inline constexpr float32 DEFAULT_ENVIRONMENT_CLIMATE_WIND_NEUTRAL_METRES_PER_SECOND = 0;

/// @brief Shared terrain and long-term climate channels exposed to generation recipes.
enum class EnvironmentFieldChannel : uint8
{
    /// Canonical absolute elevation above the terrain vertical origin, in metres.
    Elevation,
    /// Local relative elevation (sample elevation minus neighborhood disk mean / TPI), in metres.
    LocalRelief,
    /// Local neighborhood elevation span (disk maximum minus disk minimum), in metres.
    LocalReliefSpan,
    /// Dimensionless slope magnitude (rise over run), reused from ContentTerrain::TryComputeTerrainSlope.
    Slope,
    /// Downhill compass azimuth clockwise from World North (-Z) in [0, 2*pi) with explicit flat-ground flag.
    Aspect,
    /// Convex-positive differential-geometric mean curvature, in inverse metres.
    MeanCurvature,
    /// Convex-positive normal curvature along steepest slope (ridge crest > 0, cliff foot < 0), in inverse metres.
    ProfileCurvature,
    /// Convex-positive normal curvature perpendicular to slope (spur > 0, gully < 0), in inverse metres.
    TangentialCurvature,
    /// Static reference-season directional/horizon exposure in [0, 1]; excludes moving clouds and weather ticks.
    Exposure,
    /// Depression-filled elevation over the complete drainage domain, in metres.
    DrainageFilledElevation,
    /// Categorical D8 steepest-descent flow direction (TerrainFlowDirection); never interpolated.
    DrainageFlowDirection,
    /// Upslope contributing sample count including the sample itself, at least 1.
    DrainageAccumulation,
    /// Normalized topographic wetness index in [0, 1], reused from ContentTerrain::TryComputeTerrainWetness.
    Wetness,
    /// Optional static long-term mean air temperature, in degrees Celsius.
    ClimateTemperatureNormal,
    /// Optional static long-term mean relative humidity, in [0, 1].
    ClimateHumidityNormal,
    /// Optional static long-term mean liquid-water-equivalent precipitation rate, in mm/h.
    ClimatePrecipitationNormal,
    /// Optional static long-term mean horizontal cloud coverage, in [0, 1].
    ClimateCloudCoverageNormal,
    /// Optional static long-term mean ground wind velocity toward World East (+X), in m/s.
    ClimateWindXNormal,
    /// Optional static long-term mean ground wind velocity toward World South (+Z), in m/s.
    ClimateWindZNormal,
};

/// Number of channels declared by EnvironmentFieldChannel.
inline constexpr usize ENVIRONMENT_FIELD_CHANNEL_COUNT =
    static_cast<usize>(EnvironmentFieldChannel::ClimateWindZNormal) + 1;

/// @brief Stable canonical name of a channel for diagnostics and recipe bindings.
[[nodiscard]] std::string_view GetEnvironmentFieldChannelName(EnvironmentFieldChannel channel) noexcept;

/// @brief Whether a channel belongs to optional static long-term climate normals.
[[nodiscard]] constexpr bool IsEnvironmentClimateChannel(EnvironmentFieldChannel channel) noexcept
{
    return static_cast<usize>(channel) >= static_cast<usize>(EnvironmentFieldChannel::ClimateTemperatureNormal);
}

/// @brief Whether a channel depends on the complete terrain drainage domain.
[[nodiscard]] constexpr bool IsEnvironmentDrainageChannel(EnvironmentFieldChannel channel) noexcept
{
    return channel == EnvironmentFieldChannel::DrainageFilledElevation ||
           channel == EnvironmentFieldChannel::DrainageFlowDirection ||
           channel == EnvironmentFieldChannel::DrainageAccumulation || channel == EnvironmentFieldChannel::Wetness;
}

/// @brief Physical unit of values produced by a channel.
enum class EnvironmentFieldUnits : uint8
{
    /// Length or elevation in metres.
    Metres,
    /// Dimensionless vertical rise divided by horizontal run (tangent of slope angle).
    RiseOverRun,
    /// Compass azimuth in radians clockwise from World North (-Z), in [0, 2*pi).
    RadiansClockwiseFromNorth,
    /// Curvature in inverse metres (1 / m).
    InverseMetres,
    /// Dimensionless fraction in [0, 1].
    UnitFraction,
    /// Dimensionless integer count of samples.
    SampleCount,
    /// Categorical TerrainFlowDirection code.
    CategoricalFlowDirection,
    /// Temperature in degrees Celsius.
    DegreesCelsius,
    /// Precipitation rate in millimetres per hour.
    MillimetresPerHour,
    /// Velocity component in metres per second.
    MetresPerSecond,
};

/// @brief Physical units in which a channel's samples are produced.
///
/// The same table fills EnvironmentFieldDescriptor::Units, so a recipe can check an authored unit against a channel
/// before any field set is built.
/// @param channel A declared channel.
/// @return The channel's units; Metres for a value outside the enumeration.
[[nodiscard]] EnvironmentFieldUnits GetEnvironmentFieldChannelUnits(EnvironmentFieldChannel channel) noexcept;

/// @brief Coordinate space and axis orientation of a sampled field.
enum class EnvironmentFieldSpace : uint8
{
    /// Planar World XZ metres (+X East, +Y Up, -Z North) anchored to the terrain sample lattice.
    TerrainWorldPlanar,
    /// Planar World XZ metres (+X East, +Y Up, -Z North) over continuous World bounds.
    WorldPlanar,
};

/// @brief How continuous queries between grid samples or inside regions are evaluated.
enum class EnvironmentFieldInterpolation : uint8
{
    /// Piecewise planar barycentric interpolation on the canonical (0,0)-(1,1) cell diagonal.
    PiecewisePlanarSurface,
    /// Bilinear interpolation across the enclosing cell's four samples.
    Bilinear,
    /// Circular bilinear vector interpolation of defined corners; undefined when any supporting corner is flat
    /// or opposing directions cancel.
    CircularBilinearWithFlatGuard,
    /// Nearest sample without blending; required for categorical channels.
    NearestCategorical,
    /// Feathered inward smoothstep weighting over static climate regions, matching WeatherFormat.
    ClimateRegionSmoothstep,
};

/// @brief Spatial dependency support of a channel for tiling and incremental invalidation.
enum class EnvironmentFieldSupportKind : uint8
{
    /// Depends only on the queried sample (zero halo).
    Point,
    /// Depends on a bounded local neighborhood of HaloSamplesX by HaloSamplesZ samples.
    LocalStencil,
    /// Depends on the complete hydrology domain; an edit across a divide can invalidate distant basins.
    WholeDrainageDomain,
    /// Evaluated from feathered static climate regions over the climate domain.
    RegionalBounds,
};

/// @brief Policy applied when a channel's underlying source is not bound.
enum class EnvironmentFieldMissingPolicyKind : uint8
{
    /// Sampling or requirement validation fails with MissingRequiredSource naming the field, rule and source.
    Required,
    /// Sampling returns NeutralValue and sets IsNeutralFallback = true.
    OptionalNeutral,
};

/// @brief Spatial extent of a channel in both lattice coordinates (for grids) and World metres.
struct EnvironmentFieldExtent final
{
    /// Global signed lattice address of grid sample (0, 0); zero for non-grid regional channels.
    terrain::TerrainSampleAddress OriginSample{};
    /// Sample columns along +X; zero for non-grid regional channels.
    uint32 Columns = 0;
    /// Sample rows along +Z; zero for non-grid regional channels.
    uint32 Rows = 0;
    /// Western World boundary (minimum X), in metres.
    float64 MinimumXMetres = 0;
    /// Northern World boundary (minimum Z; World North is -Z), in metres.
    float64 MinimumZMetres = 0;
    /// Eastern World boundary (maximum X), in metres.
    float64 MaximumXMetres = 0;
    /// Southern World boundary (maximum Z), in metres.
    float64 MaximumZMetres = 0;
};

/// @brief Spatial neighborhood support required to evaluate a channel seamlessly across tiles.
struct EnvironmentFieldNeighborhood final
{
    /// Kind of spatial dependency.
    EnvironmentFieldSupportKind Support = EnvironmentFieldSupportKind::Point;
    /// Required column halo samples on each side for seamless evaluation; zero for Point or RegionalBounds.
    uint32 HaloSamplesX = 0;
    /// Required row halo samples on each side for seamless evaluation; zero for Point or RegionalBounds.
    uint32 HaloSamplesZ = 0;
    /// Physical support radius in metres when applicable; zero when defined purely in samples or domain-wide.
    float32 SupportRadiusMetres = 0;
};

/// @brief Missing-input behavior for one channel.
struct EnvironmentFieldMissingPolicy final
{
    /// Whether an unbound source fails or yields NeutralValue.
    EnvironmentFieldMissingPolicyKind Kind = EnvironmentFieldMissingPolicyKind::Required;
    /// Neutral fallback returned when Kind is OptionalNeutral and the channel is unbound.
    float32 NeutralValue = 0;
};

/// @brief Complete versioned spatial contract metadata for one channel.
struct EnvironmentFieldDescriptor final
{
    /// Contract version (ENVIRONMENT_FIELDS_CONTRACT_VERSION).
    uint32 ContractVersion = ENVIRONMENT_FIELDS_CONTRACT_VERSION;
    /// Channel described by this record.
    EnvironmentFieldChannel Channel = EnvironmentFieldChannel::Elevation;
    /// Physical units of sampled values.
    EnvironmentFieldUnits Units = EnvironmentFieldUnits::Metres;
    /// Coordinate space of query positions.
    EnvironmentFieldSpace Space = EnvironmentFieldSpace::TerrainWorldPlanar;
    /// Spatial extent in lattice samples and World metres.
    EnvironmentFieldExtent Extent{};
    /// Revision of the bound source; zero when unbound.
    uint64 SourceRevision = 0;
    /// Stable asset ID of the bound source; zero when unnamed or unbound.
    uint32 SourceAssetId = 0;
    /// SHA-256 content digest of the bound static source; zero when unbound.
    GenerationDigest SourceDigest{};
    /// Human-readable source identifier reported in missing-source diagnostics.
    EnvironmentIdentifier SourceName{};
    /// Physical sample spacing along +X in metres; zero for continuous regional fields.
    float32 SpacingXMetres = 0;
    /// Physical sample spacing along +Z in metres; zero for continuous regional fields.
    float32 SpacingZMetres = 0;
    /// Interpolation rule between samples or regions.
    EnvironmentFieldInterpolation Interpolation = EnvironmentFieldInterpolation::Bilinear;
    /// Spatial support and halo required for tile-seam agreement.
    EnvironmentFieldNeighborhood Neighborhood{};
    /// Behavior when the channel's source is unbound.
    EnvironmentFieldMissingPolicy MissingPolicy{};
    /// Whether an authoritative source is currently bound for this channel.
    bool IsBound = false;
};

/// @brief Outcome of an EG0 field build, update, validation or sample operation.
enum class EnvironmentFieldStatus : uint8
{
    /// The operation completed successfully.
    Success,
    /// A parameter, tile selection, channel or identifier violates its contract.
    InvalidArgument,
    /// The terrain field grid fails validation.
    InvalidGrid,
    /// A borrowed input view is invalid or does not match the grid sample count.
    InvalidStorage,
    /// The climate blob or static climate normals failed validation.
    InvalidClimate,
    /// A numeric input is NaN or infinite.
    NonFiniteInput,
    /// The queried World coordinate or lattice sample lies outside the channel's extent.
    OutsideDomain,
    /// A required channel has no bound source; see EnvironmentMissingSourceDiagnostic.
    MissingRequiredSource,
    /// An incremental update cannot reuse the base field set because layout, tile extent or domain origin changed.
    IncompatibleUpdate,
    /// Scratch or output storage could not be allocated.
    AllocationFailed,
};

/// @brief Why a channel was invalidated between two field sets.
enum class EnvironmentInvalidationReason : uint8
{
    /// Channel content and metadata are unchanged.
    None,
    /// Channel samples changed within the edited region and its local stencil halo.
    LocalEdit,
    /// Drainage or wetness changed beyond the local edit halo due to watershed rerouting or filling.
    WatershedChange,
    /// The bound static source changed (for example, updated long-term climate normals).
    SourceChanged,
    /// Derivation parameters changed (for example, exposure azimuth, relief radius or wetness bounds).
    ParameterChanged,
    /// Channel binding state changed (bound to unbound or vice versa).
    BindingChanged,
};

/// @brief Static long-term climate normal values for one region or default schedule.
struct EnvironmentClimateChannelNormals final
{
    /// Long-term mean air temperature, in degrees Celsius.
    float32 TemperatureCelsius = DEFAULT_ENVIRONMENT_CLIMATE_TEMPERATURE_NEUTRAL_CELSIUS;
    /// Long-term mean relative humidity, in [0, 1].
    float32 RelativeHumidity = DEFAULT_ENVIRONMENT_CLIMATE_HUMIDITY_NEUTRAL;
    /// Long-term mean liquid-water-equivalent precipitation rate, in mm/h.
    float32 PrecipitationMillimetresPerHour = DEFAULT_ENVIRONMENT_CLIMATE_PRECIPITATION_NEUTRAL_MM_PER_HOUR;
    /// Long-term mean horizontal cloud coverage, in [0, 1].
    float32 CloudCoverage = DEFAULT_ENVIRONMENT_CLIMATE_CLOUD_COVERAGE_NEUTRAL;
    /// Long-term mean ground wind velocity toward World East (+X), in m/s.
    float32 GroundWindXMetresPerSecond = DEFAULT_ENVIRONMENT_CLIMATE_WIND_NEUTRAL_METRES_PER_SECOND;
    /// Long-term mean ground wind velocity toward World South (+Z), in m/s.
    float32 GroundWindZMetresPerSecond = DEFAULT_ENVIRONMENT_CLIMATE_WIND_NEUTRAL_METRES_PER_SECOND;
};

/// @brief One feathered World XZ region carrying static long-term climate normals.
struct EnvironmentClimateRegionNormals final
{
    /// Stable nonzero region ID.
    uint32 RegionId = 0;
    /// Higher priorities claim coverage first; ties resolve by ascending RegionId.
    int32 Priority = 0;
    /// Outer region bounds in millimetre codes, contained in the climate domain.
    weather_format::WeatherBoundsWorld BoundsWorld{};
    /// Inward smoothstep feather distance in millimetres.
    uint32 FeatherMillimetres = 0;
    /// Static long-term normal values for this region.
    EnvironmentClimateChannelNormals Normals{};
};

/// @brief Tick-independent long-term climate normal input bound optionally to generation recipes.
///
/// Derived either from a cooked LUWTH climate blob's looping schedule averages
/// (TryBuildEnvironmentClimateNormalsFromBlob) or from directly authored static normals finalized with
/// TryFinalizeEnvironmentClimateNormals. Runtime weather simulation ticks, event ordinals and active gameplay overrides
/// never enter this structure or its SourceDigest.
struct EnvironmentClimateNormals final
{
    /// Stable nonzero climate asset ID.
    uint32 ClimateId = 0;
    /// Nonzero static climate revision.
    uint64 SourceRevision = 0;
    /// Static reference season identifier (for example 0 for annual mean or an authored season ordinal).
    uint32 ReferenceSeasonId = 0;
    /// Human-readable source name recorded in channel descriptors and diagnostics.
    EnvironmentIdentifier SourceName{};
    /// Outer climate domain bounds in millimetre codes.
    weather_format::WeatherBoundsWorld DomainWorld{};
    /// Static long-term normal values outside or between regions.
    EnvironmentClimateChannelNormals DefaultNormals{};
    /// Feathered regions in canonical resolution order (descending Priority, then ascending RegionId).
    foundation::FixedArray<EnvironmentClimateRegionNormals, MAX_ENVIRONMENT_CLIMATE_REGIONS> Regions;
    /// Canonical SHA-256 digest of the static climate normals; zero until finalized.
    GenerationDigest SourceDigest{};
};

/// @brief Extract tick-independent long-term climate normals from a cooked LUWTH climate blob.
///
/// Validates the blob with WeatherFormat::ValidateClimateRecords and computes each schedule's exact duration-weighted
/// cycle average over its loop entries ([LoopStartEntry, EntryCount)). Live simulation ticks are never read.
/// @param climateBlobBytes Complete cooked LUWTH blob bytes.
/// @param referenceSeasonId Static reference season identifier recorded in the normals and cache key.
/// @param sourceName Human-readable source name (at most MAX_ENVIRONMENT_IDENTIFIER_BYTES bytes; empty uses default).
/// @param outNormals Replaced only on Success.
/// @return Success, InvalidClimate, InvalidArgument or AllocationFailed.
[[nodiscard]] EnvironmentFieldStatus
TryBuildEnvironmentClimateNormalsFromBlob(foundation::BorrowedView<const uint8> climateBlobBytes,
                                          uint32 referenceSeasonId,
                                          std::string_view sourceName,
                                          EnvironmentClimateNormals& outNormals) noexcept;

/// @brief Validate directly authored static climate normals, sort regions into canonical order and compute
/// SourceDigest.
/// @param inoutNormals Validated and canonicalized in place only on Success; preserved on failure.
/// @return Success, InvalidClimate, NonFiniteInput or AllocationFailed.
[[nodiscard]] EnvironmentFieldStatus
TryFinalizeEnvironmentClimateNormals(EnvironmentClimateNormals& inoutNormals) noexcept;

/// @brief Borrowed terrain elevation domain bound to an EG0 field set.
struct EnvironmentTerrainSource final
{
    /// Nonzero terrain revision identifier.
    uint64 SourceRevision = 0;
    /// Optional stable terrain asset ID.
    uint32 SourceAssetId = 0;
    /// Human-readable source name (empty defaults to "terrain.heightfield").
    EnvironmentIdentifier SourceName{};
    /// Sample grid of the complete source elevation domain.
    terrain::TerrainFieldGrid Grid{};
    /// Global signed lattice address of sample (0, 0) in ElevationMetres.
    terrain::TerrainSampleAddress DomainOriginSample{};
    /// World X coordinate of global lattice sample X = 0, in metres.
    float64 WorldOriginXMetres = 0;
    /// World Z coordinate of global lattice sample Z = 0, in metres.
    float64 WorldOriginZMetres = 0;
    /// Complete source elevation field in metres, row-major, one finite value per Grid sample. Borrowed for the call.
    foundation::BorrowedView<const float32> ElevationMetres;
    /// Whether to compute whole-domain source drainage and wetness; set false to leave drainage/wetness unbound.
    bool ShouldComputeDrainage = true;
};

/// @brief Derivation parameters and per-channel missing-input policies for an EG0 field set.
struct EnvironmentFieldParameters final
{
    /// Static reference season identifier included in cache keys for seasonal exposure/climate rules.
    uint32 ReferenceSeasonId = 0;
    /// Flat-ground threshold for aspect.
    terrain::TerrainAspectParameters Aspect{};
    /// Flat-ground threshold for directional curvature.
    terrain::TerrainCurvatureParameters Curvature{};
    /// Neighborhood disk radius for local relief.
    terrain::TerrainLocalReliefParameters LocalRelief{};
    /// Static reference-season azimuth, elevation angle and optional terrain horizon search distance.
    terrain::TerrainExposureParameters Exposure{};
    /// Topographic wetness index remapping bounds.
    terrain::TerrainWetnessParameters Wetness{};
    /// Per-channel missing-input policy indexed by EnvironmentFieldChannel.
    foundation::StaticArray<EnvironmentFieldMissingPolicy, ENVIRONMENT_FIELD_CHANNEL_COUNT> MissingPolicies{};

    /// Create default parameters with terrain channels Required and optional climate channels OptionalNeutral.
    [[nodiscard]] static EnvironmentFieldParameters MakeDefault() noexcept;
};

/// @brief Complete input bundle for building or updating an EG0 field set.
struct EnvironmentFieldBuildInput final
{
    /// Borrowed terrain source; null leaves terrain channels unbound (valid only when building a climate-only check
    /// or diagnosing missing terrain sources).
    const EnvironmentTerrainSource* TerrainOrNull = nullptr;
    /// Optional borrowed static long-term climate normals; null leaves climate channels unbound.
    const EnvironmentClimateNormals* ClimateNormalsOrNull = nullptr;
    /// Derivation parameters and missing-input policies.
    EnvironmentFieldParameters Parameters = EnvironmentFieldParameters::MakeDefault();
};

/// @brief Tile subregion inside a terrain source domain for seam-consistent per-tile evaluation.
struct EnvironmentTileSelection final
{
    /// Global signed lattice address of the tile's minimum sample; must lie inside the terrain source domain.
    terrain::TerrainSampleAddress TileOriginSample{};
    /// Cells along +X (tile stores TileCellsX + 1 samples along X); at least 1.
    uint32 TileCellsX = 0;
    /// Cells along +Z (tile stores TileCellsZ + 1 samples along Z); at least 1.
    uint32 TileCellsZ = 0;
};

/// @brief One recipe rule's requirement on an environment channel.
struct EnvironmentFieldRequirement final
{
    /// Channel read by the rule.
    EnvironmentFieldChannel Channel = EnvironmentFieldChannel::Elevation;
    /// Name of the rule reading the channel (for example "alpine_treeline").
    EnvironmentIdentifier RuleName{};
    /// Expected source name to bind when the channel is missing (for example "climate.regional_normals").
    EnvironmentIdentifier ExpectedSourceName{};
    /// Whether the rule requires the channel or accepts a declared neutral value.
    EnvironmentFieldMissingPolicy MissingPolicy{};
};

/// @brief Diagnostic naming a missing required channel, the rule that needs it and the source to bind.
struct EnvironmentMissingSourceDiagnostic final
{
    /// Unbound required channel.
    EnvironmentFieldChannel Channel = EnvironmentFieldChannel::Elevation;
    /// Canonical channel name from GetEnvironmentFieldChannelName.
    EnvironmentIdentifier FieldName{};
    /// Name of the recipe rule that requested the channel.
    EnvironmentIdentifier RuleName{};
    /// Name of the expected source to bind.
    EnvironmentIdentifier ExpectedSourceName{};
};

/// @brief Result of sampling a continuous or scalar EG0 channel.
struct EnvironmentScalarSample final
{
    /// Sampled value in the channel's declared EnvironmentFieldUnits.
    float32 Value = 0;
    /// True when the channel was unbound with OptionalNeutral policy and Value is the declared neutral value.
    bool IsNeutralFallback = false;
};

/// @brief Result of sampling the Aspect channel, preserving explicit flat-ground handling.
struct EnvironmentAspectSample final
{
    /// Downhill compass azimuth clockwise from World North (-Z) in [0, 2*pi); zero when IsDefined is false.
    float32 Radians = 0;
    /// True when a downhill direction is defined; false on flat ground or canceling opposing slopes.
    bool IsDefined = false;
    /// True when Aspect was unbound with OptionalNeutral policy.
    bool IsNeutralFallback = false;
};

/// @brief Result of sampling the categorical DrainageFlowDirection channel.
struct EnvironmentFlowSample final
{
    /// Categorical D8 flow direction from nearest grid sample.
    terrain::TerrainFlowDirection Direction = terrain::TerrainFlowDirection::Outlet;
    /// True when DrainageFlowDirection was unbound with OptionalNeutral policy.
    bool IsNeutralFallback = false;
};

/// @brief Per-channel invalidation record produced by TryUpdateEnvironmentFieldSet.
struct EnvironmentChannelInvalidation final
{
    /// Channel inspected.
    EnvironmentFieldChannel Channel = EnvironmentFieldChannel::Elevation;
    /// Whether the channel's data, descriptor or digest changed.
    bool IsInvalidated = false;
    /// Primary cause of invalidation.
    EnvironmentInvalidationReason Reason = EnvironmentInvalidationReason::None;
    /// Whether DirtyRegion names a nonempty lattice rectangle of changed samples.
    bool HasDirtyRegion = false;
    /// Inclusive global lattice bounds of samples that changed; meaningful when HasDirtyRegion is true.
    terrain::TerrainSampleRegion DirtyRegion{};
    /// Count of grid samples whose value changed (zero for non-grid climate channels).
    usize ChangedSampleCount = 0;
    /// Channel content digest in the base field set.
    GenerationDigest PreviousDigest{};
    /// Channel content digest in the updated field set.
    GenerationDigest NewDigest{};
};

/// @brief Full invalidation summary comparing a base field set and an incrementally updated field set.
struct EnvironmentInvalidationReport final
{
    /// One record per channel, in EnvironmentFieldChannel order.
    foundation::StaticArray<EnvironmentChannelInvalidation, ENVIRONMENT_FIELD_CHANNEL_COUNT> Channels{};
    /// Number of channels with IsInvalidated == true.
    usize InvalidatedChannelCount = 0;
    /// True when any drainage or wetness channel changed outside the local edit and its 1-sample stencil halo.
    bool HasWatershedChange = false;
    /// Static cache key of the base field set.
    GenerationDigest PreviousCacheKey{};
    /// Static cache key of the updated field set.
    GenerationDigest NewCacheKey{};
};

/// @brief Immutable, versioned snapshot of bound terrain and optional long-term climate fields for generation recipes.
///
/// Single-owner move-only container. Sampling methods never allocate, mutate state or read runtime weather ticks.
class EnvironmentFieldSet final
{
public:
    /// Create an empty field set with default unbound descriptors.
    EnvironmentFieldSet() noexcept;
    /// Transfer owned buffers and descriptors, leaving the source empty.
    EnvironmentFieldSet(EnvironmentFieldSet&& other) noexcept = default;
    /// Replace owned buffers and descriptors by transfer, leaving a distinct source empty.
    EnvironmentFieldSet& operator=(EnvironmentFieldSet&& other) noexcept = default;

    /// Whether no channel is bound.
    [[nodiscard]] bool IsEmpty() const noexcept;

    /// Contract descriptor for a channel (units, space, extent, revision, spacing, interpolation, neighborhood,
    /// policy).
    [[nodiscard]] LUDUS_INLINE const EnvironmentFieldDescriptor&
    GetDescriptor(EnvironmentFieldChannel channel) const noexcept
    {
        return mDescriptors[static_cast<usize>(channel)];
    }

    /// SHA-256 content digest of one channel's static data and descriptor; zero when unbound.
    [[nodiscard]] LUDUS_INLINE const GenerationDigest& GetChannelDigest(EnvironmentFieldChannel channel) const noexcept
    {
        return mChannelDigests[static_cast<usize>(channel)];
    }

    /// Static cache key covering contract version, channel descriptors, static parameters, terrain digests and static
    /// climate normals. Excludes live weather ticks by construction.
    [[nodiscard]] LUDUS_INLINE const GenerationDigest& GetStaticCacheKey() const noexcept
    {
        return mStaticCacheKey;
    }

    /// Whether the terrain elevation source is bound.
    [[nodiscard]] LUDUS_INLINE bool HasTerrain() const noexcept
    {
        return mDescriptors[static_cast<usize>(EnvironmentFieldChannel::Elevation)].IsBound;
    }

    /// Whether whole-domain drainage and wetness channels are bound.
    [[nodiscard]] LUDUS_INLINE bool HasDrainage() const noexcept
    {
        return mDescriptors[static_cast<usize>(EnvironmentFieldChannel::DrainageAccumulation)].IsBound;
    }

    /// Whether optional static long-term climate normals are bound.
    [[nodiscard]] LUDUS_INLINE bool HasClimateNormals() const noexcept
    {
        return mHasClimateNormals;
    }

    /// Summary of the whole-domain drainage solve; meaningful when HasDrainage() is true.
    [[nodiscard]] LUDUS_INLINE const terrain::TerrainDrainageSummary& GetDrainageSummary() const noexcept
    {
        return mDrainageSummary;
    }

    /// Parameters used to derive the bound fields.
    [[nodiscard]] LUDUS_INLINE const EnvironmentFieldParameters& GetParameters() const noexcept
    {
        return mParameters;
    }

    /// Inclusive lattice samples this field set stores; meaningful when HasTerrain() is true.
    [[nodiscard]] terrain::TerrainSampleRegion GetGridRegion() const noexcept;

    /// Inclusive lattice samples of the complete terrain source domain, which contains GetGridRegion(); meaningful when
    /// HasTerrain() is true. A tile consumer clips its own support halo to this region.
    [[nodiscard]] terrain::TerrainSampleRegion GetDomainRegion() const noexcept;

    /// @brief World XZ position of a global lattice sample, in metres.
    ///
    /// Computed from the terrain's World origin and the global address alone, so every tile of a domain gives a shared
    /// sample the same bits.
    /// @param globalSample Sample inside GetDomainRegion(); it need not be stored in this field set.
    /// @param outWorldXMetres World X in metres (+X East); written only on Success.
    /// @param outWorldZMetres World Z in metres (+Z South); written only on Success.
    /// @return Success, MissingRequiredSource without terrain, or OutsideDomain.
    [[nodiscard]] EnvironmentFieldStatus TryGetSampleWorldPosition(terrain::TerrainSampleAddress globalSample,
                                                                   float64& outWorldXMetres,
                                                                   float64& outWorldZMetres) const noexcept;

    /// @brief Stored lattice sample nearest to a World XZ position; a midpoint resolves toward +X and +Z.
    /// @param worldXMetres World X position in metres.
    /// @param worldZMetres World Z position in metres.
    /// @param outSample Written only on Success.
    /// @return Success, NonFiniteInput, MissingRequiredSource without terrain, or OutsideDomain when the position lies
    /// outside the stored extent.
    [[nodiscard]] EnvironmentFieldStatus
    TryFindNearestGridSample(float64 worldXMetres,
                             float64 worldZMetres,
                             terrain::TerrainSampleAddress& outSample) const noexcept;

    /// @brief Sample a scalar terrain or static climate channel at a World XZ position, in metres.
    ///
    /// Rejects Aspect and DrainageFlowDirection with InvalidArgument; use TrySampleAspect and TrySampleFlowDirection.
    /// @param channel Scalar channel to query.
    /// @param worldXMetres World X position in metres (+X East).
    /// @param worldZMetres World Z position in metres (+Z South, -Z North).
    /// @param outSample Written only on Success.
    /// @return Success, OutsideDomain, MissingRequiredSource, NonFiniteInput or InvalidArgument.
    [[nodiscard]] EnvironmentFieldStatus TrySampleScalar(EnvironmentFieldChannel channel,
                                                         float64 worldXMetres,
                                                         float64 worldZMetres,
                                                         EnvironmentScalarSample& outSample) const noexcept;

    /// @brief Sample a scalar channel under a rule's explicit requirement, reporting missing required sources by name.
    /// @param requirement Rule requirement specifying the channel, rule name, expected source and missing policy.
    /// @param worldXMetres World X position in metres.
    /// @param worldZMetres World Z position in metres.
    /// @param outSample Written only on Success.
    /// @param outDiagnostic Populated when returning MissingRequiredSource; cleared on Success.
    [[nodiscard]] EnvironmentFieldStatus
    TrySampleScalarForRule(const EnvironmentFieldRequirement& requirement,
                           float64 worldXMetres,
                           float64 worldZMetres,
                           EnvironmentScalarSample& outSample,
                           EnvironmentMissingSourceDiagnostic& outDiagnostic) const noexcept;

    /// @brief Sample downhill aspect at a World XZ position with explicit flat-ground handling.
    ///
    /// Uses circular bilinear interpolation over corners with positive weight. If any supporting corner is flat
    /// (IsDefined == false) or opposing slopes cancel, outSample.IsDefined is false and outSample.Radians is zero.
    [[nodiscard]] EnvironmentFieldStatus
    TrySampleAspect(float64 worldXMetres, float64 worldZMetres, EnvironmentAspectSample& outSample) const noexcept;

    /// @brief Sample categorical D8 flow direction at a World XZ position using nearest-sample lookup.
    [[nodiscard]] EnvironmentFieldStatus
    TrySampleFlowDirection(float64 worldXMetres, float64 worldZMetres, EnvironmentFlowSample& outSample) const noexcept;

    /// @brief Read a scalar terrain channel directly at an exact global lattice sample address.
    [[nodiscard]] EnvironmentFieldStatus TryReadGridSampleScalar(EnvironmentFieldChannel channel,
                                                                 terrain::TerrainSampleAddress globalSample,
                                                                 EnvironmentScalarSample& outSample) const noexcept;

    /// @brief Read aspect directly at an exact global lattice sample address.
    [[nodiscard]] EnvironmentFieldStatus TryReadGridSampleAspect(terrain::TerrainSampleAddress globalSample,
                                                                 EnvironmentAspectSample& outSample) const noexcept;

    /// @brief Read categorical D8 flow direction directly at an exact global lattice sample address.
    [[nodiscard]] EnvironmentFieldStatus
    TryReadGridSampleFlowDirection(terrain::TerrainSampleAddress globalSample,
                                   EnvironmentFlowSample& outSample) const noexcept;

private:
    friend struct EnvironmentFieldSetAccess;

    foundation::StaticArray<EnvironmentFieldDescriptor, ENVIRONMENT_FIELD_CHANNEL_COUNT> mDescriptors{};
    foundation::StaticArray<GenerationDigest, ENVIRONMENT_FIELD_CHANNEL_COUNT> mChannelDigests{};
    GenerationDigest mStaticCacheKey{};
    EnvironmentFieldParameters mParameters = EnvironmentFieldParameters::MakeDefault();

    terrain::TerrainFieldGrid mGrid{};
    terrain::TerrainSampleAddress mOriginSample{};
    terrain::TerrainSampleAddress mDomainOriginSample{};
    terrain::TerrainFieldGrid mDomainGrid{};
    float64 mWorldOriginXMetres = 0;
    float64 mWorldOriginZMetres = 0;
    bool mIsTileSubset = false;

    foundation::Array<float32> mElevationMetres;
    foundation::Array<float32> mLocalReliefMetres;
    foundation::Array<float32> mLocalReliefSpanMetres;
    foundation::Array<float32> mSlope;
    foundation::Array<terrain::TerrainAspectSample> mAspect;
    foundation::Array<terrain::TerrainCurvatureSample> mCurvature;
    foundation::Array<float32> mExposure;
    foundation::Array<float32> mDrainageFilledElevationMetres;
    foundation::Array<terrain::TerrainFlowDirection> mDrainageFlowDirection;
    foundation::Array<uint32> mDrainageAccumulation;
    foundation::Array<float32> mWetness;
    terrain::TerrainDrainageSummary mDrainageSummary{};

    bool mHasClimateNormals = false;
    EnvironmentClimateNormals mClimateNormals{};
};

/// @brief Build a complete EG0 field set over the full terrain source domain and optional static climate normals.
///
/// Reuses ContentTerrain's slope, drainage, wetness, aspect, curvature, local relief and reference exposure kernels.
/// Every failure preserves outFieldSet.
[[nodiscard]] EnvironmentFieldStatus TryBuildEnvironmentFieldSet(const EnvironmentFieldBuildInput& input,
                                                                 EnvironmentFieldSet& outFieldSet) noexcept;

/// @brief Build a seam-consistent EG0 field set for one tile inside a terrain source domain.
///
/// Local derivative channels read their declared halo from the terrain source domain so neighbouring tiles match
/// bit-for-bit on shared seam samples. Drainage and wetness are derived from the complete source domain and sliced
/// to the tile so watersheds and outlets remain exact across tile boundaries. Every failure preserves outFieldSet.
[[nodiscard]] EnvironmentFieldStatus TryBuildEnvironmentTileFieldSet(const EnvironmentFieldBuildInput& input,
                                                                     const EnvironmentTileSelection& tile,
                                                                     EnvironmentFieldSet& outFieldSet) noexcept;

/// @brief Incrementally update an EG0 field set after a terrain edit, comparing against baseFieldSet to report every
///        invalidated channel.
///
/// Local-stencil channels copy unaffected samples from baseFieldSet and recompute only editedRegion expanded by each
/// channel's declared halo (reading halo neighbors from the updated elevation domain). Drainage and wetness recompute
/// over the complete domain and flag WatershedChange when any sample outside editedRegion plus a 1-sample halo changed.
/// Unchanged optional climate normals are reused without invalidation. The resulting field set and digests match a
/// clean TryBuildEnvironmentFieldSet of updatedInput bit-for-bit. Every failure preserves outputs.
[[nodiscard]] EnvironmentFieldStatus TryUpdateEnvironmentFieldSet(const EnvironmentFieldSet& baseFieldSet,
                                                                  const EnvironmentFieldBuildInput& updatedInput,
                                                                  terrain::TerrainSampleRegion editedRegion,
                                                                  EnvironmentFieldSet& outUpdatedFieldSet,
                                                                  EnvironmentInvalidationReport& outReport) noexcept;

/// @brief Check a list of recipe channel requirements against a bound field set, reporting every missing required
///        source by channel, rule and expected source name.
/// @param fieldSet Bound field set to inspect.
/// @param requirements Recipe requirements.
/// @param outMissing Cleared, then receives one diagnostic per unbound Required requirement.
/// @return Success when every Required channel is bound; MissingRequiredSource when outMissing is nonempty;
///         InvalidArgument or AllocationFailed on error.
[[nodiscard]] EnvironmentFieldStatus
ValidateEnvironmentFieldRequirements(const EnvironmentFieldSet& fieldSet,
                                     foundation::BorrowedView<const EnvironmentFieldRequirement> requirements,
                                     foundation::Array<EnvironmentMissingSourceDiagnostic>& outMissing) noexcept;
} // namespace ludus::content::procedural
