#include "../src/internal/mesh_ranges.h"

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace ranges = ludus::graphics::renderer::internal;

TEST_CASE("Mesh range bounds include every indexed corner and respect the available bytes", "[renderer][terrain]")
{
    constexpr usize COUNT = ranges::MINIMUM_BLOCKS;
    constexpr usize INDICES = (COUNT - 1) * ranges::INDICES_PER_BLOCK + 3;
    constexpr usize BYTES = COUNT * sizeof(math::Aabb3);
    const math::Vector3 positions[]{{-1, 0, 0}, {2, 1, 1}};
    Array<uint32> indices;
    REQUIRE(indices.TryResize(INDICES, 0) == true);
    indices[ranges::INDICES_PER_BLOCK - 1] = 1;
    indices[INDICES - 1] = 1;
    Array<math::Aabb3> blocks;
    ranges::BuildBlockBounds(positions, indices.GetData(), INDICES, { .AvailableBytes = BYTES - 1 }, blocks);
    REQUIRE(blocks.IsEmpty() == true);
    ranges::BuildBlockBounds(positions, indices.GetData(), INDICES, { .AvailableBytes = BYTES }, blocks);
    REQUIRE(blocks.GetSize() == COUNT);
    CHECK(blocks[0].Max.X == 2);
    CHECK(blocks[1].Max.X == -1);
    CHECK(blocks[COUNT - 1].Max.X == 2);
}

TEST_CASE("Visible mesh ranges preserve order, boundary contact and partial tails under a draw limit",
          "[renderer][terrain]")
{
    constexpr usize COUNT = 7;
    constexpr uint32 STEP = ranges::INDICES_PER_BLOCK;
    constexpr uint32 INDICES = (COUNT - 1) * STEP + 3;
    const math::Aabb3 hidden{{-2, 0, 0}, {-1, 1, 1}};
    const math::Aabb3 touching{{-1, 0, 0}, {0, 1, 1}};
    Array<math::Aabb3> blocks;
    REQUIRE(blocks.TryResize(COUNT, hidden) == true);
    blocks[1] = touching;
    blocks[3] = touching;
    blocks[6] = touching;
    math::Frustum frustum;
    frustum.ActiveMask = 1;
    frustum.Planes[0] = {{1, 0, 0}, 0};
    ranges::VisibleRanges visible;
    ranges::FindVisibleRanges(blocks, INDICES, {}, frustum, 0, { .MaximumDraws = 2 }, visible);
    REQUIRE(visible.Count == 2);
    CHECK(visible.Ranges[0].First == STEP);
    CHECK(visible.Ranges[0].End == 4 * STEP);
    CHECK(visible.Ranges[1].First == 6 * STEP);
    CHECK(visible.Ranges[1].End == INDICES);
    ranges::FindVisibleRanges(blocks, INDICES, {}, frustum, 0, { .MaximumDraws = 1 }, visible);
    REQUIRE(visible.Count == 1);
    CHECK(visible.Ranges[0].First == STEP);
    CHECK(visible.Ranges[0].End == INDICES);
    ranges::FindVisibleRanges(blocks, INDICES, {}, frustum, 1, { .MaximumDraws = 2 }, visible);
    REQUIRE(visible.Count == 1);
    CHECK(visible.Ranges[0].First == 0);
    CHECK(visible.Ranges[0].End == INDICES);
    math::Affine3 transform;
    transform.Translation.X = -2;
    ranges::FindVisibleRanges(blocks, INDICES, transform, frustum, 0, { .MaximumDraws = 2 }, visible);
    CHECK(visible.Count == 0);
    ranges::FindVisibleRanges(blocks, INDICES, {}, frustum, 0, { .MaximumDraws = 0 }, visible);
    CHECK(visible.Count == 0);
}

TEST_CASE("Keep the original packet when splitting would save too little geometry", "[renderer][terrain]")
{
    constexpr uint32 STEP = ranges::INDICES_PER_BLOCK;
    constexpr uint32 TOTAL = 128 * STEP;
    ranges::VisibleRanges visible;
    CHECK(ranges::ShouldSplitDraw(visible, TOTAL) == false);
    visible.Count = 1;
    visible.Ranges[0] = {0, TOTAL};
    CHECK(ranges::ShouldSplitDraw(visible, TOTAL) == false);
    visible.Ranges[0].End = STEP;
    CHECK(ranges::ShouldSplitDraw(visible, TOTAL) == true);
    visible.Count = 2;
    visible.Ranges[1] = {2 * STEP, TOTAL};
    CHECK(ranges::ShouldSplitDraw(visible, TOTAL) == false);
    visible.Ranges[1].First = 32 * STEP;
    CHECK(ranges::ShouldSplitDraw(visible, TOTAL) == true);
}
} // namespace
