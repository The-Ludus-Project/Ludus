// Greedy growth of a route network between anchors; see terrain_routes.h for the contract.

#include <ludus/content/terrain/terrain_routes.h>

#include "internal/terrain_grid.h"
#include "internal/terrain_route_network.h"
#include "internal/terrain_route_search.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::content::terrain
{
namespace
{
namespace math = foundation::math;
using foundation::Array;
using foundation::Move;
using foundation::StaticArray;
using foundation::core::int64;
using internal::FindRouteNode;
using internal::GetNearestSample;
using internal::GetSamplePosition;
using internal::RouteGround;
using internal::RoutePath;
using internal::RouteRules;
using internal::RouteSearch;
using internal::RouteSearchStatus;

constexpr usize NOT_FOUND = ~usize{0};
/// tan(22.5 degrees): a leg that ends at a node needs this share of the bend radius after its last bend.
constexpr float64 END_LEG_SHARE = 0.41421356237309503;
/// Junctions stay this many widths away from the ends of the edge they split.
constexpr float64 JUNCTION_WIDTHS = 2;
constexpr uint32 LARGEST_ID = 0xffffffffU;

/// A node of the growing network. Retained nodes come first, in order of ID; new junctions follow.
struct GrowingNode final
{
    TerrainRouteNode Node;
    uint32 Sample = 0;
    /// Whether the network that started at the first node reaches it.
    bool IsConnected = false;
};

/// An edge of the growing network, by index of its nodes.
struct GrowingEdge final
{
    usize FromNode = 0;
    usize ToNode = 0;
    /// Index of a retained edge in the input, or NOT_FOUND for a new one.
    usize Retained = NOT_FOUND;
    /// Path of a new edge that a search found.
    Array<uint32> Samples;
};

[[nodiscard]] bool IsRetained(const TerrainRouteEdge& edge) noexcept
{
    return edge.IsLocked == true || edge.WaypointCount > 0;
}

[[nodiscard]] TerrainRouteStatus GetFailure(RouteSearchStatus status) noexcept
{
    return status == RouteSearchStatus::AllocationFailed ? TerrainRouteStatus::AllocationFailed
                                                         : TerrainRouteStatus::Success;
}

class NetworkGrowth final
{
public:
    NetworkGrowth(const TerrainRouteScene& scene,
                  const TerrainRouteNetworkView& network,
                  const TerrainRouteProposalParameters& parameters) noexcept
        : mGround(scene), mNetwork(network), mParameters(parameters)
    {
    }

    [[nodiscard]] TerrainRouteStatus Run(TerrainRouteNetwork& outNetwork) noexcept;

private:
    /// Adopt anchors, locked junctions, retained edges and their ends.
    [[nodiscard]] TerrainRouteStatus retain() noexcept;
    /// Mark everything that edges join to a node.
    void connect(usize node) noexcept;
    /// Add the cheapest path from the connected network to a node outside it.
    [[nodiscard]] TerrainRouteStatus tryGrow(bool& outHasGrown) noexcept;
    /// Join the closest pair of a connected and an unconnected node with an edge that no search has found.
    [[nodiscard]] TerrainRouteStatus joinNearest() noexcept;
    [[nodiscard]] bool tryCollectSources() noexcept;
    /// Whether an edge may split at a point of its path without breaking the bend rule on either side.
    [[nodiscard]] bool canSplit(const GrowingEdge& edge, usize point) const noexcept;
    /// Give an edge an end at a point of its path and continue from there with a second edge.
    [[nodiscard]] TerrainRouteStatus splitEdge(usize edge, usize point, usize node) noexcept;
    /// Connect nodes that new edges already pass through.
    [[nodiscard]] TerrainRouteStatus absorbPassedNodes() noexcept;
    /// Node at a source sample. Splits a new edge when the sample lies inside one.
    [[nodiscard]] TerrainRouteStatus findOrAddJunction(uint32 sample, usize& outNode) noexcept;
    [[nodiscard]] TerrainRouteStatus addEdge(usize from, usize to, Array<uint32>&& samples) noexcept;
    [[nodiscard]] bool hasUnconnectedNode() const noexcept;
    [[nodiscard]] float64 getDistance(uint32 a, uint32 b) const noexcept;
    [[nodiscard]] TerrainRouteStatus write(TerrainRouteNetwork& outNetwork) noexcept;
    /// ID of a replaced junction at the same sample, or a new one.
    [[nodiscard]] uint32 takeNodeId(uint32 sample) noexcept;
    /// Replaced edge between the same nodes, or NOT_FOUND.
    [[nodiscard]] usize takeEdge(uint32 fromId, uint32 toId) noexcept;
    [[nodiscard]] TerrainRouteStatus writeEdge(const GrowingEdge& edge, TerrainRouteNetwork& inoutNetwork) noexcept;

    RouteGround mGround;
    TerrainRouteNetworkView mNetwork;
    TerrainRouteProposalParameters mParameters;
    RouteSearch mSearch;
    Array<GrowingNode> mNodes;
    Array<GrowingEdge> mEdges;
    Array<uint32> mSources;
    Array<uint32> mTargets;
    /// Which input nodes and edges the result already names.
    StaticArray<bool, MAX_TERRAIN_ROUTE_NODES> mIsNodeTaken{};
    StaticArray<bool, MAX_TERRAIN_ROUTE_EDGES> mIsEdgeTaken{};
    uint32 mNextId = 0;
};

TerrainRouteStatus NetworkGrowth::retain() noexcept
{
    const TerrainFieldGrid& grid = mGround.GetGrid();
    for (usize index = 0; index < mNetwork.Nodes.GetSize(); ++index)
    {
        const TerrainRouteNode& node = mNetwork.Nodes[index];
        bool isRetained = node.Kind == TerrainRouteNodeKind::Anchor || node.IsLocked == true;
        for (const TerrainRouteEdge& edge : mNetwork.Edges)
        {
            isRetained = isRetained == true ||
                         (IsRetained(edge) == true && (edge.FromNode == node.Id || edge.ToNode == node.Id));
        }
        mIsNodeTaken[index] = isRetained;
        if (isRetained == true &&
            mNodes.TryAdd({ .Node = node, .Sample = GetNearestSample(grid, node.PositionMetres) }) == false)
        {
            return TerrainRouteStatus::AllocationFailed;
        }
    }
    foundation::Sort(mNodes.GetData(),
                     mNodes.GetSize(),
                     [](const GrowingNode& a, const GrowingNode& b) noexcept -> bool { return a.Node.Id < b.Node.Id; });
    const auto findNode = [this](uint32 id) noexcept -> usize {
        usize node = 0;
        while (mNodes[node].Node.Id != id)
        {
            ++node;
        }
        return node;
    };
    for (usize index = 0; index < mNetwork.Edges.GetSize(); ++index)
    {
        const TerrainRouteEdge& edge = mNetwork.Edges[index];
        mIsEdgeTaken[index] = IsRetained(edge);
        if (mIsEdgeTaken[index] == false)
        {
            continue;
        }
        GrowingEdge kept;
        kept.FromNode = findNode(edge.FromNode);
        kept.ToNode = findNode(edge.ToNode);
        kept.Retained = index;
        if (mEdges.TryAdd(Move(kept)) == false)
        {
            return TerrainRouteStatus::AllocationFailed;
        }
    }
    return TerrainRouteStatus::Success;
}

void NetworkGrowth::connect(usize node) noexcept
{
    mNodes[node].IsConnected = true;
    bool hasChanged = true;
    while (hasChanged == true)
    {
        hasChanged = false;
        for (const GrowingEdge& edge : mEdges)
        {
            if (mNodes[edge.FromNode].IsConnected != mNodes[edge.ToNode].IsConnected)
            {
                mNodes[edge.FromNode].IsConnected = true;
                mNodes[edge.ToNode].IsConnected = true;
                hasChanged = true;
            }
        }
    }
}

bool NetworkGrowth::hasUnconnectedNode() const noexcept
{
    for (const GrowingNode& node : mNodes)
    {
        if (node.IsConnected == false)
        {
            return true;
        }
    }
    return false;
}

float64 NetworkGrowth::getDistance(uint32 a, uint32 b) const noexcept
{
    const math::Vector2 first = GetSamplePosition(mGround.GetGrid(), a);
    const math::Vector2 second = GetSamplePosition(mGround.GetGrid(), b);
    const float64 x = static_cast<float64>(first.X) - static_cast<float64>(second.X);
    const float64 z = static_cast<float64>(first.Y) - static_cast<float64>(second.Y);
    return math::Sqrt((x * x) + (z * z));
}

bool NetworkGrowth::canSplit(const GrowingEdge& edge, usize point) const noexcept
{
    const TerrainFieldGrid& grid = mGround.GetGrid();
    const TerrainRouteClass& routeClass = mGround.GetScene().Classes[mParameters.Class];
    const usize last = edge.Samples.GetSize() - 1;
    const float64 margin = math::Max(static_cast<float64>(routeClass.WidthMetres) * JUNCTION_WIDTHS,
                                     static_cast<float64>(routeClass.MinimumBendRadiusMetres));
    if (getDistance(edge.Samples[point], edge.Samples[0]) < margin ||
        getDistance(edge.Samples[point], edge.Samples[last]) < margin)
    {
        return false;
    }
    const auto isBend = [&edge, &grid](usize index) noexcept -> bool {
        const auto getColumn = [&edge, &grid](usize entry) noexcept -> int64 {
            return static_cast<int64>(edge.Samples[entry] % grid.Columns);
        };
        const auto getRow = [&edge, &grid](usize entry) noexcept -> int64 {
            return static_cast<int64>(edge.Samples[entry] / grid.Columns);
        };
        // Exact in samples: straight steps are parallel.
        return ((getColumn(index) - getColumn(index - 1)) * (getRow(index + 1) - getRow(index))) !=
               ((getRow(index) - getRow(index - 1)) * (getColumn(index + 1) - getColumn(index)));
    };
    if (isBend(point) == true)
    {
        return true;
    }
    const float64 legMetres = static_cast<float64>(routeClass.MinimumBendRadiusMetres) * END_LEG_SHARE;
    usize before = point - 1;
    while (before > 0 && isBend(before) == false)
    {
        --before;
    }
    usize after = point + 1;
    while (after < last && isBend(after) == false)
    {
        ++after;
    }
    return (before == 0 || getDistance(edge.Samples[before], edge.Samples[point]) >= legMetres) &&
           (after == last || getDistance(edge.Samples[point], edge.Samples[after]) >= legMetres);
}

bool NetworkGrowth::tryCollectSources() noexcept
{
    mSources.Clear();
    for (const GrowingNode& node : mNodes)
    {
        if (node.IsConnected == true && mSources.TryAdd(node.Sample) == false)
        {
            return false;
        }
    }
    for (const GrowingEdge& edge : mEdges)
    {
        for (usize point = 1; point + 1 < edge.Samples.GetSize(); ++point)
        {
            if (canSplit(edge, point) == true && mSources.TryAdd(edge.Samples[point]) == false)
            {
                return false;
            }
        }
    }
    foundation::Sort(mSources.GetData(), mSources.GetSize(), [](uint32 a, uint32 b) noexcept -> bool { return a < b; });
    usize count = 0;
    for (usize index = 0; index < mSources.GetSize(); ++index)
    {
        if (count == 0 || mSources[count - 1] != mSources[index])
        {
            mSources[count] = mSources[index];
            ++count;
        }
    }
    return mSources.TryResize(count);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the ends in path order.
TerrainRouteStatus NetworkGrowth::addEdge(usize from, usize to, Array<uint32>&& samples) noexcept
{
    if (mEdges.GetSize() == MAX_TERRAIN_ROUTE_EDGES)
    {
        return TerrainRouteStatus::CapacityExceeded;
    }
    GrowingEdge edge;
    edge.FromNode = from;
    edge.ToNode = to;
    edge.Samples = Move(samples);
    return mEdges.TryAdd(Move(edge)) == true ? TerrainRouteStatus::Success : TerrainRouteStatus::AllocationFailed;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the edge, the point on it, the node there.
TerrainRouteStatus NetworkGrowth::splitEdge(usize edge, usize point, usize node) noexcept
{
    Array<uint32> rest;
    for (usize later = point; later < mEdges[edge].Samples.GetSize(); ++later)
    {
        if (rest.TryAdd(mEdges[edge].Samples[later]) == false)
        {
            return TerrainRouteStatus::AllocationFailed;
        }
    }
    if (mEdges[edge].Samples.TryResize(point + 1) == false)
    {
        return TerrainRouteStatus::AllocationFailed;
    }
    const usize end = mEdges[edge].ToNode;
    mEdges[edge].ToNode = node;
    return addEdge(node, end, Move(rest));
}

TerrainRouteStatus NetworkGrowth::absorbPassedNodes() noexcept
{
    for (usize node = 0; node < mNodes.GetSize(); ++node)
    {
        for (usize edge = 0; edge < mEdges.GetSize() && mNodes[node].IsConnected == false; ++edge)
        {
            for (usize point = 1; point + 1 < mEdges[edge].Samples.GetSize(); ++point)
            {
                if (mEdges[edge].Samples[point] != mNodes[node].Sample || canSplit(mEdges[edge], point) == false)
                {
                    continue;
                }
                const TerrainRouteStatus status = splitEdge(edge, point, node);
                if (status != TerrainRouteStatus::Success)
                {
                    return status;
                }
                connect(node);
                break;
            }
        }
    }
    return TerrainRouteStatus::Success;
}

TerrainRouteStatus NetworkGrowth::findOrAddJunction(uint32 sample, usize& outNode) noexcept
{
    for (usize node = 0; node < mNodes.GetSize(); ++node)
    {
        if (mNodes[node].IsConnected == true && mNodes[node].Sample == sample)
        {
            outNode = node;
            return TerrainRouteStatus::Success;
        }
    }
    for (usize index = 0; index < mEdges.GetSize(); ++index)
    {
        for (usize point = 1; point + 1 < mEdges[index].Samples.GetSize(); ++point)
        {
            if (mEdges[index].Samples[point] != sample || canSplit(mEdges[index], point) == false)
            {
                continue;
            }
            if (mNodes.GetSize() == MAX_TERRAIN_ROUTE_NODES)
            {
                return TerrainRouteStatus::CapacityExceeded;
            }
            GrowingNode junction;
            junction.Node.Kind = TerrainRouteNodeKind::Junction;
            junction.Node.PositionMetres = GetSamplePosition(mGround.GetGrid(), sample);
            junction.Sample = sample;
            junction.IsConnected = true;
            outNode = mNodes.GetSize();
            return mNodes.TryAdd(junction) == true ? splitEdge(index, point, outNode)
                                                   : TerrainRouteStatus::AllocationFailed;
        }
    }
    LUDUS_ASSERT(false);
    return TerrainRouteStatus::InvalidArgument;
}

TerrainRouteStatus NetworkGrowth::tryGrow(bool& outHasGrown) noexcept
{
    outHasGrown = false;
    TerrainRouteStatus status = absorbPassedNodes();
    if (status != TerrainRouteStatus::Success)
    {
        return status;
    }
    if (hasUnconnectedNode() == false)
    {
        outHasGrown = true;
        return status;
    }
    if (tryCollectSources() == false)
    {
        return TerrainRouteStatus::AllocationFailed;
    }
    mTargets.Clear();
    for (const GrowingNode& node : mNodes)
    {
        bool isDistinct = node.IsConnected == false;
        for (const uint32 source : mSources)
        {
            isDistinct = isDistinct == true && source != node.Sample;
        }
        for (const uint32 target : mTargets)
        {
            isDistinct = isDistinct == true && target != node.Sample;
        }
        if (isDistinct == true && mTargets.TryAdd(node.Sample) == false)
        {
            return TerrainRouteStatus::AllocationFailed;
        }
    }
    if (mTargets.IsEmpty() == true)
    {
        return TerrainRouteStatus::Success;
    }
    RoutePath path;
    uint64 states = 0;
    const RouteSearchStatus search =
        mSearch.Find(mSources.AsView(), mTargets.AsView(), mParameters.MaximumSearchStates, path, states);
    if (search != RouteSearchStatus::Found)
    {
        return GetFailure(search);
    }
    usize from = 0;
    status = findOrAddJunction(path.Samples[0], from);
    if (status != TerrainRouteStatus::Success)
    {
        return status;
    }
    usize to = 0;
    while (mNodes[to].IsConnected == true || mNodes[to].Sample != path.Samples.GetLast())
    {
        ++to;
    }
    status = addEdge(from, to, Move(path.Samples));
    if (status == TerrainRouteStatus::Success)
    {
        connect(to);
        outHasGrown = true;
    }
    return status;
}

TerrainRouteStatus NetworkGrowth::joinNearest() noexcept
{
    usize from = 0;
    usize to = 0;
    float64 nearest = -1;
    for (usize inside = 0; inside < mNodes.GetSize(); ++inside)
    {
        for (usize outside = 0; outside < mNodes.GetSize(); ++outside)
        {
            const float64 distance = getDistance(mNodes[inside].Sample, mNodes[outside].Sample);
            if (mNodes[inside].IsConnected == true && mNodes[outside].IsConnected == false &&
                (nearest < 0 || distance < nearest))
            {
                nearest = distance;
                from = inside;
                to = outside;
            }
        }
    }
    const TerrainRouteStatus status = addEdge(from, to, {});
    if (status == TerrainRouteStatus::Success)
    {
        connect(to);
    }
    return status;
}

uint32 NetworkGrowth::takeNodeId(uint32 sample) noexcept
{
    usize best = NOT_FOUND;
    for (usize index = 0; index < mNetwork.Nodes.GetSize(); ++index)
    {
        if (mIsNodeTaken[index] == false &&
            GetNearestSample(mGround.GetGrid(), mNetwork.Nodes[index].PositionMetres) == sample &&
            (best == NOT_FOUND || mNetwork.Nodes[index].Id < mNetwork.Nodes[best].Id))
        {
            best = index;
        }
    }
    if (best == NOT_FOUND)
    {
        return mNextId++;
    }
    mIsNodeTaken[best] = true;
    return mNetwork.Nodes[best].Id;
}

usize NetworkGrowth::takeEdge(uint32 fromId, uint32 toId) noexcept
{
    usize best = NOT_FOUND;
    for (usize index = 0; index < mNetwork.Edges.GetSize(); ++index)
    {
        const TerrainRouteEdge& edge = mNetwork.Edges[index];
        const bool hasSameEnds =
            (edge.FromNode == fromId && edge.ToNode == toId) || (edge.FromNode == toId && edge.ToNode == fromId);
        if (mIsEdgeTaken[index] == false && hasSameEnds == true &&
            (best == NOT_FOUND || edge.Id < mNetwork.Edges[best].Id))
        {
            best = index;
        }
    }
    if (best != NOT_FOUND)
    {
        mIsEdgeTaken[best] = true;
    }
    return best;
}

TerrainRouteStatus NetworkGrowth::writeEdge(const GrowingEdge& edge, TerrainRouteNetwork& inoutNetwork) noexcept
{
    TerrainRouteEdge written;
    if (edge.Retained != NOT_FOUND)
    {
        written = mNetwork.Edges[edge.Retained];
        const uint32 first = written.FirstWaypoint;
        written.FirstWaypoint = static_cast<uint32>(inoutNetwork.WaypointsMetres.GetSize());
        for (uint32 waypoint = 0; waypoint < written.WaypointCount; ++waypoint)
        {
            if (inoutNetwork.WaypointsMetres.TryAdd(mNetwork.WaypointsMetres[first + waypoint]) == false)
            {
                return TerrainRouteStatus::AllocationFailed;
            }
        }
    }
    else
    {
        const uint32 from = mNodes[edge.FromNode].Node.Id;
        const uint32 to = mNodes[edge.ToNode].Node.Id;
        const usize replaced = takeEdge(from, to);
        written.Id = replaced == NOT_FOUND ? mNextId++ : mNetwork.Edges[replaced].Id;
        written.FromNode = replaced == NOT_FOUND ? math::Min(from, to) : mNetwork.Edges[replaced].FromNode;
        written.ToNode = replaced == NOT_FOUND ? math::Max(from, to) : mNetwork.Edges[replaced].ToNode;
        written.Class = mParameters.Class;
    }
    return inoutNetwork.Edges.TryAdd(written) == true ? TerrainRouteStatus::Success
                                                      : TerrainRouteStatus::AllocationFailed;
}

TerrainRouteStatus NetworkGrowth::write(TerrainRouteNetwork& outNetwork) noexcept
{
    TerrainRouteNetwork network;
    mNextId = mParameters.FirstId;
    for (GrowingNode& node : mNodes)
    {
        if (node.Node.Id == TERRAIN_ROUTE_NONE)
        {
            node.Node.Id = takeNodeId(node.Sample);
        }
        if (network.Nodes.TryAdd(node.Node) == false)
        {
            return TerrainRouteStatus::AllocationFailed;
        }
    }
    // Retained edges in order of ID, then new ones in the order they grew.
    foundation::Sort(mEdges.GetData(),
                     mEdges.GetSize(),
                     [this](const GrowingEdge& a, const GrowingEdge& b) noexcept -> bool {
                         if (a.Retained != NOT_FOUND && b.Retained != NOT_FOUND)
                         {
                             return mNetwork.Edges[a.Retained].Id < mNetwork.Edges[b.Retained].Id;
                         }
                         if (a.Retained != b.Retained)
                         {
                             return a.Retained != NOT_FOUND;
                         }
                         // A tree joins a pair of nodes once, so their indices order its edges.
                         return a.ToNode != b.ToNode ? a.ToNode < b.ToNode : a.FromNode < b.FromNode;
                     });
    for (const GrowingEdge& edge : mEdges)
    {
        const TerrainRouteStatus status = writeEdge(edge, network);
        if (status != TerrainRouteStatus::Success)
        {
            return status;
        }
    }
    foundation::Sort(network.Nodes.GetData(),
                     network.Nodes.GetSize(),
                     [](const TerrainRouteNode& a, const TerrainRouteNode& b) noexcept -> bool { return a.Id < b.Id; });
    foundation::Sort(network.Edges.GetData(),
                     network.Edges.GetSize(),
                     [](const TerrainRouteEdge& a, const TerrainRouteEdge& b) noexcept -> bool { return a.Id < b.Id; });
    network.NextId = mNextId;
    outNetwork = Move(network);
    return TerrainRouteStatus::Success;
}

TerrainRouteStatus NetworkGrowth::Run(TerrainRouteNetwork& outNetwork) noexcept
{
    TerrainRouteStatus status = retain();
    if (status != TerrainRouteStatus::Success)
    {
        return status;
    }
    const RouteRules rules{ .Class = mGround.GetScene().Classes[mParameters.Class], .ShouldIgnoreAreas = false };
    if (mSearch.TryPrepare(mGround, rules) == false)
    {
        return TerrainRouteStatus::AllocationFailed;
    }
    if (mNodes.IsEmpty() == false)
    {
        connect(0);
    }
    while (hasUnconnectedNode() == true)
    {
        bool hasGrown = false;
        status = tryGrow(hasGrown);
        if (status == TerrainRouteStatus::Success && hasGrown == false)
        {
            // Nothing outside is reachable. Join one node by name and go on from there.
            status = joinNearest();
        }
        if (status != TerrainRouteStatus::Success)
        {
            return status;
        }
    }
    return write(outNetwork);
}
} // namespace

TerrainRouteStatus TryProposeTerrainRouteNetwork(const TerrainRouteScene& scene,
                                                 const TerrainRouteNetworkView& network,
                                                 const TerrainRouteProposalParameters& parameters,
                                                 TerrainRouteNetwork& outNetwork) noexcept
{
    const TerrainRouteStatus status = internal::ValidateRouteInputs(scene, network, parameters.MaximumSearchStates);
    if (status != TerrainRouteStatus::Success)
    {
        return status;
    }
    bool isValid = parameters.Class < scene.Classes.GetSize() && parameters.FirstId != TERRAIN_ROUTE_NONE &&
                   parameters.FirstId <= LARGEST_ID - MAX_TERRAIN_ROUTE_NODES - MAX_TERRAIN_ROUTE_EDGES;
    for (const TerrainRouteNode& node : network.Nodes)
    {
        isValid = isValid == true && node.Id < parameters.FirstId;
    }
    for (const TerrainRouteEdge& edge : network.Edges)
    {
        isValid = isValid == true && edge.Id < parameters.FirstId;
    }
    if (isValid == false)
    {
        return TerrainRouteStatus::InvalidArgument;
    }
    NetworkGrowth growth(scene, network, parameters);
    return growth.Run(outNetwork);
}
} // namespace ludus::content::terrain
