#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>

#include <ludus/content/world_cells/world_cells.h>

/// @file
/// Replaceable partition strategies of the World cell cook (Ludus::WorldCellCook).
///
/// A strategy only maps horizontal positions to addressed rectangles. Ownership,
/// dependency groups, activation sets and the manifest do not depend on which
/// strategy ran, and consumers read cell bounds from the manifest. See
/// docs/architecture/world-partition.md, "Replace the partition".
namespace ludus::content::world_cell_cook
{
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// Result of a partition query.
enum class WorldCellPartitionStatus : uint8
{
    Ok,          ///< The query succeeded.
    OutOfRange,  ///< A position or address is not finite or lies outside the strategy's address range.
    OutOfMemory, ///< An allocation failed.
};

/// @brief Maps the horizontal plane to cells with unique signed addresses.
///
/// A strategy's cells are half-open rectangles that cover its range without overlapping. Every
/// query is a pure function of the strategy's configuration and is safe to call concurrently.
class WorldCellPartition
{
public:
    /// Destroys the strategy.
    virtual ~WorldCellPartition() = default;

    /// @brief Names the strategy and its configuration in the manifest.
    /// @return A nonzero kind (world_cell_format::FIRST_CUSTOM_PARTITION or above outside the engine),
    /// a nonzero version that changes with the addressing rules, and finite parameters.
    [[nodiscard]] virtual world_cells::WorldCellPartitionIdentity GetIdentity() const noexcept = 0;
    /// @brief Finds the cell that holds a position.
    /// @param x X in metres, in the World root frame.
    /// @param z Z in metres.
    /// @param outAddress Receives the address; unchanged on failure.
    /// @return Ok or OutOfRange.
    [[nodiscard]] virtual WorldCellPartitionStatus
    TryLocate(float64 x, float64 z, world_cells::WorldCellAddress& outAddress) const noexcept = 0;
    /// @brief Computes a cell's half-open bounds.
    /// @param address Cell address.
    /// @param outBounds Receives finite, nonempty bounds; unchanged on failure.
    /// @return Ok or OutOfRange.
    [[nodiscard]] virtual WorldCellPartitionStatus
    TryGetBounds(const world_cells::WorldCellAddress& address,
                 world_cells::WorldCellBounds& outBounds) const noexcept = 0;
    /// @brief Collects the cells that a closed rectangle touches.
    /// @param rectangle Closed rectangle in metres; may have no area.
    /// @param maximumCells Most cells to collect.
    /// @param outCount Receives the number of touched cells, even above `maximumCells`; saturates at the
    /// largest value. Unchanged on failure.
    /// @param outCells Receives each touched cell once, in any order, when there are at most `maximumCells`;
    /// otherwise receives an empty array. Unchanged on failure.
    /// @return Ok, OutOfRange or OutOfMemory.
    [[nodiscard]] virtual WorldCellPartitionStatus
    TryCollect(const world_cells::WorldCellBounds& rectangle,
               usize maximumCells,
               uint64& outCount,
               foundation::Array<world_cells::WorldCellAddress>& outCells) const noexcept = 0;

protected:
    /// Strategies are created by their concrete type.
    WorldCellPartition() = default;
    /// Copies are made through the concrete type.
    WorldCellPartition(const WorldCellPartition&) = default;
    /// Copies are made through the concrete type.
    WorldCellPartition& operator=(const WorldCellPartition&) = default;
};

/// Default cell edge in metres: two of the 64 m foliage pages of the traversal budgets, a quarter of a
/// 512 m terrain page.
inline constexpr float64 DEFAULT_CELL_SIZE = 128.0;

/// @brief Configuration of a regular planar grid.
struct RegularGridSettings final
{
    float64 CellSizeX = DEFAULT_CELL_SIZE; ///< Positive cell width in metres.
    float64 CellSizeZ = DEFAULT_CELL_SIZE; ///< Positive cell depth in metres.
    float64 OriginX = 0.0;                 ///< X in metres of the edge between cells -1 and 0.
    float64 OriginZ = 0.0;                 ///< Z in metres of the edge between cells -1 and 0.
};

/// @brief Regular planar grid: cell (X, Z) holds [Origin + index * CellSize, Origin + (index + 1) * CellSize).
class RegularGridPartition final : public WorldCellPartition
{
public:
    /// Creates a grid with the default settings.
    RegularGridPartition() noexcept = default;

    /// @brief Creates a grid.
    /// @param settings Finite origin and finite, positive cell sizes.
    /// @param outPartition Receives the grid; unchanged on failure.
    /// @return False when a setting is invalid.
    [[nodiscard]] static bool TryCreate(const RegularGridSettings& settings,
                                        RegularGridPartition& outPartition) noexcept;

    /// @copydoc WorldCellPartition::GetIdentity
    [[nodiscard]] world_cells::WorldCellPartitionIdentity GetIdentity() const noexcept override;
    /// @copydoc WorldCellPartition::TryLocate
    [[nodiscard]] WorldCellPartitionStatus
    TryLocate(float64 x, float64 z, world_cells::WorldCellAddress& outAddress) const noexcept override;
    /// @copydoc WorldCellPartition::TryGetBounds
    [[nodiscard]] WorldCellPartitionStatus
    TryGetBounds(const world_cells::WorldCellAddress& address,
                 world_cells::WorldCellBounds& outBounds) const noexcept override;
    /// @copydoc WorldCellPartition::TryCollect
    [[nodiscard]] WorldCellPartitionStatus
    TryCollect(const world_cells::WorldCellBounds& rectangle,
               usize maximumCells,
               uint64& outCount,
               foundation::Array<world_cells::WorldCellAddress>& outCells) const noexcept override;

private:
    RegularGridSettings mSettings{};
};
} // namespace ludus::content::world_cell_cook
