#include "../src/internal/terrain_levels.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/geometry.hpp>

namespace
{
using namespace ludus::foundation;
namespace internal = ludus::graphics::renderer::internal;

TEST_CASE("Camera distance selects complete terrain cuts without removing a shared edge", "[renderer][terrain]")
{
    constexpr uint32 CELLS = 200;
    constexpr uint32 EDGE = CELLS + 1;
    constexpr uint32 SPACING = 10;
    constexpr uint32 EXTENT = CELLS * SPACING;
    constexpr usize LIMIT = 400000;
    Array<math::Vector3> positions;
    Array<uint32> indices;
    REQUIRE(positions.TryResize(static_cast<usize>(EDGE) * EDGE) == true);
    for (uint32 z = 0; z < EDGE; ++z)
    {
        for (uint32 x = 0; x < EDGE; ++x)
        {
            const uint32 first = z * EDGE + x;
            positions[first] = {static_cast<float32>(x * SPACING), 0, static_cast<float32>(z * SPACING)};
            if (z < CELLS && x < CELLS)
            {
                const uint32 cell[]{first, first + EDGE, first + 1, first + 1, first + EDGE, first + EDGE + 1};
                REQUIRE(indices.TryAddRange(cell) == true);
            }
        }
    }
    Array<uint32> upload;
    const auto build = [&](usize limit) {
        return internal::BuildTerrainLevels(positions.AsView(), indices.AsView(), limit, upload);
    };
    REQUIRE(build(indices.GetSize()).Cells == 0);
    REQUIRE(upload.IsEmpty() == true);
    const internal::TerrainLevels levels = build(LIMIT);
    REQUIRE(levels.Cells == CELLS);
    constexpr math::Aabb3 BOUNDS{{0, 0, 0}, {EXTENT, 0, EXTENT}};
    constexpr uint32 HEIGHT = 1080;
    CHECK(internal::SelectTerrainRange(levels, BOUNDS, {1, 0, 1}, HEIGHT).Count == 0);
    CHECK(internal::SelectTerrainRange(levels, BOUNDS, {0, 0, -3000}, HEIGHT).Count == levels.Middle.Count);
    CHECK(internal::SelectTerrainRange(levels, BOUNDS, {0, 0, -7000}, HEIGHT).Count == levels.Far.Count);
    CHECK(internal::SelectTerrainRange(levels, BOUNDS, {0, 0, -3000}, 2 * HEIGHT).Count == 0);
    CHECK(levels.Middle.Offset == indices.GetSize() * sizeof(uint32));
    CHECK(levels.Far.Offset == levels.Middle.Offset + levels.Middle.Count * sizeof(uint32));
    CHECK(levels.Middle.Count < indices.GetSize());
    CHECK(levels.Far.Count < levels.Middle.Count);
    const internal::TerrainRange cuts[]{levels.Middle, levels.Far};
    for (const internal::TerrainRange cut : cuts)
    {
        const usize start = cut.Offset / sizeof(uint32);
        REQUIRE(start + cut.Count <= upload.GetSize());
        uint32 boundary = 0;
        float32 area = 0;
        for (usize index = start; index < start + cut.Count; index += 3)
        {
            const math::Vector3 a = positions[upload[index]];
            const math::Vector3 b = positions[upload[index + 1]];
            const math::Vector3 c = positions[upload[index + 2]];
            const float32 face = math::Cross(b - a, c - a).Y;
            REQUIRE(face > 0);
            area += face;
            for (usize i = 0; i < 3; ++i)
            {
                const math::Vector3 p = positions[upload[index + i]];
                const math::Vector3 q = positions[upload[index + (i + 1) % 3]];
                if ((p.X == q.X && (p.X == 0 || p.X == EXTENT)) || (p.Z == q.Z && (p.Z == 0 || p.Z == EXTENT)))
                {
                    REQUIRE(math::Length(q - p) == SPACING);
                    ++boundary;
                }
            }
        }
        CHECK(area == 2 * EXTENT * EXTENT);
        CHECK(boundary == 4 * CELLS);
    }
    indices[0] = 1;
    CHECK(build(LIMIT).Cells == 0);
    indices[0] = 0;
    positions[EDGE].X = 1;
    CHECK(build(LIMIT).Cells == 0);
}
} // namespace
