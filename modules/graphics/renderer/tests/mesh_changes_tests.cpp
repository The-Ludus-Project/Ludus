#include "../src/internal/mesh_changes.h"
#include "../src/internal/mesh_upload.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace internal = ludus::graphics::renderer::internal;

/// Points along X with one far corner, in a mesh that lists its changes.
struct ChangingMesh final
{
    static constexpr usize COUNT = internal::VERTICES_PER_BLOCK * 3 + 5;

    Array<math::Vector3> Positions;
    Array<renderer::RenderGraphMeshRange> Changes;
    renderer::RenderGraphMesh Mesh;

    ChangingMesh()
    {
        REQUIRE(Positions.TryResize(COUNT) == true);
        for (usize index = 0; index < COUNT; ++index)
        {
            Positions[index] = {static_cast<float32>(index), 0, 0};
        }
        Mesh.Content.Identity = renderer::MakeRenderGraphMeshIdentity();
        Mesh.Content.Revision = 1;
        Mesh.Content.BaseRevision = 1;
        Bind();
    }
    void Bind()
    {
        Mesh.Geometry.Positions = Positions.GetData();
        Mesh.Geometry.VertexCount = Positions.GetSize();
        Mesh.Content.Vertices = Changes.AsView();
    }
    /// Move or append one vertex in a new revision.
    void Place(uint32 vertex, const math::Vector3& position)
    {
        if (vertex == Positions.GetSize())
        {
            REQUIRE(Positions.TryAdd(position) == true);
        }
        Positions[vertex] = position;
        ++Mesh.Content.Revision;
        REQUIRE(Changes.TryAdd({ .First = vertex, .Count = 1, .Revision = Mesh.Content.Revision }) == true);
        Bind();
    }
};

void CheckBounds(const math::Aabb3& actual, const math::Vector3& minimum, const math::Vector3& maximum)
{
    CHECK(actual.Min == minimum);
    CHECK(actual.Max == maximum);
}
} // namespace

TEST_CASE("Mesh identities are nonzero and differ", "[renderer][mesh-changes]")
{
    const uint64 first = renderer::MakeRenderGraphMeshIdentity();
    CHECK(first != 0);
    CHECK(renderer::MakeRenderGraphMeshIdentity() != first);
}

TEST_CASE("Changed runs cover whole blocks once and end with the mesh", "[renderer][mesh-changes]")
{
    constexpr usize BLOCK = 8;
    constexpr usize COUNT = 45;
    const StaticArray<renderer::RenderGraphMeshRange, 6> ranges{{{ .First = 41, .Count = 9, .Revision = 5 },
                                                                 { .First = 3, .Count = 1, .Revision = 2 },
                                                                 { .First = 17, .Count = 1, .Revision = 4 },
                                                                 { .First = 9, .Count = 8, .Revision = 5 },
                                                                 { .First = 90, .Count = 6, .Revision = 5 },
                                                                 { .First = 30, .Count = 0, .Revision = 5 }}};
    const BorrowedView<const renderer::RenderGraphMeshRange> view{ranges.GetData(), ranges.GetSize()};
    Array<internal::IndexRange> runs;
    REQUIRE(internal::TryFindChangedRuns(view, 2, COUNT, BLOCK, runs) == true);
    REQUIRE(runs.GetSize() == 2);
    CHECK(runs[0].First == 8);
    CHECK(runs[0].End == 24);
    CHECK(runs[1].First == 40);
    CHECK(runs[1].End == COUNT);
    REQUIRE(internal::TryFindChangedRuns(view, 5, COUNT, BLOCK, runs) == true);
    CHECK(runs.IsEmpty() == true);
}

