// Edge visibility (scene_edge_visibility.slang, issue 3942): raw GPU records of the edge_visibility fixture against
// each case's authored answer and the CPU answer (EvaluateEdgeVisibilityCase) to the same encoded case.
// Classifications, first failure reasons and charged queries match exactly, by position from Slang and by name from
// LUSL, at every placement and once per traversal strategy.

#include "../src/internal/reference_data.h"
#include "../src/internal/scene_edge_hit.h"
#include "edge_visibility_cases.luslh"
#include "edge_visibility_scene.h"
#include "renderer_composite.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <new>
#include <string_view>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace internal = ludus::graphics::renderer::internal;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace testing = ludus::graphics::renderer::testing;
namespace threading = ludus::foundation::threading;

namespace
{
constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr uint64 COLD_TIMEOUT_NANOSECONDS = LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Milliseconds(1);
// A scene revision with both 32-bit halves nonzero, so both generation words are checked.
constexpr uint64 SCENE_REVISION = (uint64{3} << 32) | 5;
constexpr uint32 REVISION_HIGH_SHIFT = 32;
constexpr uint32 INVALID_INDEX = ~uint32{0};
constexpr uint32 VECTOR_WORDS = 4;

struct RhiGuard final
{
    LUDUS_INLINE RhiGuard() noexcept
    {
        rhi::Shutdown();
    }
    LUDUS_INLINE ~RhiGuard() noexcept
    {
        rhi::Shutdown();
    }
};

struct PackageLocation final
{
    std::string_view Directory;
    std::string_view File;
};
core::UniquePtr<renderer::RenderGraphPackage> LoadPackage(const PackageLocation& location)
{
    filesystem::Directory directory;
    REQUIRE(directory.Open(location.Directory).Succeeded() == true);
    filesystem::File file;
    REQUIRE(directory.OpenRead(location.File, file).Succeeded() == true);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
    REQUIRE(read.Outcome.Succeeded() == true);
    REQUIRE(read.BytesRead == bytes.GetSize());
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
    REQUIRE(package.Get() != nullptr);
    REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    return package;
}

// One case's records, as EdgeVisibilityCaseRecord and EdgeVisibilityNamedRecord lay them out.
struct CaseRecord final
{
    StaticArray<uint32, VECTOR_WORDS> Result{};
    StaticArray<uint32, VECTOR_WORDS> Queries{};
    StaticArray<uint32, VECTOR_WORDS> Point{};
    StaticArray<uint32, VECTOR_WORDS> Receiver{};
};
struct NamedRecord final
{
    StaticArray<uint32, VECTOR_WORDS> Result{};
};
static_assert(sizeof(CaseRecord) == usize{VECTOR_WORDS} * VECTOR_WORDS * sizeof(uint32));
static_assert(sizeof(NamedRecord) == usize{VECTOR_WORDS} * sizeof(uint32));
struct PlacementRecords final
{
    StaticArray<CaseRecord, EDGE_VISIBILITY_CASE_CAPACITY> Cases{};
    StaticArray<NamedRecord, EDGE_VISIBILITY_CASE_CAPACITY> Named{};
};

template <typename Record>
void ReadRecords(rhi::DeviceHandle device,
                 const renderer::RenderGraph& graph,
                 uint32 resource,
                 StaticArray<Record, EDGE_VISIBILITY_CASE_CAPACITY>& outRecords)
{
    REQUIRE(resource != INVALID_INDEX);
    rhi::BufferHandle buffer;
    usize bufferBytes = 0;
    REQUIRE(graph.GetPersistentBuffer(resource, buffer, bufferBytes) == rhi::RasterStatus::Ready);
    constexpr usize READ_BYTES = sizeof(Record) * EDGE_VISIBILITY_CASE_CAPACITY;
    REQUIRE(bufferBytes >= READ_BYTES);
    const uint64 beginning = time::NowTicks();
    rhi::ReadbackTicket ticket;
    rhi::RasterStatus status = rhi::RequestBufferReadback(device, buffer, 0, READ_BYTES, ticket);
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < COLD_TIMEOUT_NANOSECONDS)
    {
        threading::SleepFor(POLL_INTERVAL);
        status = rhi::GetStatus(device, ticket);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(outRecords.GetData()), READ_BYTES) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
}

using ScenePointers = StaticArray<const testing::EdgeVisibilityScene*, testing::EDGE_VISIBILITY_PLACEMENTS>;
using RecordTable = StaticArray<PlacementRecords, testing::EDGE_VISIBILITY_PLACEMENTS>;

