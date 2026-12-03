#include "renderer_authored.h"
#include "renderer_authored_shadow.h"
#include "renderer_clustered_authored_shadow.h"
#include "renderer_clustered_clear_coat_trial.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_output.h"
#include "renderer_shadow.h"

#include <ludus/content/content.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/environment.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/resources/scene.h>

#include <span>
#include <string_view>

using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace content = ludus::content;
namespace format = ludus::content::scene_format;
namespace resources = ludus::resources;
namespace
{
constexpr uint32 AUTHORED_BINDING_COUNT = 11;
constexpr uint64 PREPARATION_DEADLINE_TICKS = 10 * time::NANOSECONDS_PER_SECOND;

rhi::RasterStatus
WaitForMaterialProgram(rr::Renderer& inoutRenderer, rhi::RasterStatus status, rr::MaterialProgram program)
{
    const uint64 start = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - start < PREPARATION_DEADLINE_TICKS)
    {
        threading::YieldThread();
        status = inoutRenderer.GetStatus(program);
    }
    return status;
}
constexpr uint32 REPLAY_EXTENT = 64;
constexpr usize PIXEL_BYTES = 4;
constexpr usize REPLAY_ROW_BYTES = REPLAY_EXTENT * PIXEL_BYTES;
constexpr usize REPLAY_BYTES = REPLAY_EXTENT * REPLAY_ROW_BYTES;
constexpr uint32 REPLAY_OBJECT_COUNT = 2;
constexpr float32 EDITED_COAT_ETA = 1.75F;
constexpr int32 REPLAY_FAILED = 9;
using ReplayPixels = StaticArray<uint8, REPLAY_BYTES>;

bool LoadReplayScene(const char* path, resources::SceneDefinition& outScene)
{
    constexpr usize FIXTURE_BYTE_LIMIT = 1024 * 1024;
    content::Bytes bytes;
    if (content::ReadFile(".", std::string_view(path), FIXTURE_BYTE_LIMIT, bytes) != content::Status::Ok)
    {
        return false;
    }
    const std::span<const uint8> data = bytes.Data();
    return resources::SceneDefinition::Decode(data.data(), data.size(), outScene) == resources::Status::Ok;
}

uint64 FindEditedSlot(const resources::SceneDefinition& scene)
{
    for (const resources::SceneObject& object : scene.Objects)
    {
        const resources::SceneMaterial& material = scene.Materials[object.Material];
        if (material.Scattering.Model == format::MaterialModel::CoatedDiffuse &&
            material.Scattering.CoatingEta == EDITED_COAT_ETA)
        {
            return object.SourceId;
        }
    }
    return 0;
}

template <typename Query>
bool WaitForReady(const Query& query)
{
    const uint64 start = time::NowTicks();
    rhi::RasterStatus status = query();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - start < PREPARATION_DEADLINE_TICKS)
    {
        threading::YieldThread();
        status = query();
    }
    return status == rhi::RasterStatus::Ready;
}

