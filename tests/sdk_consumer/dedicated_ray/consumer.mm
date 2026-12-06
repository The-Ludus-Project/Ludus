// Run with the source-tree SDK and after installing it. The Metal queue gate
// makes the first trace remain in flight while the second binds its own table.
#include "renderer_composite.h"

#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/native_interop.h>
#include <ludus/graphics/rhi/ray.h>

#include <string>

#import <Metal/Metal.h>

namespace
{
using namespace ludus::foundation;
namespace format = ludus::content::render_graph_format;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace composite = ludus::shaders::renderer_composite;
using Status = rhi::RasterStatus;

constexpr logging::LogCategory LOG_RAY{"DedicatedRay"};
constexpr uint32 EXTENT = 2;
constexpr usize PIXEL_COUNT = static_cast<usize>(EXTENT) * EXTENT;
constexpr usize ACCUMULATION_WORD_COUNT = PIXEL_COUNT * renderer::RENDER_GRAPH_ACCUMULATION_WORDS;
constexpr uint64 TIMEOUT_NANOSECONDS = 120 * time::NANOSECONDS_PER_SECOND;
constexpr int SKIPPED = 77;
constexpr float32 FRONT_RECORD = .25F;
constexpr float32 REAR_RECORD = .75F;

template <typename Poll>
bool WaitUntilReady(std::string_view operation, Status status, Poll poll)
{
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < TIMEOUT_NANOSECONDS)
    {
        threading::SleepFor(time::Milliseconds(1));
        status = poll();
    }
    if (status != Status::Ready)
    {
        LUDUS_LOG_ERROR(LOG_RAY, "{} returned status {}", operation, static_cast<uint32>(status));
    }
    return status == Status::Ready;
}

bool LoadPackage(std::string_view path, renderer::RenderGraphPackage& outPackage)
{
    const usize separator = path.find_last_of('/');
    filesystem::Directory directory;
    filesystem::File file;
    Array<uint8> bytes;
    if (separator == std::string_view::npos || directory.Open(path.substr(0, separator)).Succeeded() == false ||
        directory.OpenRead(path.substr(separator + 1), file).Succeeded() == false ||
        file.Size() > format::MAX_PACKAGE_BYTES || bytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return false;
    }
    const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
    return read.Outcome.Succeeded() == true && read.BytesRead == bytes.GetSize() &&
           outPackage.Decode(bytes) == renderer::RenderGraphPackageStatus::Ready;
}

bool Prepare(rhi::DeviceHandle device,
             const renderer::RenderGraphPackage& package,
             bool isForegroundOpaque,
             renderer::RenderGraph& outGraph)
{
    const renderer::RenderGraphPrograms programs = package.GetPrograms(composite::Vertex(), composite::Fragment());
    if (WaitUntilReady("preparing pipeline",
                       outGraph.Initialize(device, package.GetPlan(), programs, nullptr, EXTENT, EXTENT),
                       [&] { return outGraph.Poll(); }) == false)
    {
        return false;
    }
    constexpr usize TRIANGLE_CORNERS = 3;
    constexpr float32 FRONT_DISTANCE_WORLD = .25F;
    constexpr float32 REAR_DISTANCE_WORLD = .75F;
    const StaticArray<math::Vector3, TRIANGLE_CORNERS> positionsMesh{{{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}}};
    const StaticArray<uint32, TRIANGLE_CORNERS> indices{{0, 1, 2}};
    const StaticArray<math::Vector2, TRIANGLE_CORNERS> texcoords{{{0, 0}, {1, 0}, {.5F, 1}}};
    constexpr usize RGBA_CHANNELS = 4;
    constexpr uint8 WHITE_CHANNEL = 255;
    const StaticArray<uint8, RGBA_CHANNELS> transparentTexel{{WHITE_CHANNEL, WHITE_CHANNEL, WHITE_CHANNEL, 0}};
    const StaticArray<uint32, 2> bindings{{0, 1}};
    StaticArray<renderer::RenderGraphMesh, 2> meshes{};
    StaticArray<renderer::RenderGraphItem, 2> items{};
    StaticArray<renderer::SceneShaderMaterial, 2> materials{};
    for (uint32 index = 0; index < meshes.GetSize(); ++index)
    {
        meshes[index].Geometry = {positionsMesh.GetData(),
                                  positionsMesh.GetSize(),
                                  indices.GetData(),
                                  indices.GetSize()};
        meshes[index].Geometry.Texcoords = texcoords.GetData();
        meshes[index].MaterialBindings = {&bindings[index], 1};
        items[index].SourceId = index + 1;
        items[index].MeshIndex = index;
    }
    items[0].MeshToWorld.Translation.Z = FRONT_DISTANCE_WORLD;
    items[1].MeshToWorld.Translation.Z = REAR_DISTANCE_WORLD;
    materials[0].BaseColor = {FRONT_RECORD, 0, 0};
    materials[1].BaseColor = {REAR_RECORD, 0, 0};
    if (isForegroundOpaque == false)
    {
        materials[0].IsAlphaMasked = true;
        materials[0].ColorTexture = {transparentTexel.GetData(),
                                     transparentTexel.GetSize(),
                                     transparentTexel.GetSize(),
                                     1,
                                     1,
                                     rhi::RasterFormat::Rgba8Unorm};
    }
    renderer::SceneShaderInputs inputs;
    inputs.Materials = materials;
    renderer::ViewDescription camera;
    camera.OrthographicCamera = true;
    renderer::RenderGraphReport report;
    return WaitUntilReady("preparing two-triangle scene",
                          outGraph.Update(meshes,
                                          items,
                                          {&camera, 1},
                                          1,
                                          renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                          report,
                                          &inputs),
                          [&] { return outGraph.Poll(); }) &&
           WaitUntilReady("preparing trace bindings", outGraph.PrepareEncoding(), [&] {
               return outGraph.PrepareEncoding();
           });
}

