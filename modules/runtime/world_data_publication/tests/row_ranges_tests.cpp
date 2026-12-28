#include "internal/row_ranges.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::internal;
using ludus::foundation::Array;
using ludus::foundation::StaticArray;

TEST_CASE("Changed rows merge into ascending ranges and an unordered list marks every row")
{
    RowRanges rows;
    const StaticArray<WorldDataRange, 3> first{{{2, 1}, {4, 2}, {10, 1}}};
    const StaticArray<WorldDataRange, 3> second{{{0, 0}, {3, 1}, {12, 3}}};
    rows.Add({first.GetData(), first.GetSize()});
    rows.Add({second.GetData(), second.GetSize()});
    REQUIRE(rows.GetRanges().GetSize() == 3);
    REQUIRE(rows.GetRanges()[0].First == 2);
    REQUIRE(rows.GetRanges()[0].Count == 4);
    REQUIRE(rows.GetRanges()[1].First == 10);
    REQUIRE(rows.GetRanges()[2].Count == 3);

    const StaticArray<WorldDataRange, 2> unordered{{{8, 1}, {1, 1}}};
    rows.Add({unordered.GetData(), unordered.GetSize()});
    REQUIRE(rows.IsAll() == true);
    REQUIRE(rows.GetRanges().IsEmpty() == true);
    rows.Clear();
    REQUIRE(rows.IsAll() == false);
    RowRanges every;
    every.SetAll();
    rows.Add(every);
    REQUIRE(rows.IsAll() == true);
}

TEST_CASE("More fragments than the bound keep every changed row and stay disjoint")
{
    constexpr usize ROW_COUNT = 4096;
    constexpr usize FRAGMENT_STEP = 3;
    RowRanges rows;
    Array<WorldDataRange> fragments;
    for (usize row = 0; row < ROW_COUNT; row += FRAGMENT_STEP)
    {
        REQUIRE(fragments.TryAdd({ .First = row, .Count = 1 }) == true);
    }
    rows.Add(fragments);
    REQUIRE(rows.IsAll() == false);
    REQUIRE(rows.GetRanges().GetSize() <= MAX_ROW_RANGES);
    usize previousEnd = 0;
    usize next = 0;
    for (const WorldDataRange& range : rows.GetRanges())
    {
        REQUIRE((range.First > previousEnd || previousEnd == 0) == true);
        previousEnd = range.First + range.Count;
        REQUIRE(next >= range.First);
        while (next < previousEnd)
        {
            next += FRAGMENT_STEP;
        }
    }
    REQUIRE(next >= ROW_COUNT);
}
