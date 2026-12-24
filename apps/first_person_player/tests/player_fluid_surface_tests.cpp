#include "player_simulation.h"
#include <ludus/gameplay/playable_world/playable_snapshot.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
namespace renderer = graphics::renderer;

struct Pool final
{
    PlayerSimulation Session;
    Array<renderer::RenderGraphMesh> Meshes;
    Array<renderer::RenderGraphItem> Items;
};

void OpenPool(Pool& outPool)
{
    PlayableSnapshot snapshot;
    constexpr usize CORNERS = 4;
    constexpr StaticArray<math::Vector3, CORNERS> RECTANGLE_MESH{{{-1, 0, -1}, {-1, 0, 1}, {1, 0, -1}, {1, 0, 1}}};
    resources::SceneMesh mesh;
    REQUIRE(mesh.Positions.TryAddRange(RECTANGLE_MESH.AsView()) == true);
    REQUIRE(snapshot.Scene.Meshes.TryAdd(Move(mesh)) == true);
    REQUIRE(snapshot.Scene.Objects.TryResize(1) == true);
    const PlayerFluidSurface settings{ .ObjectIndex = 0, .RestingDepth = 0.5, .InitialRipple = 0.03, .Damping = 0.06 };
    REQUIRE(snapshot.FluidSurfaces.TryAdd(settings) == true);
    REQUIRE(outPool.Meshes.TryResize(1) == true);
    REQUIRE(outPool.Items.TryResize(1) == true);
    REQUIRE(outPool.Session.Fluids.Open(snapshot, outPool.Meshes, outPool.Items) == true);
    REQUIRE(outPool.Session.Start(snapshot.Atmosphere) == true);
    REQUIRE(outPool.Items[0].MeshIndex == 1);
}

TEST_CASE("A mounted Play surface publishes fluid geometry at fixed ticks", "[playable-world][fluid-surface]")
{
    Pool fast;
    Pool slow;
    OpenPool(fast);
    OpenPool(slow);
    const renderer::MeshDescription& fastMesh = fast.Meshes[1].Geometry;
    const renderer::MeshDescription& slowMesh = slow.Meshes[1].Geometry;
    REQUIRE(fastMesh.VertexCount > 4);
    const usize center = fastMesh.VertexCount / 2;
    const float32 startingHeight = fastMesh.Positions[center].Y;
    REQUIRE(startingHeight > 0);
    CHECK(fastMesh.Positions[0].Y < 0);
    CHECK(math::Abs(fastMesh.Positions[0].Y - fastMesh.Positions[fastMesh.VertexCount - 1].Y) < 0.000001F);
    REQUIRE(fast.Session.Advance({}, true) == true);
    REQUIRE(slow.Session.Advance({}, true) == true);
    REQUIRE(fast.Session.Advance({time::Milliseconds(10).Nanoseconds}, true) == true);
    CHECK(fast.Session.Fluids.GetRevision() == 1);
    for (uint64 millisecond = 20; millisecond <= 300; millisecond += 10)
    {
        REQUIRE(fast.Session.Advance({time::Milliseconds(millisecond).Nanoseconds}, true) == true);
    }
    for (uint64 millisecond = 50; millisecond <= 300; millisecond += 50)
    {
        REQUIRE(slow.Session.Advance({time::Milliseconds(millisecond).Nanoseconds}, true) == true);
    }
    CHECK(fast.Session.Fluids.GetRevision() == slow.Session.Fluids.GetRevision());
    CHECK(fast.Session.Fluids.GetRevision() > 1);
    CHECK(fastMesh.Positions[center].Y != startingHeight);
    REQUIRE(fastMesh.VertexCount == slowMesh.VertexCount);
    for (usize index = 0; index < fastMesh.VertexCount; ++index)
    {
        CHECK(fastMesh.Positions[index] == slowMesh.Positions[index]);
        CHECK(fastMesh.Normals[index] == slowMesh.Normals[index]);
        CHECK(fastMesh.Normals[index].Y > 0);
    }
    const uint64 previousRevision = fast.Session.Fluids.GetRevision();
    REQUIRE(fast.Session.Advance({time::Seconds(1).Nanoseconds}, false) == true);
    REQUIRE(fast.Session.Advance({time::Seconds(2).Nanoseconds}, true) == true);
    CHECK(fast.Session.Fluids.GetRevision() == previousRevision);
}
} // namespace
} // namespace ludus::first_person
