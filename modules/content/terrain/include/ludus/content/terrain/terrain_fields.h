#pragma once

// Derived terrain fields of slice T1: slope, finite-domain D8 drainage over a
// depression-filled surface, and a topographic wetness field. Every operation
// is a serial reference over one complete grid: a streamed page is not a
// hydrology boundary, so callers pass the whole drainage domain. Contracts:
// docs/architecture/terrain-generation.md#erosion-and-hydrology-domains and
// docs/modules/content/terrain.md.
//
// Thanks to John F. O'Callaghan and David M. Mark, "The extraction of drainage
// networks from digital elevation data", Computer Vision, Graphics, and Image
// Processing 28(3), pp. 323-344, 1984 (https://doi.org/10.1016/S0734-189X(84)80011-0),
// for steepest-descent (D8) routing and contributing-area accumulation. Thanks
// to Richard Barnes, Clarence Lehman and David Mulla, "Priority-Flood: An
// optimal depression-filling and watershed-labeling algorithm for digital
// elevation models", Computers & Geosciences 62, pp. 117-127, 2014
// (https://doi.org/10.1016/j.cageo.2013.04.024), for filling depressions from
// the domain border with a priority queue. Ludus departs by keeping the flood's
// spanning forest as the deterministic route across flats instead of adding an
// epsilon gradient, so filled heights stay exact spill levels. Thanks to Keith
// J. Beven and Mike J. Kirkby, "A physically based, variable contributing area
// model of basin hydrology", Hydrological Sciences Bulletin 24(1), pp. 43-69,
// 1979 (https://doi.org/10.1080/02626667909491834), for the wetness index
// ln(a / tan b). No source code is copied from these works.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain
{
using foundation::core::float32;
using foundation::core::float64;
using foundation::core::int32;
using foundation::core::uint32;
using foundation::core::uint64;
using foundation::core::uint8;
using foundation::core::usize;

/// Version of the neighbour order, fill rule, routing and wetness formulas below; store it with cooked fields.
inline constexpr uint32 TERRAIN_FIELDS_LAYOUT_VERSION = 2;
/// Version of the aspect, curvature, local relief and reference exposure formulas below; store it with cooked fields.
inline constexpr uint32 TERRAIN_ATTRIBUTES_LAYOUT_VERSION = 1;
/// Most samples on one grid axis (4096 cells plus the shared edge).
inline constexpr uint32 MAX_TERRAIN_FIELD_AXIS_SAMPLES = 4097;
/// Fewest samples on one grid axis.
inline constexpr uint32 MIN_TERRAIN_FIELD_AXIS_SAMPLES = 2;
/// Neighbours a sample can drain to.
inline constexpr uint32 TERRAIN_FLOW_NEIGHBOURS = 8;
/// Default slope magnitude (rise over run) at or below which aspect is undefined on flat ground.
inline constexpr float32 DEFAULT_TERRAIN_ASPECT_MINIMUM_SLOPE = 1.0e-5F;
/// Default slope magnitude (rise over run) at or below which directional curvature (profile/tangential) is zero.
inline constexpr float32 DEFAULT_TERRAIN_CURVATURE_MINIMUM_SLOPE = 1.0e-5F;
/// Default neighborhood disk radius for local relief, in metres.
inline constexpr float32 DEFAULT_TERRAIN_LOCAL_RELIEF_RADIUS_METRES = 16;
/// Largest supported neighborhood radius in samples along one axis for local relief.
inline constexpr uint32 MAX_TERRAIN_LOCAL_RELIEF_RADIUS_SAMPLES = 32;
/// Default reference azimuth for exposure: pi radians (World South, +Z).
inline constexpr float32 DEFAULT_TERRAIN_EXPOSURE_AZIMUTH_RADIANS = foundation::math::kPiF;
/// Default reference elevation angle for exposure: pi/4 radians (45 degrees above horizontal).
inline constexpr float32 DEFAULT_TERRAIN_EXPOSURE_ELEVATION_RADIANS = foundation::math::kHalfPiF * 0.5F;
/// Largest supported static horizon search reach in samples for reference exposure.
inline constexpr uint32 MAX_TERRAIN_EXPOSURE_HORIZON_SAMPLES = 64;

/// @brief Regular sample grid shared by every field: Columns along X, Rows along Z, row-major storage.
///
/// Cells may be rectangular: a terrain whose width and depth differ but whose sample counts match has different
/// spacing on each axis. Every distance, slope and area below uses the spacing of its own axis.
struct TerrainFieldGrid final
{
    /// Samples along X, MIN_TERRAIN_FIELD_AXIS_SAMPLES through MAX_TERRAIN_FIELD_AXIS_SAMPLES.
    uint32 Columns = 0;
    /// Samples along Z, MIN_TERRAIN_FIELD_AXIS_SAMPLES through MAX_TERRAIN_FIELD_AXIS_SAMPLES.
    uint32 Rows = 0;
    /// Distance between neighbouring columns, in metres; finite and positive.
    float32 SpacingXMetres = 1;
    /// Distance between neighbouring rows, in metres; finite and positive.
    float32 SpacingZMetres = 1;
};

/// @brief Samples in a grid; Columns times Rows, without range checks.
[[nodiscard]] constexpr usize GetTerrainSampleCount(const TerrainFieldGrid& grid) noexcept
{
    return static_cast<usize>(grid.Columns) * grid.Rows;
}

/// @brief Ground area one sample represents, SpacingXMetres times SpacingZMetres, in square metres.
[[nodiscard]] constexpr float32 GetTerrainSampleAreaSquareMetres(const TerrainFieldGrid& grid) noexcept
{
    return grid.SpacingXMetres * grid.SpacingZMetres;
}

/// @brief Whether both axes lie within the admitted sample range and both spacings are finite and positive.
[[nodiscard]] bool IsTerrainFieldGridValid(const TerrainFieldGrid& grid) noexcept;

/// @brief Outcome of a field operation. Any failure leaves every output view unchanged.
enum class TerrainFieldStatus : uint8
{
    /// The operation succeeded.
    Success,
    /// The grid fails IsTerrainFieldGridValid.
    InvalidGrid,
    /// An input or output view is invalid or does not hold one value per sample.
    InvalidStorage,
    /// An input sample or parameter is NaN or infinite.
    NonFiniteInput,
    /// A parameter violates its documented range.
    InvalidArgument,
    /// Scratch storage could not be allocated.
    AllocationFailed,
};

/// @brief Where a sample drains. The first eight are the D8 neighbours in counter-clockwise order from +X.
enum class TerrainFlowDirection : uint8
{
    /// Column + 1.
    PositiveX,
    /// Column + 1, row + 1.
    PositiveXPositiveZ,
    /// Row + 1.
    PositiveZ,
    /// Column - 1, row + 1.
    NegativeXPositiveZ,
    /// Column - 1.
    NegativeX,
    /// Column - 1, row - 1.
    NegativeXNegativeZ,
    /// Row - 1.
    NegativeZ,
    /// Column + 1, row - 1.
    PositiveXNegativeZ,
    /// The sample leaves the domain; only border samples drain out.
    Outlet,
};

/// @brief Column and row step of one flow direction.
struct TerrainFlowOffset final
{
    /// Column step, -1 through 1.
    int32 X = 0;
    /// Row step, -1 through 1.
    int32 Z = 0;
};

/// @brief Column and row step of a direction; Outlet steps nowhere.
[[nodiscard]] constexpr TerrainFlowOffset GetTerrainFlowOffset(TerrainFlowDirection direction) noexcept
{
    switch (direction)
    {
        case TerrainFlowDirection::PositiveX:
            return {1, 0};
        case TerrainFlowDirection::PositiveXPositiveZ:
            return {1, 1};
        case TerrainFlowDirection::PositiveZ:
            return {0, 1};
        case TerrainFlowDirection::NegativeXPositiveZ:
            return {-1, 1};
        case TerrainFlowDirection::NegativeX:
            return {-1, 0};
        case TerrainFlowDirection::NegativeXNegativeZ:
            return {-1, -1};
        case TerrainFlowDirection::NegativeZ:
            return {0, -1};
        case TerrainFlowDirection::PositiveXNegativeZ:
            return {1, -1};
        case TerrainFlowDirection::Outlet:
            break;
    }
    return {0, 0};
}

/// @brief Slope magnitude (rise over run, the tangent of the slope angle) from central differences.
///
/// Border samples use one-sided differences. Elevations must be finite.
/// Differences and magnitudes use binary64. One scratch float32 per sample defers publication
/// until every slope fits the finite float32 range. Reduce the rise or increase the spacing
/// when a magnitude exceeds this range.
/// @param grid The sample grid.
/// @param elevationMetres One elevation per sample, in metres.
/// @param outSlope One dimensionless slope per sample; written only on Success.
/// @return InvalidArgument for an out-of-range slope or AllocationFailed for insufficient scratch storage.
[[nodiscard]] TerrainFieldStatus TryComputeTerrainSlope(const TerrainFieldGrid& grid,
                                                        foundation::BorrowedView<const float32> elevationMetres,
                                                        foundation::BorrowedView<float32> outSlope) noexcept;

/// @brief Diagnostics of one drainage solve.
struct TerrainDrainageSummary final
{
    /// Samples whose filled elevation exceeds their input elevation.
    usize FilledSamples = 0;
    /// Largest fill depth, in metres.
    float32 MaximumFillMetres = 0;
    /// Samples that drain out of the domain.
    usize OutletSamples = 0;
    /// Sum of the accumulation at the outlets; equals the sample count, since every sample drains out.
    uint64 OutletAccumulation = 0;
};

/// @brief Fill depressions from the border, route every sample downhill by D8 and count contributing samples.
///
/// Depressions fill to their spill level; flats and filled lakes drain along the flood's spanning forest toward
/// their spill point, so the routing has no cycles and every sample reaches an Outlet. Steepness is the drop over
/// the metric distance to the neighbour, so rectangular cells route correctly. Ties between equally steep
/// neighbours resolve in TerrainFlowDirection order. The result depends only on the inputs, never on scratch
/// or traversal order. Accumulation counts the sample itself plus every sample upstream of it.
/// @param grid The complete drainage domain.
/// @param elevationMetres One finite elevation per sample, in metres.
/// @param outFilledElevationMetres The depression-filled surface; at least the input elevation.
/// @param outFlowDirection Where each sample drains.
/// @param outAccumulation Contributing samples including the sample itself, at least one.
/// @param outSummary Fill and outlet diagnostics.
/// @return Success, or a failure that leaves every output unchanged. InvalidArgument indicates that
/// the largest fill depth exceeds the finite float32 range. Reduce the input elevation span and retry.
[[nodiscard]] TerrainFieldStatus
TryComputeTerrainDrainage(const TerrainFieldGrid& grid,
                          foundation::BorrowedView<const float32> elevationMetres,
                          foundation::BorrowedView<float32> outFilledElevationMetres,
                          foundation::BorrowedView<TerrainFlowDirection> outFlowDirection,
                          foundation::BorrowedView<uint32> outAccumulation,
                          TerrainDrainageSummary& outSummary) noexcept;

/// @brief Drain the domain only through declared outlets instead of its whole border.
///
/// Every other border sample acts as a closed wall, so ground that would have drained across it fills to the lowest
/// path toward an outlet. Filling, routing, tie order and accumulation otherwise follow TryComputeTerrainDrainage.
/// A bed changes only the route across flat fill, which then follows the lowest ground below it instead of the
/// sample order. Without one, a route through a lake can run along its shore.
/// Moving an outlet can change any sample, so always solve the whole domain again.
/// @param grid The complete drainage domain.
/// @param elevationMetres One finite elevation per sample, in metres.
/// @param outletSamples Border samples water may leave through, in any order. Empty opens the whole border.
/// @param bedMetres Finite ground elevation of each sample below standing water, in metres; empty for none.
/// @param outFilledElevationMetres The depression-filled surface; at least the input elevation.
/// @param outFlowDirection Where each sample drains.
/// @param outAccumulation Contributing samples including the sample itself, at least one.
/// @param outSummary Fill and outlet diagnostics.
/// @return Success, or a failure that leaves every output unchanged. InvalidArgument also covers an outlet that is
/// outside the grid, off its border or listed twice.
[[nodiscard]] TerrainFieldStatus
TryComputeTerrainOutletDrainage(const TerrainFieldGrid& grid,
                                foundation::BorrowedView<const float32> elevationMetres,
                                foundation::BorrowedView<const uint32> outletSamples,
                                foundation::BorrowedView<const float32> bedMetres,
                                foundation::BorrowedView<float32> outFilledElevationMetres,
                                foundation::BorrowedView<TerrainFlowDirection> outFlowDirection,
                                foundation::BorrowedView<uint32> outAccumulation,
                                TerrainDrainageSummary& outSummary) noexcept;

/// Default wetness index mapped to 0: a one-sample catchment on a 1:7 slope at one metre spacing.
inline constexpr float32 DEFAULT_TERRAIN_WETNESS_MINIMUM_INDEX = 2;
/// Default wetness index mapped to 1: roughly a 160,000 m catchment on a 1:1 slope at one metre spacing.
inline constexpr float32 DEFAULT_TERRAIN_WETNESS_MAXIMUM_INDEX = 12;
/// Default slope floor: one millimetre of rise per metre, so flats keep a finite index.
inline constexpr float32 DEFAULT_TERRAIN_WETNESS_MINIMUM_SLOPE = 0.001F;

/// @brief Declared bounds that map the topographic wetness index onto [0, 1].
struct TerrainWetnessParameters final
{
    /// Index value mapped to wetness 0; finite.
    float32 MinimumIndex = DEFAULT_TERRAIN_WETNESS_MINIMUM_INDEX;
    /// Index value mapped to wetness 1; finite and above MinimumIndex.
    float32 MaximumIndex = DEFAULT_TERRAIN_WETNESS_MAXIMUM_INDEX;
    /// Smallest slope used in the quotient, so flat samples stay finite; finite and positive.
    float32 MinimumSlope = DEFAULT_TERRAIN_WETNESS_MINIMUM_SLOPE;
};

/// @brief Wetness in [0, 1] from ln(a / tan b): specific catchment area over slope, remapped by the parameters.
///
/// The specific catchment area is the upslope area, accumulation times GetTerrainSampleAreaSquareMetres, over the
/// contour length of one sample, sqrt(SpacingXMetres * SpacingZMetres). Slopes below MinimumSlope are clamped up
/// to it.
/// @param grid The sample grid.
/// @param slope Dimensionless slope per sample, as TryComputeTerrainSlope writes it.
/// @param accumulation Contributing samples per sample, as TryComputeTerrainDrainage writes it; at least one.
/// @param parameters Index bounds and the slope floor.
/// @param outWetness One value in [0, 1] per sample; written only on Success.
[[nodiscard]] TerrainFieldStatus TryComputeTerrainWetness(const TerrainFieldGrid& grid,
                                                          foundation::BorrowedView<const float32> slope,
                                                          foundation::BorrowedView<const uint32> accumulation,
                                                          const TerrainWetnessParameters& parameters,
                                                          foundation::BorrowedView<float32> outWetness) noexcept;

/// @brief Parameters controlling aspect classification on flat ground.
struct TerrainAspectParameters final
{
    /// Slope magnitude (rise over run) at or below which aspect is undefined; finite and nonnegative.
    float32 MinimumSlope = DEFAULT_TERRAIN_ASPECT_MINIMUM_SLOPE;
};

/// @brief Downhill compass orientation of one terrain sample, shared by terrain material rules and environment recipes.
///
/// The World horizontal frame has +X East and -Z North (+Z South). When IsDefined is true, Radians is the downhill
/// compass azimuth clockwise from North (-Z) in [0, 2*pi): 0 is North (-Z), pi/2 is East (+X), pi is South (+Z) and
/// 3*pi/2 is West (-X). When IsDefined is false, the surface is flat within MinimumSlope and Radians is zero; any
/// rule that reads aspect must handle the flat-ground branch explicitly.
struct TerrainAspectSample final
{
    /// Downhill azimuth in radians clockwise from North (-Z), in [0, 2*pi); zero when IsDefined is false.
    float32 Radians = 0;
    /// Whether the sample has a defined downhill direction.
    bool IsDefined = false;
};

/// @brief Horizontal unit vector in World space (+X East, +Y Up, -Z North) corresponding to a compass azimuth.
/// @param azimuthRadians Clockwise angle from North (-Z) in radians; finite.
/// @return Horizontal unit vector (sin(azimuth), 0, -cos(azimuth)).
[[nodiscard]] foundation::math::Vector3d ComputeTerrainCompassDirectionWorld(float64 azimuthRadians) noexcept;

/// @brief Downhill aspect per sample from physical-spacing central differences (one-sided at borders).
///
/// Gradients are evaluated in binary64 with SpacingXMetres and SpacingZMetres, matching TryComputeTerrainSlope.
/// Samples whose slope magnitude is at or below parameters.MinimumSlope yield IsDefined = false and Radians = 0.
/// @param grid The sample grid.
/// @param elevationMetres One finite elevation per sample, in metres.
/// @param parameters Flat-ground slope threshold.
/// @param outAspect One aspect sample per grid sample; written only on Success.
/// @return Success, or a failure that preserves outAspect.
[[nodiscard]] TerrainFieldStatus
TryComputeTerrainAspect(const TerrainFieldGrid& grid,
                        foundation::BorrowedView<const float32> elevationMetres,
                        const TerrainAspectParameters& parameters,
                        foundation::BorrowedView<TerrainAspectSample> outAspect) noexcept;

/// @brief Parameters controlling directional curvature on flat ground.
struct TerrainCurvatureParameters final
{
    /// Slope magnitude (rise over run) at or below which profile and tangential curvatures are zero;
    /// finite and nonnegative. Mean curvature remains defined from the second partial derivatives.
    float32 MinimumSlope = DEFAULT_TERRAIN_CURVATURE_MINIMUM_SLOPE;
};

/// @brief Differential-geometric terrain curvatures of one sample, in inverse metres.
///
/// Positive curvature denotes convex-upward topography (ridges, crests, spurs), negative curvature denotes
/// concave-upward topography (gullies, valleys, cliff feet), and flat or tilted planes have zero curvature.
/// Where slope magnitude exceeds MinimumSlope, MeanPerMetre equals 0.5 * (ProfilePerMetre + TangentialPerMetre).
/// Where slope magnitude is at or below MinimumSlope, ProfilePerMetre and TangentialPerMetre are zero because
/// the steepest-slope and contour directions are undefined, while MeanPerMetre remains defined.
struct TerrainCurvatureSample final
{
    /// Mean curvature (average of orthogonal normal curvatures), in inverse metres.
    float32 MeanPerMetre = 0;
    /// Normal curvature along the steepest-slope plane (convex crest > 0, concave cliff foot < 0), in inverse metres.
    float32 ProfilePerMetre = 0;
    /// Normal curvature perpendicular to slope (divergent spur > 0, convergent gully < 0), in inverse metres.
    float32 TangentialPerMetre = 0;
};

/// @brief Mean, profile and tangential curvature per sample using physical spacings in binary64.
///
/// Interior samples use central 3x3 differences; domain borders use one-sided second differences when the axis has
/// at least three samples, so quadratic surfaces stay exact at the border.
/// @param grid The sample grid.
/// @param elevationMetres One finite elevation per sample, in metres.
/// @param parameters Flat-ground threshold for directional curvatures.
/// @param outCurvature One curvature sample per grid sample; written only on Success.
/// @return Success, InvalidArgument when a curvature overflows binary32 or parameters are invalid, or another failure
///         that preserves outCurvature.
[[nodiscard]] TerrainFieldStatus
TryComputeTerrainCurvature(const TerrainFieldGrid& grid,
                           foundation::BorrowedView<const float32> elevationMetres,
                           const TerrainCurvatureParameters& parameters,
                           foundation::BorrowedView<TerrainCurvatureSample> outCurvature) noexcept;

/// @brief Neighborhood disk radius for local relief computation.
struct TerrainLocalReliefParameters final
{
    /// Physical disk radius around each sample, in metres; finite and positive.
    float32 RadiusMetres = DEFAULT_TERRAIN_LOCAL_RELIEF_RADIUS_METRES;
};

/// @brief Local relief of one sample relative to its physical neighborhood disk, in metres.
struct TerrainLocalReliefSample final
{
    /// Sample elevation minus the neighborhood disk mean (topographic position index), in metres.
    /// Positive on peaks and ridges, negative in valleys and gullies, zero on flats and interior tilted planes.
    float32 RelativeElevationMetres = 0;
    /// Maximum minus minimum elevation inside the neighborhood disk, in metres; nonnegative.
    float32 ElevationSpanMetres = 0;
};

/// @brief Compute the sample halo required on each axis for local relief on a grid.
/// @param grid Valid sample grid.
/// @param parameters Local relief radius in metres.
/// @param outHaloX Required column halo samples; written only on Success.
/// @param outHaloZ Required row halo samples; written only on Success.
/// @return Success, InvalidGrid, NonFiniteInput or InvalidArgument when the radius exceeds
///         MAX_TERRAIN_LOCAL_RELIEF_RADIUS_SAMPLES on either axis.
[[nodiscard]] TerrainFieldStatus TryGetTerrainLocalReliefHaloSamples(const TerrainFieldGrid& grid,
                                                                     const TerrainLocalReliefParameters& parameters,
                                                                     uint32& outHaloX,
                                                                     uint32& outHaloZ) noexcept;

/// @brief Local relief (relative elevation and neighborhood elevation span) per sample over a physical disk.
///
/// Distinguishes local topographic prominence from absolute elevation. Neighborhood membership tests
/// (dx * SpacingXMetres)^2 + (dz * SpacingZMetres)^2 <= RadiusMetres^2 in binary64.
/// @param grid The sample grid.
/// @param elevationMetres One finite elevation per sample, in metres.
/// @param parameters Physical disk radius; must fit MAX_TERRAIN_LOCAL_RELIEF_RADIUS_SAMPLES per axis.
/// @param outLocalRelief One local relief sample per grid sample; written only on Success.
/// @return Success, or a failure that preserves outLocalRelief.
[[nodiscard]] TerrainFieldStatus
TryComputeTerrainLocalRelief(const TerrainFieldGrid& grid,
                             foundation::BorrowedView<const float32> elevationMetres,
                             const TerrainLocalReliefParameters& parameters,
                             foundation::BorrowedView<TerrainLocalReliefSample> outLocalRelief) noexcept;

/// @brief Static reference-season directional and optional horizon exposure parameters.
///
/// Uses the same compass azimuth convention as TerrainAspectSample (clockwise from World North, -Z).
/// Reference exposure is a static recipe input; moving cloud shadows and live weather ticks belong in simulation.
struct TerrainExposureParameters final
{
    /// Compass azimuth toward the reference source clockwise from World North (-Z), in radians; finite.
    float32 AzimuthRadians = DEFAULT_TERRAIN_EXPOSURE_AZIMUTH_RADIANS;
    /// Elevation angle above horizontal in [0, pi/2] radians; finite.
    float32 ElevationRadians = DEFAULT_TERRAIN_EXPOSURE_ELEVATION_RADIANS;
    /// Static terrain horizon occlusion search distance in metres; finite and nonnegative.
    /// Zero evaluates pure local incidence max(0, dot(normal, sourceDirection)). Positive values additionally
    /// zero exposure where terrain along the horizontal direction toward the source rises above ElevationRadians.
    float32 HorizonSearchDistanceMetres = 0;
};

/// @brief Compute the sample halo required on each axis for reference exposure on a grid.
/// @param grid Valid sample grid.
/// @param parameters Exposure parameters.
/// @param outHaloX Required column halo samples (at least 1 for surface normals); written only on Success.
/// @param outHaloZ Required row halo samples (at least 1 for surface normals); written only on Success.
/// @return Success, InvalidGrid, NonFiniteInput or InvalidArgument when horizon steps exceed
///         MAX_TERRAIN_EXPOSURE_HORIZON_SAMPLES or angles are out of range.
[[nodiscard]] TerrainFieldStatus TryGetTerrainExposureHaloSamples(const TerrainFieldGrid& grid,
                                                                  const TerrainExposureParameters& parameters,
                                                                  uint32& outHaloX,
                                                                  uint32& outHaloZ) noexcept;

/// @brief Reference-season directional exposure in [0, 1] per sample from smooth shading normal and optional horizon.
///
/// The upward smooth shading normal is normalize(-dh/dx, 1, -dh/dz) from physical-spacing central differences.
/// The unit direction toward the reference source is (cos(e)*sin(a), sin(e), -cos(e)*cos(a)).
/// @param grid The sample grid.
/// @param elevationMetres One finite elevation per sample, in metres.
/// @param parameters Reference azimuth, elevation angle and optional horizon search distance.
/// @param outExposure One exposure value in [0, 1] per grid sample; written only on Success.
/// @return Success, or a failure that preserves outExposure.
[[nodiscard]] TerrainFieldStatus TryComputeTerrainExposure(const TerrainFieldGrid& grid,
                                                           foundation::BorrowedView<const float32> elevationMetres,
                                                           const TerrainExposureParameters& parameters,
                                                           foundation::BorrowedView<float32> outExposure) noexcept;
} // namespace ludus::content::terrain
