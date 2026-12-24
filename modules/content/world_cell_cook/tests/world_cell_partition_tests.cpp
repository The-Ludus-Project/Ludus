#include "world_cell_test_world.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

namespace cook = ludus::content::world_cell_cook;
namespace cells = ludus::content::world_cells;
namespace foundation = ludus::foundation;
namespace format = ludus::content::world_cell_format;

using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;

namespace
{
constexpr float64 CELL_SIZE = cook::DEFAULT_CELL_SIZE;

cells::WorldCellAddress Locate(const cook::WorldCellPartition& partition, float64 x, float64 z)
{
    cells::WorldCellAddress address;
    REQUIRE(partition.TryLocate(x, z, address) == cook::WorldCellPartitionStatus::Ok);
    return address;
}

/// Grid whose odd rows are shifted by half a cell: neighbours differ from a regular grid's, and an
/// address does not follow from a floor of the position alone.
class ShiftedRowPartition final : public cook::WorldCellPartition
{
public:
    [[nodiscard]] cells::WorldCellPartitionIdentity GetIdentity() const noexcept override
    {
        cells::WorldCellPartitionIdentity identity;
        identity.Kind = format::FIRST_CUSTOM_PARTITION;
        identity.Version = 1;
        identity.Parameters[0] = CELL_SIZE;
        return identity;
    }
    // NOLINTBEGIN(bugprone-easily-swappable-parameters): X, then Z, as in the interface.
    [[nodiscard]] cook::WorldCellPartitionStatus
    TryLocate(float64 x, float64 z, cells::WorldCellAddress& outAddress) const noexcept override
    {
        cells::WorldCellAddress row;
        cells::WorldCellAddress column;
        const cook::WorldCellPartitionStatus status = mGrid.TryLocate(0.0, z, row);
        if (status != cook::WorldCellPartitionStatus::Ok)
        {
            return status;
        }
        const cook::WorldCellPartitionStatus columnStatus = mGrid.TryLocate(x - getShift(row.Z), 0.0, column);
        if (columnStatus == cook::WorldCellPartitionStatus::Ok)
        {
            outAddress = { .X = column.X, .Z = row.Z };
        }
        return columnStatus;
    }
    // NOLINTEND(bugprone-easily-swappable-parameters)
    [[nodiscard]] cook::WorldCellPartitionStatus TryGetBounds(const cells::WorldCellAddress& address,
                                                              cells::WorldCellBounds& outBounds) const noexcept override
    {
        const cook::WorldCellPartitionStatus status = mGrid.TryGetBounds(address, outBounds);
        if (status == cook::WorldCellPartitionStatus::Ok)
        {
            outBounds.MinimumX += getShift(address.Z);
            outBounds.MaximumX += getShift(address.Z);
        }
        return status;
    }
    [[nodiscard]] cook::WorldCellPartitionStatus
    TryCollect(const cells::WorldCellBounds& rectangle,
               usize maximumCells,
               uint64& outCount,
               foundation::Array<cells::WorldCellAddress>& outCells) const noexcept override
    {
        cells::WorldCellAddress first;
        cells::WorldCellAddress last;
        if (mGrid.TryLocate(0.0, rectangle.MinimumZ, first) != cook::WorldCellPartitionStatus::Ok ||
            mGrid.TryLocate(0.0, rectangle.MaximumZ, last) != cook::WorldCellPartitionStatus::Ok)
        {
            return cook::WorldCellPartitionStatus::OutOfRange;
        }
        foundation::Array<cells::WorldCellAddress> collected;
        uint64 count = 0;
        for (ludus::foundation::int32 z = first.Z; z <= last.Z; ++z)
        {
            cells::WorldCellBounds row = rectangle;
            row.MinimumX -= getShift(z);
            row.MaximumX -= getShift(z);
            row.MinimumZ = CELL_SIZE * z;
            row.MaximumZ = row.MinimumZ;
            uint64 rowCount = 0;
            foundation::Array<cells::WorldCellAddress> rowCells;
            const cook::WorldCellPartitionStatus status = mGrid.TryCollect(row, maximumCells, rowCount, rowCells);
            if (status != cook::WorldCellPartitionStatus::Ok)
            {
                return status;
            }
            count += rowCount;
            collected.AddRange(rowCells.AsView());
        }
        if (count > maximumCells)
        {
            collected.Clear();
        }
        outCount = count;
        outCells = foundation::Move(collected);
        return cook::WorldCellPartitionStatus::Ok;
    }

private:
    [[nodiscard]] static float64 getShift(ludus::foundation::int32 row) noexcept
    {
        return (row & 1) != 0 ? CELL_SIZE / 2.0 : 0.0;
    }

