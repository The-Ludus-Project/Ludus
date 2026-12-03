#include "depth_separation_bits.h"
#include "fixture.h"
#include "renderer_composite.h"

#include <ludus/content/content.h>
#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/resources/scene.h>

#include <bit>
#include <string_view>

namespace
{
using namespace ludus::foundation;
using namespace ludus::depth_separation_fixture;
namespace content = ludus::content;
namespace format = content::render_graph_format;
namespace renderer = ludus::graphics::renderer;
namespace resources = ludus::resources;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;
LUDUS_DEFINE_LOG_CATEGORY(LOG_DEPTH_SEPARATION, "DepthSeparation");
constexpr usize MAX_INPUT_BYTES = 64 * 1024 * 1024;
constexpr time::Duration WAIT_BUDGET = time::Seconds(60);
constexpr usize SURFACE_COUNT = 2;
constexpr usize TRIANGLE_VERTEX_COUNT = 3;
constexpr usize CAPTURE_COUNT = 4;
using Pixel = StaticArray<uint8, COLOR_BYTES>;

template <typename Operation>
bool WaitFor(rhi::DeviceHandle device, Status status, Operation operation)
{
    time::Deadline deadline;
    if (deadline.Arm(time::Now(), WAIT_BUDGET) != time::TimeStatus::Ok)
    {
        return false;
    }
    while ((status == Status::Pending || status == Status::NotReady) && deadline.IsExpired(time::Now()) == false)
    {
        if (rhi::PollLifetime(device) != Status::Ready)
        {
            return false;
        }
        status = operation();
        threading::SleepFor(time::Milliseconds(1));
    }
    return status == Status::Ready;
}

bool LoadView(bool isReverse, renderer::ViewDescription& outView)
{
    content::Bytes bytes;
    constexpr usize CAMERA_BYTES = CAMERA_FLOATS * sizeof(uint32);
    if (content::ReadFile(".", "world-camera.bin", CAMERA_BYTES, bytes) != content::Status::Ok ||
        bytes.Data().size() != CAMERA_BYTES)
    {
        return false;
    }
    StaticArray<float32, CAMERA_FLOATS> values;
    for (usize i = 0; i < CAMERA_FLOATS; ++i)
    {
        uint32 bits = 0;
        if (TryReadLittleEndian({bytes.Data().data() + i * sizeof(bits), sizeof(bits)}, bits) == false)
        {
            return false;
        }
        values[i] = std::bit_cast<float32>(bits);
    }
    usize component = 0;
    for (math::Vector4& column : outView.WorldToClip.Columns)
    {
        column = {values[component], values[component + 1], values[component + 2], values[component + 3]};
        component += CAMERA_COLUMN_FLOATS;
        if (isReverse == false)
        {
            column.Z = column.W - column.Z;
        }
    }
    outView.CameraPosition = {values[component], values[component + 1], values[component + 2]};
    component += CAMERA_VECTOR_FLOATS;
    outView.CameraForward = {values[component], values[component + 1], values[component + 2]};
    outView.Depth = isReverse == true ? renderer::DepthConvention::ReverseZ : renderer::DepthConvention::Conventional;
    return true;
}

struct QuadScene final
{
    resources::SceneDefinition Cooked;
    StaticArray<renderer::SceneShaderMaterial, SURFACE_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, SURFACE_COUNT> Meshes{};
    StaticArray<renderer::RenderGraphItem, SURFACE_COUNT> Items{};
    StaticArray<uint32, SURFACE_COUNT> MaterialBindings{{0, 1}};

