#include "../src/internal/terrain_normals.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace internal = ludus::graphics::renderer::internal;
using Status = ludus::graphics::rhi::RasterStatus;

TEST_CASE("A shared cliff corner can face into only one of its triangles", "[renderer][terrain]")
{
    constexpr usize VERTICES = 4;
    constexpr usize INDICES = 6;
    Array<internal::Vertex> vertices;
    REQUIRE(vertices.TryResize(VERTICES) == true);
    vertices[0].Position = {0, 0, 0};
    vertices[1].Position = {0, 0, 1};
    vertices[2].Position = {1, 8, 0};
    vertices[3].Position = {1, 0, 1};
    for (internal::Vertex& vertex : vertices)
    {
        vertex.Normal = {0, 1, 0};
    }
    vertices[1].Normal = {1, 0.1F, 0};
    vertices[1].Uv = {0.5F, 1};
    const StaticArray<uint32, INDICES> indices{{0, 1, 2, 2, 1, 3}};
    Array<uint32> repaired;
    SECTION("One split retains attributes and leaves its shared neighbor alone")
    {
        REQUIRE(internal::RepairTerrainNormals({indices.GetData(), INDICES}, VERTICES + 1, vertices, repaired) ==
                Status::Ready);
        REQUIRE(repaired.GetSize() == INDICES);
        REQUIRE(vertices.GetSize() == VERTICES + 1);
        CHECK(repaired[1] == VERTICES);
        CHECK(repaired[4] == 1);
        CHECK(vertices[1].Normal.X == 1);
        CHECK(vertices[VERTICES].Uv.X == vertices[1].Uv.X);
        CHECK(vertices[VERTICES].Position.Z == vertices[1].Position.Z);
        CHECK(vertices[VERTICES].Normal.X < 0);
        CHECK(vertices[VERTICES].Normal.Y > 0);
    }
    SECTION("The physical vertex limit includes splits")
    {
        CHECK(internal::RepairTerrainNormals({indices.GetData(), INDICES}, VERTICES, vertices, repaired) ==
              Status::InvalidDescription);
        CHECK(vertices.GetSize() == VERTICES);
        CHECK(repaired.IsEmpty() == true);
    }
    SECTION("An unrelated reversed face rules out a height surface")
    {
        vertices[3].Position.X = -1;
        REQUIRE(internal::RepairTerrainNormals({indices.GetData(), INDICES}, VERTICES, vertices, repaired) ==
                Status::Ready);
        CHECK(repaired.IsEmpty() == true);
    }
}
} // namespace