    cook::RegularGridPartition mGrid;
};
} // namespace

TEST_CASE("The regular grid addresses half-open signed cells", "[world-cells][partition]")
{
    const cook::RegularGridPartition grid;
    CHECK(Locate(grid, 0.0, 0.0) == cells::WorldCellAddress{ .X = 0, .Z = 0 });
    CHECK(Locate(grid, -0.1, -0.1) == cells::WorldCellAddress{ .X = -1, .Z = -1 });
    CHECK(Locate(grid, -0.0, 0.0) == cells::WorldCellAddress{ .X = 0, .Z = 0 });
    CHECK(Locate(grid, CELL_SIZE, -CELL_SIZE) == cells::WorldCellAddress{ .X = 1, .Z = -1 });
    CHECK(Locate(grid, std::nextafter(CELL_SIZE, 0.0), std::nextafter(-CELL_SIZE, -1000.0)) ==
          cells::WorldCellAddress{ .X = 0, .Z = -2 });

    cells::WorldCellBounds bounds;
    REQUIRE(grid.TryGetBounds({ .X = -1, .Z = 2 }, bounds) == cook::WorldCellPartitionStatus::Ok);
    CHECK(bounds == cells::WorldCellBounds
    {
        .MinimumX = -128.0,
        .MinimumZ = 256.0,
        .MaximumX = 0.0,
        .MaximumZ = 384.0,
    });
}

TEST_CASE("The regular grid locates points inside the bounds it reports", "[world-cells][partition]")
{
    cook::RegularGridPartition grid;
    // A cell size and origin that binary fractions cannot represent make the division round across edges.
    REQUIRE(
        cook::RegularGridPartition::TryCreate({ .CellSizeX = 0.1, .CellSizeZ = 33.3, .OriginX = 0.7, .OriginZ = -1.9 },
                                              grid) == true);
    constexpr int SAMPLE_COUNT = 2000;
    for (int i = -SAMPLE_COUNT; i <= SAMPLE_COUNT; ++i)
    {
        const float64 x = 0.7 + 0.1 * i;
        const float64 z = -1.9 + 33.3 * i;
        const cells::WorldCellAddress address = Locate(grid, x, z);
        cells::WorldCellBounds bounds;
        REQUIRE(grid.TryGetBounds(address, bounds) == cook::WorldCellPartitionStatus::Ok);
        const bool isInside =
            x >= bounds.MinimumX && x < bounds.MaximumX && z >= bounds.MinimumZ && z < bounds.MaximumZ;
        REQUIRE(isInside == true);
    }
}