// Run the fixture once per placed scene, in one graph, and read every case record.
void RunCases(const PackageLocation& location, bool isNative, const ScenePointers& scenes, RecordTable& outRecords)
{
    RhiGuard session;
    rhi::DeviceHandle device{};
    rhi::SurfaceHandle surface{};
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.ResourcesPerGraph = renderer::VISIBILITY_GRAPH_RESOURCE_CAPACITY;
    description.Preferred.RayQueries = isNative;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface, &failure);
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        FAIL("Edge visibility parity requires a GPU adapter");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::RayCapabilities capabilities;
    if (isNative == true && rhi::GetRayCapabilities(device, capabilities) == rhi::RasterStatus::Unsupported)
    {
        SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing is unavailable; the NativeQuery "
             "configuration cannot run");
    }
    {
        renderer::RenderGraph graph;
        const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
        const renderer::RenderGraphPlan plan = package->GetPlan();
        const renderer::RenderGraphPrograms programs =
            package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        const auto finish = [&graph](rhi::RasterStatus status) {
            const uint64 beginning = time::NowTicks();
            while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < COLD_TIMEOUT_NANOSECONDS)
            {
                threading::SleepFor(POLL_INTERVAL);
                status = graph.Poll();
            }
            CAPTURE(graph.GetLastFailureStage());
            REQUIRE(status == rhi::RasterStatus::Ready);
        };
        finish(graph.Initialize(device, plan, programs));
        StaticArray<renderer::ViewDescription, 1> cameras{};
        cameras[0].OrthographicCamera = true;
        uint32 caseResource = INVALID_INDEX;
        uint32 namedResource = INVALID_INDEX;
        for (usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
        {
            if (plan.Passes[pass].WorkItemCount == EDGE_VISIBILITY_CASE_CAPACITY)
            {
                // The Slang pass comes first in the graph.
                (caseResource == INVALID_INDEX ? caseResource : namedResource) = plan.Passes[pass].Buffer0;
            }
        }
        for (usize placement = 0; placement < scenes.GetSize(); ++placement)
        {
            CAPTURE(placement);
            const testing::EdgeVisibilityScene& scene = *scenes[placement];
            renderer::RenderGraphReport report;
            finish(graph.Update({scene.Meshes.GetData(), scene.Meshes.GetSize()},
                                {scene.Items.GetData(), scene.Items.GetSize()},
                                {cameras.GetData(), cameras.GetSize()},
                                SCENE_REVISION + placement,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                &scene.Inputs));
            rhi::SubmissionToken completion;
            REQUIRE(graph.Render(surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
            const uint64 beginning = time::NowTicks();
            rhi::RasterStatus status = rhi::GetStatus(device, completion);
            while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < COLD_TIMEOUT_NANOSECONDS)
            {
                threading::SleepFor(POLL_INTERVAL);
                status = rhi::GetStatus(device, completion);
            }
            REQUIRE(status == rhi::RasterStatus::Ready);
            ReadRecords(device, graph, caseResource, outRecords[placement].Cases);
            ReadRecords(device, graph, namedResource, outRecords[placement].Named);
        }
    }
}

