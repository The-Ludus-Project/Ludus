#include "internal/habitat_movement.h"

#include "internal/habitat_regions.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::BorrowedView;

/// Resolution of the reluctance: steps in one multiple of the distance.
constexpr uint64 RELUCTANCE_STEPS = 256;
constexpr float64 MILLIMETRES_PER_METRE = 1000.0;

/// A node waiting in the route search, ordered by cost and then node.
struct QueueEntry final
{
    uint64 Cost = 0;
    uint32 Node = 0;
};

[[nodiscard]] bool IsBefore(const QueueEntry& left, const QueueEntry& right) noexcept
{
    return left.Cost != right.Cost ? left.Cost < right.Cost : left.Node < right.Node;
}

/// Binary min-heap over QueueEntry.
class RouteQueue final
{
public:
    [[nodiscard]] bool IsEmpty() const noexcept
    {
        return mEntries.IsEmpty();
    }

    [[nodiscard]] bool TryPush(const QueueEntry& entry) noexcept
    {
        if (mEntries.TryAdd(entry) == false)
        {
            return false;
        }
        usize index = mEntries.GetSize() - 1;
        while (index > 0)
        {
            const usize parent = (index - 1) / 2;
            if (IsBefore(mEntries[index], mEntries[parent]) == false)
            {
                break;
            }
            swapEntries(index, parent);
            index = parent;
        }
        return true;
    }

    [[nodiscard]] QueueEntry Pop() noexcept
    {
        const QueueEntry result = mEntries[0];
        mEntries[0] = mEntries.GetLast();
        mEntries.RemoveLast();
        usize index = 0;
        while (true)
        {
            usize least = index;
            for (usize child = 2 * index + 1; child <= 2 * index + 2 && child < mEntries.GetSize(); ++child)
            {
                least = IsBefore(mEntries[child], mEntries[least]) == true ? child : least;
            }
            if (least == index)
            {
                return result;
            }
            swapEntries(index, least);
            index = least;
        }
    }

private:
    void swapEntries(usize left, usize right) noexcept
    {
        const QueueEntry saved = mEntries[left];
        mEntries[left] = mEntries[right];
        mEntries[right] = saved;
    }

    Array<QueueEntry> mEntries;
};

/// Twice the signed area of a triangle: which side of the line from a to b the point lies on.
[[nodiscard]] float64 GetSide(const HabitatPoint& a, const HabitatPoint& b, const HabitatPoint& point) noexcept
{
    return (b.XMetres - a.XMetres) * (point.ZMetres - a.ZMetres) -
           (b.ZMetres - a.ZMetres) * (point.XMetres - a.XMetres);
}

/// Whether a point on the line through a and b lies between them.
[[nodiscard]] bool IsBetween(const HabitatPoint& a, const HabitatPoint& b, const HabitatPoint& point) noexcept
{
    return point.XMetres >= math::Min(a.XMetres, b.XMetres) && point.XMetres <= math::Max(a.XMetres, b.XMetres) &&
           point.ZMetres >= math::Min(a.ZMetres, b.ZMetres) && point.ZMetres <= math::Max(a.ZMetres, b.ZMetres);
}

/// Whether two closed segments share a point. Touching counts, so a barrier through a node closes the node's edges.
[[nodiscard]] bool
DoSegmentsTouch(const HabitatPoint& a, const HabitatPoint& b, const HabitatPoint& c, const HabitatPoint& d) noexcept
{
    const float64 sideA = GetSide(c, d, a);
    const float64 sideB = GetSide(c, d, b);
    const float64 sideC = GetSide(a, b, c);
    const float64 sideD = GetSide(a, b, d);
    if (((sideA > 0 && sideB < 0) || (sideA < 0 && sideB > 0)) &&
        ((sideC > 0 && sideD < 0) || (sideC < 0 && sideD > 0)))
    {
        return true;
    }
    return (sideA == 0 && IsBetween(c, d, a) == true) || (sideB == 0 && IsBetween(c, d, b) == true) ||
           (sideC == 0 && IsBetween(a, b, c) == true) || (sideD == 0 && IsBetween(a, b, d) == true);
}

/// Clamps a floating index before it is converted, so a barrier far outside the terrain stays valid.
[[nodiscard]] int64 ClampIndex(float64 index, int64 count) noexcept
{
    return static_cast<int64>(math::Clamp(index, 0.0, static_cast<float64>(count - 1)));
}
} // namespace