TEST_CASE("The regular grid rejects unusable settings and positions", "[world-cells][partition]")
{
    constexpr float64 INFINITE = std::numeric_limits<float64>::infinity();
    constexpr float64 NOT_A_NUMBER = std::numeric_limits<float64>::quiet_NaN();
    cook::RegularGridPartition grid;
    CHECK(cook::RegularGridPartition::TryCreate({ .CellSizeX = 0.0 }, grid) == false);
    CHECK(cook::RegularGridPartition::TryCreate({ .CellSizeZ = -1.0 }, grid) == false);
    CHECK(cook::RegularGridPartition::TryCreate({ .CellSizeX = INFINITE }, grid) == false);
    CHECK(cook::RegularGridPartition::TryCreate({ .OriginX = NOT_A_NUMBER }, grid) == false);
    CHECK(grid.GetIdentity().Parameters[0] == CELL_SIZE);

    cells::WorldCellAddress address{ .X = 5, .Z = 5 };
    CHECK(grid.TryLocate(NOT_A_NUMBER, 0.0, address) == cook::WorldCellPartitionStatus::OutOfRange);
    CHECK(grid.TryLocate(INFINITE, 0.0, address) == cook::WorldCellPartitionStatus::OutOfRange);
    CHECK(grid.TryLocate(0.0, 1.0e12, address) == cook::WorldCellPartitionStatus::OutOfRange);
    CHECK(address == cells::WorldCellAddress{ .X = 5, .Z = 5 });
}

TEST_CASE("The regular grid counts every touched cell but collects only up to the limit", "[world-cells][partition]")
{
    const cook::RegularGridPartition grid;
    uint64 count = 0;
    foundation::Array<cells::WorldCellAddress> collected;
    const cells::WorldCellBounds seam{ .MinimumX = -1.0, .MinimumZ = 0.0, .MaximumX = 1.0, .MaximumZ = 0.0 };
    REQUIRE(grid.TryCollect(seam, 2, count, collected) == cook::WorldCellPartitionStatus::Ok);
    CHECK(count == 2);
    REQUIRE(collected.GetSize() == 2);
    CHECK(collected[0] == cells::WorldCellAddress{ .X = -1, .Z = 0 });

    REQUIRE(grid.TryCollect(seam, 1, count, collected) == cook::WorldCellPartitionStatus::Ok);
    CHECK(count == 2);
    CHECK(collected.IsEmpty() == true);

    // A closed rectangle that ends on an edge touches the next cell.
    const cells::WorldCellBounds edge{ .MinimumX = 1.0, .MinimumZ = 1.0, .MaximumX = CELL_SIZE, .MaximumZ = 2.0 };
    REQUIRE(grid.TryCollect(edge, 2, count, collected) == cook::WorldCellPartitionStatus::Ok);
    CHECK(count == 2);
}

TEST_CASE("A different partition cooks through the same rules and reader", "[world-cells][partition]")
{
    cook::tests::TestWorld world;
    // The seam of the shifted row -1 lies at 64 m, that of row 0 at 0 m and 128 m.
    world.AddBox("bridge", 64.0, -10.0, 4.0);
    world.AddBox("crate", 64.0, 10.0, 4.0);
    foundation::Array<foundation::uint8> manifest;
    cook::WorldCellCookReport report;
    const ShiftedRowPartition shifted;
    REQUIRE(world.Cook(shifted, {}, manifest, report) == cook::WorldCellCookStatus::Ok);
    const cells::WorldCellManifestView view = cook::tests::OpenManifest(manifest);
    CHECK(view.GetHeader().Partition.Kind == format::FIRST_CUSTOM_PARTITION);
    CHECK(view.GetCellCount() == 3);
    CHECK(cook::tests::GetOwner(view, "bridge") == cells::WorldCellAddress{ .X = 0, .Z = -1 });
    CHECK(cook::tests::GetEntryFlags(view, { .X = -1, .Z = -1 }, "bridge") == format::ENTRY_INTERSECTS);
    CHECK(cook::tests::GetOwner(view, "crate") == cells::WorldCellAddress{ .X = 0, .Z = 0 });
    CHECK(cook::tests::FindCell(view, { .X = 0, .Z = -1 }).Bounds.MinimumX == 64.0);

    // The regular grid keeps the same bridge in one cell: only the strategy differs.
    const foundation::Array<foundation::uint8> regular = world.Cook();
    CHECK(cook::tests::OpenManifest(regular).GetCellCount() == 2);
}
