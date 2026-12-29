#include <ludus/content/region_tiles/region_tile.h>

#include <catch2/catch_test_macros.hpp>
#include <ludus/content/content.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace
{
using namespace ludus::content::plan_format;
using namespace ludus::content::region_tiles;
using ludus::foundation::Array;
using ludus::foundation::StaticArray;

// Record widths of schema 1. A changed record needs a new REGION_TILE_SCHEMA.
static_assert(REGION_TILE_SCHEMA == 1);
static_assert(REGION_TILE_HEADER_BYTES == 18);
static_assert(REGION_CELL_RECORD_BYTES == 4);
static_assert(REGION_ROAD_RECORD_BYTES == 6);
static_assert(REGION_LOT_RECORD_BYTES == 15);

constexpr uint16 EDGE = 2;
constexpr uint32 REGION = 7;
constexpr uint16 INTERFACE = 3;
constexpr uint16 BLOCK = 4;
constexpr uint16 STREET = 5;

template <typename RecordType>
void Append(Array<uint8>& inoutBytes, const RecordType& record)
{
    StaticArray<uint8, GetRecordBytes<RecordType>()> bytes{};
    REQUIRE(TryEncodeRecord(record, {bytes.GetData(), bytes.GetSize()}) == true);
    REQUIRE(inoutBytes.TryAddRange({bytes.GetData(), bytes.GetSize()}) == true);
}

/// The first of two tiles: a road along row zero and one lot south of it. Built from the format alone.
struct Fixture final
{
    RegionTileHeader Header{REGION_TILE_SCHEMA, REGION, 0, 2, EDGE, 0, INTERFACE};
    RegionRoadRecord FirstRoad{{0, 0}, REGION_LINK_EAST, REGION_ROAD_ALL};
    RegionLotRecord Lot{BLOCK, GetPlanSlot({0, 1}), 0, STREET, EDGE, 0, 0, EDGE};

    [[nodiscard]] Array<uint8> Encode() const
    {
        Array<uint8> bytes;
        Append(bytes, Header);
        const auto count = [&](uint8 value, bool isWide) {
            REQUIRE(bytes.TryAdd(value) == true);
            REQUIRE((isWide == false || bytes.TryAdd(0) == true));
        };
        count(EDGE, true);
        Append(bytes, RegionCellRecord{{0, 0}});
        Append(bytes, RegionCellRecord{{1, 0}});
        count(EDGE, true);
        Append(bytes, FirstRoad);
        Append(bytes, RegionRoadRecord{{1, 0}, REGION_LINK_EAST | REGION_LINK_WEST, REGION_ROAD_ALL});
        count(1, false);
        Append(bytes, Lot);
        Append(bytes, RegionCellRecord{{0, 1}});
        Append(bytes, RegionCellRecord{{1, 1}});
        const ludus::content::Digest digest = ludus::content::Hash({bytes.GetData(), bytes.GetSize()});
        for (const uint8 byte : digest.Data)
        {
            REQUIRE(bytes.TryAdd(byte) == true);
        }
        return bytes;
    }
};
} // namespace

TEST_CASE("A cooked tile is read from its format alone")
{
    const Array<uint8> bytes = Fixture{}.Encode();
    RegionTile tile;
    REQUIRE(TryDecodeRegionTile(bytes, tile) == true);
    CHECK(tile.Region == REGION);
    CHECK(tile.CellsPerSide == EDGE);
    CHECK(tile.ExitInterface == INTERFACE);
    REQUIRE(tile.Route.GetSize() == EDGE);
    REQUIRE(tile.Roads.GetSize() == EDGE);
    CHECK(tile.Roads[1].Identity == RegionIdentity{REGION, 0, 1});
    CHECK(tile.Roads[1].IsStreet == true);
    REQUIRE(tile.Lots.GetSize() == 1);
    CHECK(tile.Lots[0].Identity == RegionIdentity{REGION, BLOCK, GetPlanSlot({0, 1})});
    CHECK(tile.Lots[0].Cells.GetSize() == EDGE);
}

TEST_CASE("A tile with a valid digest but broken contents is refused")
{
    Fixture fixture;
    SECTION("Schema")
    {
        ++fixture.Header.Schema;
    }
    SECTION("Too many tiles")
    {
        fixture.Header.TileCount = MAX_REGION_TILES + 1;
    }
    SECTION("Missing interface")
    {
        fixture.Header.ExitInterface = 0;
    }
    SECTION("Route cell that is not a through road")
    {
        fixture.FirstRoad.Kinds = REGION_ROAD_STREET;
    }
    SECTION("Unknown link flag")
    {
        fixture.FirstRoad.Links = REGION_LINK_ALL + 1;
    }
    SECTION("Lot in another tile")
    {
        fixture.Lot.Slot = GetPlanSlot({EDGE, 1});
    }
    SECTION("Slot outside the lattice")
    {
        fixture.Lot.Slot = static_cast<uint16>(MAX_PLAN_CELLS);
    }
    SECTION("Buildable lot without a street")
    {
        fixture.Lot.Street = 0;
    }
    SECTION("More cells than the file holds")
    {
        ++fixture.Lot.CellCount;
    }
    RegionTile tile;
    tile.Region = REGION + 1;
    CHECK(TryDecodeRegionTile(fixture.Encode(), tile) == false);
    CHECK(tile.Region == REGION + 1);
}

TEST_CASE("Truncated records and tiles are refused")
{
    const Array<uint8> bytes = Fixture{}.Encode();
    RegionTile tile;
    for (usize size = 0; size < bytes.GetSize(); ++size)
    {
        CHECK(TryDecodeRegionTile({bytes.GetData(), size}, tile) == false);
    }
    RegionTileHeader header;
    CHECK(TryDecodeRecord({bytes.GetData(), REGION_TILE_HEADER_BYTES - 1}, header) == false);
    CHECK(header.Region == 0);
    StaticArray<uint8, REGION_TILE_HEADER_BYTES - 1> small{};
    CHECK(TryEncodeRecord(header, {small.GetData(), small.GetSize()}) == false);
}
