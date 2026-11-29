// Installed SDK: identical masked/opaque overlap through the default graph's two configurations.
#include "masked_Default.h"
#include "masked_ZPrepass.h"
#include "renderer_composite.h"

#include <ludus/foundation/base/diagnostic.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace packages = ludus::render_graph_packages;
constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr usize TEXEL_BYTES = 4;
constexpr usize PIXEL_BYTES = usize{WIDTH} * HEIGHT * TEXEL_BYTES;
constexpr usize CORNER_COUNT = 3;
constexpr usize MATERIAL_COUNT = 3;
constexpr usize MASK_BYTES = TEXEL_BYTES * 2;
using Pixels = StaticArray<uint8, PIXEL_BYTES>;

bool Fail(std::string_view message) noexcept
{
    base::EmergencyReport(base::DiagnosticSeverity::Error, "SDK masked prepass", message);
    return false;
}

bool WaitForGraph(renderer::RenderGraph& inoutGraph, rhi::RasterStatus status) noexcept
{
    time::Deadline deadline;
    if (deadline.Arm(time::Now(), time::Seconds(120)) != time::TimeStatus::Ok)
    {
        return Fail("Cannot arm graph preparation deadline");
    }
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        status = inoutGraph.Poll();
    }
    return status == rhi::RasterStatus::Ready;
}

bool DrawAndRead(rhi::DeviceHandle device,
                 rhi::SurfaceHandle surface,
                 renderer::RenderGraph& inoutGraph,
                 Pixels& outPixels) noexcept
{
    if (rhi::BeginFrame(device, surface) != rhi::DeviceStatus::Ready ||
        inoutGraph.Encode(surface) != rhi::RasterStatus::Ready)
    {
        return Fail("Cannot acquire or encode the graph frame");
    }
    rhi::SubmissionToken completion;
    if (rhi::EndFrame(device, completion) != rhi::RasterStatus::Ready ||
        WaitForGraph(inoutGraph, inoutGraph.ConfirmSubmission(completion)) == false)
    {
        return Fail("Cannot submit or confirm graph frame");
    }
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    time::Deadline exportDeadline;
    if (exportDeadline.Arm(time::Now(), time::Seconds(120)) != time::TimeStatus::Ok)
    {
        return Fail("Cannot arm export deadline");
    }
    rhi::RasterStatus exported = inoutGraph.GetExport(0, texture, aspect);
    while ((exported == rhi::RasterStatus::Pending || exported == rhi::RasterStatus::NotReady) &&
           exportDeadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        static_cast<void>(inoutGraph.Poll());
        exported = inoutGraph.GetExport(0, texture, aspect);
    }
    if (exported != rhi::RasterStatus::Ready || aspect != rhi::TextureAspect::Color)
    {
        return Fail("Cannot read the submitted color export");
    }
    rhi::ReadbackTicket ticket;
    const rhi::RasterStatus requested = rhi::RequestTextureReadback(device,
                                                                    texture,
                                                                    { .Width = WIDTH, .Height = HEIGHT },
                                                                    usize{WIDTH} * TEXEL_BYTES,
                                                                    ticket);
    if (requested != rhi::RasterStatus::Ready && requested != rhi::RasterStatus::Pending)
    {
        return Fail("Cannot request color readback");
    }
    time::Deadline deadline;
    if (deadline.Arm(time::Now(), time::Seconds(120)) != time::TimeStatus::Ok)
    {
        return Fail("Cannot arm readback deadline");
    }
    rhi::RasterStatus copied = rhi::RasterStatus::Pending;
    while ((copied == rhi::RasterStatus::Pending || copied == rhi::RasterStatus::NotReady) &&
           deadline.IsExpired(time::Now()) == false)
    {
        copied = rhi::CopyReadback(device, ticket, outPixels.GetData(), outPixels.GetSize());
        threading::SleepFor(time::Milliseconds(1));
    }
    const rhi::RasterStatus released = rhi::Release(device, ticket);
    return copied == rhi::RasterStatus::Ready && released == rhi::RasterStatus::Ready;
}

