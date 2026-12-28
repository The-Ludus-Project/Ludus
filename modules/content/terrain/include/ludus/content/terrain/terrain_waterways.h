#pragma once

// Waterways of terrain slice T2: solve rivers, standing water and bank exclusions over one complete drainage domain
// from authored outlets, lake levels and protected crossings. The solver cuts channels, drains the result again and
// repeats a bounded number of times until the recomputed rivers stay in ground it cut or flooded. A constraint it
// cannot meet is reported by index and leaves every output unchanged. Contracts:
// docs/architecture/environment-generation.md#rivers-and-shores-eg4-implemented and
// docs/modules/content/terrain.md#rivers-lakes-and-shores.
//
// Drainage, hydraulic geometry and stream order follow the works credited in terrain_fields.h and terrain_rivers.h.
// Thanks to Jean-David Génevaux, Éric Galin, Eric Guérin, Adrien Peytavie and Bedřich Beneš, "Terrain Generation Using
// Procedural Models Based on Hydrology", ACM Transactions on Graphics 32(4), article 143, 2013
// (https://doi.org/10.1145/2461912.2461996), for treating outlets and the river network as authored controls that the
// terrain must respect. Ludus keeps a raster D8 solve and does not implement their construction tree.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_rivers.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain
{
using foundation::core::uint16;

/// Version of the level rule, pool rule, settling test, shore trace and exclusion rule; store it with cooked data.
inline constexpr uint32 TERRAIN_WATERWAYS_LAYOUT_VERSION = 1;
/// Most declared outlets of one solve.
inline constexpr usize MAX_TERRAIN_WATERWAY_OUTLETS = 8;
/// Most authored lakes of one solve.
inline constexpr usize MAX_TERRAIN_WATERWAY_LAKES = 16;
/// Most protected crossings of one solve.
inline constexpr usize MAX_TERRAIN_WATERWAY_CROSSINGS = 16;
/// Most carving passes a caller may allow.
inline constexpr uint32 MAX_TERRAIN_WATERWAY_PASSES = 16;
/// Most rows a bank exclusion may reach across.
inline constexpr uint32 MAX_TERRAIN_BANK_EXCLUSION_ROWS = 256;
/// Index meaning "no constraint", "not authored" or "no sample".
inline constexpr uint32 TERRAIN_WATERWAY_NONE = 0xffffffffU;

/// Default carving passes before a solve is reported as unsettled.
inline constexpr uint32 DEFAULT_TERRAIN_WATERWAY_PASSES = 8;
/// Default depth from which standing water on a river counts as a lake, in metres.
inline constexpr float32 DEFAULT_TERRAIN_LAKE_DEPTH_METRES = 0.5F;
/// Default deepest cut below the original ground, in metres.
inline constexpr float32 DEFAULT_TERRAIN_MAXIMUM_CUT_METRES = 8;
/// Default distance from water kept free of placement, in metres.
inline constexpr float32 DEFAULT_TERRAIN_BANK_EXCLUSION_METRES = 2;

/// @brief A lake held at an authored water level.
struct TerrainLakeLevel final
{
    /// Point under the lake, in metres from the grid's first sample: X along the columns, Y along the rows.
    foundation::math::Vector2 PositionMetres{};
    /// Water surface elevation in metres.
    float32 LevelMetres = 0;
};

/// @brief A place where a route will cross the river, kept usable by the solve.
///
/// The two landings are the discs around the ends. Their ground is never lowered and must stay dry, and a river must
/// pass between them. Rivers may route around a landing.
struct TerrainCrossing final
{
    /// Centre of the first landing, in metres from the grid's first sample.
    foundation::math::Vector2 FromMetres{};
    /// Centre of the second landing, in metres from the grid's first sample.
    foundation::math::Vector2 ToMetres{};
    /// Radius of both landings in metres; finite and positive. The sample nearest each centre is always covered.
    float32 LandingRadiusMetres = 1;
};

/// @brief Authored constraints of one solve. Views stay alive for the call.
struct TerrainWaterwayConstraints final
{
    /// Border samples water may leave through; empty opens the whole border.
    foundation::BorrowedView<const uint32> OutletSamples;
    /// Lakes held at authored levels.
    foundation::BorrowedView<const TerrainLakeLevel> Lakes;
    /// Crossings to keep usable.
    foundation::BorrowedView<const TerrainCrossing> Crossings;
};

/// @brief Rules shared by every river and lake of one solve.
struct TerrainWaterwayParameters final
{
    /// Channel rule and cross-section.
    TerrainRiverParameters River;
    /// Standing water at least this deep is a lake; shallower water on a river belongs to the river. Finite and
    /// nonnegative, in metres.
    float32 LakeDepthMetres = DEFAULT_TERRAIN_LAKE_DEPTH_METRES;
    /// Deepest cut below the original ground, in metres; finite and positive. A deeper cut is a conflict.
    float32 MaximumCutMetres = DEFAULT_TERRAIN_MAXIMUM_CUT_METRES;
    /// Horizontal distance from water that BankExclusion marks, in metres; finite and nonnegative.
    float32 BankExclusionMetres = DEFAULT_TERRAIN_BANK_EXCLUSION_METRES;
    /// Carving passes before the solve is reported as unsettled, 1 through MAX_TERRAIN_WATERWAY_PASSES.
    uint32 MaximumPasses = DEFAULT_TERRAIN_WATERWAY_PASSES;
};

/// @brief Outcome of a waterway solve. Only Success writes the result.
enum class TerrainWaterwayStatus : uint8
{
    /// The rivers settled and every constraint holds.
    Success,
    /// The grid fails IsTerrainFieldGridValid.
    InvalidGrid,
    /// A view is invalid, or the elevation does not hold one value per sample.
    InvalidStorage,
    /// A parameter or constraint violates its documented range or lies outside the grid.
    InvalidArgument,
    /// An elevation is NaN or infinite.
    NonFiniteInput,
    /// Storage could not be allocated.
    AllocationFailed,
    /// The constraints cannot all hold; the conflict names the one to change.
    Conflict,
};

/// @brief Why the constraints of a solve cannot all hold.
enum class TerrainWaterwayConflictKind : uint8
{
    /// No conflict.
    None,
    /// The ground at a lake's position drains freely, so no level can stand there. Move the lake into a depression.
    LakeHasNoBasin,
    /// The ground at a lake's position is not below its level. Raise the level above LimitMetres.
    LakeIsDry,
    /// A lake's level is above its spill point. Lower it to LimitMetres.
    LakeAboveSpill,
    /// A lake's level disagrees with OtherConstraint, or with the water below it, which stands at LimitMetres.
    LakeLevelsDisagree,
    /// A declared outlet lies on a crossing's landing.
    CrossingOnOutlet,
    /// A river has no way around a crossing's landing.
    CrossingBlocksRiver,
    /// Water standing at LimitMetres covers a crossing's landing, whose ground is at ValueMetres.
    CrossingFlooded,
    /// No river passes between a crossing's landings.
    CrossingMissesRiver,
    /// A river would cut ValueMetres into the ground, deeper than LimitMetres. Constraint is the lake whose level
    /// causes the cut, or TERRAIN_WATERWAY_NONE.
    CutTooDeep,
    /// The recomputed rivers still leave the cut ground after the last allowed pass. Raise the catchment that starts
    /// a river, or MaximumPasses.
    Unsettled,
};

/// @brief The first conflict found, with the values a caller needs to offer a repair.
struct TerrainWaterwayConflict final
{
    /// What failed.
    TerrainWaterwayConflictKind Kind = TerrainWaterwayConflictKind::None;
    /// Index into Lakes for the lake kinds and CutTooDeep, or into Crossings for the crossing kinds.
    uint32 Constraint = TERRAIN_WATERWAY_NONE;
    /// The second lake of LakeLevelsDisagree, when it is authored.
    uint32 OtherConstraint = TERRAIN_WATERWAY_NONE;
    /// Sample where the conflict shows.
    uint32 Sample = TERRAIN_WATERWAY_NONE;
    /// The value that failed, in metres.
    float32 ValueMetres = 0;
    /// The value it was compared with, in metres.
    float32 LimitMetres = 0;
};

/// @brief What covers a sample.
enum class TerrainWaterKind : uint8
{
    /// Dry ground.
    None,
    /// A river channel, or standing water on a river that is shallower than LakeDepthMetres.
    River,
    /// Standing water of a lake.
    Lake,
};

/// Exclusion flag of samples under water.
inline constexpr uint8 TERRAIN_EXCLUSION_WATER = 1;
/// Exclusion flag of dry samples within BankExclusionMetres of water.
inline constexpr uint8 TERRAIN_EXCLUSION_BANK = 2;
/// Exclusion flag of samples on a crossing's landing.
inline constexpr uint8 TERRAIN_EXCLUSION_CROSSING = 4;

/// @brief One lake of a solve.
struct TerrainLake final
{
    /// Water surface elevation in metres.
    float32 LevelMetres = 0;
    /// Largest water depth in metres.
    float32 MaximumDepthMetres = 0;
    /// Samples under the lake.
    uint32 Samples = 0;
    /// Index into TerrainWaterwayConstraints::Lakes, or TERRAIN_WATERWAY_NONE for a lake that drainage formed.
    uint32 AuthoredLake = TERRAIN_WATERWAY_NONE;
};

/// @brief One shoreline of a lake: the outer shore or the shore of an island.
struct TerrainShoreLoop final
{
    /// Index of the first point in ShorePointsMetres.
    uint32 FirstPoint = 0;
    /// Points of the loop. A closed loop does not repeat its first point.
    uint32 PointCount = 0;
    /// Index into Lakes.
    uint32 Lake = 0;
    /// False when the shore ends at the domain border.
    bool IsClosed = false;
};

/// @brief Counts of one solve.
struct TerrainWaterwaySummary final
{
    /// Carving passes run, at least one.
    uint32 Passes = 0;
    /// Whole-domain drainage solves run, including the one after the last carve.
    uint32 DrainageSolves = 0;
    /// Samples lowered below the original ground.
    usize CarvedSamples = 0;
    /// Largest lowering in metres.
    float32 MaximumCutMetres = 0;
    /// Samples under rivers.
    usize RiverSamples = 0;
    /// Samples under lakes.
    usize LakeSamples = 0;
    /// Dry samples marked as bank.
    usize BankSamples = 0;
};

/// @brief Owned result of one solve. Every per-sample array is row-major over the grid.
struct TerrainWaterways final
{
    /// Ground after carving, at most the input elevation.
    foundation::Array<float32> CarvedElevationMetres;
    /// Water surface where wet; the carved elevation where dry.
    foundation::Array<float32> WaterSurfaceMetres;
    /// What covers each sample.
    foundation::Array<TerrainWaterKind> Water;
    /// TERRAIN_EXCLUSION_* flags of each sample.
    foundation::Array<uint8> Exclusions;
    /// Sample indices of every river segment, as TryExtractTerrainRivers orders them.
    foundation::Array<uint32> RiverPoints;
    /// Water level at each river point in metres; it never rises along a segment or into the next one.
    foundation::Array<float32> RiverLevelsMetres;
    /// River segments with downstream links and Strahler order.
    foundation::Array<TerrainRiverSegment> RiverSegments;
    /// Lakes in ascending order of their first sample.
    foundation::Array<TerrainLake> Lakes;
    /// Shoreline points in metres from the grid's first sample. Each lies on an edge of the terrain's triangles
    /// (diagonals join a cell's (0,0) to its (1,1) sample) where the carved ground meets the lake level. Where a river
    /// enters or leaves, both ends of the edge are under water and the point is the edge's middle.
    foundation::Array<foundation::math::Vector2> ShorePointsMetres;
    /// Shorelines. Walking a loop from above with +X right and +Z down keeps the lake on one side throughout.
    foundation::Array<TerrainShoreLoop> ShoreLoops;
    /// Counts of the solve.
    TerrainWaterwaySummary Summary;
};

/// @brief Whether every parameter lies in its documented range for a grid.
[[nodiscard]] bool AreTerrainWaterwayParametersValid(const TerrainFieldGrid& grid,
                                                     const TerrainWaterwayParameters& parameters) noexcept;

/// @brief Border sample nearest to a position, ties to the lowest index.
/// @param grid A valid grid.
/// @param positionMetres Position in metres from the grid's first sample.
[[nodiscard]] uint32 FindNearestTerrainBorderSample(const TerrainFieldGrid& grid,
                                                    foundation::math::Vector2 positionMetres) noexcept;

/// @brief Solve rivers, lakes, shores and exclusions for one complete drainage domain.
///
/// 1. Drain the ground with the landings raised as barriers, lower each authored lake's way out to its level and
///    drain again.
/// 2. Find the pools, which are the depressions of the drained ground, and route the channels. A river starts at
///    MinimumCatchmentSquareMetres. A pool holds water when it is authored or a channel crosses it, so a hollow
///    without a river stays dry.
/// 3. Set the water level of each channel sample below the original ground, then lower it to the lowest level
///    upstream and raise it to the level downstream, so water never runs uphill and a lake backs up into its rivers.
/// 4. Cut the sections, never on a landing and never through a pool's rim except along the channel itself. Cuts of
///    earlier passes stay. Level the rivers again on the ground that the cut left.
/// 5. Drain the pools' surfaces and the carved ground over the whole domain. Repeat from 2 with that drainage until
///    every river is wet and every recomputed channel stays inside the ground the last pass cut or flooded.
///
/// The result depends only on the inputs, so an incremental caller and a clean cook agree exactly. Any edit can move
/// a watershed: solve the complete domain again rather than a tile of it.
/// @param grid The complete drainage domain.
/// @param elevationMetres The ground before carving, one finite value per sample.
/// @param parameters Channel, lake, cut, bank and pass rules.
/// @param constraints Outlets, lakes and crossings, up to their documented maximum counts.
/// @param outWaterways Replaced only on Success.
/// @param outConflict Written only on Conflict.
[[nodiscard]] TerrainWaterwayStatus TrySolveTerrainWaterways(const TerrainFieldGrid& grid,
                                                             foundation::BorrowedView<const float32> elevationMetres,
                                                             const TerrainWaterwayParameters& parameters,
                                                             const TerrainWaterwayConstraints& constraints,
                                                             TerrainWaterways& outWaterways,
                                                             TerrainWaterwayConflict& outConflict) noexcept;

/// @brief Turn exclusion flags into a placement mask, for example a foliage mask channel.
/// @param exclusions Flags per sample, as TrySolveTerrainWaterways writes them.
/// @param excludedFlags TERRAIN_EXCLUSION_* flags that forbid placement.
/// @param outMask One value per sample: zero where a flag is set, 65535 elsewhere; written only on success.
/// @return False when a view is invalid or the sizes differ.
[[nodiscard]] bool TryWriteTerrainPlacementMask(foundation::BorrowedView<const uint8> exclusions,
                                                uint8 excludedFlags,
                                                foundation::BorrowedView<uint16> outMask) noexcept;
} // namespace ludus::content::terrain
