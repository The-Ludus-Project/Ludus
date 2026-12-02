#include "forward_lit.h"
#include "renderer_composite.h"

#include <ludus/content/content.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/resources/scene.h>

#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace content = ludus::content;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace graph = ludus::render_graph_packages::forward_lit;
using Status = rhi::RasterStatus;
LUDUS_DEFINE_LOG_CATEGORY(LOG_GLTF_DELIVERY, "gltf-delivery");

constexpr uint32 WIDTH = 128;
constexpr uint32 HEIGHT = 64;
constexpr usize ROW_BYTES = WIDTH * content::scene_format::TEXEL_BYTES;
// Admission limit for this one small qualification fixture.
constexpr usize MAX_FIXTURE_BYTES = 1024 * 1024;
constexpr uint64 WAIT_NANOSECONDS = 60 * time::NANOSECONDS_PER_SECOND;

template <typename Poll>
bool WaitUntilReady(Status status, const Poll& poll) noexcept
{
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < WAIT_NANOSECONDS)
    {
        threading::YieldThread();
        status = poll();
    }
    return status == Status::Ready;
}

bool ReadFrame(rhi::DeviceHandle device, rhi::TextureHandle texture) noexcept
{
    rhi::TextureRegion region;
    region.Width = WIDTH;
    region.Height = HEIGHT;
    rhi::ReadbackTicket ticket;
    const Status requested = rhi::RequestTextureReadback(device, texture, region, ROW_BYTES, ticket);
    if (requested != Status::Ready && requested != Status::Pending)
    {
        LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY, "Texture readback request failed ({})", static_cast<uint32>(requested));
        return false;
    }
    StaticArray<uint8, ROW_BYTES * HEIGHT> pixels;
    const bool isRead = WaitUntilReady(requested,
                                       [&] {
                                           static_cast<void>(rhi::PollLifetime(device));
                                           return rhi::GetStatus(device, ticket);
                                       }) == true &&
                        rhi::CopyReadback(device, ticket, pixels.GetData(), pixels.GetSize()) == Status::Ready;
    static_cast<void>(rhi::Release(device, ticket));
    if (isRead == false)
    {
        LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY, "Texture readback did not complete.");
        return false;
    }
    const content::Status saved =
        content::SaveFile(".", "gltf-frame.rgba", {pixels.GetData(), pixels.GetSize()}, nullptr);
    if (saved != content::Status::Ok)
    {
        LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY, "Cannot write gltf-frame.rgba ({})", static_cast<uint32>(saved));
        return false;
    }
    return true;
}

rhi::TextureCpuContent GetTexture(const ludus::resources::SceneTexture& texture) noexcept
{
    return {texture.Pixels.GetData(),
            texture.Pixels.GetSize(),
            texture.Pixels.GetSize() / texture.Height,
            texture.Width,
            texture.Height,
            texture.IsLinear == true ? rhi::RasterFormat::Rgba8Unorm : rhi::RasterFormat::Rgba8Srgb};
}