bool HabitatMovementGraph::TryBuild(const Array<float32>& edgeGrades, const Array<uint8>& wetEdges) noexcept
{
    const usize nodeCount = mLattice.GetNodeCount();
    if (mOpenEdges.TryResize(nodeCount) == false || mBarrierEdges.TryResize(nodeCount) == false)
    {
        return false;
    }
    const float64 spacingX = mLattice.SampleSpacingXMetres * static_cast<float64>(mLattice.Stride);
    const float64 spacingZ = mLattice.SampleSpacingZMetres * static_cast<float64>(mLattice.Stride);
    for (usize edge = 0; edge < HABITAT_FORWARD_EDGE_COUNT; ++edge)
    {
        const float64 x = static_cast<float64>(HABITAT_FORWARD_STEPS[edge].X) * spacingX;
        const float64 z = static_cast<float64>(HABITAT_FORWARD_STEPS[edge].Z) * spacingZ;
        const float64 millimetres = math::Floor(math::Sqrt(x * x + z * z) * MILLIMETRES_PER_METRE + 0.5);
        mLengthMillimetres[edge] = math::Max(static_cast<uint64>(millimetres), uint64{1});
    }
    mReluctanceSteps =
        static_cast<uint64>(math::Floor(mSpecies.Movement.Reluctance * static_cast<float64>(RELUCTANCE_STEPS) + 0.5));
    const float64 radians = math::DegreesToRadians(mSpecies.Movement.MaximumSlopeDegrees);
    const float64 maximumGrade = math::Sin(radians) / math::Cos(radians);
    for (uint32 node = 0; node < nodeCount; ++node)
    {
        for (usize edge = 0; edge < HABITAT_FORWARD_EDGE_COUNT; ++edge)
        {
            const float64 grade = static_cast<float64>(edgeGrades[node * HABITAT_FORWARD_EDGE_COUNT + edge]);
            const bool isWet = ((static_cast<uint32>(wetEdges[node]) >> edge) & 1U) != 0;
            const uint32 neighbour = getNeighbour(node, edge);
            if (grade < 0 || grade > maximumGrade || neighbour == node ||
                (isWet == true && mSpecies.Movement.CanCrossWater == false))
            {
                continue;
            }
            mOpenEdges[node] = static_cast<uint8>(mOpenEdges[node] | (1U << edge));
            mOpenEdges[neighbour] =
                static_cast<uint8>(mOpenEdges[neighbour] | (1U << (edge + HABITAT_FORWARD_EDGE_COUNT)));
        }
    }
    for (const HabitatBarrier& barrier : mBarriers)
    {
        if (IsHabitatSpeciesListed(barrier.Species, mSpecies.Id.GetView()) == false)
        {
            continue;
        }
        for (usize i = 1; i < barrier.Points.GetSize(); ++i)
        {
            blockSegment(barrier.Points[i - 1], barrier.Points[i]);
        }
    }
    return true;
}

bool HabitatMovementGraph::TryLabelComponents(HabitatBarrierMode mode, Array<uint32>& outLabels) const noexcept
{
    const uint32 nodeCount = static_cast<uint32>(mLattice.GetNodeCount());
    Array<uint32> labels;
    Array<uint32> pending;
    if (labels.TryResize(nodeCount, nodeCount) == false)
    {
        return false;
    }
    for (uint32 first = 0; first < nodeCount; ++first)
    {
        if (labels[first] != nodeCount)
        {
            continue;
        }
        labels[first] = first;
        if (pending.TryAdd(first) == false)
        {
            return false;
        }
        while (pending.IsEmpty() == false)
        {
            const uint32 node = pending.GetLast();
            pending.RemoveLast();
            for (usize edge = 0; edge < HABITAT_EDGE_COUNT; ++edge)
            {
                if (isOpen(node, edge, mode) == false)
                {
                    continue;
                }
                const uint32 neighbour = getNeighbour(node, edge);
                if (labels[neighbour] == nodeCount)
                {
                    labels[neighbour] = first;
                    if (pending.TryAdd(neighbour) == false)
                    {
                        return false;
                    }
                }
            }
        }
    }
    outLabels.Swap(labels);
    return true;
}

bool HabitatMovementGraph::TryComputeCosts(BorrowedView<const uint32> destinations,
                                           BorrowedView<const HabitatScore> scores,
                                           HabitatBarrierMode mode,
                                           Array<uint64>& outCosts) const noexcept
{
    Array<uint64> costs;
    RouteQueue queue;
    if (costs.TryResize(mLattice.GetNodeCount(), HABITAT_UNREACHABLE) == false)
    {
        return false;
    }
    for (const uint32 destination : destinations)
    {
        costs[destination] = 0;
        if (queue.TryPush({ .Cost = 0, .Node = destination }) == false)
        {
            return false;
        }
    }
    while (queue.IsEmpty() == false)
    {
        const QueueEntry entry = queue.Pop();
        if (entry.Cost != costs[entry.Node])
        {
            continue;
        }
        for (usize edge = 0; edge < HABITAT_EDGE_COUNT; ++edge)
        {
            if (isOpen(entry.Node, edge, mode) == false)
            {
                continue;
            }
            const uint32 neighbour = getNeighbour(entry.Node, edge);
            const uint64 cost = entry.Cost + getEdgeCost(edge, scores[entry.Node], scores[neighbour]);
            if (cost < costs[neighbour])
            {
                costs[neighbour] = cost;
                if (queue.TryPush({ .Cost = cost, .Node = neighbour }) == false)
                {
                    return false;
                }
            }
        }
    }
    outCosts.Swap(costs);
    return true;
}

