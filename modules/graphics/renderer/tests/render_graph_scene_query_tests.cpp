// Scene query interface v2 (scene_query.slang, issue 3682): raw GPU records of the scene_query_v2 fixture against the
// independent float64 full-scan oracle (scene_query_oracle.h) on masked holes, coincident instances, exact ties,
// closed intervals, misses, self-intersections, exclusions and visibility, plus the per-query budget charge and every
// hit record rejection. The fixture runs once per traversal strategy; the v2 triangle provider ignores the strategy.

#include "renderer_composite.h"
#include "scene_query_case_checks.h"
#include "scene_query_cases.h"
#include "scene_query_scene.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <new>
#include <string_view>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace testing = ludus::graphics::renderer::testing;
namespace threading = ludus::foundation::threading;

namespace
{
using testing::CaseRecord;
constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr uint64 COLD_TIMEOUT_NANOSECONDS = LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Milliseconds(1);
constexpr usize RECORD_UINTS = testing::SCENE_QUERY_CASE_RECORD_UINTS;
constexpr usize RECORD_BYTES = sizeof(CaseRecord);
constexpr uint32 INVALID_INDEX = ~uint32{0};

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

// Run the fixture once and read every case record.
Array<CaseRecord> RunCases(const PackageLocation& location, bool isNative, const testing::SceneQueryScene& scene)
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
        FAIL("Scene query v2 parity requires a GPU adapter");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::RayCapabilities capabilities;
    if (isNative == true && rhi::GetRayCapabilities(device, capabilities) == rhi::RasterStatus::Unsupported)
    {
        SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing is unavailable; the NativeQuery "
             "configuration cannot run");
    }
    Array<CaseRecord> records;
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
        renderer::RenderGraphReport report;
        finish(graph.Update({scene.Meshes.GetData(), scene.Meshes.GetSize()},
                            {scene.Items.GetData(), scene.Items.GetSize()},
                            {cameras.GetData(), cameras.GetSize()},
                            testing::SCENE_QUERY_CASE_REVISION,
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
        uint32 resource = INVALID_INDEX;
        for (usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
        {
            if (plan.Passes[pass].WorkItemCount == SCENE_QUERY_CASE_COUNT)
            {
                resource = plan.Passes[pass].Buffer0;
            }
        }
        REQUIRE(resource != INVALID_INDEX);
        rhi::BufferHandle buffer;
        usize bufferBytes = 0;
        REQUIRE(graph.GetPersistentBuffer(resource, buffer, bufferBytes) == rhi::RasterStatus::Ready);
        const usize readBytes = RECORD_BYTES * SCENE_QUERY_CASE_COUNT;
        REQUIRE(bufferBytes >= readBytes);
        Array<uint32> words;
        REQUIRE(words.TryResize(RECORD_UINTS * SCENE_QUERY_CASE_COUNT) == true);
        rhi::ReadbackTicket ticket;
        status = rhi::RequestBufferReadback(device, buffer, 0, readBytes, ticket);
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < COLD_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(POLL_INTERVAL);
            status = rhi::GetStatus(device, ticket);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(words.GetData()), readBytes) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
        REQUIRE(records.TryResize(SCENE_QUERY_CASE_COUNT) == true);
        for (usize index = 0; index < SCENE_QUERY_CASE_COUNT; ++index)
        {
            for (usize word = 0; word < RECORD_UINTS; ++word)
            {
                records[index].Words[word] = words[index * RECORD_UINTS + word];
            }
        }
    }
    return records;
}

void CheckSceneQueryParity(const PackageLocation& location, bool isNative, bool hasPackedTieOrder)
{
    const testing::SceneQueryScene source;
    const Array<CaseRecord> records = RunCases(location, isNative, source);

    testing::CheckSceneQueryCases(records, source, hasPackedTieOrder);
}
} // namespace

TEST_CASE("Scene query v2 records match the CPU oracle with the compute BVH strategy",
          "[render-graph][gpu][scene-query-v2][reference-compute]")
{
    CheckSceneQueryParity({LUDUS_RG3_SCENE_QUERY_V2_BVH_DIRECTORY, "rg2_scene_query_v2_bvh.lurgrt"}, false, true);
}

TEST_CASE("Scene query v2 records match the CPU oracle with the triangle loop strategy",
          "[render-graph][gpu][scene-query-v2][reference-compute]")
{
    CheckSceneQueryParity({LUDUS_RG3_SCENE_QUERY_V2_LOOP_DIRECTORY, "rg2_scene_query_v2_loop.lurgrt"}, false, true);
}

TEST_CASE("Scene query v2 records match the CPU oracle with the native query strategy",
          "[render-graph][gpu][scene-query-v2][reference-compute]")
{
    CheckSceneQueryParity({LUDUS_RG3_SCENE_QUERY_V2_NATIVE_DIRECTORY, "rg2_scene_query_v2_native.lurgrt"}, true, false);
}