bool CheckOutput(rhi::DeviceHandle device, const renderer::RenderGraph& graph, bool isForegroundOpaque)
{
    StaticArray<math::Vector4, ACCUMULATION_WORD_COUNT> words{};
    rhi::BufferHandle buffer;
    if (graph.GetAccumulation(0, buffer) != Status::Ready)
    {
        return false;
    }
    rhi::ReadbackTicket ticket;
    const Status requested = rhi::RequestBufferReadback(device, buffer, 0, sizeof(words), ticket);
    if (WaitUntilReady("reading the accumulation", requested, [&] { return rhi::GetStatus(device, ticket); }) == false)
    {
        return false;
    }
    const Status copied = rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(words.GetData()), sizeof(words));
    if (rhi::Release(device, ticket) != Status::Ready || copied != Status::Ready)
    {
        return false;
    }
    constexpr float32 FIRST_SENTINEL_AFTER_HIT = 18;
    constexpr float32 SECOND_SENTINEL_AFTER_HIT = 30;
    for (usize pixel = 0; pixel < PIXEL_COUNT; ++pixel)
    {
        const math::Vector4 actual = words[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
        const math::Vector3 expected{isForegroundOpaque == true ? FRONT_RECORD : REAR_RECORD,
                                     isForegroundOpaque == true ? 1.0F : 0.0F,
                                     pixel % EXTENT == 0 ? FIRST_SENTINEL_AFTER_HIT : SECOND_SENTINEL_AFTER_HIT};
        if (math::Vector3{actual.X, actual.Y, actual.Z} != expected)
        {
            LUDUS_LOG_ERROR(LOG_RAY,
                            "Pixel {} yielded ({}, {}, {}), expected ({}, {}, {})",
                            pixel,
                            actual.X,
                            actual.Y,
                            actual.Z,
                            expected.X,
                            expected.Y,
                            expected.Z);
            return false;
        }
    }
    return true;
}

struct QueueGate final
{
    id<MTLSharedEvent> EventOrNull = nil;
    rhi::NativeDeviceLease Lease;

    ~QueueGate()
    {
        // Unblock already accepted work before any graph or device is destroyed.
        EventOrNull.signaledValue = 1;
        static_cast<void>(rhi::ReleaseNativeDevice(Lease));
    }

    bool Close(rhi::DeviceHandle device)
    {
        rhi::NativeDeviceInfo native;
        if (rhi::AcquireNativeDevice(device, Lease) != Status::Ready ||
            rhi::GetNativeDeviceInfo(Lease, native) != Status::Ready || native.Identity.Api != rhi::Backend::Metal)
        {
            return false;
        }
        id<MTLDevice> metalDevice = (__bridge id<MTLDevice>)native.Identity.Device.GetObject();
        id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)native.Identity.CommandQueue.GetObject();
        EventOrNull = [metalDevice newSharedEvent];
        id<MTLCommandBuffer> waitOrNull = [queue commandBuffer];
        if (EventOrNull == nil || waitOrNull == nil)
        {
            return false;
        }
        [waitOrNull encodeWaitForEvent:EventOrNull value:1];
        [waitOrNull commit];
        return true;
    }
};

