#include "internal/region_route.h"

#include <ludus/foundation/containers/borrowed_view.hpp>

namespace ludus::content::procedural::internal
{
namespace
{
using foundation::BorrowedView;
using foundation::int64;
using foundation::StaticArray;

constexpr usize PHASES = 2;
// East, south, west and north. The order breaks ties between equally cheap roads.
constexpr StaticArray<int32, RouteField::DIRECTIONS> STEP_X{{1, 0, -1, 0}};
constexpr StaticArray<int32, RouteField::DIRECTIONS> STEP_Z{{0, 1, 0, -1}};

struct QueueEntry final
{
    RegionRouteKey Key = 0;
    usize State = 0;
};

[[nodiscard]] bool IsBefore(const QueueEntry& left, const QueueEntry& right) noexcept
{
    return left.Key < right.Key || (left.Key == right.Key && left.State < right.State);
}

/// A binary heap ordered by key, then state.
class StateQueue final
{
public:
    [[nodiscard]] bool TryPush(QueueEntry entry) noexcept
    {
        if (mEntries.TryAdd(entry) == false)
        {
            return false;
        }
        usize child = mEntries.GetSize() - 1;
        while (child != 0)
        {
            const usize parent = (child - 1) / 2;
            if (IsBefore(mEntries[child], mEntries[parent]) == false)
            {
                break;
            }
            swapEntries(child, parent);
            child = parent;
        }
        return true;
    }

    [[nodiscard]] bool TryPop(QueueEntry& outEntry) noexcept
    {
        if (mEntries.IsEmpty() == true)
        {
            return false;
        }
        outEntry = mEntries[0];
        mEntries[0] = mEntries.GetLast();
        mEntries.RemoveLast();
        usize parent = 0;
        while (true)
        {
            usize first = parent;
            for (usize child = 2 * parent + 1; child <= 2 * parent + 2 && child < mEntries.GetSize(); ++child)
            {
                if (IsBefore(mEntries[child], mEntries[first]) == true)
                {
                    first = child;
                }
            }
            if (first == parent)
            {
                return true;
            }
            swapEntries(first, parent);
            parent = first;
        }
    }

private:
    void swapEntries(usize first, usize second) noexcept
    {
        const QueueEntry entry = mEntries[first];
        mEntries[first] = mEntries[second];
        mEntries[second] = entry;
    }

