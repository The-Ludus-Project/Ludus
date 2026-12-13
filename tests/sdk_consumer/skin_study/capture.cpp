// One v14 skin mesh per invocation. Keep the SDK's transport and LUHDR encoder on both paths.
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/content/content.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/graphics/renderer/environment.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/runtime/resources/scene.h>

#include "ray_query.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_output.h"
#include "renderer_reference.h"
#include "renderer_reference_reduce.h"
#include "renderer_shadow.h"

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace resources = ludus::resources;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;

constexpr uint32 SIDE = 40;
constexpr uint32 SAMPLES = 48;
constexpr uint64 SEED = 2545;
constexpr usize BUDGET_BYTES = usize{128} * 1024 * 1024;
constexpr uint32 TILE_PIXELS = 512;
// Same cold preparation allowance as the unsanitized reference tests. The SDK omits the test target.
constexpr uint64 TIMEOUT_TICKS = 180 * time::NANOSECONDS_PER_SECOND;

template <typename Poll>
bool WaitForReady(Status status, Poll poll)
{
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < TIMEOUT_TICKS)
    {
        threading::YieldThread();
        status = poll();
    }
    return status == Status::Ready;
}

bool PrepareLighting(const resources::SceneDefinition& scene,
                     rhi::DeviceHandle device,
                     renderer::EnvironmentMap& outEnvironment,
                     renderer::DirectLight& outLight,
                     renderer::ReferenceCaptureDescription& inoutCapture)
{
    if (scene.Lights.GetSize() == 1)
    {
        const resources::SceneLight& light = scene.Lights[0];
        if (light.Kind != resources::SceneLightKind::Spot || light.IsEnabled == false ||
            light.IntensityRgb.X != light.IntensityRgb.Y || light.IntensityRgb.X != light.IntensityRgb.Z)
        {
            return false;
        }
        outLight.SourceId = light.SourceId;
        outLight.Kind = renderer::LightKind::Spot;
        outLight.Intensity = light.IntensityRgb.X;
        outLight.Position = light.PositionWorld;
        outLight.Direction = light.DirectionWorld;
        outLight.Range = light.Range;
        outLight.InnerCos = light.InnerCos;
        outLight.OuterCos = light.OuterCos;
        inoutCapture.Lights = &outLight;
        inoutCapture.LightCount = 1;
        return true;
    }
    const resources::SceneEnvironment& source = scene.Environment;
    Array<math::Vector4> pixels;
    if (scene.Lights.IsEmpty() == false || source.Rgb != math::Vector3{1, 1, 1} ||
        pixels.TryResize(source.Pixels.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < pixels.GetSize(); ++i)
    {
        const math::Vector3 color = source.Pixels[i];
        pixels[i] = {color.X, color.Y, color.Z, 1};
    }
    constexpr uint32 FILTER_WIDTH = 16;
    constexpr uint32 FILTER_SAMPLES = 16;
    const renderer::EnvironmentDescription description{pixels.GetData(),
                                                       source.Width,
                                                       source.Height,
                                                       FILTER_WIDTH,
                                                       FILTER_SAMPLES,
                                                       BUDGET_BYTES};
    inoutCapture.EnvironmentTextureOrNull = &outEnvironment;
    return WaitForReady(outEnvironment.Initialize(device, description), [&]() { return outEnvironment.GetStatus(); });
}

bool CreateSnapshot(const resources::SceneDefinition& scene,
                    renderer::Renderer& inoutRenderer,
                    renderer::Snapshot& outSnapshot)
{
    renderer::MaterialProgram program;
    if (WaitForReady(inoutRenderer.PrewarmLitProgram(shaders::renderer_lit::Vertex(),
                                                     shaders::renderer_lit::Fragment(),
                                                     shaders::renderer_lit_shadow::Fragment(),
                                                     program),
                     [&]() { return inoutRenderer.GetStatus(program); }) == false)
    {
        return false;
    }
    const resources::SceneMesh& mesh = scene.Meshes[0];
    renderer::MeshDescription geometry{mesh.Positions.GetData(),
                                       mesh.Positions.GetSize(),
                                       mesh.Indices.GetData(),
                                       mesh.Indices.GetSize()};
    geometry.Normals = mesh.Normals.GetData();
    geometry.Texcoords = mesh.Texcoords.GetData();
    renderer::SceneItem item;
    item.SourceId = scene.Objects[0].SourceId;
    item.Transform = scene.Objects[0].Transform;
    const resources::SceneMaterial& skin = scene.Materials[0];
    renderer::LitMaterialDescription material;
    material.Scattering = skin.Scattering;
    material.Roughness = skin.Roughness;
    material.Surface.Tint = {skin.Reflectance.X, skin.Reflectance.Y, skin.Reflectance.Z, 1};
    renderer::LightSelection selection;
    return WaitForReady(inoutRenderer.CreateMesh(geometry, item.Geometry),
                        [&]() { return inoutRenderer.GetStatus(item.Geometry); }) == true &&
           WaitForReady(inoutRenderer.CreateLitMaterial(program, material, item.Surface, selection),
                        [&]() { return inoutRenderer.GetStatus(item.Surface); }) == true &&
           inoutRenderer.CreateSnapshot(&item, 1, outSnapshot) == Status::Ready;
}

bool Capture(const resources::SceneDefinition& scene,
             rhi::DeviceHandle device,
             rhi::SurfaceHandle surface,
             bool isGpu,
             filesystem::WriteDirectory& inoutDirectory)
{
    renderer::Renderer engine;
    if (engine.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) !=
            Status::Ready ||
        engine.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) !=
            Status::Ready ||
        engine.InitializeLighting(shaders::renderer_output::Vertex(),
                                  shaders::renderer_output::Fragment(),
                                  shaders::renderer_shadow::Fragment()) != Status::Ready)
    {
        return false;
    }
    const renderer::ReferenceTraversal traversal =
        isGpu == true ? renderer::ReferenceTraversal::GpuCompute : renderer::ReferenceTraversal::CpuOracle;
    const renderer::ReferenceRenderingOptions options{traversal, BUDGET_BYTES, BUDGET_BYTES, TILE_PIXELS, BUDGET_BYTES};
    const Status enabled = isGpu == true
                               ? engine.EnableReferenceRendering(shaders::renderer_reference::Compute(),
                                                                 shaders::renderer_reference_reduce::Compute(),
                                                                 options)
                               : engine.EnableReferenceRendering(shaders::ray_query::Query(), options);
    renderer::Snapshot snapshot;
    renderer::ReferenceCaptureDescription description;
    renderer::EnvironmentMap environment;
    renderer::DirectLight light;
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    constexpr float32 NEAR_WORLD = .05F;
    if (enabled != Status::Ready || CreateSnapshot(scene, engine, snapshot) == false ||
        PrepareLighting(scene, device, environment, light, description) == false ||
        math::TryLookAt(scene.Eye, scene.Target, scene.Up, worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(scene.VerticalFov, 1, NEAR_WORLD, 1, viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    description.WorldToClip = viewToClip * worldToView;
    description.CameraPosition = scene.Eye;
    description.ReverseZ = true;
    description.Width = SIDE;
    description.Height = SIDE;
    description.TargetSamples = SAMPLES;
    description.MaxDepth = 1;
    description.CenterRays = true;
    description.Seed = SEED;
    renderer::ReferenceCapture capture;
    const Status start = engine.BeginReferenceCapture(snapshot, description, capture);
    renderer::ReferenceCaptureInfo info;
    if ((start != Status::Ready && start != Status::Pending) ||
        WaitForReady(Status::Pending, [&]() { return engine.AdvanceReferenceCapture(capture, surface); }) == false ||
        engine.GetReferenceCaptureInfo(capture, info) != Status::Ready || info.Complete == false ||
        info.Traversal != traversal || info.InvalidContributions != 0 || info.SkippedTriangles != 0)
    {
        return false;
    }
    constexpr usize HEADER_BYTES = 256;
    constexpr usize PIXEL_BYTES = 16;
    Array<uint8> bytes;
    usize written = 0;
    return bytes.TryResize(HEADER_BYTES + usize{SIDE} * SIDE * PIXEL_BYTES) == true &&
           engine.EncodeReferenceHdr(capture, bytes.GetData(), bytes.GetSize(), written) == Status::Ready &&
           inoutDirectory.Publish(isGpu == true ? "gpu.luhdr" : "cpu.luhdr", {bytes.GetData(), written})
                   .Outcome.Succeeded() == true;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    ludus::content::Bytes bundle;
    resources::SceneDefinition scene;
    filesystem::WriteDirectory directory;
    if (argumentCount != 2 || directory.Open(arguments[1]).Succeeded() == false ||
        ludus::content::ReadFile(arguments[1], "scene.luscn", BUDGET_BYTES, bundle) != ludus::content::Status::Ok ||
        resources::SceneDefinition::Decode(bundle.Data().data(), bundle.Data().size(), scene) !=
            resources::Status::Ok ||
        scene.Objects.GetSize() != 1 || scene.Meshes.GetSize() != 1 || scene.Materials.GetSize() != 1 ||
        scene.Materials[0].Scattering.Model != ludus::content::scene_format::MaterialModel::Skin)
    {
        return 1;
    }
    rhi::DeviceDescription request;
    request.Required.PortableRaster = true;
    request.Required.Compute = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, request, device, surface) != rhi::DeviceStatus::Ready)
    {
        return 2;
    }
    const bool hasCpu = Capture(scene, device, surface, false, directory);
    const bool hasGpu = hasCpu == true && Capture(scene, device, surface, true, directory);
    rhi::Shutdown();
    return hasGpu == true ? 0 : 3;
}
