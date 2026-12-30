#pragma once

// Least-cost road search over one tile, or over a whole strip for the serial baseline. See region_plan.h.

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/architecture/region_plan.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/content/procedural/core/generation_trace.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::procedural::internal
{
/// Cost of a level step.
inline constexpr uint32 REGION_STEP_COST = 16;
/// Cost of a pair of anchors that no road joins.
inline constexpr uint32 REGION_UNREACHABLE = ~uint32{0};
/// Bits of an interface ordinal; holds MAX_REGION_INTERFACES values.
inline constexpr uint32 REGION_ORDINAL_BITS = 3;
static_assert((usize{1} << REGION_ORDINAL_BITS) == MAX_REGION_INTERFACES);

/// @brief A road cost with the interface choices below it, so equal costs resolve to the lowest interface IDs, the
///        westmost boundary first. Adding two keys adds their costs and joins their choices.
using RegionRouteKey = uint64;
inline constexpr RegionRouteKey REGION_KEY_UNREACHABLE = ~RegionRouteKey{0};
inline constexpr uint32 REGION_KEY_SHIFT = REGION_ORDINAL_BITS * (MAX_REGION_TILES - 1);

/// @brief The key of crossing one boundary at an interface.
[[nodiscard]] LUDUS_INLINE constexpr RegionRouteKey MakeRegionCrossingKey(usize boundary, usize ordinal) noexcept
{
    return static_cast<RegionRouteKey>(ordinal) << (REGION_ORDINAL_BITS * (MAX_REGION_TILES - 2 - boundary));
}

/// @brief One tile's ground, stop and possible ends. Points are relative to the tile.
struct RouteTile final
{
    uint16 Edge = 0;
    uint16 MaximumClimb = 0;
    uint16 ClimbCost = 0;
    uint32 SearchBudget = 0;
    bool IsLast = false;
    /// Zero without a stop.
    uint16 StopId = 0;
    PlanPoint Stop;
    /// Start of the road, or the western cells of the interfaces in ascending order of ID.
    foundation::StaticArray<PlanPoint, MAX_REGION_INTERFACES> Entries{};
    usize EntryCount = 0;
    /// Goal of the road, or the eastern cells of the interfaces in ascending order of ID.
    foundation::StaticArray<PlanPoint, MAX_REGION_INTERFACES> Exits{};
    usize ExitCount = 0;
    /// One flag per cell.
    foundation::Array<uint8> Closed;
    /// (Edge + 1) squared height codes, including the samples shared with the next tiles.
    foundation::Array<int32> Heights;
};

/// @brief Decode the parameters of a survey or route stage.
[[nodiscard]] GenerationStatus TryReadRouteTile(foundation::BorrowedView<const uint8> parameters,
                                                RouteTile& outTile) noexcept;

/// @brief A position of the road. HasStopped records whether the tile's stop lies behind it.
struct RouteState final
{
    uint16 Tile = 0;
    PlanPoint At;
    bool HasStopped = false;
    [[nodiscard]] bool operator==(const RouteState&) const noexcept = default;
};

/// @brief Distances from every position to one target.
class RouteField final
{
public:
    /// @brief Search backward from a target.
    /// @param tiles One tile, or a strip whose boundaries may only be crossed eastward at an exit.
    /// @param target Last cell of the road, in the last of the tiles.
    /// @param budget Most states to settle.
    /// @param inoutSettled Increased by the states settled, also on failure.
    [[nodiscard]] GenerationStatus TrySolve(foundation::BorrowedView<const RouteTile> tiles,
                                            PlanPoint target,
                                            uint32 budget,
                                            uint32& inoutSettled) noexcept;

    /// The key from a position to the target, or REGION_KEY_UNREACHABLE.
    [[nodiscard]] RegionRouteKey GetKey(RouteState state) const noexcept;
    /// The state in which the road enters a tile at a cell.
    [[nodiscard]] RouteState Enter(uint16 tile, PlanPoint at) const noexcept;
    /// @brief Follow the cheapest road, taking the first of east, south, west and north among equals.
    /// @param from A state with a finite key.
    /// @param outStates Receives the positions from `from` to the target.
    /// @return False when an allocation fails.
    [[nodiscard]] bool TryWalk(RouteState from, foundation::Array<RouteState>& outStates) const noexcept;
    /// Whether a road may take the step, with its key.
    [[nodiscard]] bool
    TryStep(RouteState from, usize direction, RouteState& outTo, RegionRouteKey& outKey) const noexcept;

    /// Directions in tie order.
    static constexpr usize DIRECTIONS = 4;

private:
    [[nodiscard]] usize getIndex(RouteState state) const noexcept;
    [[nodiscard]] RouteState getState(usize index) const noexcept;
    [[nodiscard]] bool tryStepBack(RouteState to, usize direction, bool hasStopped, RouteState& outFrom) const noexcept;

    foundation::BorrowedView<const RouteTile> mTiles;
    foundation::Array<RegionRouteKey> mKeys;
    RouteState mTarget;
};

/// Stage kernels of the road. Each reads its stage's parameters and appends its canonical product.
[[nodiscard]] GenerationStatus SurveyRegionTile(foundation::BorrowedView<const uint8> parameters,
                                                GenerationByteWriter& outProduct) noexcept;
[[nodiscard]] GenerationStatus AgreeOnRegionInterfaces(GenerationInputProducts surveys,
                                                       GenerationByteWriter& outProduct) noexcept;
[[nodiscard]] GenerationStatus SelectRegionPorts(foundation::BorrowedView<const uint8> parameters,
                                                 foundation::BorrowedView<const uint8> agreement,
                                                 GenerationByteWriter& outProduct) noexcept;
[[nodiscard]] GenerationStatus RouteRegionTile(foundation::BorrowedView<const uint8> parameters,
                                               foundation::BorrowedView<const uint8> ports,
                                               GenerationByteWriter& outProduct) noexcept;

/// @brief The decoded product of AgreeOnRegionInterfaces.
struct RegionAgreement final
{
    /// None, Corridor or Boundary.
    RegionFailure Failure = RegionFailure::None;
    /// Tile or boundary of a failure.
    uint16 Location = 0;
    /// Corridor: the anchor out of reach, relative to the tile, and whether it is the tile's stop.
    PlanPoint Conflict;
    uint16 StopId = 0;
    /// Boundary: ordinals usable from each side.
    uint8 West = 0;
    uint8 East = 0;
    uint32 Cost = 0;
    uint32 Rejected = 0;
    uint8 TileCount = 0;
    /// The chosen ordinal of each boundary.
    foundation::StaticArray<uint8, MAX_REGION_TILES> Ordinals{};
};

[[nodiscard]] bool TryReadRegionAgreement(foundation::BorrowedView<const uint8> product,
                                          RegionAgreement& outAgreement) noexcept;
/// States settled by a survey or route product, its last field.
[[nodiscard]] uint32 ReadSettledStates(foundation::BorrowedView<const uint8> product) noexcept;
/// Whether a route product is a legal walk between the selected ports.
[[nodiscard]] bool IsRegionRouteValid(foundation::BorrowedView<const uint8> parameters,
                                      foundation::BorrowedView<const uint8> ports,
                                      foundation::BorrowedView<const uint8> product) noexcept;
/// Whether a survey product has the shape its parameters require.
[[nodiscard]] bool IsRegionSurveyValid(foundation::BorrowedView<const uint8> parameters,
                                       foundation::BorrowedView<const uint8> product) noexcept;
} // namespace ludus::content::procedural::internal