    foundation::Array<QueueEntry> mEntries;
};

[[nodiscard]] PlanPoint ReadPoint(GenerationByteReader& inoutReader) noexcept
{
    const uint16 x = inoutReader.ReadUInt16();
    return {x, inoutReader.ReadUInt16()};
}

void WritePoint(PlanPoint point, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt16(point.X);
    inoutWriter.WriteUInt16(point.Z);
}

[[nodiscard]] bool TryReadEnds(GenerationByteReader& inoutReader,
                               uint16 edge,
                               StaticArray<PlanPoint, MAX_REGION_INTERFACES>& outPoints,
                               usize& outCount) noexcept
{
    outCount = inoutReader.ReadUInt8();
    if (outCount == 0 || outCount > MAX_REGION_INTERFACES)
    {
        return false;
    }
    for (usize i = 0; i < outCount; ++i)
    {
        outPoints[i] = ReadPoint(inoutReader);
        if (outPoints[i].X >= edge || outPoints[i].Z >= edge)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] GenerationStatus Finish(const GenerationByteWriter& writer) noexcept
{
    return writer.HasFailed() == true ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
}

/// The costs a survey reports.
struct Survey final
{
    usize EntryCount = 0;
    usize ExitCount = 0;
    StaticArray<uint32, MAX_REGION_INTERFACES * MAX_REGION_INTERFACES> Costs{};
    uint16 StopId = 0;
    PlanPoint Unreached;

    [[nodiscard]] uint32 GetCost(usize entry, usize exit) const noexcept
    {
        return Costs[entry * MAX_REGION_INTERFACES + exit];
    }
};

[[nodiscard]] bool TryReadSurvey(BorrowedView<const uint8> product, Survey& outSurvey) noexcept
{
    GenerationByteReader reader(product);
    outSurvey.EntryCount = reader.ReadUInt8();
    outSurvey.ExitCount = reader.ReadUInt8();
    if (outSurvey.EntryCount == 0 || outSurvey.EntryCount > MAX_REGION_INTERFACES || outSurvey.ExitCount == 0 ||
        outSurvey.ExitCount > MAX_REGION_INTERFACES)
    {
        return false;
    }
    for (usize entry = 0; entry < outSurvey.EntryCount; ++entry)
    {
        for (usize exit = 0; exit < outSurvey.ExitCount; ++exit)
        {
            outSurvey.Costs[entry * MAX_REGION_INTERFACES + exit] = reader.ReadUInt32();
        }
    }
    outSurvey.StopId = reader.ReadUInt16();
    outSurvey.Unreached = ReadPoint(reader);
    (void)reader.ReadUInt32();
    return reader.IsAtEnd();
}

/// Cost of leaving the tile from one of its exits, or REGION_UNREACHABLE when the step is too steep.
[[nodiscard]] uint32 GetCrossingCost(const RouteTile& tile, PlanPoint exit) noexcept
{
    const usize row = static_cast<usize>(exit.Z) * (tile.Edge + usize{1});
    const int64 climb = static_cast<int64>(tile.Heights[row + tile.Edge]) - tile.Heights[row + tile.Edge - 1];
    const int64 height = climb < 0 ? -climb : climb;
    return height > tile.MaximumClimb ? REGION_UNREACHABLE
                                      : REGION_STEP_COST + static_cast<uint32>(height) * tile.ClimbCost;
}
} // namespace

GenerationStatus TryReadRouteTile(BorrowedView<const uint8> parameters, RouteTile& outTile) noexcept
{
    GenerationByteReader reader(parameters);
    outTile.Edge = reader.ReadUInt16();
    outTile.MaximumClimb = reader.ReadUInt16();
    outTile.ClimbCost = reader.ReadUInt16();
    outTile.SearchBudget = reader.ReadUInt32();
    outTile.IsLast = reader.ReadUInt8() != 0;
    outTile.StopId = reader.ReadUInt16();
    outTile.Stop = ReadPoint(reader);
    const uint16 edge = outTile.Edge;
    if (reader.HasFailed() == true || edge == 0 || edge > MAX_BUILDING_AXIS ||
        outTile.MaximumClimb > MAX_REGION_CLIMB || outTile.ClimbCost > MAX_REGION_CLIMB || outTile.Stop.X >= edge ||
        outTile.Stop.Z >= edge || TryReadEnds(reader, edge, outTile.Entries, outTile.EntryCount) == false ||
        TryReadEnds(reader, edge, outTile.Exits, outTile.ExitCount) == false)
    {
        return GenerationStatus::InvalidInput;
    }
    const usize samples = (edge + usize{1}) * (edge + usize{1});
    if (outTile.Closed.TryResize(static_cast<usize>(edge) * edge) == false ||
        outTile.Heights.TryResize(samples) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (uint8& isClosed : outTile.Closed)
    {
        isClosed = reader.ReadUInt8();
    }
    for (int32& height : outTile.Heights)
    {
        height = reader.ReadInt32();
    }
    return reader.IsAtEnd() == true ? GenerationStatus::Success : GenerationStatus::InvalidInput;
}

usize RouteField::getIndex(RouteState state) const noexcept
{
    const usize edge = mTiles[0].Edge;
    const usize cell = (state.Tile * edge + state.At.Z) * edge + state.At.X;
    return cell * PHASES + (state.HasStopped == true ? 1 : 0);
}

RouteState RouteField::getState(usize index) const noexcept
{
    const usize edge = mTiles[0].Edge;
    const usize cell = index / PHASES;
    return {static_cast<uint16>(cell / (edge * edge)),
            {static_cast<uint16>(cell % edge), static_cast<uint16>(cell / edge % edge)},
            index % PHASES != 0};
}

RouteState RouteField::Enter(uint16 tile, PlanPoint at) const noexcept
{
    return {tile, at, mTiles[tile].StopId == 0 || mTiles[tile].Stop == at};
}

RegionRouteKey RouteField::GetKey(RouteState state) const noexcept
{
    return mKeys[getIndex(state)];
}

bool RouteField::TryStep(RouteState from, usize direction, RouteState& outTo, RegionRouteKey& outKey) const noexcept
{
    const RouteTile& tile = mTiles[from.Tile];
    const usize edge = tile.Edge;
    if (tile.Closed[from.At.Z * edge + from.At.X] != 0)
    {
        return false;
    }
    if (direction == 0 && from.At.X + 1U == edge)
    {
        // Leave the tile once, eastward, at one of the authored interfaces and after its stop.
        if (from.HasStopped == false || from.Tile + usize{1} >= mTiles.GetSize())
        {
            return false;
        }
        for (usize ordinal = 0; ordinal < tile.ExitCount; ++ordinal)
        {
            if (tile.Exits[ordinal] == from.At)
            {
                const uint32 cost = GetCrossingCost(tile, from.At);
                const PlanPoint next{0, from.At.Z};
                const uint16 nextTile = static_cast<uint16>(from.Tile + 1);
                if (cost == REGION_UNREACHABLE || mTiles[nextTile].Closed[next.Z * edge] != 0)
                {
                    return false;
                }
                outTo = Enter(nextTile, next);
                outKey = (RegionRouteKey{cost} << REGION_KEY_SHIFT) + MakeRegionCrossingKey(from.Tile, ordinal);
                return true;
            }
        }
        return false;
    }
    const int32 x = from.At.X + STEP_X[direction];
    const int32 z = from.At.Z + STEP_Z[direction];
    if (x < 0 || z < 0 || static_cast<usize>(x) >= edge || static_cast<usize>(z) >= edge)
    {
        return false;
    }
    const PlanPoint next{static_cast<uint16>(x), static_cast<uint16>(z)};
    if (tile.Closed[next.Z * edge + next.X] != 0)
    {
        return false;
    }
    const int64 climb = static_cast<int64>(tile.Heights[next.Z * (edge + 1) + next.X]) -
                        tile.Heights[from.At.Z * (edge + 1) + from.At.X];
    const int64 height = climb < 0 ? -climb : climb;
    if (height > tile.MaximumClimb)
    {
        return false;
    }
    outTo = {from.Tile, next, from.HasStopped == true || next == tile.Stop};
    outKey = RegionRouteKey{REGION_STEP_COST + static_cast<uint32>(height) * tile.ClimbCost} << REGION_KEY_SHIFT;
    return true;
}

bool RouteField::tryStepBack(RouteState to, usize direction, bool hasStopped, RouteState& outFrom) const noexcept
{
    const int32 edge = mTiles[0].Edge;
    int32 x = to.At.X - STEP_X[direction];
    const int32 z = to.At.Z - STEP_Z[direction];
    uint16 tile = to.Tile;
    if (x < 0 && tile != 0)
    {
        --tile;
        x = edge - 1;
    }
    if (x < 0 || z < 0 || x >= edge || z >= edge)
    {
        return false;
    }
    outFrom = {tile, {static_cast<uint16>(x), static_cast<uint16>(z)}, hasStopped};
    // A road standing on its stop has always stopped.
    return hasStopped == true || (mTiles[tile].StopId != 0 && mTiles[tile].Stop != outFrom.At);
}

GenerationStatus RouteField::TrySolve(BorrowedView<const RouteTile> tiles,
                                      PlanPoint target,
                                      uint32 budget,
                                      uint32& inoutSettled) noexcept
{
    mTiles = tiles;
    const usize edge = tiles[0].Edge;
    mTarget = {static_cast<uint16>(tiles.GetSize() - 1), target, true};
    mKeys.Clear();
    if (mKeys.TryResize(tiles.GetSize() * edge * edge * PHASES, REGION_KEY_UNREACHABLE) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    if (tiles[mTarget.Tile].Closed[target.Z * edge + target.X] != 0)
    {
        return GenerationStatus::Success;
    }
    StateQueue queue;
    mKeys[getIndex(mTarget)] = 0;
    if (queue.TryPush({0, getIndex(mTarget)}) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    uint32 settled = 0;
    QueueEntry entry;
    while (queue.TryPop(entry) == true)
    {
        if (entry.Key != mKeys[entry.State])
        {
            continue;
        }
        if (settled == budget)
        {
            return GenerationStatus::SearchExhausted;
        }
        ++settled;
        ++inoutSettled;
        const RouteState to = getState(entry.State);
        for (usize direction = 0; direction < DIRECTIONS; ++direction)
        {
            for (usize phase = 0; phase < PHASES; ++phase)
            {
                RouteState from;
                RouteState reached;
                RegionRouteKey step = 0;
                if (tryStepBack(to, direction, phase != 0, from) == false ||
                    TryStep(from, direction, reached, step) == false || reached != to)
                {
                    continue;
                }
                const usize index = getIndex(from);
                const RegionRouteKey key = entry.Key + step;
                if (key < mKeys[index])
                {
                    mKeys[index] = key;
                    if (queue.TryPush({key, index}) == false)
                    {
                        return GenerationStatus::OutOfMemory;
                    }
                }
            }
        }
    }
    return GenerationStatus::Success;
}

bool RouteField::TryWalk(RouteState from, foundation::Array<RouteState>& outStates) const noexcept
{
    outStates.Clear();
    RouteState state = from;
    while (outStates.TryAdd(state) == true)
    {
        if (state == mTarget)
        {
            return true;
        }
        const RegionRouteKey remaining = GetKey(state);
        bool hasMoved = false;
        for (usize direction = 0; direction < DIRECTIONS && hasMoved == false; ++direction)
        {
            RouteState next;
            RegionRouteKey step = 0;
            if (TryStep(state, direction, next, step) == true && GetKey(next) != REGION_KEY_UNREACHABLE &&
                GetKey(next) + step == remaining)
            {
                state = next;
                hasMoved = true;
            }
        }
        LUDUS_ASSERT(hasMoved == true);
        if (hasMoved == false)
        {
            return false;
        }
    }
    return false;
}

GenerationStatus SurveyRegionTile(BorrowedView<const uint8> parameters, GenerationByteWriter& outProduct) noexcept
{
    RouteTile tile;
    GenerationStatus status = TryReadRouteTile(parameters, tile);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    StaticArray<uint32, MAX_REGION_INTERFACES * MAX_REGION_INTERFACES> costs;
    costs.Fill(REGION_UNREACHABLE);
    uint32 settled = 0;
    bool canLeaveStop = tile.StopId == 0;
    RouteField field;
    for (usize exit = 0; exit < tile.ExitCount; ++exit)
    {
        status = field.TrySolve({&tile, 1}, tile.Exits[exit], tile.SearchBudget - settled, settled);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        const uint32 crossing = tile.IsLast == true ? 0 : GetCrossingCost(tile, tile.Exits[exit]);
        if (crossing == REGION_UNREACHABLE)
        {
            continue;
        }
        canLeaveStop = canLeaveStop == true || field.GetKey({0, tile.Stop, true}) != REGION_KEY_UNREACHABLE;
        for (usize entry = 0; entry < tile.EntryCount; ++entry)
        {
            const RegionRouteKey key = field.GetKey(field.Enter(0, tile.Entries[entry]));
            if (key != REGION_KEY_UNREACHABLE)
            {
                costs[entry * MAX_REGION_INTERFACES + exit] = static_cast<uint32>(key >> REGION_KEY_SHIFT) + crossing;
            }
        }
    }
    outProduct.WriteUInt8(static_cast<uint8>(tile.EntryCount));
    outProduct.WriteUInt8(static_cast<uint8>(tile.ExitCount));
    for (usize entry = 0; entry < tile.EntryCount; ++entry)
    {
        for (usize exit = 0; exit < tile.ExitCount; ++exit)
        {
            outProduct.WriteUInt32(costs[entry * MAX_REGION_INTERFACES + exit]);
        }
    }
    // The anchor to name if no pair connects: the stop when the road can leave it but not reach it.
    const bool isStopUnreached = tile.StopId != 0 && canLeaveStop == true;
    outProduct.WriteUInt16(isStopUnreached == true ? tile.StopId : 0);
    WritePoint(isStopUnreached == true ? tile.Stop : tile.Exits[0], outProduct);
    outProduct.WriteUInt32(settled);
    return Finish(outProduct);
}

// Thanks to Isaac Karth and Adam M. Smith, "WaveFunctionCollapse is Constraint Solving in the Wild", FDG 2017,
// sections 2.2 and 4, https://doi.org/10.1145/3102071.3110566. They describe propagation, which prunes values that lead
// to dead ends from a variable's domain, and a greedy solver that must restart on a conflict. Here a boundary is a
// variable and its interfaces are the domain. Each tile reports exactly which pairs it can join, so the strip is solved
// without a tentative choice. Thanks also to Raoul Heese, "Quantum Wave Function Collapse for Procedural Content
// Generation", section 4.3, https://arxiv.org/abs/2312.13853, whose hybrid solver conditions each partition on the
// partitions already fixed. Ludus fixes the boundary first instead, so no tile is conditioned on another's content.
GenerationStatus AgreeOnRegionInterfaces(GenerationInputProducts surveys, GenerationByteWriter& outProduct) noexcept
{
    const usize count = surveys.GetSize();
    if (count == 0 || count > MAX_REGION_TILES)
    {
        return GenerationStatus::InvalidInput;
    }
    foundation::Array<Survey> tiles;
    if (tiles.TryResize(count) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize t = 0; t < count; ++t)
    {
        if (TryReadSurvey(surveys[t], tiles[t]) == false || (t != 0 && tiles[t - 1].ExitCount != tiles[t].EntryCount))
        {
            return GenerationStatus::InvalidInput;
        }
    }
    // Best key from each entry to the goal, solved from the last tile to the first.
    using Keys = StaticArray<RegionRouteKey, MAX_REGION_INTERFACES>;
    StaticArray<Keys, MAX_REGION_TILES> best{};
    StaticArray<StaticArray<uint8, MAX_REGION_INTERFACES>, MAX_REGION_TILES> choice{};
    for (usize t = count; t-- != 0;)
    {
        best[t].Fill(REGION_KEY_UNREACHABLE);
        for (usize entry = 0; entry < tiles[t].EntryCount; ++entry)
        {
            for (usize exit = 0; exit < tiles[t].ExitCount; ++exit)
            {
                const uint32 cost = tiles[t].GetCost(entry, exit);
                const RegionRouteKey rest = t + 1 == count ? 0 : best[t + 1][exit];
                if (cost == REGION_UNREACHABLE || rest == REGION_KEY_UNREACHABLE)
                {
                    continue;
                }
                const RegionRouteKey crossing = t + 1 == count ? 0 : MakeRegionCrossingKey(t, exit);
                const RegionRouteKey key = (RegionRouteKey{cost} << REGION_KEY_SHIFT) + crossing + rest;
                if (key < best[t][entry])
                {
                    best[t][entry] = key;
                    choice[t][entry] = static_cast<uint8>(exit);
                }
            }
        }
    }
    // Follow what is usable from the west to name the first tile or boundary that cannot continue.
    RegionAgreement result;
    uint8 reached = 1;
    for (usize t = 0; t < count && result.Failure == RegionFailure::None; ++t)
    {
        uint8 usable = 0;
        uint8 next = 0;
        for (usize entry = 0; entry < tiles[t].EntryCount; ++entry)
        {
            for (usize exit = 0; exit < tiles[t].ExitCount; ++exit)
            {
                if (tiles[t].GetCost(entry, exit) != REGION_UNREACHABLE)
                {
                    usable = static_cast<uint8>(usable | (1U << entry));
                    if (((reached >> entry) & 1U) != 0)
                    {
                        next = static_cast<uint8>(next | (1U << exit));
                    }
                }
            }
        }
        if (t != 0)
        {
            for (uint8 difference = static_cast<uint8>(reached ^ usable); difference != 0;
                 difference = static_cast<uint8>(difference & (difference - 1U)))
            {
                ++result.Rejected;
            }
        }
        if (next == 0)
        {
            const bool isCorridor = usable == 0;
            result.Failure = isCorridor == true ? RegionFailure::Corridor : RegionFailure::Boundary;
            result.Location = static_cast<uint16>(isCorridor == true ? t : t - 1);
            result.Conflict = tiles[t].Unreached;
            result.StopId = tiles[t].StopId;
            result.West = isCorridor == true ? 0 : reached;
            result.East = usable;
        }
        reached = next;
    }
    outProduct.WriteUInt8(static_cast<uint8>(result.Failure));
    outProduct.WriteUInt16(result.Location);
    WritePoint(result.Conflict, outProduct);
    outProduct.WriteUInt16(result.StopId);
    outProduct.WriteUInt8(result.West);
    outProduct.WriteUInt8(result.East);
    const bool isSolved = result.Failure == RegionFailure::None;
    outProduct.WriteUInt32(isSolved == true ? static_cast<uint32>(best[0][0] >> REGION_KEY_SHIFT) : 0);
    outProduct.WriteUInt32(result.Rejected);
    outProduct.WriteUInt8(static_cast<uint8>(count));
    usize entry = 0;
    for (usize t = 0; t < count; ++t)
    {
        entry = isSolved == true ? choice[t][entry] : 0;
        outProduct.WriteUInt8(static_cast<uint8>(entry));
    }
    return Finish(outProduct);
}

bool TryReadRegionAgreement(BorrowedView<const uint8> product, RegionAgreement& outAgreement) noexcept
{
    GenerationByteReader reader(product);
    const uint8 failure = reader.ReadUInt8();
    if (failure > static_cast<uint8>(RegionFailure::Boundary) || failure == static_cast<uint8>(RegionFailure::Terrain))
    {
        return false;
    }
    outAgreement.Failure = static_cast<RegionFailure>(failure);
    outAgreement.Location = reader.ReadUInt16();
    outAgreement.Conflict = ReadPoint(reader);
    outAgreement.StopId = reader.ReadUInt16();
    outAgreement.West = reader.ReadUInt8();
    outAgreement.East = reader.ReadUInt8();
    outAgreement.Cost = reader.ReadUInt32();
    outAgreement.Rejected = reader.ReadUInt32();
    outAgreement.TileCount = reader.ReadUInt8();
    if (outAgreement.TileCount == 0 || outAgreement.TileCount > MAX_REGION_TILES)
    {
        return false;
    }
    for (usize i = 0; i < outAgreement.TileCount; ++i)
    {
        outAgreement.Ordinals[i] = reader.ReadUInt8();
        if (outAgreement.Ordinals[i] >= MAX_REGION_INTERFACES)
        {
            return false;
        }
    }
    return reader.IsAtEnd();
}

// Projecting one tile's ends out of the agreement keeps its route cached when only other boundaries change.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): parameters, then inputs in stage order.
GenerationStatus SelectRegionPorts(BorrowedView<const uint8> parameters,
                                   BorrowedView<const uint8> agreement,
                                   GenerationByteWriter& outProduct) noexcept
{
    GenerationByteReader reader(parameters);
    const uint16 tile = reader.ReadUInt16();
    RegionAgreement choices;
    if (reader.IsAtEnd() == false || TryReadRegionAgreement(agreement, choices) == false ||
        choices.Failure != RegionFailure::None || tile >= choices.TileCount)
    {
        return GenerationStatus::InvalidInput;
    }
    outProduct.WriteUInt8(tile == 0 ? 0 : choices.Ordinals[tile - usize{1}]);
    outProduct.WriteUInt8(choices.Ordinals[tile]);
    return Finish(outProduct);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): parameters, then inputs in stage order.
GenerationStatus RouteRegionTile(BorrowedView<const uint8> parameters,
                                 BorrowedView<const uint8> ports,
                                 GenerationByteWriter& outProduct) noexcept
{
    RouteTile tile;
    GenerationStatus status = TryReadRouteTile(parameters, tile);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    GenerationByteReader reader(ports);
    const usize entry = reader.ReadUInt8();
    const usize exit = reader.ReadUInt8();
    if (reader.IsAtEnd() == false || entry >= tile.EntryCount || exit >= tile.ExitCount)
    {
        return GenerationStatus::InvalidInput;
    }
    uint32 settled = 0;
    RouteField field;
    status = field.TrySolve({&tile, 1}, tile.Exits[exit], tile.SearchBudget, settled);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const RouteState start = field.Enter(0, tile.Entries[entry]);
    if (field.GetKey(start) == REGION_KEY_UNREACHABLE)
    {
        return GenerationStatus::InvalidInput;
    }
    foundation::Array<RouteState> states;
    if (field.TryWalk(start, states) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    outProduct.WriteUInt16(static_cast<uint16>(states.GetSize()));
    for (const RouteState& state : states)
    {
        WritePoint(state.At, outProduct);
    }
    outProduct.WriteUInt32(settled);
    return Finish(outProduct);
}

uint32 ReadSettledStates(BorrowedView<const uint8> product) noexcept
{
    if (product.GetSize() < sizeof(uint32))
    {
        return 0;
    }
    GenerationByteReader reader({product.GetDataOrNull() + product.GetSize() - sizeof(uint32), sizeof(uint32)});
    return reader.ReadUInt32();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): parameters, then inputs in stage order, then the product.
bool IsRegionRouteValid(BorrowedView<const uint8> parameters,
                        BorrowedView<const uint8> ports,
                        BorrowedView<const uint8> product) noexcept
{
    RouteTile tile;
    if (TryReadRouteTile(parameters, tile) != GenerationStatus::Success)
    {
        return false;
    }
    GenerationByteReader portReader(ports);
    const usize entry = portReader.ReadUInt8();
    const usize exit = portReader.ReadUInt8();
    GenerationByteReader reader(product);
    const uint16 count = reader.ReadUInt16();
    if (portReader.IsAtEnd() == false || entry >= tile.EntryCount || exit >= tile.ExitCount || count == 0)
    {
        return false;
    }
    PlanPoint previous = tile.Entries[entry];
    bool hasStopped = tile.StopId == 0;
    for (uint16 i = 0; i < count; ++i)
    {
        const PlanPoint point = ReadPoint(reader);
        const int32 x = static_cast<int32>(point.X) - previous.X;
        const int32 z = static_cast<int32>(point.Z) - previous.Z;
        if (reader.HasFailed() == true || point.X >= tile.Edge || point.Z >= tile.Edge ||
            tile.Closed[static_cast<usize>(point.Z) * tile.Edge + point.X] != 0 || x * x + z * z != (i == 0 ? 0 : 1))
        {
            return false;
        }
        hasStopped = hasStopped == true || point == tile.Stop;
        previous = point;
    }
    (void)reader.ReadUInt32();
    return reader.IsAtEnd() == true && hasStopped == true && previous == tile.Exits[exit];
}

bool IsRegionSurveyValid(BorrowedView<const uint8> parameters, BorrowedView<const uint8> product) noexcept
{
    RouteTile tile;
    Survey survey;
    return TryReadRouteTile(parameters, tile) == GenerationStatus::Success && TryReadSurvey(product, survey) == true &&
           survey.EntryCount == tile.EntryCount && survey.ExitCount == tile.ExitCount;
}
} // namespace ludus::content::procedural::internal
