#include <ludus/content/world_cell_cook/world_cell_partition.h>

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::world_cell_cook
{
namespace format = world_cell_format;

using foundation::int32;
using foundation::int64;
using world_cells::WorldCellAddress;
using world_cells::WorldCellBounds;
using world_cells::WorldCellPartitionIdentity;

namespace
{
/// Version 1 of the regular grid's addressing rules.
constexpr uint32 REGULAR_GRID_VERSION = 1;
/// Lowest and highest cell index. One index is kept back at each end, so that rounding can move by one.
constexpr int32 LOWEST_INDEX = -2'147'483'647;
constexpr int32 HIGHEST_INDEX = 2'147'483'646;

float64 ComputeEdge(float64 index, float64 origin, float64 size) noexcept
{
    return origin + index * size;
}

/// Finds the index whose half-open interval holds `position`.
bool TryLocateAxis(float64 position, float64 origin, float64 size, int32& outIndex) noexcept
{
    float64 index = math::Floor((position - origin) / size);
    // The division can round across an edge. The edges decide, because cells store them.
    if (position < ComputeEdge(index, origin, size))
    {
        index -= 1.0;
    }
    else if (position >= ComputeEdge(index + 1.0, origin, size))
    {
        index += 1.0;
    }
    // Written so that NaN fails.
    if ((index >= float64{LOWEST_INDEX} && index <= float64{HIGHEST_INDEX}) == false)
    {
        return false;
    }
    outIndex = static_cast<int32>(index);
    return true;
}
} // namespace

bool RegularGridPartition::TryCreate(const RegularGridSettings& settings, RegularGridPartition& outPartition) noexcept
{
    if (math::IsFinite(settings.CellSizeX) == false || math::IsFinite(settings.CellSizeZ) == false ||
        math::IsFinite(settings.OriginX) == false || math::IsFinite(settings.OriginZ) == false ||
        settings.CellSizeX <= 0.0 || settings.CellSizeZ <= 0.0)
    {
        return false;
    }
    outPartition.mSettings = settings;
    return true;
}

WorldCellPartitionIdentity RegularGridPartition::GetIdentity() const noexcept
{
    WorldCellPartitionIdentity identity;
    identity.Kind = format::PARTITION_REGULAR_GRID;
    identity.Version = REGULAR_GRID_VERSION;
    identity.Parameters = {mSettings.CellSizeX, mSettings.CellSizeZ, mSettings.OriginX, mSettings.OriginZ};
    return identity;
}

WorldCellPartitionStatus
RegularGridPartition::TryLocate(float64 x, float64 z, WorldCellAddress& outAddress) const noexcept
{
    WorldCellAddress address;
    if (TryLocateAxis(x, mSettings.OriginX, mSettings.CellSizeX, address.X) == false ||
        TryLocateAxis(z, mSettings.OriginZ, mSettings.CellSizeZ, address.Z) == false)
    {
        return WorldCellPartitionStatus::OutOfRange;
    }
    outAddress = address;
    return WorldCellPartitionStatus::Ok;
}

WorldCellPartitionStatus RegularGridPartition::TryGetBounds(const WorldCellAddress& address,
                                                            WorldCellBounds& outBounds) const noexcept
{
    const float64 x = static_cast<float64>(address.X);
    const float64 z = static_cast<float64>(address.Z);
    const WorldCellBounds bounds =
    {
        .MinimumX = ComputeEdge(x, mSettings.OriginX, mSettings.CellSizeX),
        .MinimumZ = ComputeEdge(z, mSettings.OriginZ, mSettings.CellSizeZ),
        .MaximumX = ComputeEdge(x + 1.0, mSettings.OriginX, mSettings.CellSizeX),
        .MaximumZ = ComputeEdge(z + 1.0, mSettings.OriginZ, mSettings.CellSizeZ),
    };
    // Far from a large origin the edges can round together or overflow; such a cell holds nothing.
    if ((bounds.MinimumX < bounds.MaximumX && bounds.MinimumZ < bounds.MaximumZ) == false ||
        math::IsFinite(bounds.MinimumX) == false || math::IsFinite(bounds.MaximumX) == false ||
        math::IsFinite(bounds.MinimumZ) == false || math::IsFinite(bounds.MaximumZ) == false)
    {
        return WorldCellPartitionStatus::OutOfRange;
    }
    outBounds = bounds;
    return WorldCellPartitionStatus::Ok;
}

WorldCellPartitionStatus RegularGridPartition::TryCollect(const WorldCellBounds& rectangle,
                                                          usize maximumCells,
                                                          uint64& outCount,
                                                          foundation::Array<WorldCellAddress>& outCells) const noexcept
{
    WorldCellAddress first;
    WorldCellAddress last;
    if (TryLocate(rectangle.MinimumX, rectangle.MinimumZ, first) != WorldCellPartitionStatus::Ok ||
        TryLocate(rectangle.MaximumX, rectangle.MaximumZ, last) != WorldCellPartitionStatus::Ok || last.X < first.X ||
        last.Z < first.Z)
    {
        return WorldCellPartitionStatus::OutOfRange;
    }
    // Each side is below 2^32, so the product fits 64 bits.
    const uint64 columns = static_cast<uint64>(int64{last.X} - int64{first.X}) + 1;
    const uint64 rows = static_cast<uint64>(int64{last.Z} - int64{first.Z}) + 1;
    const uint64 count = columns * rows;
    foundation::Array<WorldCellAddress> cells;
    if (count <= maximumCells)
    {
        if (cells.TryEnsureCapacity(static_cast<usize>(count)) == false)
        {
            return WorldCellPartitionStatus::OutOfMemory;
        }
        for (int32 z = first.Z; z <= last.Z; ++z)
        {
            for (int32 x = first.X; x <= last.X; ++x)
            {
                cells.Add(WorldCellAddress{ .X = x, .Z = z });
            }
        }
    }
    outCount = count;
    outCells = Move(cells);
    return WorldCellPartitionStatus::Ok;
}
} // namespace ludus::content::world_cell_cook
