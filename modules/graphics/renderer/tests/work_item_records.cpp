#include "work_item_records.h"

#include "renderer_composite.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>

#include <new>

namespace ludus::graphics::renderer::testing
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace threading = ludus::foundation::threading;

namespace
{
constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr uint64 COLD_TIMEOUT_NANOSECONDS = LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Milliseconds(1);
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

core::UniquePtr<renderer::RenderGraphPackage> LoadPackage(const WorkItemPackage& location)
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
} // namespace

Array<uint8> RunWorkItemBytes(const WorkItemPackage& location,
                              bool isNative,
                              const WorkItemScene& scene,
                              usize recordBytes,
                              uint32 recordCount)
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
        FAIL("Work-item record fixtures require a GPU adapter");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::RayCapabilities capabilities;
    if (isNative == true && rhi::GetRayCapabilities(device, capabilities) == rhi::RasterStatus::Unsupported)
    {
        SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing is unavailable; the NativeQuery "
             "configuration cannot run");
    }
    Array<uint8> records;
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
        finish(graph.Update(scene.Meshes,
                            scene.Items,
                            {cameras.GetData(), cameras.GetSize()},
                            scene.SourceRevision,
                            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                            report,
                            scene.InputsOrNull));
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
            if (plan.Passes[pass].WorkItemCount == recordCount)
            {
                resource = plan.Passes[pass].Buffer0;
            }
        }
        REQUIRE(resource != INVALID_INDEX);
        rhi::BufferHandle buffer;
        usize bufferBytes = 0;
        REQUIRE(graph.GetPersistentBuffer(resource, buffer, bufferBytes) == rhi::RasterStatus::Ready);
        const usize readBytes = recordBytes * recordCount;
        REQUIRE(bufferBytes >= readBytes);
        REQUIRE(records.TryResize(readBytes) == true);
        rhi::ReadbackTicket ticket;
        status = rhi::RequestBufferReadback(device, buffer, 0, readBytes, ticket);
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < COLD_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(POLL_INTERVAL);
            status = rhi::GetStatus(device, ticket);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(device, ticket, records.GetData(), readBytes) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
    }
    return records;
}
} // namespace ludus::graphics::renderer::testing
