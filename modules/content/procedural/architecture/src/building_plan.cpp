#include <ludus/content/procedural/architecture/building_plan.h>

#include "internal/facade.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/status.hpp>

namespace ludus::content::procedural
{
namespace
{
using foundation::int64;
using foundation::StaticArray;
using terrain::TerrainTile;
using terrain::TerrainTileAddress;
using terrain::TerrainTileStatus;
constexpr uint32 ROOM_DOMAIN = 0x524f4f4d; // ROOM
constexpr usize MAX_STATES = MAX_BUILDING_CELLS * 2;
constexpr usize DIRECTIONS = 4;

usize Index(PlanPoint point, uint16 width) noexcept
{
    return static_cast<usize>(point.Z) * width + point.X;
}

bool Contains(PlanArea area, PlanPoint point) noexcept
{
    return point.X >= area.Start.X && point.Z >= area.Start.Z && point.X < area.Start.X + area.Width &&
           point.Z < area.Start.Z + area.Depth;
}

bool Fits(const BuildingInput& input, PlanArea area) noexcept
{
    return area.Width != 0 && area.Depth != 0 && area.Start.X + area.Width <= input.Width &&
           area.Start.Z + area.Depth <= input.Depth;
}

bool IsNeighbor(PlanPoint a, PlanPoint b) noexcept
{
    return (a.X == b.X && (a.Z + 1 == b.Z || b.Z + 1 == a.Z)) || (a.Z == b.Z && (a.X + 1 == b.X || b.X + 1 == a.X));
}

struct DiagnosticIds final
{
    uint16 Subject = 0;
    uint16 Related = 0;
};

GenerationStatus Reject(BuildingPlan& inoutPlan, PlanFailure failure, PlanPoint point, DiagnosticIds ids = {}) noexcept
{
    inoutPlan.Failure = failure;
    inoutPlan.Subject = ids.Subject;
    inoutPlan.Related = ids.Related;
    inoutPlan.Conflict = point;
    return GenerationStatus::ConstraintFailed;
}

bool IsSamePage(TerrainTileAddress a, TerrainTileAddress b) noexcept
{
    return a.X == b.X && a.Z == b.Z;
}

// Project the whole regional solve onto half-open terrain pages. A render cut can coarsen
// independently. Only pages intersecting the bounded rectangle are accepted.
bool TryMapPages(const BuildingInput& input, BuildingPlan& inoutPlan) noexcept
{
    if (input.Tiles.IsEmpty() == true || input.Tiles.GetSize() > MAX_BUILDING_RULES)
    {
        return false;
    }
    const terrain::TerrainTileDescription first = input.Tiles[0].GetDescription();
    StaticArray<bool, MAX_BUILDING_RULES> used{};
    for (uint16 z = 0; z < input.Depth; ++z)
    {
        for (uint16 x = 0; x < input.Width; ++x)
        {
            terrain::TerrainCellAddress address;
            if (terrain::TryLocateTerrainCell(
                    {static_cast<int64>(input.OriginX) + x, static_cast<int64>(input.OriginZ) + z},
                    first.CellsPerSide,
                    address) != TerrainTileStatus::Success)
            {
                return false;
            }
            bool hasOwner = false;
            for (usize i = 0; i < input.Tiles.GetSize(); ++i)
            {
                if (IsSamePage(input.Tiles[i].GetDescription().Address, address.Tile) == true)
                {
                    if (hasOwner == true)
                    {
                        return false;
                    }
                    used[i] = true;
                    hasOwner = true;
                }
            }
            if (hasOwner == false)
            {
                return false;
            }
            inoutPlan.Cells[Index({x, z}, input.Width)].Page = address.Tile;
        }
    }
    for (usize i = 0; i < input.Tiles.GetSize(); ++i)
    {
        const TerrainTile& tile = input.Tiles[i];
        const terrain::TerrainTileDescription page = tile.GetDescription();
        if (used[i] == false || tile.IsEmpty() == true || page.CellsPerSide != first.CellsPerSide)
        {
            return false;
        }
        for (usize j = 0; j < i; ++j)
        {
            const TerrainTileAddress other = input.Tiles[j].GetDescription().Address;
            const int64 dx = page.Address.X - other.X;
            const int64 dz = page.Address.Z - other.Z;
            if (dx >= -1 && dx <= 1 && dz >= -1 && dz <= 1 &&
                terrain::CheckTerrainTileSeam(tile, input.Tiles[j]) != TerrainTileStatus::Success)
            {
                return false;
            }
        }
    }
    return true;
}

GenerationStatus FillRooms(const BuildingInput& input, BuildingPlan& inoutPlan) noexcept
{
    foundation::math::RandomKey key;
    if (foundation::math::TryMakeRandomKey(input.Seed, ROOM_DOMAIN, key) != foundation::math::MathStatus::Success)
    {
        return GenerationStatus::InvalidInput;
    }
    for (const PlanArea& area : input.Context)
    {
        if (Fits(input, area) == false)
        {
            return GenerationStatus::InvalidInput;
        }
    }
    for (const RoomEnvelope& room : input.Rooms)
    {
        if (room.Room == 0 || room.Module == 0 || Fits(input, room.Area) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        const uint32 choice = foundation::math::SampleUInt32(key, {input.Building, room.Room, 0});
        const uint16 module = room.Alternative != 0 && choice % 2 != 0 ? room.Alternative : room.Module;
        for (uint16 z = room.Area.Start.Z; z < room.Area.Start.Z + room.Area.Depth; ++z)
        {
            for (uint16 x = room.Area.Start.X; x < room.Area.Start.X + room.Area.Width; ++x)
            {
                PlanCell& cell = inoutPlan.Cells[Index({x, z}, input.Width)];
                if (cell.Room != 0)
                {
                    return Reject(inoutPlan,
                                  PlanFailure::Occupancy,
                                  {x, z},
                                  { .Subject = room.Room, .Related = cell.Room });
                }
                cell.Room = room.Room;
                cell.Module = module;
            }
        }
    }
    for (uint16 layer = 0; layer < 2; ++layer)
    {
        const foundation::BorrowedView<const PlanArea> areas = layer == 0 ? input.Exclusions : input.Obstacles;
        for (const PlanArea& area : areas)
        {
            if (Fits(input, area) == false)
            {
                return GenerationStatus::InvalidInput;
            }
            for (uint16 z = area.Start.Z; z < area.Start.Z + area.Depth; ++z)
            {
                for (uint16 x = area.Start.X; x < area.Start.X + area.Width; ++x)
                {
                    PlanCell& cell = inoutPlan.Cells[Index({x, z}, input.Width)];
                    if (layer == 0 && cell.Room != 0)
                    {
                        return Reject(inoutPlan, PlanFailure::Occupancy, {x, z}, { .Subject = cell.Room });
                    }
                    cell.IsBlocked = true;
                }
            }
        }
    }
    return GenerationStatus::Success;
}

GenerationStatus CheckDoors(const BuildingInput& input, BuildingPlan& inoutPlan) noexcept
{
    bool hasPending = false;
    bool hasActionDoor = input.Action.Id == 0;
    for (usize i = 0; i < input.Doors.GetSize(); ++i)
    {
        const PlanDoor& door = input.Doors[i];
        const PlanArea area = door.Clearance;
        if (door.Id == 0 || IsNeighbor(door.From, door.To) == false || Fits(input, area) == false ||
            Contains(area, door.From) == false || Contains(area, door.To) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (input.Doors[j].Id == door.Id)
            {
                return GenerationStatus::InvalidInput;
            }
        }
        if (door.Id == input.Action.Door)
        {
            hasActionDoor = true;
        }
        PlanCell& from = inoutPlan.Cells[Index(door.From, input.Width)];
        PlanCell& to = inoutPlan.Cells[Index(door.To, input.Width)];
        uint16& edge = door.From.X != door.To.X ? (door.From.X < door.To.X ? from.East : to.East)
                                                : (door.From.Z < door.To.Z ? from.South : to.South);
        if (edge != 0)
        {
            return GenerationStatus::InvalidInput;
        }
        edge = door.Id;
        Clearance& check = inoutPlan.Checks[i];
        check = door.HasEvidence == true ? Clearance::Clear : Clearance::Pending;
        hasPending = hasPending == true || door.HasEvidence == false;
        for (uint16 z = area.Start.Z; z < area.Start.Z + area.Depth; ++z)
        {
            for (uint16 x = area.Start.X; x < area.Start.X + area.Width; ++x)
            {
                PlanCell& cell = inoutPlan.Cells[Index({x, z}, input.Width)];
                cell.IsReserved = true;
                if (check == Clearance::Clear && (cell.IsBlocked == true || cell.Room == 0 || from.Room == to.Room ||
                                                  (cell.Room != from.Room && cell.Room != to.Room)))
                {
                    check = Clearance::Blocked;
                    if (inoutPlan.Failure == PlanFailure::None)
                    {
                        Reject(inoutPlan, PlanFailure::Door, {x, z}, { .Subject = door.Id, .Related = cell.Room });
                    }
                }
            }
        }
    }
    if (inoutPlan.Failure != PlanFailure::None)
    {
        return GenerationStatus::ConstraintFailed;
    }
    if (hasPending == true)
    {
        return GenerationStatus::NotReady;
    }
    if (hasActionDoor == false)
    {
        return GenerationStatus::InvalidInput;
    }
    for (const RoomRelation& relation : input.Relations)
    {
        bool hasOpening = false;
        for (const PlanDoor& door : input.Doors)
        {
            const uint16 a = inoutPlan.Find(door.From)->Room;
            const uint16 b = inoutPlan.Find(door.To)->Room;
            if ((relation.First == a && relation.Second == b) || (relation.Second == a && relation.First == b))
            {
                hasOpening = true;
                break;
            }
        }
        if (hasOpening != relation.IsRequired)
        {
            return Reject(inoutPlan,
                          PlanFailure::Adjacency,
                          {},
                          { .Subject = relation.First, .Related = relation.Second });
        }
    }
    return GenerationStatus::Success;
}

bool CanStep(const BuildingPlan& plan, PlanPoint a, PlanPoint b, uint16 locked) noexcept
{
    const PlanCell* nextOrNull = plan.Find(b);
    if (nextOrNull == nullptr || nextOrNull->Room == 0 || nextOrNull->IsBlocked == true || IsNeighbor(a, b) == false)
    {
        return false;
    }
    const PlanCell& cell = *plan.Find(a);
    const uint16 door =
        a.X != b.X ? (a.X < b.X ? cell.East : nextOrNull->East) : (a.Z < b.Z ? cell.South : nextOrNull->South);
    return cell.Room == nextOrNull->Room || (door != 0 && door != locked);
}

GenerationStatus CheckRoute(const BuildingInput& input, BuildingPlan& inoutPlan) noexcept
{
    const RouteAction& action = input.Action;
    const PlanCell* startOrNull = inoutPlan.Find(input.Start);
    const PlanCell* actionOrNull = inoutPlan.Find(action.At);
    if (startOrNull == nullptr || inoutPlan.Find(input.Goal) == nullptr || (action.Id != 0 && actionOrNull == nullptr))
    {
        return GenerationStatus::InvalidInput;
    }
    if (startOrNull->Room == 0 || startOrNull->IsBlocked == true)
    {
        return Reject(inoutPlan, PlanFailure::Route, input.Start);
    }
    // One monotone action doubles the search space. Predecessors reconstruct only the admitted walk.
    const usize count = inoutPlan.Cells.GetSize();
    StaticArray<usize, MAX_STATES> previous{};
    StaticArray<usize, MAX_STATES> queue{};
    usize tail = 0;
    const auto enqueue = [&](PlanPoint point, bool isOpen, usize parent) noexcept {
        const usize state = Index(point, input.Width) + (isOpen == true ? count : 0);
        if (previous[state] == 0)
        {
            previous[state] = parent + 1;
            queue[tail++] = state;
        }
    };
    const bool isUnconditional = action.Id == 0;
    enqueue(input.Start, isUnconditional, MAX_STATES);
    bool hasOpened = isUnconditional;
    const bool hasSketch = input.Sketch.IsEmpty() == false;
    if (hasSketch == true && (input.Sketch[0] != input.Start || input.Sketch[input.Sketch.GetSize() - 1] != input.Goal))
    {
        return Reject(inoutPlan, PlanFailure::Route, input.Start);
    }
    for (usize head = 0; head < tail; ++head)
    {
        if (inoutPlan.Expanded >= input.SearchBudget)
        {
            return GenerationStatus::SearchExhausted;
        }
        ++inoutPlan.Expanded;
        usize state = queue[head];
        const usize index = state % count;
        const PlanPoint point{static_cast<uint16>(index % input.Width), static_cast<uint16>(index / input.Width)};
        const bool isOpen = state >= count;
        if (point == input.Goal && isOpen == true)
        {
            while (hasSketch == false && state != MAX_STATES)
            {
                inoutPlan.Cells[state % count].IsRoute = true;
                state = previous[state] - 1;
            }
            return GenerationStatus::Success;
        }
        if (isOpen == false && point == action.At && action.CanUnlock == true)
        {
            enqueue(point, true, state);
            hasOpened = true;
        }
        const StaticArray<PlanPoint, DIRECTIONS> neighbors{{{static_cast<uint16>(point.X + 1), point.Z},
                                                            {point.X, static_cast<uint16>(point.Z + 1)},
                                                            {static_cast<uint16>(point.X - 1), point.Z},
                                                            {point.X, static_cast<uint16>(point.Z - 1)}}};
        for (const PlanPoint next : neighbors)
        {
            if (CanStep(inoutPlan, point, next, isOpen == true ? 0 : action.Door) == true)
            {
                enqueue(next, isOpen, state);
            }
        }
    }
    if (hasOpened == false)
    {
        return Reject(inoutPlan,
                      PlanFailure::Action,
                      action.At,
                      {
                          .Subject = action.Id,
                          .Related = actionOrNull->Room,
                      });
    }
    return Reject(inoutPlan, PlanFailure::Route, input.Goal);
}

GenerationStatus Solve(const BuildingInput& input, GenerationCacheStore& inoutCache, BuildingPlan& inoutPlan) noexcept
{
    if (input.Building == 0 || input.Width == 0 || input.Depth == 0 || input.Rooms.IsEmpty() == true ||
        input.Tiles.IsValid() == false || input.Rooms.IsValid() == false || input.Exclusions.IsValid() == false ||
        input.Obstacles.IsValid() == false || input.Context.IsValid() == false || input.Doors.IsValid() == false ||
        input.Relations.IsValid() == false || input.Sketch.IsValid() == false)
    {
        return GenerationStatus::InvalidInput;
    }
    if (input.Width > MAX_BUILDING_AXIS || input.Depth > MAX_BUILDING_AXIS ||
        input.Rooms.GetSize() > MAX_BUILDING_RULES || input.Doors.GetSize() > MAX_BUILDING_RULES ||
        input.Exclusions.GetSize() > MAX_BUILDING_RULES || input.Obstacles.GetSize() > MAX_BUILDING_RULES ||
        input.Context.GetSize() > MAX_BUILDING_RULES || input.Relations.GetSize() > MAX_BUILDING_RULES ||
        input.Sketch.GetSize() > MAX_BUILDING_CELLS)
    {
        return GenerationStatus::CapacityExceeded;
    }
    inoutPlan.Width = input.Width;
    if (inoutPlan.Cells.TryResize(static_cast<usize>(input.Width) * input.Depth) == false ||
        inoutPlan.Checks.TryResize(input.Doors.GetSize()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    if (TryMapPages(input, inoutPlan) == false)
    {
        return Reject(inoutPlan, PlanFailure::Terrain, {});
    }
    GenerationStatus status = FillRooms(input, inoutPlan);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    for (const PlanPoint point : input.Sketch)
    {
        if (inoutPlan.Find(point) == nullptr)
        {
            return Reject(inoutPlan, PlanFailure::Route, point);
        }
        inoutPlan.Cells[Index(point, input.Width)].IsRoute = true;
    }
    status = CheckDoors(input, inoutPlan);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    status = CheckRoute(input, inoutPlan);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    if (input.Sketch.IsEmpty() == false)
    {
        bool isOpen = input.Action.Id == 0;
        PlanPoint previous = input.Start;
        for (usize i = 0; i < input.Sketch.GetSize(); ++i)
        {
            const PlanPoint point = input.Sketch[i];
            if (i != 0 && CanStep(inoutPlan, previous, point, isOpen == true ? 0 : input.Action.Door) == false)
            {
                return Reject(inoutPlan, PlanFailure::Route, point);
            }
            if (point == input.Action.At && input.Action.CanUnlock == true)
            {
                isOpen = true;
            }
            previous = point;
        }
        if (isOpen == false)
        {
            return Reject(inoutPlan,
                          PlanFailure::Action,
                          input.Action.At,
                          { .Subject = input.Action.Id, .Related = inoutPlan.Find(input.Action.At)->Room });
        }
    }
    return internal::TrySplitFacade(input, inoutCache, inoutPlan);
}
} // namespace

const PlanCell* BuildingPlan::Find(PlanPoint point) const noexcept
{
    const usize index = Index(point, Width);
    return point.X < Width && index < Cells.GetSize() ? &Cells[index] : nullptr;
}

GenerationStatus
TryPlanBuilding(const BuildingInput& input, GenerationCacheStore& inoutCache, BuildingPlan& outPlan) noexcept
{
    outPlan = {};
    outPlan.Status = Solve(input, inoutCache, outPlan);
    return outPlan.Status;
}
} // namespace ludus::content::procedural
