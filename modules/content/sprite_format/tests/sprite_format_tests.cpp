#include <ludus/content/sprite_format/luspr.h>

#include <catch2/catch_test_macros.hpp>

namespace format = ludus::content::sprite_format;

TEST_CASE("LUSPR version 1 field offsets and record widths are fixed", "[content][sprites]")
{
    CHECK(format::MAGIC.size() == 8);
    CHECK(format::FORMAT_VERSION_OFFSET == 8);
    CHECK(format::FLAGS_OFFSET == 12);
    CHECK(format::FILTER_OFFSET == 16);
    CHECK(format::GUTTER_OFFSET == 20);
    CHECK(format::CELL_WIDTH_OFFSET == 24);
    CHECK(format::CELL_HEIGHT_OFFSET == 28);
    CHECK(format::PIVOT_X_OFFSET == 32);
    CHECK(format::PIVOT_Y_OFFSET == 36);
    CHECK(format::COLUMNS_OFFSET == 40);
    CHECK(format::ROWS_OFFSET == 44);
    CHECK(format::PAGE_COUNT_OFFSET == 48);
    CHECK(format::FRAME_COUNT_OFFSET == 52);
    CHECK(format::CLIP_COUNT_OFFSET == 56);
    CHECK(format::NORMAL_PAGE_COUNT_OFFSET == 60);
    CHECK(format::HEADER_BYTES == 64);
    CHECK(format::PAGE_RECORD_BYTES == 8);
    CHECK(format::FRAME_OFFSET_X_FIELD == 10);
    CHECK(format::FRAME_RECORD_BYTES == 14);
    CHECK(format::CLIP_FIRST_FRAME_FIELD == 32);
    CHECK(format::CLIP_FRAME_NANOSECONDS_FIELD == 40);
    CHECK(format::CLIP_RECORD_BYTES == 52);
}