bool TraceBoth(rhi::DeviceHandle device, rhi::SurfaceHandle surface, const renderer::RenderGraphPackage& package)
{
    LUDUS_LOG_INFO(LOG_RAY,
                   "Tracing masked and opaque scenes with {}",
                   renderer::RequiresNativeRayPipeline(package.GetPlan()) == true ? "dedicated stages"
                                                                                  : "inline queries");
    renderer::RenderGraph masked;
    renderer::RenderGraph opaque;
    if (Prepare(device, package, false, masked) == false || Prepare(device, package, true, opaque) == false)
    {
        return false;
    }
    rhi::SubmissionToken first;
    rhi::SubmissionToken second;
    {
        QueueGate gate;
        if (gate.Close(device) == false || masked.Render(surface, EXTENT, EXTENT, first) != Status::Ready ||
            rhi::GetStatus(device, first) != Status::Pending ||
            opaque.Render(surface, EXTENT, EXTENT, second) != Status::Ready ||
            rhi::GetStatus(device, first) != Status::Pending || rhi::GetStatus(device, second) != Status::Pending)
        {
            LUDUS_LOG_ERROR(LOG_RAY, "Failed to record both traces with the first held in flight");
            return false;
        }
    }
    return WaitUntilReady("completing the masked trace",
                          Status::Pending,
                          [&] { return rhi::GetStatus(device, first); }) &&
           WaitUntilReady("completing the opaque trace",
                          Status::Pending,
                          [&] { return rhi::GetStatus(device, second); }) &&
           CheckOutput(device, masked, false) && CheckOutput(device, opaque, true);
}

bool RejectMisplacedFunctionTables(rhi::DeviceHandle device, const renderer::RenderGraphPackage& package)
{
    const renderer::RenderGraphPrograms programs = package.GetPrograms(composite::Vertex(), composite::Fragment());
    // Move one compiler-owned buffer argument without changing reflection, entry points or linked symbols.
    // Buffer 13 is vacant in this fixture.
    for (const std::string_view binding : {"[[buffer(11)]]", "[[buffer(12)]]"})
    {
        rhi::RasterShaderDescription description = programs.NativeRayStages;
        std::string source{description.Artifact.Msl};
        const usize position = source.find(binding);
        if (position == std::string::npos)
        {
            return false;
        }
        source.replace(position, binding.size(), "[[buffer(13)]]");
        description.Artifact.Msl = source;
        rhi::RasterShaderHandle shader;
        rhi::BindingLayoutHandle layout;
        rhi::ComputePipelineHandle pipeline;
        const bool hasShader = rhi::CreateRasterShader(device, description, shader) == Status::Ready;
        const bool hasLayout = rhi::CreateBindingLayout(device, description.Bindings, layout) == Status::Ready;
        const bool wasRejected =
            hasShader == true && hasLayout == true &&
            rhi::CreateComputePipeline(device, { .Shader = shader, .Layout = layout }, pipeline) == Status::Failed;
        static_cast<void>(rhi::Destroy(device, pipeline));
        static_cast<void>(rhi::Destroy(device, layout));
        static_cast<void>(rhi::Destroy(device, shader));
        if (wasRejected == false)
        {
            LUDUS_LOG_ERROR(LOG_RAY, "Native pipeline accepted an incorrect table binding {}", binding);
            return false;
        }
    }
    return true;
}

int Run()
{
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Preferred.RayQueries = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo failure;
    if (rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, device, surface, &failure) !=
        rhi::DeviceStatus::Ready)
    {
        return failure.Error == rhi::StartupError::AdapterUnavailable ? SKIPPED : 1;
    }
    rhi::RayCapabilities capabilities;
    const Status status = rhi::GetRayCapabilities(device, capabilities);
    if (status == Status::Unsupported || (status == Status::Ready && capabilities.RayPipelines == false))
    {
        LUDUS_LOG_INFO(LOG_RAY,
                       "[capability-unavailable:ray-pipelines] Native ray pipelines unavailable on this Metal adapter");
        return SKIPPED;
    }
    renderer::RenderGraphPackage hardware;
    renderer::RenderGraphPackage query;
    if (status != Status::Ready || LoadPackage(LUDUS_DEDICATED_RAY_HARDWARE, hardware) == false ||
        LoadPackage(LUDUS_DEDICATED_RAY_QUERY, query) == false ||
        renderer::RequiresNativeRayPipeline(hardware.GetPlan()) == false ||
        renderer::RequiresNativeRayPipeline(query.GetPlan()) == true)
    {
        LUDUS_LOG_ERROR(LOG_RAY, "Invalid dedicated-ray fixture or runtime package");
        return 1;
    }
    return RejectMisplacedFunctionTables(device, hardware) && TraceBoth(device, surface, query) &&
                   TraceBoth(device, surface, hardware)
               ? 0
               : 1;
}
} // namespace

int main()
{
    @autoreleasepool
    {
        static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
        const int result = Run();
        rhi::Shutdown();
        static_cast<void>(logging::LogSystem::Shutdown());
        return result;
    }
}