bool Draw(const ludus::resources::SceneDefinition& scene) noexcept
{
    namespace resources = ludus::resources;
    if (scene.Objects.GetSize() != 1)
    {
        return false;
    }
    const resources::SceneObject& object = scene.Objects[0];
    const resources::SceneMesh& sourceMesh = scene.Meshes[object.Mesh];
    const resources::SceneMaterial& source = scene.Materials[object.Material];
    if (source.EmissionTexture >= scene.Textures.GetSize() || source.SurfaceTexture >= scene.Textures.GetSize())
    {
        LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY, "The cooked Sign material is missing its emission or normal map.");
        return false;
    }
    renderer::RenderGraphMesh mesh;
    mesh.Geometry.Positions = sourceMesh.Positions.GetData();
    mesh.Geometry.VertexCount = sourceMesh.Positions.GetSize();
    mesh.Geometry.Indices = sourceMesh.Indices.GetData();
    mesh.Geometry.IndexCount = sourceMesh.Indices.GetSize();
    mesh.Geometry.Normals = sourceMesh.Normals.GetData();
    mesh.Geometry.Texcoords = sourceMesh.Texcoords.GetData();
    mesh.Geometry.Tangents = sourceMesh.Tangents.AsView();
    const uint32 materialIndex = 0;
    mesh.MaterialBindings = {&materialIndex, 1};
    renderer::RenderGraphItem item;
    item.SourceId = object.SourceId;
    item.MeshToWorld = object.Transform;
    renderer::SceneShaderMaterial material;
    material.BaseColor = source.Reflectance;
    material.Emission = source.Emission;
    material.NormalScale = source.NormalScale;
    material.Roughness = source.Roughness;
    material.Metallic = source.Metallic;
    material.EmissionTexture = GetTexture(scene.Textures[source.EmissionTexture]);
    material.SurfaceTexture = GetTexture(scene.Textures[source.SurfaceTexture]);
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};

    // A fixed orthographic camera lets the driver check where the actual
    // emissive quad lands. The World placement is never supplied by the oracle.
    constexpr float32 CAMERA_DISTANCE = 3;
    constexpr float32 CAMERA_X = 1.5F;
    constexpr float32 FAR_PLANE = 10;
    renderer::ViewDescription camera;
    camera.CameraPosition = {CAMERA_X, 0.5F, CAMERA_DISTANCE};
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    if (math::TryLookAt(camera.CameraPosition, {CAMERA_X, 0.5F, 0}, {0, 1, 0}, worldToView) !=
            math::MathStatus::Success ||
        math::TryOrthographicReverseZ(-2, 2, -1, 1, 0.5F, FAR_PLANE, viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    camera.WorldToClip = viewToClip * worldToView;
    camera.Depth = renderer::DepthConvention::ReverseZ;
    camera.OrthographicCamera = true;

    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    if (rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface) !=
        rhi::DeviceStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY, "Create a headless native Metal device for the fixture.");
        return false;
    }
    renderer::RenderGraph raster;
    const renderer::RenderGraphPlan plan = graph::MakePlan();
    const renderer::RenderGraphPrograms programs = graph::MakePrograms(ludus::shaders::renderer_composite::Vertex(),
                                                                       ludus::shaders::renderer_composite::Fragment());
    const auto poll = [&] { return raster.Poll(); };
    renderer::RenderGraphReport report;
    if (WaitUntilReady(raster.Initialize(device, plan, programs, nullptr, WIDTH, HEIGHT), poll) == false ||
        WaitUntilReady(raster.Update({&mesh, 1},
                                     {&item, 1},
                                     {&camera, 1},
                                     1,
                                     renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                     report,
                                     &inputs,
                                     1),
                       poll) == false)
    {
        LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY, "Forward-lit graph could not prepare the cooked Sign.");
        return false;
    }
    rhi::SubmissionToken completion;
    const Status rendered = raster.Render(surface, WIDTH, HEIGHT, completion);
    if ((rendered != Status::Ready && rendered != Status::Pending) ||
        WaitUntilReady(rhi::GetStatus(device, completion), [&] {
            static_cast<void>(rhi::PollLifetime(device));
            return rhi::GetStatus(device, completion);
        }) == false)
    {
        LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY, "Forward-lit submission failed ({})", static_cast<uint32>(rendered));
        return false;
    }
    for (usize index = 0; index < plan.Resources.GetSize(); ++index)
    {
        const content::render_graph_format::Resource& resource = plan.Resources[index];
        if (resource.IsExported != 0 && resource.Kind == content::render_graph_format::Aspect::Color)
        {
            rhi::TextureHandle texture;
            rhi::TextureAspect aspect;
            const Status exported = raster.GetExport(static_cast<uint32>(index), texture, aspect);
            if (exported != Status::Ready)
            {
                LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY,
                                "The color export is unavailable ({})",
                                static_cast<uint32>(exported));
                return false;
            }
            return ReadFrame(device, texture);
        }
    }
    LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY, "Forward-lit plan has no color export.");
    return false;
}

bool Run(std::string_view program) noexcept
{
    content::Bytes bytes;
    const usize filename = program.rfind('/');
    const std::string_view directory = filename == std::string_view::npos ? "." : program.substr(0, filename);
    String root;
    const bool isBundle = directory.ends_with("/Contents/MacOS");
    const std::string_view relativeRoot = isBundle == true ? "/../Resources/qualified-content" : "/qualified-content";
    if (root.TryAssign(directory) != StringStatus::Ok || root.TryAppend(relativeRoot) != StringStatus::Ok)
    {
        return false;
    }
    content::Status loaded = content::ReadFile(root.GetView(), "scene.luscn", MAX_FIXTURE_BYTES, bytes);
    if (loaded == content::Status::NotFound && isBundle == true && root.TryAssign(directory) == StringStatus::Ok &&
        root.TryAppend("/../../../qualified-content") == StringStatus::Ok)
    {
        loaded = content::ReadFile(root.GetView(), "scene.luscn", MAX_FIXTURE_BYTES, bytes);
    }
    if (loaded != content::Status::Ok)
    {
        LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY,
                        "Cannot read the admitted scene in {}. Build the project payload first.",
                        root.GetView());
        return false;
    }
    ludus::resources::SceneDefinition scene;
    if (ludus::resources::SceneDefinition::Decode(bytes.Data().data(), bytes.Data().size(), scene) !=
            ludus::resources::Status::Ok ||
        Draw(scene) == false)
    {
        LUDUS_LOG_ERROR(LOG_GLTF_DELIVERY, "The game could not render and read back the cooked Sign.");
        return false;
    }
    StaticArray<uint8, sizeof(uint32)> placement;
    return TryWriteLittleEndian(__builtin_bit_cast(uint32, scene.Objects[0].Transform.Translation.X),
                                placement.AsView()) == true &&
           content::SaveFile(".", "gltf-placement.bin", {placement.GetData(), placement.GetSize()}, nullptr) ==
               content::Status::Ok;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    logging::LogConfig configuration;
    configuration.EnableFile = false;
    logging::LogSystem::Initialize(configuration);
    constexpr int EDITOR_ARGUMENT_COUNT = 3;
    const bool isEditorPlay = argumentCount == EDITOR_ARGUMENT_COUNT && std::string_view(arguments[1]) == "--level" &&
                              std::string_view(arguments[2]) == "sign.world.json";
    const bool isSuccessful = (argumentCount == 1 || isEditorPlay == true) && Run(arguments[0]) == true;
    rhi::Shutdown();
    logging::LogSystem::Shutdown();
    return isSuccessful == true ? 0 : 1;
}