    bool Load()
    {
        content::Bytes bytes;
        if (content::ReadFile(".", "scene.luscn", MAX_INPUT_BYTES, bytes) != content::Status::Ok ||
            resources::SceneDefinition::Decode(bytes.Data().data(), bytes.Data().size(), Cooked) !=
                resources::Status::Ok ||
            Cooked.Objects.GetSize() != SURFACE_COUNT || Cooked.Lights.IsEmpty() == false)
        {
            return false;
        }
        for (uint32 surface = 0; surface < SURFACE_COUNT; ++surface)
        {
            const resources::SceneObject& object = Cooked.Objects[surface];
            const resources::SceneMesh& mesh = Cooked.Meshes[object.Mesh];
            const resources::SceneMaterial& material = Cooked.Materials[object.Material];
            const bool isFront = material.Emission.X > material.Emission.Y;
            const uint32 destination = isFront == true ? 0 : 1;
            if (Items[destination].SourceId != 0 || mesh.Positions.IsEmpty() == true)
            {
                return false;
            }
            // The glTF importer may bake placement into the cooked mesh.
            constexpr float32 MAX_COOKED_POSITION_ERROR_METRES = .00001F;
            const float32 expectedWorldZ = -(isFront == true ? FRONT_CENTRE_METRES : REAR_CENTRE_METRES);
            for (const math::Vector3& positionMesh : mesh.Positions)
            {
                const float32 positionWorldZ = math::TransformPoint(object.Transform, positionMesh).Z;
                if (math::Abs(positionWorldZ - expectedWorldZ) > MAX_COOKED_POSITION_ERROR_METRES)
                {
                    LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION,
                                    "Cooked quad has world z {} m, expected {} m",
                                    positionWorldZ,
                                    expectedWorldZ);
                    return false;
                }
            }
            Materials[destination].Emission = material.Emission;
            Materials[destination].BaseColor = material.Reflectance;
            Meshes[destination].Geometry = {mesh.Positions.GetData(),
                                            mesh.Positions.GetSize(),
                                            mesh.Indices.GetData(),
                                            mesh.Indices.GetSize()};
            Meshes[destination].Geometry.Normals = mesh.Normals.GetData();
            renderer::RenderGraphItem& item = Items[destination];
            item.SourceId = destination + 1;
            item.MeshIndex = destination;
            item.MeshToWorld = object.Transform;
            item.MaterialOverrides = {&MaterialBindings[destination], 1};
        }
        return true;
    }
};

bool ReadPixel(rhi::DeviceHandle device, rhi::TextureHandle texture, Pixel& outPixel)
{
    constexpr rhi::TextureRegion REGION{ .X = SAMPLE_X, .Y = SAMPLE_Y, .Width = 1, .Height = 1 };
    rhi::ReadbackTicket ticket;
    const Status requested = rhi::RequestTextureReadback(device, texture, REGION, outPixel.GetSize(), ticket);
    if (requested != Status::Pending)
    {
        LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION, "Pixel readback request failed ({})", static_cast<uint32>(requested));
        return false;
    }
    const bool hasBytes = WaitFor(device, Status::Pending, [&]() { return rhi::GetStatus(device, ticket); }) == true &&
                          rhi::CopyReadback(device, ticket, outPixel.GetData(), outPixel.GetSize()) == Status::Ready;
    return rhi::Release(device, ticket) == Status::Ready && hasBytes == true;
}

struct DepthReadback final
{
    rhi::BindingLayoutHandle Layout;
    rhi::RasterPipelineHandle Pipeline;
    rhi::BufferHandle Vertices;
    rhi::BufferHandle Indices;
    rhi::TextureHandle Output;

    bool Initialize(rhi::DeviceHandle device)
    {
        const rhi::RasterShaderDescription vertex = shaders::depth_separation_bits::Vertex();
        const rhi::RasterShaderDescription fragment = shaders::depth_separation_bits::Fragment();
        const rhi::RasterVertexStream stream{sizeof(math::Vector4), false};
        const rhi::RasterVertexAttribute attribute{0, 0, 0, rhi::RasterVertexFormat::Float4};
        rhi::RasterPipelineDescription description;
        description.Streams = {&stream, 1};
        description.Attributes = {&attribute, 1};
        description.Target = rhi::RasterTarget::Rgba8Unorm;
        constexpr float32 OVERSCAN = 3;
        const StaticArray<math::Vector4, TRIANGLE_VERTEX_COUNT> vertices{
            {{-1, -1, 0, 1}, {OVERSCAN, -1, 0, 1}, {-1, OVERSCAN, 0, 1}}};
        const StaticArray<uint32, TRIANGLE_VERTEX_COUNT> indices{{0, 1, 2}};
        if (rhi::CreateRasterShader(device, vertex, description.Vertex) != Status::Ready ||
            rhi::CreateRasterShader(device, fragment, description.Fragment) != Status::Ready ||
            rhi::CreateBindingLayout(device, fragment.Bindings, Layout) != Status::Ready)
        {
            return false;
        }
        description.Layout = Layout;
        return rhi::CreateRasterPipeline(device, description, Pipeline) == Status::Ready &&
               rhi::CreateBuffer(device,
                                 {rhi::BufferRole::Vertex, sizeof(vertices)},
                                 {reinterpret_cast<const uint8*>(vertices.GetData()), sizeof(vertices)},
                                 Vertices) == Status::Ready &&
               rhi::CreateBuffer(device,
                                 {rhi::BufferRole::Index32, sizeof(indices)},
                                 {reinterpret_cast<const uint8*>(indices.GetData()), sizeof(indices)},
                                 Indices) == Status::Ready &&
               rhi::CreateTexture(device, { .Width = WIDTH, .Height = HEIGHT, .Attachment = true }, {}, Output) ==
                   Status::Ready;
    }