bool HabitatMovementGraph::TryTraceRoute(uint32 start,
                                         BorrowedView<const uint64> costs,
                                         BorrowedView<const HabitatScore> scores,
                                         HabitatBarrierMode mode,
                                         Array<uint32>& outNodes,
                                         float64& outLengthMetres) const noexcept
{
    LUDUS_ASSERT(costs[start] != HABITAT_UNREACHABLE);
    Array<uint32> nodes;
    uint64 millimetres = 0;
    uint32 node = start;
    if (nodes.TryAdd(node) == false)
    {
        return false;
    }
    while (costs[node] != 0)
    {
        uint32 next = node;
        usize nextEdge = 0;
        for (usize edge = 0; edge < HABITAT_EDGE_COUNT; ++edge)
        {
            if (isOpen(node, edge, mode) == false)
            {
                continue;
            }
            const uint32 neighbour = getNeighbour(node, edge);
            const uint64 cost = getEdgeCost(edge, scores[node], scores[neighbour]);
            const bool isOnRoute = costs[node] >= cost && costs[neighbour] == costs[node] - cost;
            if (isOnRoute == true && (next == node || neighbour < next))
            {
                next = neighbour;
                nextEdge = edge;
            }
        }
        LUDUS_ASSERT(next != node);
        millimetres += mLengthMillimetres[nextEdge % HABITAT_FORWARD_EDGE_COUNT];
        node = next;
        if (nodes.TryAdd(node) == false)
        {
            return false;
        }
    }
    outNodes.Swap(nodes);
    outLengthMetres = static_cast<float64>(millimetres) / MILLIMETRES_PER_METRE;
    return true;
}

usize HabitatMovementGraph::FindBarrier(uint32 from, uint32 to, HabitatPoint& outCrossing) const noexcept
{
    const HabitatPoint start = getNodePosition(from);
    const HabitatPoint end = getNodePosition(to);
    for (usize index = 0; index < mBarriers.GetSize(); ++index)
    {
        const HabitatBarrier& barrier = mBarriers[index];
        if (IsHabitatSpeciesListed(barrier.Species, mSpecies.Id.GetView()) == false)
        {
            continue;
        }
        for (usize i = 1; i < barrier.Points.GetSize(); ++i)
        {
            const HabitatPoint& first = barrier.Points[i - 1];
            const HabitatPoint& second = barrier.Points[i];
            if (DoSegmentsTouch(start, end, first, second) == false)
            {
                continue;
            }
            const float64 startSide = GetSide(first, second, start);
            const float64 endSide = GetSide(first, second, end);
            // A barrier along the edge has no single crossing; its first touched node stands for it.
            const float64 fraction = startSide == endSide ? 0.0 : startSide / (startSide - endSide);
            const float64 t = math::Clamp(fraction, 0.0, 1.0);
            outCrossing =
            {
                .XMetres = start.XMetres + (end.XMetres - start.XMetres) * t,
                .ZMetres = start.ZMetres + (end.ZMetres - start.ZMetres) * t,
            };
            return index;
        }
    }
    return HABITAT_NO_INDEX;
}