// Draw the edited slot in both cooked snapshots, through the installed recipe. The sibling overlaps
// it in the fixture. Use the selected slot's original geometry, saved camera and authored lighting.
bool RenderSavedSlot(rr::Renderer& inoutRenderer,
                     rhi::DeviceHandle device,
                     rhi::SurfaceHandle surface,
                     rr::MaterialProgram program,
                     const resources::SceneDefinition& scene,
                     uint64 sourceId,
                     ReplayPixels& outPixels)
{
    if (scene.Objects.GetSize() != REPLAY_OBJECT_COUNT || scene.Lights.GetSize() != 1 || scene.Environment.Width != 0)
    {
        return false;
    }
    const resources::SceneLight& sourceLight = scene.Lights[0];
    if (sourceLight.Kind != resources::SceneLightKind::Directional || sourceLight.IsEnabled == false)
    {
        return false;
    }
    const resources::SceneObject* objectOrNull = nullptr;
    for (const resources::SceneObject& object : scene.Objects)
    {
        if (object.SourceId == sourceId)
        {
            objectOrNull = &object;
            break;
        }
    }
    if (objectOrNull == nullptr)
    {
        return false;
    }
    const resources::SceneMaterial& source = scene.Materials[objectOrNull->Material];
    if (source.Scattering.Model != format::MaterialModel::CoatedDiffuse || source.IsAlphaMasked == true)
    {
        return false;
    }
    rr::DirectLight light;
    light.SourceId = sourceLight.SourceId;
    light.Direction = sourceLight.DirectionWorld;
    light.Intensity =
        math::Max(sourceLight.IntensityRgb.X, math::Max(sourceLight.IntensityRgb.Y, sourceLight.IntensityRgb.Z));
    if (light.Intensity == 0)
    {
        return false;
    }
    light.Color = sourceLight.IntensityRgb / light.Intensity;
    const rr::LightClusterDescription clusters;
    rr::LitMaterialDescription material;
    material.Surface.Tint = {source.Reflectance.X, source.Reflectance.Y, source.Reflectance.Z, 1};
    material.Roughness = source.Roughness;
    material.Scattering = source.Scattering;
    material.AreAuthoredInputsEnabled = true;
    material.EnvironmentRadiance = scene.Environment.Rgb;
    material.EnvironmentIrradiance = scene.Environment.Rgb * math::kPiF;
    material.Lights = &light;
    material.LightCount = 1;
    material.Clusters = &clusters;
    if (source.Texture != format::NO_TEXTURE)
    {
        const resources::SceneTexture& texture = scene.Textures[source.Texture];
        const rhi::RasterFormat textureFormat =
            texture.IsLinear == true ? rhi::RasterFormat::Rgba8Unorm : rhi::RasterFormat::Rgba8Srgb;
        const rhi::TextureUpload upload{{texture.Pixels.GetData(), texture.Pixels.GetSize()},
                                        static_cast<usize>(texture.Width) * PIXEL_BYTES};
        material.Surface.Sampler.Filter = rhi::RasterFilter::Linear;
        material.Surface.Sampler.U = source.Repeat == true ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
        material.Surface.Sampler.V = material.Surface.Sampler.U;
        if (rhi::CreateTexture(device,
                               {texture.Width, texture.Height, textureFormat},
                               upload,
                               material.Surface.Texture) != rhi::RasterStatus::Ready)
        {
            return false;
        }
    }

    const resources::SceneMesh& mesh = scene.Meshes[objectOrNull->Mesh];
    rr::MeshDescription geometry{mesh.Positions.GetData(),
                                 mesh.Positions.GetSize(),
                                 mesh.Indices.GetData(),
                                 mesh.Indices.GetSize()};
    geometry.Normals = mesh.Normals.GetData();
    geometry.Texcoords = mesh.Texcoords.GetData();
    rr::SceneItem item;
    item.Transform = objectOrNull->Transform;
    item.SourceId = sourceId;
    rr::LightSelection selection;
    const rhi::RasterStatus created = inoutRenderer.CreateLitMaterial(program, material, item.Surface, selection);
    if ((created != rhi::RasterStatus::Ready && created != rhi::RasterStatus::Pending) ||
        WaitForReady([&]() { return inoutRenderer.GetStatus(item.Surface); }) == false ||
        inoutRenderer.CreateMesh(geometry, item.Geometry) != rhi::RasterStatus::Ready)
    {
        return false;
    }
    constexpr float32 NEAR_METRES = 0.01F;
    constexpr float32 FAR_METRES = 100;
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    if (math::TryLookAt(scene.Eye, scene.Target, scene.Up, worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(scene.VerticalFov, 1, NEAR_METRES, FAR_METRES, viewToClip) !=
            math::MathStatus::Success)
    {
        return false;
    }
    rr::ViewDescription view;
    view.WorldToClip = viewToClip * worldToView;
    view.CameraPosition = scene.Eye;
    view.Depth = rr::DepthConvention::ReverseZ;
    rr::Snapshot snapshot;
    rr::PreparedView prepared;
    rr::ViewReport report;
    if (inoutRenderer.CreateSnapshot(&item, 1, snapshot) != rhi::RasterStatus::Ready)
    {
        return false;
    }
    const rhi::RasterStatus preparedStatus = inoutRenderer.PrepareView(snapshot, view, prepared, report);
    rhi::TextureHandle target;
    if ((preparedStatus != rhi::RasterStatus::Ready && preparedStatus != rhi::RasterStatus::Pending) ||
        WaitForReady([&]() { return inoutRenderer.GetStatus(prepared); }) == false || report.Visible != 1 ||
        rhi::CreateTexture(device,
                           {
                               .Width = REPLAY_EXTENT,
                               .Height = REPLAY_EXTENT,
                               .Format = rhi::RasterFormat::Rgba8Unorm,
                               .Attachment = true,
                           },
                           {},
                           target) != rhi::RasterStatus::Ready ||
        rhi::BeginFrame(device, surface) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    const rhi::RasterStatus drawn = inoutRenderer.DrawView(prepared, { .Color = target, .ClearDepth = 0 });
    rhi::SubmissionToken completion;
    const rhi::RasterStatus submitted = rhi::EndFrame(device, completion);
    rhi::ReadbackTicket ticket;
    if (drawn != rhi::RasterStatus::Ready || submitted != rhi::RasterStatus::Ready ||
        rhi::RequestTextureReadback(device,
                                    target,
                                    { .Width = REPLAY_EXTENT, .Height = REPLAY_EXTENT },
                                    REPLAY_ROW_BYTES,
                                    ticket) != rhi::RasterStatus::Pending ||
        WaitForReady([&]() {
            const rhi::RasterStatus polled = rhi::PollLifetime(device);
            return polled == rhi::RasterStatus::Ready ? rhi::GetStatus(device, ticket) : polled;
        }) == false ||
        rhi::CopyReadback(device, ticket, outPixels.GetData(), outPixels.GetSize()) != rhi::RasterStatus::Ready)
    {
        return false;
    }
    return rhi::Release(device, ticket) == rhi::RasterStatus::Ready &&
           rhi::Destroy(device, target) == rhi::RasterStatus::Ready &&
           inoutRenderer.Release(prepared) == rhi::RasterStatus::Ready &&
           inoutRenderer.Release(snapshot) == rhi::RasterStatus::Ready &&
           inoutRenderer.Release(item.Surface) == rhi::RasterStatus::Ready &&
           inoutRenderer.Release(item.Geometry) == rhi::RasterStatus::Ready &&
           (rhi::IsNull(material.Surface.Texture) == true ||
            rhi::Destroy(device, material.Surface.Texture) == rhi::RasterStatus::Ready);
}

bool VerifySavedReplay(rr::Renderer& inoutRenderer,
                       rhi::DeviceHandle device,
                       rhi::SurfaceHandle surface,
                       rr::MaterialProgram program,
                       const char* beforePath,
                       const char* afterPath)
{
    resources::SceneDefinition before;
    resources::SceneDefinition after;
    if (LoadReplayScene(beforePath, before) == false || LoadReplayScene(afterPath, after) == false)
    {
        return false;
    }
    const uint64 sourceId = FindEditedSlot(after);
    ReplayPixels beforePixels{};
    ReplayPixels afterPixels{};
    if (sourceId == 0 ||
        RenderSavedSlot(inoutRenderer, device, surface, program, before, sourceId, beforePixels) == false ||
        RenderSavedSlot(inoutRenderer, device, surface, program, after, sourceId, afterPixels) == false)
    {
        return false;
    }
    for (usize pixel = 0; pixel < REPLAY_BYTES; pixel += PIXEL_BYTES)
    {
        if (beforePixels[pixel] > 0 && afterPixels[pixel] > 0 && beforePixels[pixel] != afterPixels[pixel])
        {
            return true;
        }
    }
    return false;
}
} // namespace
int32 main(int32 argumentCount, char** arguments)
{
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription request;
    request.Required.PortableRaster = true;
    request.RequiredProfile.Raster.MinBindings = AUTHORED_BINDING_COUNT;
    if (rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, request, device, surface) != rhi::DeviceStatus::Ready)
    {
        return 1;
    }
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rr::Renderer renderer;
    if (renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) !=
            rhi::RasterStatus::Ready ||
        renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) !=
            rhi::RasterStatus::Ready ||
        renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                    shaders::renderer_output::Fragment(),
                                    shaders::renderer_shadow::Fragment()) != rhi::RasterStatus::Ready)
    {
        return 2;
    }
    rr::MaterialProgram program;
    rhi::RasterStatus status = renderer.PrewarmLitProgram(shaders::renderer_authored::Vertex(),
                                                          shaders::renderer_authored::Fragment(),
                                                          shaders::renderer_authored_shadow::Fragment(),
                                                          program);
    if (WaitForMaterialProgram(renderer, status, program) != rhi::RasterStatus::Ready)
    {
        return 3;
    }
    const math::Vector4 pixels[]{{125952, 4, 1, 1}, {0, 2, 0, 1}, {1, 0, 0, 1}, {0, 0, 0, 1}};
    rr::EnvironmentDescription source;
    source.PixelsOrNull = pixels;
    source.Width = source.Height = 2;
    source.FilterWidth = 16;
    source.FilterSamples = 16;
    source.CpuByteBudget = usize{1024} * 1024;
    rr::EnvironmentMap environment;
    status = environment.Initialize(device, source);
    const uint64 environmentStart = time::NowTicks();
    while (status == rhi::RasterStatus::Pending &&
           time::NowTicks() - environmentStart < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = environment.GetStatus();
    }
    if (status != rhi::RasterStatus::Ready)
    {
        return 4;
    }
    rr::LitMaterialDescription description;
    description.AreAuthoredInputsEnabled = true;
    description.EnvironmentOrNull = &environment;
    rr::MaterialVersion material;
    rr::LightSelection lights;
    status = renderer.CreateLitMaterial(program, description, material, lights);
    const uint64 start = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - start < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = renderer.GetStatus(material);
    }
    if (status != rhi::RasterStatus::Ready)
    {
        return 5;
    }
    rr::MaterialProgram clearCoatProgram;
    status = renderer.PrewarmLitProgram(shaders::renderer_clustered_clear_coat_trial::Vertex(),
                                        shaders::renderer_clustered_clear_coat_trial::Fragment(),
                                        shaders::renderer_clustered_authored_shadow::Fragment(),
                                        clearCoatProgram);
    if (WaitForMaterialProgram(renderer, status, clearCoatProgram) != rhi::RasterStatus::Ready)
    {
        return 6;
    }
    constexpr int32 REPLAY_ARGUMENT_COUNT = 3;
    if (argumentCount != 1 &&
        (argumentCount != REPLAY_ARGUMENT_COUNT ||
         VerifySavedReplay(renderer, device, surface, clearCoatProgram, arguments[1], arguments[2]) == false))
    {
        return REPLAY_FAILED;
    }
    const rr::LightClusterDescription clusters;
    description.Clusters = &clusters;
    description.Scattering.Model = format::MaterialModel::CoatedDiffuse;
    rr::MaterialVersion clearCoat;
    status = renderer.CreateLitMaterial(clearCoatProgram, description, clearCoat, lights);
    const uint64 coatStart = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - coatStart < PREPARATION_DEADLINE_TICKS)
    {
        threading::YieldThread();
        status = renderer.GetStatus(clearCoat);
    }
    environment.Reset();
    if (status != rhi::RasterStatus::Ready || renderer.GetStatus(material) != rhi::RasterStatus::Ready ||
        renderer.GetStatus(clearCoat) != rhi::RasterStatus::Ready)
    {
        return 7;
    }
    return renderer.Release(material) == rhi::RasterStatus::Ready &&
                   renderer.Release(clearCoat) == rhi::RasterStatus::Ready
               ? 0
               : 8;
}