void CheckEdgeVisibilityParity(const PackageLocation& location, bool isNative)
{
    const testing::EdgeVisibilityCases cases = testing::MakeEdgeVisibilityCases();
    using SceneOwner = core::UniquePtr<testing::EdgeVisibilityScene>;
    using JobOwner = core::UniquePtr<internal::ReferenceJob>;
    using CaseWords = StaticArray<testing::EdgeVisibilityCaseWords, testing::EDGE_VISIBILITY_CASES>;
    StaticArray<SceneOwner, testing::EDGE_VISIBILITY_PLACEMENTS> sources;
    StaticArray<JobOwner, testing::EDGE_VISIBILITY_PLACEMENTS> jobs;
    StaticArray<CaseWords, testing::EDGE_VISIBILITY_PLACEMENTS> words{};
    ScenePointers scenes{};
    for (usize placement = 0; placement < sources.GetSize(); ++placement)
    {
        const testing::EdgeVisibilityPlacement& where = testing::EDGE_VISIBILITY_PLACEMENT_TABLE[placement];
        testing::EdgeVisibilityScene* allocationOrNull = new (std::nothrow) testing::EdgeVisibilityScene{where};
        sources[placement] = SceneOwner{allocationOrNull};
        REQUIRE(sources[placement].Get() != nullptr);
        jobs[placement] = testing::BuildEdgeVisibilityReferenceScene(*sources[placement]);
        for (usize index = 0; index < cases.GetSize(); ++index)
        {
            words[placement][index] = testing::EncodeEdgeVisibilityCase(jobs[placement]->Scene, where, cases[index]);
            testing::WriteEdgeVisibilityCase(words[placement][index], index, *sources[placement]);
        }
        scenes[placement] = sources[placement].Get();
    }
    RecordTable records{};
    RunCases(location, isNative, scenes, records);

    for (usize placement = 0; placement < sources.GetSize(); ++placement)
    {
        const uint64 revision = SCENE_REVISION + placement;
        const internal::EdgeHitGeneration generation{
            {static_cast<uint32>(revision), static_cast<uint32>(revision >> REVISION_HIGH_SHIFT)}};
        for (usize index = 0; index < cases.GetSize(); ++index)
        {
            const testing::EdgeVisibilityCase& testCase = cases[index];
            CAPTURE(placement, testCase.Name);
            const CaseRecord& record = records[placement].Cases[index];
            CHECK(record.Queries[2] == index + 1);
            const math::Vector3 receiverWorld{std::bit_cast<float32>(record.Receiver[0]),
                                              std::bit_cast<float32>(record.Receiver[1]),
                                              std::bit_cast<float32>(record.Receiver[2])};
            const testing::EdgeVisibilityResult expected = testing::EvaluateEdgeVisibilityCase(jobs[placement]->Scene,
                                                                                               generation,
                                                                                               words[placement][index],
                                                                                               receiverWorld);
            CHECK(record.Result[0] == static_cast<uint32>(expected.Construction));
            CHECK(record.Result[1] == expected.Answer.Query);
            CHECK(record.Result[2] == expected.Answer.Reason);
            CHECK(record.Result[3] == (expected.Answer.Query == testing::EDGE_VISIBILITY_FAILURE ? 1U : 0U));
            CHECK(record.Queries[0] == expected.Answer.VisibilityQueries);
            CHECK(record.Queries[1] == 0);
            CHECK(record.Queries[3] == expected.Edge.FaceCount);
            // No query moves the diffraction point that a caller's phase reads.
            CHECK(record.Point[0] == std::bit_cast<uint32>(expected.Edge.PositionWorld.X));
            CHECK(record.Point[1] == std::bit_cast<uint32>(expected.Edge.PositionWorld.Y));
            CHECK(record.Point[2] == std::bit_cast<uint32>(expected.Edge.PositionWorld.Z));
            if (testCase.IsOriginOnly == false ||
                testing::EDGE_VISIBILITY_PLACEMENT_TABLE[placement].OffsetWorld.X == 0)
            {
                CHECK(record.Result[1] == testCase.Expected.Query);
                CHECK(record.Result[2] == testCase.Expected.Reason);
                CHECK(record.Queries[0] == testCase.Expected.VisibilityQueries);
            }
            if (testCase.Edit == EDGE_VISIBILITY_EDIT_NONE || testCase.Edit == EDGE_VISIBILITY_EDIT_CLEARED)
            {
                const NamedRecord& named = records[placement].Named[index];
                CHECK(named.Result[0] == record.Result[1]);
                CHECK(named.Result[1] == record.Result[2]);
                CHECK(named.Result[2] == record.Queries[0]);
                CHECK(named.Result[3] == index + 1);
            }
        }
    }
}
} // namespace

TEST_CASE("Edge visibility records match the CPU answers with the compute BVH strategy",
          "[render-graph][gpu][edge-visibility][reference-compute]")
{
    CheckEdgeVisibilityParity({LUDUS_RG3_EDGE_VISIBILITY_BVH_DIRECTORY, "rg2_edge_visibility_bvh.lurgrt"}, false);
}

TEST_CASE("Edge visibility records match the CPU answers with the triangle loop strategy",
          "[render-graph][gpu][edge-visibility][reference-compute]")
{
    CheckEdgeVisibilityParity({LUDUS_RG3_EDGE_VISIBILITY_LOOP_DIRECTORY, "rg2_edge_visibility_loop.lurgrt"}, false);
}

TEST_CASE("Edge visibility records match the CPU answers with the native query strategy",
          "[render-graph][gpu][edge-visibility][reference-compute]")
{
    CheckEdgeVisibilityParity({LUDUS_RG3_EDGE_VISIBILITY_NATIVE_DIRECTORY, "rg2_edge_visibility_native.lurgrt"}, true);
}