TEST_CASE("Kept bounds follow the changed vertices", "[renderer][mesh-changes]")
{
    ChangingMesh source;
    const float32 last = static_cast<float32>(ChangingMesh::COUNT - 1);
    internal::KeptMeshBounds first;
    CheckBounds(internal::ComputeKeptBounds(source.Mesh, nullptr, first), {0, 0, 0}, {last, 0, 0});

    // Growth, then the corner that made a bound moves inward.
    source.Place(static_cast<uint32>(ChangingMesh::COUNT), {4, 7, 0});
    source.Place(0, {5, -3, 0});
    internal::KeptMeshBounds second;
    CheckBounds(internal::ComputeKeptBounds(source.Mesh, &first, second), {1, -3, 0}, {last, 7, 0});
    CHECK(second.Revision == source.Mesh.Content.Revision);

    SECTION("only the listed blocks are read")
    {
        // The owner breaks its promise here, which shows that the vertex was not visited.
        source.Positions[internal::VERTICES_PER_BLOCK] = {0, 100, 0};
        source.Place(1, {1, -9, 0});
        internal::KeptMeshBounds third;
        CheckBounds(internal::ComputeKeptBounds(source.Mesh, &second, third), {1, -9, 0}, {last, 7, 0});
    }
    SECTION("a mesh that lists too few changes is read whole")
    {
        source.Positions[2] = {2, 50, 0};
        source.Mesh.Content.Revision += 1;
        source.Mesh.Content.BaseRevision = source.Mesh.Content.Revision;
        internal::KeptMeshBounds third;
        CheckBounds(internal::ComputeKeptBounds(source.Mesh, &second, third), {1, -3, 0}, {last, 50, 0});
    }
    SECTION("another identity is read whole")
    {
        source.Positions[2] = {2, 50, 0};
        source.Mesh.Content.Identity = renderer::MakeRenderGraphMeshIdentity();
        internal::KeptMeshBounds third;
        CheckBounds(internal::ComputeKeptBounds(source.Mesh, &second, third), {1, -3, 0}, {last, 50, 0});
    }
    SECTION("a mesh without an identity keeps nothing")
    {
        source.Mesh.Content = {};
        internal::KeptMeshBounds third;
        CheckBounds(internal::ComputeKeptBounds(source.Mesh, &second, third), {1, -3, 0}, {last, 7, 0});
        CHECK(third.Identity == 0);
        CHECK(third.Blocks.IsEmpty() == true);
    }
    SECTION("a changed vertex that is not finite empties the bounds")
    {
        source.Place(3, {std::numeric_limits<float32>::infinity(), 0, 0});
        internal::KeptMeshBounds third;
        CHECK(math::IsEmpty(internal::ComputeKeptBounds(source.Mesh, &second, third)) == true);
        CHECK(third.Identity == 0);
    }
}

TEST_CASE("Updated block boxes equal rebuilt ones", "[renderer][mesh-changes]")
{
    constexpr usize BLOCKS = internal::MINIMUM_BLOCKS + 1;
    Array<math::Vector3> positions;
    Array<uint32> indices;
    REQUIRE(positions.TryResize(BLOCKS) == true);
    REQUIRE(indices.TryResize(BLOCKS * internal::INDICES_PER_BLOCK) == true);
    for (usize block = 0; block < BLOCKS; ++block)
    {
        positions[block] = {static_cast<float32>(block), 0, 0};
    }
    for (usize index = 0; index < indices.GetSize(); ++index)
    {
        indices[index] = static_cast<uint32>(index / internal::INDICES_PER_BLOCK);
    }
    internal::MeshUpdate update;
    update.Geometry.Positions = positions.GetData();
    update.Geometry.VertexCount = positions.GetSize();
    update.Geometry.Indices = indices.GetData();
    update.Geometry.IndexCount = indices.GetSize();
    const internal::BlockBudget budget{ .AvailableBytes = 2 * BLOCKS * sizeof(math::Aabb3) };
    Array<math::Aabb3> kept;
    internal::BuildBlockBounds(positions.GetData(), indices.GetData(), indices.GetSize(), budget, kept);
    REQUIRE(kept.GetSize() == BLOCKS);
    const auto check = [&]() {
        Array<math::Aabb3> rebuilt;
        internal::BuildBlockBounds(positions.GetData(), indices.GetData(), update.Geometry.IndexCount, budget, rebuilt);
        REQUIRE(kept.GetSize() == rebuilt.GetSize());
        for (usize block = 0; block < kept.GetSize(); ++block)
        {
            CHECK(kept[block].Min == rebuilt[block].Min);
            CHECK(kept[block].Max == rebuilt[block].Max);
        }
    };
    indices[2 * internal::INDICES_PER_BLOCK + 1] = 90;
    const internal::IndexRange run{2 * internal::INDICES_PER_BLOCK, 4 * internal::INDICES_PER_BLOCK};
    update.Indices = {&run, 1};
    internal::UpdateBlockBounds(update, budget, kept);
    CHECK(kept[2].Max.X == 90);
    check();
    // One block fewer still has boxes. Below the minimum the whole mesh is one draw.
    update.Indices = {};
    update.Geometry.IndexCount -= internal::INDICES_PER_BLOCK;
    internal::UpdateBlockBounds(update, budget, kept);
    check();
    update.Geometry.IndexCount -= internal::INDICES_PER_BLOCK;
    internal::UpdateBlockBounds(update, budget, kept);
    CHECK(kept.IsEmpty() == true);
    // Growing back past the minimum builds every box.
    update.Geometry.IndexCount += 2 * internal::INDICES_PER_BLOCK;
    internal::UpdateBlockBounds(update, budget, kept);
    check();
}
