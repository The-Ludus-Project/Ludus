#include "../src/internal/terrain_levels.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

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
    const auto select = [&](math::Vector3 position, uint32 height) {
        ludus::graphics::renderer::ViewDescription view;
        view.CameraPosition = position;
        view.LodWidth = height;
        view.LodHeight = height;
        return internal::SelectTerrainRange(levels, BOUNDS, {}, view);
    };
    CHECK(select({1, 0, 1}, HEIGHT).Count == 0);
    CHECK(select({0, 0, -3000}, HEIGHT).Count == levels.Middle.Count);
    CHECK(select({0, 0, -7000}, HEIGHT).Count == levels.Far.Count);
    CHECK(select({0, 0, -3000}, 2 * HEIGHT).Count == 0);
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
    CHECK(build(indices.GetSize() + levels.Middle.Count + 3).Cells == 0);
    CHECK(upload.IsEmpty() == true);
    indices[0] = 1;
    CHECK(build(LIMIT).Cells == 0);
    indices[0] = 0;
    positions[EDGE].X = 1;
    CHECK(build(LIMIT).Cells == 0);
}

TEST_CASE("World grid cuts bound displaced detail on both diagonals", "[renderer][terrain]")
{
    constexpr uint32 SIDE = 32;
    constexpr uint32 ROW = SIDE + 1;
    constexpr usize COUNT = usize{ROW} * ROW;
    constexpr float32 PEAK = 0.75F;
    for (const bool isCanonical : {true, false})
    {
        Array<math::Vector3> positions;
        Array<uint32> indices;
        REQUIRE(positions.TryResize(COUNT) == true);
        for (uint32 z = 0; z < ROW; ++z)
        {
            for (uint32 x = 0; x < ROW; ++x)
            {
                const uint32 a = z * ROW + x;
                positions[a] = {static_cast<float32>(x), 0, static_cast<float32>(z)};
                if (x < SIDE && z < SIDE)
                {
                    const uint32 b = a + ROW;
                    const uint32 canonical[]{a, b + 1, a + 1, a, b, b + 1};
                    const uint32 other[]{a, b, a + 1, a + 1, b, b + 1};
                    REQUIRE(indices.TryAddRange(isCanonical == true ? BorrowedView<const uint32>{canonical}
                                                                    : BorrowedView<const uint32>{other}) == true);
                }
            }
        }
        positions[15 * ROW + 15].Y = PEAK;
        Array<uint32> upload;
        const internal::TerrainLevels levels =
            internal::BuildTerrainLevels(positions.AsView(), indices.AsView(), 3 * indices.GetSize(), upload);
        REQUIRE(levels.Cells == SIDE);
        for (const internal::TerrainRange cut : {levels.Middle, levels.Far})
        {
            CHECK(cut.ErrorMetres >= static_cast<float64>(PEAK));
            CHECK(cut.ErrorMetres < static_cast<float64>(PEAK) + 0.001);
            // Every directed edge occurs once and has a reverse unless on the perimeter.
            Array<uint8> edges;
            REQUIRE(edges.TryResize(COUNT * COUNT, 0) == true);
            const usize start = cut.Offset / sizeof(uint32);
            for (usize triangle = start; triangle < start + cut.Count; triangle += 3)
            {
                for (usize i = 0; i < 3; ++i)
                {
                    const uint32 a = upload[triangle + i];
                    const uint32 b = upload[triangle + (i + 1) % 3];
                    REQUIRE(a < COUNT);
                    REQUIRE(b < COUNT);
                    REQUIRE(edges[a * COUNT + b] == 0);
                    edges[a * COUNT + b] = 1;
                }
            }
            usize perimeter = 0;
            for (usize i = 0; i < edges.GetSize(); ++i)
            {
                const usize a = i / COUNT;
                const usize b = i % COUNT;
                if (edges[i] != 0 && edges[b * COUNT + a] == 0)
                {
                    const math::Vector3 p = positions[a];
                    const math::Vector3 q = positions[b];
                    REQUIRE(((p.X == q.X && (p.X == 0 || p.X == SIDE)) || (p.Z == q.Z && (p.Z == 0 || p.Z == SIDE))));
                    REQUIRE(math::Length(q - p) == 1);
                    ++perimeter;
                }
            }
            CHECK(perimeter == usize{4} * SIDE);
        }

        ludus::graphics::renderer::SceneItem item;
        ludus::graphics::renderer::ViewDescription view;
        view.CameraPosition = {16, 1, 160};
        view.MaximumTerrainErrorMetres = 1;
        math::Matrix4 camera;
        REQUIRE(math::TryLookAt(view.CameraPosition, {16, 1, 0}, {0, 1, 0}, camera) == math::MathStatus::Success);
        const auto select = [&](uint32 pixels, float32 fieldRadians) {
            math::Matrix4 projection;
            REQUIRE(math::TryPerspectiveReverseZ(fieldRadians, 1, 1, 300, projection) == math::MathStatus::Success);
            view.WorldToClip = projection * camera;
            view.LodWidth = pixels;
            view.LodHeight = pixels;
            return internal::SelectTerrainRange(levels, {{0, 0, 0}, {SIDE, 2 * PEAK, SIDE}}, item, view);
        };
        CHECK(select(160, 1).Count == levels.Far.Count);
        CHECK(select(400, 1).Count == 0);
        CHECK(select(160, 0.4F).Count == 0);
        CHECK(select(200, 0.7F).Count == 0);
        item.PreviousLod = true;
        CHECK(select(200, 0.7F).Count == levels.Far.Count);
        item.Transform.Columns[1].Y = 2;
        CHECK(select(120, 1).Count == 0);
    }
}
} // namespace