    bool Read(rhi::DeviceHandle device, rhi::SurfaceHandle surface, rhi::TextureHandle texture, Pixel& outPixel) const
    {
        rhi::TextureViewHandle depth;
        if (rhi::CreateTextureView(device, texture, { .Aspect = rhi::TextureAspect::Depth }, depth) != Status::Ready)
        {
            return false;
        }
        const rhi::RasterBindingResource resource{ .Texture = depth };
        const rhi::RasterVertexSlice vertices{Vertices, 0, sizeof(math::Vector4) * TRIANGLE_VERTEX_COUNT};
        rhi::RasterDraw drawing;
        drawing.Pipeline = Pipeline;
        drawing.Vertices = {&vertices, 1};
        drawing.Indices = Indices;
        drawing.IndexCount = TRIANGLE_VERTEX_COUNT;
        drawing.VertexCount = TRIANGLE_VERTEX_COUNT;
        rhi::SubmissionToken completion;
        const Status bound = rhi::CreateBindingSet(device, Layout, {&resource, 1}, drawing.Bindings);
        if (bound != Status::Ready || rhi::BeginFrame(device, surface) != rhi::DeviceStatus::Ready)
        {
            LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION, "Could not bind the depth aspect and begin its readback frame");
            return false;
        }
        const Status pass = rhi::BeginRasterPass(device, { .Color = Output });
        const Status draw = pass == Status::Ready ? rhi::DrawIndexed(device, drawing) : pass;
        const Status ended = rhi::EndFrame(device, completion);
        if (pass != Status::Ready || draw != Status::Ready || ended != Status::Ready)
        {
            LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION,
                            "Depth packing failed (pass {}, draw {}, submission {})",
                            static_cast<uint32>(pass),
                            static_cast<uint32>(draw),
                            static_cast<uint32>(ended));
            return false;
        }
        return rhi::Destroy(device, drawing.Bindings) == Status::Ready &&
               rhi::Destroy(device, depth) == Status::Ready && ReadPixel(device, Output, outPixel) == true;
    }
};

uint32 FindResource(const renderer::RenderGraphPlan& plan, format::Aspect aspect)
{
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        if (plan.Resources[resource].Kind == aspect &&
            (aspect == format::Aspect::Depth || plan.Resources[resource].IsExported != 0))
        {
            return resource;
        }
    }
    return format::ABSENT;
}

