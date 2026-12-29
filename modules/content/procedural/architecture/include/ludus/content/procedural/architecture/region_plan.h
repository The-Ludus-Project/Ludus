#pragma once

// Regional plans over a strip of terrain tiles: one through road, a residential block split into lots with street
// access, and authored assignments that follow a named place. Each tile first reports which boundary interfaces it can
// use. The region then agrees on one interface per boundary before any tile is refined, so the accepted result does not
// depend on the order in which tiles arrive. Contract:
// docs/architecture/procedural-content-generation.md#p5-regional-planning-and-streamed-execution.

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/architecture/building_plan.h>
#include <ludus/content/procedural/architecture/modular_assembly.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/content/procedural/core/generation_executor.h>
#include <ludus/content/procedural/core/generation_trace.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::procedural
{
/// Most tiles in one region. They form a strip along +X.
inline constexpr usize MAX_REGION_TILES = 4;
/// Most interfaces authored for one boundary.
inline constexpr usize MAX_REGION_INTERFACES = 8;
/// Most lots and interior parcels of one block.
inline constexpr usize MAX_REGION_LOTS = 64;
/// Most assignments in one region.
inline constexpr usize MAX_REGION_ASSIGNMENTS = 16;
/// Largest climb between neighboring cells, and largest cost of one climbed height code.
inline constexpr uint16 MAX_REGION_CLIMB = 255;
/// Default search states one unit of work may settle.
inline constexpr uint32 DEFAULT_REGION_SEARCH_STATES = 16384;
/// Schema of an encoded RegionTile.
inline constexpr uint32 REGION_TILE_SCHEMA = 1;

/// @brief A place on a tile boundary where the through road may cross, joining the last column of one tile to the first
///        column of the next on the same row.
struct RegionInterface final
{
    /// Stable nonzero ID, unique in the region. Equal costs resolve to the lowest ID.
    uint16 Id = 0;
    /// Boundary between tiles Boundary and Boundary + 1.
    uint16 Boundary = 0;
    /// Row of the crossing; unique per boundary.
    uint16 Row = 0;
    /// A locked interface is an authored anchor: the road must use it. At most one per boundary.
    bool IsLocked = false;
};

/// @brief A cell the through road must visit. At most one per tile.
struct RegionStop final
{
    /// Stable nonzero ID.
    uint16 Id = 0;
    /// The cell, relative to the region's first cell.
    PlanPoint At;
};

/// @brief A straight authored street that gives lots their frontage.
struct RegionStreet final
{
    /// Stable ID; zero omits the street and every lot.
    uint16 Id = 0;
    /// First cell.
    PlanPoint From;
    /// Last cell, on the same row or column.
    PlanPoint To;
};

/// @brief How a block is split into lots along its street.
struct RegionLotRule final
{
    /// Stable ID of the block; nonzero with a street.
    uint16 Block = 0;
    /// Shortest street frontage of a buildable lot, in cell edges.
    uint16 MinimumFrontage = 1;
    /// Deepest lot, in cells measured away from the street.
    uint16 MaximumDepth = 1;
};

/// @brief A rectangle of an authored lot. Repeating a lot joins its rectangles into one
/// connected parcel.
struct RegionManualLot final
{
    /// Nonzero name of the lot within the partition. Published identities come from the cells instead.
    uint16 Lot = 0;
    /// Cells of the lot.
    PlanArea Area;
};

/// @brief A named road junction or landmark that assignments refer to.
struct RegionAnchor final
{
    /// Stable nonzero ID.
    uint16 Id = 0;
    /// The street cell it marks.
    PlanPoint At;
};

/// @brief How an assignment finds its lot.
enum class RegionBinding : uint8
{
    /// The lot with one exact identity. It is lost when that lot is no longer generated.
    ExplicitLot,
    /// The only lot that meets the selector's conditions near the anchor.
    Selector,
};

/// @brief An authored style for one lot.
struct RegionAssignment final
{
    /// Stable nonzero ID.
    uint16 Id = 0;
    /// The anchor it belongs to. Diagnostics name it.
    uint16 Anchor = 0;
    /// Style given to the lot; nonzero.
    uint16 Style = 0;
    /// How the lot is found.
    RegionBinding Binding = RegionBinding::Selector;
    /// Identity slot of the lot for ExplicitLot.
    uint16 Lot = 0;
    /// Farthest street cell from the anchor, along the street, that a candidate may front for Selector.
    uint16 Reach = 0;
    /// Shortest frontage of a candidate for Selector.
    uint16 MinimumFrontage = 1;
};

/// @brief Authored inputs of one region. Views are borrowed for the call and may be in any order.
struct RegionInput final
{
    /// Stable nonzero scope of every generated identity.
    uint32 Region = 0;
    /// Address of the westmost tile.
    terrain::TerrainTileAddress FirstTile;
    /// Tiles along +X, 1 through MAX_REGION_TILES.
    uint16 TileCount = 0;
    /// Tile edge. TileCount times CellsPerSide is at most MAX_BUILDING_AXIS.
    uint16 CellsPerSide = 0;
    /// Terrain revision every tile must have.
    uint64 TerrainRevision = 0;
    /// First cell of the road, in the first tile.
    PlanPoint Start;
    /// Last cell of the road, in the last tile.
    PlanPoint Goal;
    /// Cells the road may not enter. The block is always closed to the road.
    foundation::BorrowedView<const PlanArea> Obstacles;
    /// At least one interface per boundary.
    foundation::BorrowedView<const RegionInterface> Interfaces;
    /// Cells the road must visit.
    foundation::BorrowedView<const RegionStop> Stops;
    /// Largest height difference between neighboring road cells, in height codes, up to MAX_REGION_CLIMB.
    uint16 MaximumClimb = 0;
    /// Cost of one height code. A level step costs 16. Up to MAX_REGION_CLIMB.
    uint16 ClimbCost = 0;
    /// Street of the block.
    RegionStreet Street;
    /// Split rule.
    RegionLotRule Rule;
    /// Rectangles whose union is the block's outline.
    foundation::BorrowedView<const PlanArea> Block;
    /// Parts of the block that may stay without street access.
    foundation::BorrowedView<const PlanArea> Interiors;
    /// An authored partition that replaces the split rule, at most MAX_REGION_LOTS rectangles. It must meet the same
    /// requirements.
    foundation::BorrowedView<const RegionManualLot> ManualLots;
    /// Places assignments refer to.
    foundation::BorrowedView<const RegionAnchor> Anchors;
    /// Authored assignments.
    foundation::BorrowedView<const RegionAssignment> Assignments;
    /// Most search states one unit of work may settle. The serial baseline gets this amount per tile.
    uint32 SearchBudget = DEFAULT_REGION_SEARCH_STATES;
};

/// Road link flag: the road or street continues along +X.
inline constexpr uint8 REGION_LINK_EAST = 1;
/// Road link flag: the road or street continues along +Z.
inline constexpr uint8 REGION_LINK_SOUTH = 2;
/// Road link flag: the road or street continues along -X.
inline constexpr uint8 REGION_LINK_WEST = 4;
/// Road link flag: the road or street continues along -Z.
inline constexpr uint8 REGION_LINK_NORTH = 8;

/// @brief One road cell.
struct RegionRoad final
{
    /// Region, span zero, and slot MAX_BUILDING_AXIS * Z + X. Independent of tiles and of the path's order.
    AssemblyIdentity Identity;
    /// The cell, relative to the region's first cell.
    PlanPoint At;
    /// REGION_LINK_* flags.
    uint8 Links = 0;
    /// Whether the through road uses the cell.
    bool IsThrough = false;
    /// Whether the cell belongs to the authored street.
    bool IsStreet = false;
    /// Field-wise equality.
    [[nodiscard]] bool operator==(const RegionRoad&) const noexcept = default;
};

/// @brief What a parcel is for.
enum class RegionLotUse : uint8
{
    /// A lot with enough street frontage to build on.
    Buildable,
    /// Land without the required frontage that the author admitted as an interior.
    Interior,
};

/// @brief One parcel of the block. The tile that owns its identity cell publishes all of it.
struct RegionLot final
{
    /// Region, block, and the slot of the lot's first frontage cell, or of its first cell for an interior.
    AssemblyIdentity Identity;
    /// Building land or an admitted interior.
    RegionLotUse Use = RegionLotUse::Buildable;
    /// The street it fronts; zero for an interior.
    uint16 Street = 0;
    /// Cell edges shared with the street.
    uint16 Frontage = 0;
    /// The assignment bound to the lot, or zero.
    uint16 Assignment = 0;
    /// The assigned style, or zero.
    uint16 Style = 0;
    /// Cells in row order. They may lie in a neighboring tile.
    foundation::Array<PlanPoint> Cells;
};

/// @brief The accepted content one tile publishes.
struct RegionTile final
{
    /// Region the tile belongs to.
    uint32 Region = 0;
    /// Position in the strip, counted from the west.
    uint16 Tile = 0;
    /// Tile edge in cells.
    uint16 CellsPerSide = 0;
    /// Interface on the western boundary, or zero for the first tile.
    uint16 EntryInterface = 0;
    /// Interface on the eastern boundary, or zero for the last tile.
    uint16 ExitInterface = 0;
    /// Cells of the through road from west to east, in travel order. A detour to a stop can visit a cell twice.
    foundation::Array<PlanPoint> Route;
    /// Road cells of the tile in row order.
    foundation::Array<RegionRoad> Roads;
    /// Parcels whose identity cell lies in the tile.
    foundation::Array<RegionLot> Lots;
};

/// @brief Decode and verify the bytes of one tile product.
/// @param bytes A complete product, including its trailing digest.
/// @param outTile Replaced only on success.
/// @return False for another schema, truncated or trailing bytes, a digest mismatch, a cell outside the region, a
///         broken route, or an allocation failure.
[[nodiscard]] bool TryDecodeRegionTile(foundation::BorrowedView<const uint8> bytes, RegionTile& outTile) noexcept;

/// @brief The rule a region breaks first.
enum class RegionFailure : uint8
{
    /// No rule is broken.
    None,
    /// A tile has another layout, revision or codec, or two tiles disagree along their shared edge.
    Terrain,
    /// A tile cannot connect its own anchors, whatever its neighbors choose. Conflict is the anchor out of reach.
    Corridor,
    /// Both sides of a boundary have usable interfaces but none in common.
    Boundary,
    /// Two authored lots overlap, or one leaves the block.
    Overlap,
    /// An authored partition leaves part of the block unassigned.
    Coverage,
    /// A parcel, or a separate part of one, lacks the required street frontage and is not an admitted interior.
    Frontage,
    /// An assignment has no candidate near its anchor, or its explicit lot is gone.
    AnchorMissing,
    /// Several lots meet an assignment's conditions equally.
    AnchorAmbiguous,
    /// Two assignments select one lot.
    AnchorContested,
};

/// @brief How one assignment was resolved.
struct RegionResolution final
{
    /// The assignment.
    uint16 Assignment = 0;
    /// Its anchor.
    uint16 Anchor = 0;
    /// None when exactly one lot was found.
    RegionFailure Failure = RegionFailure::None;
    /// Lots that meet the conditions.
    uint16 Candidates = 0;
    /// Lots tested to find them.
    uint16 Comparisons = 0;
    /// Slot of the bound lot, or of the first candidate.
    uint16 Lot = 0;
    /// Slot of the second candidate when there are several.
    uint16 Other = 0;
    /// Field-wise equality.
    [[nodiscard]] bool operator==(const RegionResolution&) const noexcept = default;
};

/// @brief Work spent on one plan. Diagnostic only; it never affects the result.
struct RegionWork final
{
    /// Search states settled by units that ran.
    uint32 SettledStates = 0;
    /// Largest number settled by one unit, the longest step of a streamed plan.
    uint32 PeakUnitStates = 0;
    /// Stages that ran.
    uint32 Executed = 0;
    /// Stages read from the cache that this plan had not run itself.
    uint32 Reused = 0;
    /// Interfaces that one side of a boundary could use and the other could not.
    uint32 RejectedInterfaces = 0;
};

/// @brief The IDs of the interfaces one side of a boundary can use; unused entries are zero.
using RegionInterfaceIds = foundation::StaticArray<uint16, MAX_REGION_INTERFACES>;

/// @brief A regional plan with its diagnostics. It can be read before acceptance.
struct RegionPlan final
{
    /// Only Success can be published. NotReady while work or tiles are outstanding.
    GenerationStatus Status = GenerationStatus::NotReady;
    /// The broken rule for ConstraintFailed.
    RegionFailure Failure = RegionFailure::None;
    /// Tile of a Terrain or Corridor failure, or boundary of a Boundary failure. Two tiles that disagree along their
    /// shared edge name the eastern one.
    uint16 Location = 0;
    /// The stop out of reach, the street of a parcel, or the anchor of an assignment.
    uint16 Subject = 0;
    /// Slot of the failed parcel, or the assignment.
    uint16 Related = 0;
    /// Frontage of the failed parcel, in cell edges.
    uint16 Frontage = 0;
    /// First implicated cell, relative to the region's first cell.
    PlanPoint Conflict;
    /// Interfaces usable from the west of a failed boundary.
    RegionInterfaceIds WestInterfaces{};
    /// Interfaces usable from the east of a failed boundary.
    RegionInterfaceIds EastInterfaces{};
    /// Parcels, also present when the plan fails after the split.
    foundation::Array<RegionLot> Lots;
    /// One entry per assignment in ascending order of ID.
    foundation::Array<RegionResolution> Resolutions;
    /// Tiles in strip order; complete on Success.
    foundation::Array<RegionTile> Tiles;
    /// Encoded bytes of each tile, in the same order.
    foundation::Array<foundation::Array<uint8>> Products;
    /// Cost of the through road; a level step costs 16.
    uint32 RouteCost = 0;
    /// Work spent.
    RegionWork Work;
};

/// @brief Plan a region with one search over the whole strip and no cache. The baseline that streamed plans must equal.
///
/// The search knows nothing of tile agreement: it minimises cost over all cells at once and crosses every boundary
/// eastward exactly once. Lots, assignments and encoding use the same functions as RegionPlanner.
/// @param input Authored inputs.
/// @param tiles Every tile of the region, in any order.
/// @param outPlan Replaced on every call. A road failure is reported as Corridor without a location.
/// @return Success; InvalidInput or CapacityExceeded for a malformed input; ConstraintFailed; SearchExhausted; or
///         OutOfMemory.
[[nodiscard]] GenerationStatus TryPlanRegionSerial(const RegionInput& input,
                                                   foundation::BorrowedView<const terrain::TerrainTile> tiles,
                                                   RegionPlan& outPlan) noexcept;

/// @brief What RegionPlanner::Step can do next.
enum class RegionProgress : uint8
{
    /// No candidate has begun.
    Idle,
    /// Another call to Step will do work.
    Working,
    /// Every arrived tile is processed and another tile must arrive.
    Waiting,
    /// The candidate can be published.
    Ready,
    /// The candidate failed. GetPreview explains why.
    Failed,
};

/// @brief Plans a region as its tiles arrive, one bounded unit of work per call, and owns the accepted plan.
///
/// Call Step once per frame or tick to spread the work. No call waits. The accepted plan changes only through
/// TryPublish: beginning, waiting, failing and discarding leave it untouched.
/// The planner borrows its cache, which must outlive it. Single-owner; not thread-safe.
class RegionPlanner final
{
public:
    /// Create an idle planner with an empty accepted plan.
    explicit RegionPlanner(GenerationCacheStore& inoutCache) noexcept;
    /// The coordinator refers to the cache and kernel of one planner.
    RegionPlanner(const RegionPlanner&) = delete;
    /// The coordinator refers to the cache and kernel of one planner.
    RegionPlanner& operator=(const RegionPlanner&) = delete;

    /// @brief Copy the inputs and begin a candidate with every tile absent. Discards an earlier candidate.
    /// @return Success; InvalidInput; CapacityExceeded; or OutOfMemory. On failure the preview holds the status.
    [[nodiscard]] GenerationStatus TryBegin(const RegionInput& input) noexcept;

    /// @brief Supply the ground of one tile. The tile is not retained.
    /// @return Success; NotReady without a candidate; InvalidInput for a tile outside the region or one that already
    ///         arrived; ConstraintFailed with RegionFailure::Terrain; or OutOfMemory. The last two fail the candidate.
    [[nodiscard]] GenerationStatus TryArrive(const terrain::TerrainTile& tile) noexcept;

    /// @brief Do at most one unit of work: one tile's interfaces, the agreement, the lots, the assignments or the
    ///        refinement of one tile, always in that order once every tile has arrived.
    /// @return What the next call can do.
    RegionProgress Step() noexcept;

    /// @brief Make a ready candidate the accepted plan.
    /// @param revision GetRevision of the candidate the caller inspected.
    /// @return Success; StaleCandidate for another revision; NotReady; or OutOfMemory. The accepted plan is unchanged
    /// on
    ///         failure.
    [[nodiscard]] GenerationStatus TryPublish(uint64 revision) noexcept;

    /// Drop the candidate and keep the accepted plan. The revision advances.
    void Discard() noexcept;

    /// What Step can do next.
    [[nodiscard]] RegionProgress GetProgress() const noexcept;

    /// The candidate and its diagnostics; valid until the next non-const call.
    [[nodiscard]] LUDUS_INLINE const RegionPlan& GetPreview() const noexcept
    {
        return mPreview;
    }
    /// The accepted plan; valid until the next successful TryPublish.
    [[nodiscard]] LUDUS_INLINE const RegionPlan& GetAccepted() const noexcept
    {
        return mAccepted;
    }
    /// Identifies the current candidate.
    [[nodiscard]] LUDUS_INLINE uint64 GetRevision() const noexcept
    {
        return mRevision;
    }
    /// Stage evaluations of the current candidate, in execution order.
    [[nodiscard]] LUDUS_INLINE const GenerationTrace& GetTrace() const noexcept
    {
        return mTrace;
    }

private:
    /// Runs and validates the stages of a region. It keeps no state, so stages depend on their inputs only.
    class StageKernel final : public GenerationStageKernel
    {
    public:
        /// Run one stage from its encoded parameters and validated inputs.
        [[nodiscard]] GenerationStatus TryExecute(const GenerationStage& stage,
                                                  GenerationInputProducts inputs,
                                                  GenerationByteWriter& outProduct) noexcept override;
        /// Whether bytes read from the cache are a complete product of the stage.
        [[nodiscard]] bool IsValidProduct(const GenerationStage& stage,
                                          GenerationInputProducts inputs,
                                          foundation::BorrowedView<const uint8> product) noexcept override;
    };

    /// Terrain of one tile as far as it is known.
    struct Ground final
    {
        /// The expected layout until the tile arrives, then the tile's own.
        terrain::TerrainTileDescription Description;
        /// Whether TryArrive accepted the tile.
        bool HasArrived = false;
        /// Whether the tile's interface costs are in the cache.
        bool IsSurveyed = false;
    };

    [[nodiscard]] GenerationStatus tryAddStage(uint32 scope,
                                               uint32 stage,
                                               uint32 operation,
                                               foundation::BorrowedView<const uint8> parameters,
                                               foundation::BorrowedView<const usize> inputs) noexcept;
    [[nodiscard]] GenerationStatus trySurvey(usize tile) noexcept;
    [[nodiscard]] GenerationStatus tryBuildPlan() noexcept;
    [[nodiscard]] GenerationStatus tryRunUnit() noexcept;
    [[nodiscard]] GenerationStatus tryReadUnit(usize unit) noexcept;
    void countWork(usize firstRecord) noexcept;
    RegionProgress fail(GenerationStatus status) noexcept;

    StageKernel mKernel;
    GenerationCoordinator mCoordinator;
    GenerationTrace mTrace;
    GenerationCandidate mCandidate;
    foundation::Array<GenerationStage> mStages;
    foundation::Array<Ground> mGrounds;
    /// Encoded inputs: one road and one cook block per tile, then the lot and assignment blocks. A tile's heights
    /// complete its road block when it arrives.
    foundation::Array<foundation::Array<uint8>> mParameters;
    foundation::StaticArray<RegionInterfaceIds, MAX_REGION_TILES> mInterfaces{};
    RegionPlan mPreview;
    RegionPlan mAccepted;
    uint64 mRevision = 0;
    usize mUnit = 0;
    uint32 mRegion = 0;
    bool mHasPlan = false;
};
} // namespace ludus::content::procedural