bool RunPair(rhi::DeviceHandle device, rhi::SurfaceHandle surface) noexcept
{
    const StaticArray<math::Vector3, CORNER_COUNT> positionsMesh{{{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}}};
    const StaticArray<math::Vector3, CORNER_COUNT> normalsMesh{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    const StaticArray<math::Vector2, CORNER_COUNT> texcoordsUv{{{0, 0}, {1, 0}, {.5F, 1}}};
    const StaticArray<uint32, CORNER_COUNT> indices{{0, 1, 2}};
    const StaticArray<uint8, MASK_BYTES> mask{{255, 255, 255, 0, 255, 255, 255, 255}};
    const StaticArray<uint32, MATERIAL_COUNT> bindings{{0, 1, 2}};
    StaticArray<renderer::RenderGraphMesh, MATERIAL_COUNT> meshes{};
    StaticArray<renderer::RenderGraphItem, MATERIAL_COUNT> items{};
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> materials{};
    for (usize index = 0; index < MATERIAL_COUNT; ++index)
    {
        meshes[index].Geometry.Positions = positionsMesh.GetData();
        meshes[index].Geometry.Normals = normalsMesh.GetData();
        meshes[index].Geometry.Texcoords = texcoordsUv.GetData();
        meshes[index].Geometry.VertexCount = CORNER_COUNT;
        meshes[index].Geometry.Indices = indices.GetData();
        meshes[index].Geometry.IndexCount = CORNER_COUNT;
        meshes[index].MaterialBindings = {&bindings[index], 1};
        items[index].SourceId = index + 1;
        items[index].MeshIndex = static_cast<uint32>(index);
        materials[index].BaseColor = {};
        materials[index].ShouldRegisterRasterMeshLight = false;
    }
    items[0].MeshToWorld.Translation.Z = -.25F;
    items[2].MeshToWorld.Translation.Z = .25F;
    materials[0].Emission = {.25F, 0, 0};
    materials[1].Emission = {0, .5F, 0};
    materials[2].Emission = {0, 0, .75F};
    materials[2].IsAlphaMasked = true;
    materials[2].ColorTexture = {mask.GetData(), mask.GetSize(), MASK_BYTES, 2, 1, rhi::RasterFormat::Rgba8Srgb};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    renderer::ViewDescription camera;
    camera.Depth = renderer::DepthConvention::ReverseZ;
    camera.OrthographicCamera = true;
    Pixels ordinary;
    for (usize configuration = 0; configuration < 2; ++configuration)
    {
        renderer::RenderGraph graph;
        const renderer::RenderGraphPrograms programs =
            configuration == 0
                ? packages::masked_Default::MakePrograms(ludus::shaders::renderer_composite::Vertex(),
                                                         ludus::shaders::renderer_composite::Fragment())
                : packages::masked_ZPrepass::MakePrograms(ludus::shaders::renderer_composite::Vertex(),
                                                          ludus::shaders::renderer_composite::Fragment());
        const renderer::RenderGraphPlan plan =
            configuration == 0 ? packages::masked_Default::MakePlan() : packages::masked_ZPrepass::MakePlan();
        if (WaitForGraph(graph, graph.Initialize(device, plan, programs, nullptr, WIDTH, HEIGHT)) == false)
        {
            return Fail("Cannot initialize installed graph programs");
        }
        renderer::RenderGraphReport report;
        if (WaitForGraph(graph,
                         graph.Update({meshes.GetData(), meshes.GetSize()},
                                      {items.GetData(), items.GetSize()},
                                      {&camera, 1},
                                      1,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      report,
                                      &inputs,
                                      1)) == false)
        {
            return Fail("Cannot prepare identical masked scene");
        }
        Pixels pixels;
        if (DrawAndRead(device, surface, graph, pixels) == false)
        {
            return Fail("Cannot draw or read installed graph");
        }
        constexpr usize HOLE_PIXEL = (usize{32} * WIDTH + 40) * TEXEL_BYTES;
        constexpr usize SOLID_PIXEL = (usize{32} * WIDTH + 56) * TEXEL_BYTES;
        if (pixels[HOLE_PIXEL + 1] == 0 || pixels[HOLE_PIXEL + 2] != 0 || pixels[SOLID_PIXEL + 2] == 0 ||
            pixels[SOLID_PIXEL + 1] != 0)
        {
            return Fail("Known hole or solid pixel has the wrong winner");
        }
        if (configuration == 0)
        {
            ordinary = pixels;
        }
        else if (pixels != ordinary)
        {
            return Fail("Default and ZPrepass installed images differ");
        }
    }
    return true;
}
} // namespace

int main()
{
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    if (rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface) !=
        rhi::DeviceStatus::Ready)
    {
        return 1;
    }
    const bool hasPassed = RunPair(device, surface);
    const rhi::DeviceStatus destroyed = rhi::DestroyDevice(device);
    return hasPassed == true && destroyed == rhi::DeviceStatus::Ready ? 0 : 1;
}