bool Draw(rhi::DeviceHandle device,
          rhi::SurfaceHandle surface,
          const renderer::RenderGraphPackage& package,
          const renderer::ViewDescription& view,
          const QuadScene& scene,
          const char* packageName)
{
    renderer::RenderGraph graph;
    const renderer::RenderGraphPlan plan = package.GetPlan();
    const auto poll = [&]() { return graph.Poll(); };
    const renderer::RenderGraphPrograms programs =
        package.GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const uint32 depth = FindResource(plan, format::Aspect::Depth);
    const uint32 color = FindResource(plan, format::Aspect::Color);
    DepthReadback depthReadback;
    if (depth == format::ABSENT || color == format::ABSENT || programs.HasClusteredDeferred == false ||
        WaitFor(device, graph.Initialize(device, plan, programs, nullptr, WIDTH, HEIGHT), poll) == false ||
        graph.CanUseReverseDepth() == false || depthReadback.Initialize(device) == false)
    {
        LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION, "Graph or depth reader preparation failed for {}", packageName);
        return false;
    }
    rhi::DeviceInfo information;
    if (rhi::GetDeviceInfo(device, information) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    renderer::SceneShaderInputs inputs;
    inputs.Materials = scene.Materials.AsView();
    constexpr usize FIRST_PAIRED_CAPTURE = 2;
    for (usize capture = 0; capture < CAPTURE_COUNT; ++capture)
    {
        const usize first = capture % SURFACE_COUNT;
        StaticArray<renderer::RenderGraphItem, SURFACE_COUNT> items{{scene.Items[first], scene.Items[1 - first]}};
        items[0].SourceId = 1;
        items[1].SourceId = 2;
        const usize count = capture < FIRST_PAIRED_CAPTURE ? 1 : SURFACE_COUNT;
        const uint64 revision = capture + 1;
        renderer::RenderGraphReport report;
        const Status updated = graph.Update(scene.Meshes.AsView(),
                                            {items.GetData(), count},
                                            {&view, 1},
                                            revision,
                                            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                            report,
                                            &inputs,
                                            revision);
        rhi::SubmissionToken completion;
        if (WaitFor(device, updated, poll) == false ||
            WaitFor(device, graph.Render(surface, WIDTH, HEIGHT, completion), [&]() {
                return rhi::GetStatus(device, completion);
            }) == false)
        {
            LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION, "Draw {} failed for {}", capture, packageName);
            return false;
        }
        Pixel colorBytes;
        Pixel depthBytes;
        rhi::TextureHandle colorTexture;
        rhi::TextureHandle depthTexture;
        rhi::TextureAspect aspect;
        if (WaitFor(device, Status::NotReady, [&]() { return graph.GetExport(color, colorTexture, aspect); }) ==
                false ||
            aspect != rhi::TextureAspect::Color || ReadPixel(device, colorTexture, colorBytes) == false)
        {
            LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION, "Color readback failed for draw {} of {}", capture, packageName);
            return false;
        }
        if (WaitFor(device,
                    Status::NotReady,
                    [&]() { return graph.GetResourceAllocation(depth, depthTexture, aspect); }) == false ||
            aspect != rhi::TextureAspect::Depth ||
            depthReadback.Read(device, surface, depthTexture, depthBytes) == false)
        {
            LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION, "Depth readback failed for draw {} of {}", capture, packageName);
            return false;
        }
        uint32 depthBits = 0;
        if (TryReadLittleEndian(depthBytes.AsView(), depthBits) == false)
        {
            return false;
        }
        LUDUS_LOG_INFO(LOG_DEPTH_SEPARATION,
                       "DEPTH_SAMPLE {} {} {} {} {} {} {} {} {}",
                       packageName,
                       capture,
                       static_cast<uint32>(information.Startup.SelectedBackend),
                       WIDTH,
                       HEIGHT,
                       static_cast<uint32>(colorBytes[0]),
                       static_cast<uint32>(colorBytes[1]),
                       static_cast<uint32>(colorBytes[2]),
                       depthBits);
    }
    return true;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    constexpr int EXPECTED_ARGUMENT_COUNT = 3;
    if (argumentCount != EXPECTED_ARGUMENT_COUNT)
    {
        return 1;
    }
    const char* packageName = arguments[1];
    const std::string_view convention = arguments[2];
    if (convention != "reverse-Z" && convention != "conventional")
    {
        return 1;
    }
    logging::LogConfig logging;
    logging.EnableFile = false;
    logging::LogSystem::Initialize(logging);
    content::Bytes bytes;
    QuadScene scene;
    renderer::ViewDescription view;
    renderer::RenderGraphPackage package;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    bool isComplete = false;
    if (scene.Load() == false)
    {
        LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION, "Could not decode a two-quad scene from scene.luscn");
    }
    else if (LoadView(convention == "reverse-Z", view) == false)
    {
        LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION, "Could not decode the presented camera from world-camera.bin");
    }
    else if (content::ReadFile(".", packageName, MAX_INPUT_BYTES, bytes) != content::Status::Ok ||
             package.Decode({bytes.Data().data(), bytes.Data().size()}) != renderer::RenderGraphPackageStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION, "Could not decode graph package {}", packageName);
    }
    else
    {
        rhi::StartupInfo startup;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface, &startup);
        if (started == rhi::DeviceStatus::Ready)
        {
            isComplete = Draw(device, surface, package, view, scene, packageName);
        }
        else
        {
            LUDUS_LOG_ERROR(LOG_DEPTH_SEPARATION,
                            "Native adapter startup failed (status {}, error {})",
                            static_cast<uint32>(started),
                            static_cast<uint32>(startup.Error));
        }
    }
    rhi::Shutdown();
    logging::LogSystem::Shutdown();
    return isComplete == true ? 0 : 1;
}
