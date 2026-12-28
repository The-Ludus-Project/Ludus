#pragma once

#include <ludus/content/procedural/architecture/modular_assembly.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>

namespace ludus::content::procedural
{
/// Maximum horizontal extent per axis of one bounded solve, in terrain cells.
inline constexpr uint16 MAX_BUILDING_AXIS = 32;
/// Most cells or route samples in a building.
inline constexpr usize MAX_BUILDING_CELLS = static_cast<usize>(MAX_BUILDING_AXIS) * MAX_BUILDING_AXIS;
/// Maximum authored rectangles, openings or room relations per list.
inline constexpr usize MAX_BUILDING_RULES = 64;

/// Local terrain cell relative to the building origin.
struct PlanPoint final
{
    /// Column from the west.
    uint16 X = 0;
    /// Row from the north.
    uint16 Z = 0;
    /// Compare both coordinates.
    [[nodiscard]] bool operator==(const PlanPoint&) const noexcept = default;
};

/// Half-open local rectangle in cells.
struct PlanArea final
{
    /// Minimum corner.
    PlanPoint Start;
    /// Extent along X.
    uint16 Width = 1;
    /// Extent along Z.
    uint16 Depth = 1;
};

/// An authored floor rectangle. Repeating a room ID joins disjoint rectangles into one footprint.
struct RoomEnvelope final
{
    /// Stable nonzero room ID.
    uint16 Room = 0;
    /// Occupied floor cells.
    PlanArea Area;
    /// Module used by default.
    uint16 Module = 1;
    /// Optional second module chosen by seed and room. Zero locks the default.
    uint16 Alternative = 0;
};

/// One explicit opening through the shared wall of two rooms.
struct PlanDoor final
{
    /// Stable nonzero opening ID.
    uint16 Id = 0;
    /// First floor cell.
    PlanPoint From;
    /// Cardinal neighbor in the other room.
    PlanPoint To;
    /// Reserved footprint containing both cells.
    PlanArea Clearance;
    /// False withholds clearance evidence, preventing publication.
    bool HasEvidence = true;
};

/// Direct adjacency requirement independent of reachability.
struct RoomRelation final
{
    /// First room.
    uint16 First = 0;
    /// Second room.
    uint16 Second = 0;
    /// Require an opening if true, prohibit one otherwise.
    bool IsRequired = true;
};

/// A single optional, monotone interaction supplied by the game.
struct RouteAction final
{
    /// Stable action ID or zero for unconditional movement.
    uint16 Id = 0;
    /// Initially locked opening.
    uint16 Door = 0;
    /// Where to perform the action.
    PlanPoint At;
    /// Script revision for provenance.
    uint32 Revision = 0;
    /// Whether this revision admits the transition.
    bool CanUnlock = true;
};

/// A straight facade runs along +X over the entrance's inner row.
struct FacadeRule final
{
    /// Stable facade ID or zero to omit facade generation.
    uint16 Id = 0;
    /// Reserved opening, from the exterior apron toward +Z.
    uint16 Entrance = 0;
    /// Minimum bay width on the left.
    uint16 LeftWidth = 1;
    /// Minimum bay width on the right.
    uint16 RightWidth = 1;
    /// Module for each of the two ground branches.
    uint16 SharedWindow = 1;
    /// Module for the independent upper branch.
    uint16 UpperWindow = 1;
    /// Mask of global bay ordinals on the upper floor to receive the sill edit.
    uint32 UpperBays = 0;
    /// Selected sill height in centimetres.
    uint16 Sill = 0;
    /// First module for partially covered slots.
    uint16 Screen = 2;
    /// Opaque module for fully covered slots.
    uint16 Wall = 2;
};

/// Borrowed inputs for one regional solve. All views must remain valid only for the call.
struct BuildingInput final
{
    /// Stable nonzero scope.
    uint32 Building = 0;
    /// Addressed variation seed.
    uint64 Seed = 0;
    /// Signed minimum terrain cell X.
    int32 OriginX = 0;
    /// Signed minimum terrain cell Z.
    int32 OriginZ = 0;
    /// Number of columns.
    uint16 Width = 0;
    /// Number of rows.
    uint16 Depth = 0;
    /// Complete intersecting terrain revision in any order.
    foundation::BorrowedView<const terrain::TerrainTile> Tiles;
    /// Floor rectangles.
    foundation::BorrowedView<const RoomEnvelope> Rooms;
    /// Protected land where floors are forbidden.
    foundation::BorrowedView<const PlanArea> Exclusions;
    /// Solid placements that remove walkable cells.
    foundation::BorrowedView<const PlanArea> Obstacles;
    /// Frozen neighboring lots projected onto the facade row.
    foundation::BorrowedView<const PlanArea> Context;
    /// Wall openings.
    foundation::BorrowedView<const PlanDoor> Doors;
    /// Required and forbidden direct links.
    foundation::BorrowedView<const RoomRelation> Relations;
    /// Locked start cell.
    PlanPoint Start;
    /// Mandatory destination.
    PlanPoint Goal;
    /// Optional ordered cardinal walk including start and goal.
    foundation::BorrowedView<const PlanPoint> Sketch;
    /// Optional interaction contract.
    RouteAction Action;
    /// Optional split rules.
    FacadeRule Facade;
    /// Maximum expanded navigation states.
    usize SearchBudget = MAX_BUILDING_CELLS * 2;
};

/// Per-cell navigation and preview data in canonical row order.
struct PlanCell final
{
    /// Floor owner or zero for open land.
    uint16 Room = 0;
    /// Selected floor module.
    uint16 Module = 0;
    /// True for excluded land or a solid placement.
    bool IsBlocked = false;
    /// True for cells in the required walk.
    bool IsRoute = false;
    /// True for any doorway reservation.
    bool IsReserved = false;
    /// Opening on the positive X boundary, zero for no door.
    uint16 East = 0;
    /// Opening on the positive Z boundary, zero for no door.
    uint16 South = 0;
    /// Unique home page, independent of render LOD.
    terrain::TerrainTileAddress Page;
};

/// Evidence for one clearance check.
enum class Clearance : uint8
{
    /// Unchecked.
    Pending,
    /// A required cell is obstructed.
    Blocked,
    /// Every required cell is free.
    Clear,
};

/// A module placed by the facade split. Identity span is the facade, slot addresses floor, side and local bay.
struct FacadeSlot final
{
    /// Persistent building, facade and slot.
    AssemblyIdentity Identity;
    /// Left endpoint in local cells.
    PlanPoint Start;
    /// Extent in cells.
    uint16 Width = 0;
    /// Storey counted from zero.
    uint16 Floor = 0;
    /// Selected module.
    uint16 Module = 0;
    /// Sill height in centimetres.
    uint16 Sill = 0;
    /// Compare geometry, identity and production result.
    [[nodiscard]] bool operator==(const FacadeSlot&) const noexcept = default;
};

/// First cause for a staged refusal.
enum class PlanFailure : uint8
{
    /// No constraint failed.
    None,
    /// Invalid or missing terrain or unequal shared samples.
    Terrain,
    /// Overlapping room or exclusion.
    Occupancy,
    /// Reserved opening obstructed.
    Door,
    /// Direct adjacency contradicts the program.
    Adjacency,
    /// Required interaction is unreachable or ineffective.
    Action,
    /// Missing walk or infeasible sketch.
    Route,
    /// Facade cannot fit its footprint.
    Facade,
};

/// Owned plan and diagnostics, also readable before acceptance.
struct BuildingPlan final
{
    /// Result of this solve. Only Success may publish.
    GenerationStatus Status = GenerationStatus::NotReady;
    /// Violated rule family.
    PlanFailure Failure = PlanFailure::None;
    /// Affected room, door, action or facade ID.
    uint16 Subject = 0;
    /// Related room or constraint.
    uint16 Related = 0;
    /// First implicated cell.
    PlanPoint Conflict;
    /// Width of the row-major grid.
    uint16 Width = 0;
    /// Canonical navigation grid.
    foundation::Array<PlanCell> Cells;
    /// One result in input door order.
    foundation::Array<Clearance> Checks;
    /// Split placements.
    foundation::Array<FacadeSlot> Slots;
    /// Number of expanded states.
    usize Expanded = 0;
    /// Facade branches reused by the executor.
    usize Reused = 0;

    /// Find a cell, or null outside the grid. Borrow ends on plan replacement.
    [[nodiscard]] const PlanCell* Find(PlanPoint point) const noexcept;
};

/// Plan rooms, validate navigation and split the facade. Replaces outPlan even on failure for inspection.
/// The caller owns the cache. Invoke serially. A missing clearance check returns NotReady.
[[nodiscard]] GenerationStatus
TryPlanBuilding(const BuildingInput& input, GenerationCacheStore& inoutCache, BuildingPlan& outPlan) noexcept;
} // namespace ludus::content::procedural
