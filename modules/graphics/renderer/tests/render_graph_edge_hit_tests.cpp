// Checked edge construction (scene_edge_hit.slang, issue 3941): raw GPU records of the edge_hit fixture against the
// CPU twin (scene_edge_hit.h) on the same packed scene and the same requests. Classifications, face identities,
// instances, generations and hierarchy cost match exactly; the error bound matches within binary32 rounding of the
// shader's sum (EDGE_ERROR_RELATIVE_TOLERANCE), and no case charges a ray query. The fixture runs once per traversal
// strategy; MakeEdgeHit reads the packed hierarchy under each.

#include "../src/internal/reference_data.h"
#include "../src/internal/scene_edge_hit.h"
#include "edge_hit_cases.h"
#include "edge_hit_scene.h"
#include "renderer_composite.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/scalar.hpp>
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
constexpr uint32 RECORD_WORDS = 7;
constexpr usize RECORD_UINTS = usize{RECORD_WORDS} * 4;
constexpr usize RECORD_BYTES = RECORD_UINTS * sizeof(uint32);
constexpr uint32 INVALID_INDEX = ~uint32{0};
// The shader sums three binary32 magnitudes and scales them once (four roundings) where the twin uses binary64.
constexpr float64 EDGE_ERROR_RELATIVE_TOLERANCE = 1e-6;
// The GPU and CPU UTD solvers place the diffraction point within this distance in metres on the unit wedge.
constexpr float64 UTD_POINT_TOLERANCE = 1e-5;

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

// One case's record, as the fixture's EdgeHitCaseRecord lays it out.
enum class RecordWord : uint8
{
    Result = 0,
    Identity = 1,
    Faces = 2,
    Point = 3,
    Error = 4,
    Request = 5,
    Queries = 6,
};
struct CaseRecord final
{
    StaticArray<uint32, RECORD_UINTS> Words{};
    [[nodiscard]] uint32 Get(RecordWord word, uint32 component) const
    {
        return Words[usize{static_cast<uint32>(word)} * 4 + component];
    }
    [[nodiscard]] float32 GetFloat(RecordWord word, uint32 component) const
    {
        return std::bit_cast<float32>(Get(word, component));
    }
};

// Run the fixture once and read every case record.
Array<CaseRecord> RunCases(const PackageLocation& location, bool isNative, const testing::EdgeHitScene& scene)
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
        FAIL("Checked edge construction parity requires a GPU adapter");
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
                            SCENE_REVISION,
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
            if (plan.Passes[pass].WorkItemCount == EDGE_HIT_CASE_COUNT)
            {
                resource = plan.Passes[pass].Buffer0;
            }
        }
        REQUIRE(resource != INVALID_INDEX);
        rhi::BufferHandle buffer;
        usize bufferBytes = 0;
        REQUIRE(graph.GetPersistentBuffer(resource, buffer, bufferBytes) == rhi::RasterStatus::Ready);
        const usize readBytes = RECORD_BYTES * EDGE_HIT_CASE_COUNT;
        REQUIRE(bufferBytes >= readBytes);
        Array<uint32> words;
        REQUIRE(words.TryResize(RECORD_UINTS * EDGE_HIT_CASE_COUNT) == true);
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
        REQUIRE(records.TryResize(EDGE_HIT_CASE_COUNT) == true);
        for (usize index = 0; index < EDGE_HIT_CASE_COUNT; ++index)
        {
            for (usize word = 0; word < RECORD_UINTS; ++word)
            {
                records[index].Words[word] = words[index * RECORD_UINTS + word];
            }
        }
    }
    return records;
}