uint32 HabitatMovementGraph::FindBlockedNeighbour(uint32 node) const noexcept
{
    for (usize edge = 0; edge < HABITAT_EDGE_COUNT; ++edge)
    {
        if (isOpen(node, edge, HabitatBarrierMode::Ignore) == true &&
            isOpen(node, edge, HabitatBarrierMode::Respect) == false)
        {
            return getNeighbour(node, edge);
        }
    }
    return node;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the node, then the edge that leaves it.
uint32 HabitatMovementGraph::getNeighbour(uint32 node, usize edge) const noexcept
{
    const HabitatStep& step = HABITAT_FORWARD_STEPS[edge % HABITAT_FORWARD_EDGE_COUNT];
    const int64 sign = edge < HABITAT_FORWARD_EDGE_COUNT ? 1 : -1;
    const int64 columns = mLattice.Columns;
    const int64 column = node % mLattice.Columns + sign * step.X;
    const int64 row = node / mLattice.Columns + sign * step.Z;
    if (column < 0 || column >= columns || row < 0 || row >= static_cast<int64>(mLattice.Rows))
    {
        return node;
    }
    return static_cast<uint32>(row * columns + column);
}

bool HabitatMovementGraph::isOpen(uint32 node, usize edge, HabitatBarrierMode mode) const noexcept
{
    const uint32 closed = mode == HabitatBarrierMode::Respect ? mBarrierEdges[node] : 0U;
    return (((mOpenEdges[node] & ~closed) >> edge) & 1U) != 0;
}

uint64 HabitatMovementGraph::getEdgeCost(usize edge, const HabitatScore& left, const HabitatScore& right) const noexcept
{
    constexpr uint64 TWO_FULL_SCORES = 2 * static_cast<uint64>(HABITAT_SCORE_UNITS);
    const uint64 unsuitable = TWO_FULL_SCORES - left.Units - right.Units;
    return mLengthMillimetres[edge % HABITAT_FORWARD_EDGE_COUNT] *
           (RELUCTANCE_STEPS + mReluctanceSteps * unsuitable / TWO_FULL_SCORES);
}

HabitatPoint HabitatMovementGraph::getNodePosition(uint32 node) const noexcept
{
    return mLattice.GetSamplePosition(mLattice.GetNodeSample(node));
}

void HabitatMovementGraph::blockEdge(uint32 node, usize forwardEdge) noexcept
{
    const uint32 neighbour = getNeighbour(node, forwardEdge);
    if (neighbour == node)
    {
        return;
    }
    mBarrierEdges[node] = static_cast<uint8>(mBarrierEdges[node] | (1U << forwardEdge));
    mBarrierEdges[neighbour] =
        static_cast<uint8>(mBarrierEdges[neighbour] | (1U << (forwardEdge + HABITAT_FORWARD_EDGE_COUNT)));
    mHasBlockedEdges = mHasBlockedEdges == true || isOpen(node, forwardEdge, HabitatBarrierMode::Ignore) == true;
}

void HabitatMovementGraph::blockSegment(const HabitatPoint& start, const HabitatPoint& end) noexcept
{
    // Edges owned by one row of nodes span the band down to the next row. Only columns under the part of the segment
    // inside that band can be crossed, so a long barrier costs its length rather than its bounding box.
    const HabitatPoint origin = mLattice.GetSamplePosition(mLattice.First);
    const float64 spacingX = mLattice.SampleSpacingXMetres * static_cast<float64>(mLattice.Stride);
    const float64 spacingZ = mLattice.SampleSpacingZMetres * static_cast<float64>(mLattice.Stride);
    const float64 startRow = (start.ZMetres - origin.ZMetres) / spacingZ;
    const float64 endRow = (end.ZMetres - origin.ZMetres) / spacingZ;
    const float64 startColumn = (start.XMetres - origin.XMetres) / spacingX;
    const float64 endColumn = (end.XMetres - origin.XMetres) / spacingX;
    const int64 rows = mLattice.Rows;
    const int64 columns = mLattice.Columns;
    const float64 lowestRow = math::Min(startRow, endRow);
    const float64 highestRow = math::Max(startRow, endRow);
    if (highestRow < -1 || lowestRow > static_cast<float64>(rows))
    {
        return;
    }
    const int64 lastRow = ClampIndex(math::Floor(highestRow) + 1, rows);
    for (int64 row = ClampIndex(math::Floor(lowestRow) - 1, rows); row <= lastRow; ++row)
    {
        float64 enter = 0;
        float64 leave = 1;
        if (startRow != endRow)
        {
            const float64 top = (static_cast<float64>(row) - startRow) / (endRow - startRow);
            const float64 bottom = (static_cast<float64>(row + 1) - startRow) / (endRow - startRow);
            enter = math::Clamp(math::Min(top, bottom), 0.0, 1.0);
            leave = math::Clamp(math::Max(top, bottom), 0.0, 1.0);
        }
        const float64 enterColumn = startColumn + (endColumn - startColumn) * enter;
        const float64 leaveColumn = startColumn + (endColumn - startColumn) * leave;
        // One extra column on each side covers the diagonals and rounding.
        const int64 lastColumn = ClampIndex(math::Floor(math::Max(enterColumn, leaveColumn)) + 2, columns);
        for (int64 column = ClampIndex(math::Floor(math::Min(enterColumn, leaveColumn)) - 1, columns);
             column <= lastColumn;
             ++column)
        {
            const uint32 node = static_cast<uint32>(row * columns + column);
            for (usize edge = 0; edge < HABITAT_FORWARD_EDGE_COUNT; ++edge)
            {
                const uint32 neighbour = getNeighbour(node, edge);
                if (neighbour != node &&
                    DoSegmentsTouch(getNodePosition(node), getNodePosition(neighbour), start, end) == true)
                {
                    blockEdge(node, edge);
                }
            }
        }
    }
}
} // namespace ludus::content::procedural
