#pragma once

// Movement of one species over the planning nodes: which edges its slope limit, water and barriers leave open, what
// connects, and the cheapest route. Costs are integers and ties go to the lowest node, so routes never depend on
// rounding or on the order of the work.

#include "habitat_layers.h"

#include <ludus/content/procedural/biome/habitat_plan.h>
#include <ludus/foundation/containers/array.hpp>

namespace ludus::content::procedural
{
/// Cost of a node that no route reaches.
inline constexpr uint64 HABITAT_UNREACHABLE = ~uint64{0};
/// Edges of a node: its forward edges, then the same edges of its neighbours backwards.
inline constexpr usize HABITAT_EDGE_COUNT = 2 * HABITAT_FORWARD_EDGE_COUNT;

/// Whether a barrier blocks an edge or is ignored to see what it separates.
enum class HabitatBarrierMode : uint8
{
    Respect,
    Ignore,
};

class HabitatMovementGraph final
{
public:
    /// The arguments are borrowed for the life of the graph.
    HabitatMovementGraph(const HabitatLattice& lattice,
                         const HabitatSpecies& species,
                         const foundation::Array<HabitatBarrier>& barriers) noexcept
        : mLattice(lattice), mSpecies(species), mBarriers(barriers)
    {
    }

    /// Classify every edge.
    /// @param edgeGrades Steepest step of each forward edge, negative where the edge leaves the terrain.
    /// @param wetEdges Bit per forward edge that touches water.
    /// @return False when storage is unavailable.
    [[nodiscard]] bool TryBuild(const foundation::Array<float32>& edgeGrades,
                                const foundation::Array<uint8>& wetEdges) noexcept;

    /// Whether a barrier closes an edge that slope and water leave open.
    [[nodiscard]] bool HasBlockedEdges() const noexcept
    {
        return mHasBlockedEdges;
    }

    /// Label every node with the lowest node it can reach. False when storage is unavailable.
    [[nodiscard]] bool TryLabelComponents(HabitatBarrierMode mode, foundation::Array<uint32>& outLabels) const noexcept;

    /// Cheapest cost from every node to the nearest destination.
    /// @param scores Species score of every node.
    [[nodiscard]] bool TryComputeCosts(foundation::BorrowedView<const uint32> destinations,
                                       foundation::BorrowedView<const HabitatScore> scores,
                                       HabitatBarrierMode mode,
                                       foundation::Array<uint64>& outCosts) const noexcept;

    /// Follow costs downhill from a reachable node to its destination.
    [[nodiscard]] bool TryTraceRoute(uint32 start,
                                     foundation::BorrowedView<const uint64> costs,
                                     foundation::BorrowedView<const HabitatScore> scores,
                                     HabitatBarrierMode mode,
                                     foundation::Array<uint32>& outNodes,
                                     float64& outLengthMetres) const noexcept;

    /// First barrier, by index, across the edge between two neighbouring nodes, and where; HABITAT_NO_INDEX when none.
    [[nodiscard]] usize FindBarrier(uint32 from, uint32 to, HabitatPoint& outCrossing) const noexcept;

    /// First neighbour that only a barrier separates from the node, or the node itself when none is.
    [[nodiscard]] uint32 FindBlockedNeighbour(uint32 node) const noexcept;

private:
    [[nodiscard]] uint32 getNeighbour(uint32 node, usize edge) const noexcept;
    [[nodiscard]] bool isOpen(uint32 node, usize edge, HabitatBarrierMode mode) const noexcept;
    [[nodiscard]] uint64 getEdgeCost(usize edge, const HabitatScore& left, const HabitatScore& right) const noexcept;
    [[nodiscard]] HabitatPoint getNodePosition(uint32 node) const noexcept;
    void blockEdge(uint32 node, usize forwardEdge) noexcept;
    void blockSegment(const HabitatPoint& start, const HabitatPoint& end) noexcept;

    const HabitatLattice& mLattice;
    const HabitatSpecies& mSpecies;
    const foundation::Array<HabitatBarrier>& mBarriers;
    foundation::Array<uint8> mOpenEdges;    ///< Bit per edge that slope and water leave open.
    foundation::Array<uint8> mBarrierEdges; ///< Bit per edge that a barrier crosses.
    foundation::StaticArray<uint64, HABITAT_FORWARD_EDGE_COUNT> mLengthMillimetres{};
    uint64 mReluctanceSteps = 0;
    bool mHasBlockedEdges = false;
};
} // namespace ludus::content::procedural