void CheckEdgeHitParity(const PackageLocation& location, bool isNative)
{
    const testing::EdgeHitScene source;
    const Array<CaseRecord> records = RunCases(location, isNative, source);
    const core::UniquePtr<internal::ReferenceJob> job = testing::BuildEdgeHitReferenceScene(source);
    const internal::ReferenceSceneData& scene = job->Scene;
    const internal::EdgeHitGeneration generation{
        {static_cast<uint32>(SCENE_REVISION), static_cast<uint32>(SCENE_REVISION >> REVISION_HIGH_SHIFT)}};

    for (uint32 index = 0; index < EDGE_HIT_CASE_COUNT; ++index)
    {
        CAPTURE(index);
        const CaseRecord& record = records[index];
        CHECK(record.Get(RecordWord::Queries, 3) == index);
        // MakeEdgeHit and IsEdgeHitCurrent spend no ray query.
        CHECK(record.Get(RecordWord::Queries, 0) == 0);
        CHECK(record.Get(RecordWord::Queries, 1) == 0);

        // The shader built the request the C++ case table describes, from the same packed triangles.
        const testing::EdgeHitCase testCase = testing::MakeEdgeHitCase(scene, generation, index);
        internal::EdgeHitRequest request = testCase.Request;
        CHECK(record.Get(RecordWord::Request, 0) == request.TriangleIndex);
        CHECK(record.Get(RecordWord::Request, 1) == request.BeginCorner);
        CHECK(record.Get(RecordWord::Request, 2) == request.EndCorner);
        CHECK(record.Get(RecordWord::Request, 3) == request.StackCapacity);
        const math::Vector3 gpuPoint{record.GetFloat(RecordWord::Point, 0),
                                     record.GetFloat(RecordWord::Point, 1),
                                     record.GetFloat(RecordWord::Point, 2)};
        if (index == EDGE_HIT_CASE_UTD_POINT)
        {
            CHECK((record.Get(RecordWord::Point, 3) & EDGE_HIT_FLAG_UTD_DIFFRACTING) != 0);
            CHECK(math::Abs(static_cast<float64>(gpuPoint.X) - static_cast<float64>(request.PointWorld.X)) <=
                  UTD_POINT_TOLERANCE);
            CHECK(math::Abs(static_cast<float64>(gpuPoint.Y) - static_cast<float64>(request.PointWorld.Y)) <=
                  UTD_POINT_TOLERANCE);
            CHECK(math::Abs(static_cast<float64>(gpuPoint.Z) - static_cast<float64>(request.PointWorld.Z)) <=
                  UTD_POINT_TOLERANCE);
        }
        else
        {
            for (uint32 component = 0; component < 3; ++component)
            {
                const float32 expected = component == 0
                                             ? request.PointWorld.X
                                             : (component == 1 ? request.PointWorld.Y : request.PointWorld.Z);
                CHECK(record.Get(RecordWord::Point, component) == std::bit_cast<uint32>(expected));
            }
        }
        // Matched inputs: the twin repeats the shader's request with the shader's own point.
        request.PointWorld = gpuPoint;
        internal::EdgeHit hit;
        internal::EdgeHitSearchCost cost;
        const internal::EdgeHitStatus status = internal::MakeEdgeHit(scene, request, hit, cost);
        CHECK(status == testCase.Expected);
        CHECK(record.Get(RecordWord::Result, 0) == static_cast<uint32>(status));
        CHECK(record.Get(RecordWord::Result, 1) == hit.FaceCount);
        if (index != EDGE_HIT_CASE_DEFAULT_STACK)
        {
            CHECK(record.Get(RecordWord::Result, 2) == cost.NodeVisits);
            CHECK(record.Get(RecordWord::Result, 3) == cost.StackPeak);
        }
        CHECK(record.Get(RecordWord::Identity, 0) == hit.InstanceIndex);
        CHECK(record.Get(RecordWord::Identity, 1) == hit.SeedTriangleIndex);
        CHECK(record.Get(RecordWord::Identity, 2) == hit.BeginCorner);
        CHECK(record.Get(RecordWord::Identity, 3) == hit.EndCorner);
        CHECK(record.Get(RecordWord::Faces, 0) == hit.TriangleIndices[0]);
        CHECK(record.Get(RecordWord::Faces, 1) == hit.TriangleIndices[1]);
        CHECK(record.Get(RecordWord::Faces, 2) == hit.Generation[0]);
        CHECK(record.Get(RecordWord::Faces, 3) == hit.Generation[1]);
        CHECK(record.Get(RecordWord::Error, 3) == (hit.IsValid == true ? 1U : 0U));
        const StaticArray<float64, 3> cpuError{
            {hit.PositionErrorWorld.X, hit.PositionErrorWorld.Y, hit.PositionErrorWorld.Z}};
        for (uint32 component = 0; component < 3; ++component)
        {
            const float64 gpuError = static_cast<float64>(record.GetFloat(RecordWord::Error, component));
            CHECK(math::Abs(gpuError - cpuError[component]) <= cpuError[component] * EDGE_ERROR_RELATIVE_TOLERANCE);
        }

        const uint32 flags = record.Get(RecordWord::Point, 3) & ~EDGE_HIT_FLAG_UTD_DIFFRACTING;
        const bool isReady = status == internal::EdgeHitStatus::Ready;
        const uint32 expectedFlags =
            isReady == true ? EDGE_HIT_FLAG_POINT_UNCHANGED | EDGE_HIT_FLAG_CURRENT : EDGE_HIT_FLAG_OUTPUT_CLEARED;
        CHECK(flags == expectedFlags);
        CHECK(internal::IsEdgeHitCurrent(scene, generation, hit) == isReady);
    }
}
} // namespace

TEST_CASE("Checked edge construction records match the CPU twin with the compute BVH strategy",
          "[render-graph][gpu][edge-hit][reference-compute]")
{
    CheckEdgeHitParity({LUDUS_RG3_EDGE_HIT_BVH_DIRECTORY, "rg2_edge_hit_bvh.lurgrt"}, false);
}

TEST_CASE("Checked edge construction records match the CPU twin with the native query strategy",
          "[render-graph][gpu][edge-hit][reference-compute]")
{
    CheckEdgeHitParity({LUDUS_RG3_EDGE_HIT_NATIVE_DIRECTORY, "rg2_edge_hit_native.lurgrt"}, true);
}
