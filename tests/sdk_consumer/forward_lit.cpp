// Installed-SDK graph consumer: compare cloud and fog reporting on the forward and default configurations.
// The forward graph also checks mesh reuse after a material update.
#include "forward_lit.h"
#include "cooked_scene/cooked_scene.h"
#include "default_with_clouds.h"
#include "first_person_player/player_file.h"
#include "fog_partition.h"
#include "renderer_composite.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/renderer/world_feature.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include <cstdio>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
constexpr uint32 WIDTH = 640;
constexpr uint32 HEIGHT = 360;
constexpr usize TRIANGLE_CORNERS = 3;
namespace timing = ludus::foundation::time;
constexpr uint64 COLD_GPU_TIMEOUT_SECONDS = 120;
bool WaitForGraph(renderer::RenderGraph& inoutGraph, rhi::RasterStatus status) noexcept
{
    timing::Deadline deadline;
    if (deadline.Arm(timing::Now(), timing::Seconds(COLD_GPU_TIMEOUT_SECONDS)) != timing::TimeStatus::Ok)
    {
        return false;
    }
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(timing::Now()) == false)
    {
        threading::YieldThread();
        status = inoutGraph.Poll();
    }
    return status == rhi::RasterStatus::Ready;
}
int CheckGraph(rhi::DeviceHandle device,
               rhi::SurfaceHandle surface,
               const renderer::RenderGraphPlan& plan,
               const renderer::RenderGraphPrograms& programs,
               bool shouldOmitClouds) noexcept
{
    renderer::RenderGraph rendererGraph;
    if (WaitForGraph(rendererGraph, rendererGraph.Initialize(device, plan, programs, nullptr, WIDTH, HEIGHT)) == false)
    {
        return 1;
    }
    const StaticArray<math::Vector3, TRIANGLE_CORNERS> positions{{{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}}};
    const StaticArray<math::Vector3, TRIANGLE_CORNERS> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    const StaticArray<uint32, TRIANGLE_CORNERS> indices{{0, 1, 2}};
    renderer::RenderGraphMesh mesh;
    mesh.Geometry.Positions = positions.GetData();
    mesh.Geometry.VertexCount = positions.GetSize();
    mesh.Geometry.Normals = normals.GetData();
    mesh.Geometry.Indices = indices.GetData();
    mesh.Geometry.IndexCount = indices.GetSize();
    const uint32 materialIndex = 0;
    mesh.MaterialBindings = {&materialIndex, 1};
    renderer::RenderGraphItem item;
    item.SourceId = 1;
    renderer::SceneShaderMaterial material;
    material.Emission = {1, 0, 0};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    renderer::ViewDescription camera;
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.Clouds.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = true;
    camera.Atmosphere.Fog.HeightExtinctionPerMetre = 0.01F;
    camera.Atmosphere.Fog.LocalExtinctionPerMetre = 0.2F;
    camera.Atmosphere.Fog.Volume.HalfSizeWorld = {1, 1, 1};
    const renderer::WorldFeatureMask fogBit = renderer::GetWorldFeatureBit(renderer::WorldFeature::Fog);
    const renderer::WorldFeatureMask cloudLayerBit = renderer::GetWorldFeatureBit(renderer::WorldFeature::CloudLayer);
    renderer::RenderGraphSceneRevisions revisions{1, 1, 1, 1, 1};
    renderer::RenderGraphReport report;
    const auto update = [&](uint64 revision) noexcept {
        return WaitForGraph(rendererGraph,
                            rendererGraph.Update({&mesh, 1},
                                                 {&item, 1},
                                                 {&camera, 1},
                                                 revision,
                                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                 report,
                                                 &inputs,
                                                 0,
                                                 revisions));
    };
    if (update(1) == false || ((rendererGraph.GetReport().UnrenderedWorldFeatures & fogBit) != 0) != shouldOmitClouds ||
        ((rendererGraph.GetReport().UnrenderedWorldFeatures & cloudLayerBit) != 0) != shouldOmitClouds)
    {
        return 1;
    }
    rhi::SubmissionToken completion;
    if (rendererGraph.Render(surface, WIDTH, HEIGHT, completion) != rhi::RasterStatus::Ready)
    {
        return 1;
    }
    timing::Deadline deadline;
    if (deadline.Arm(timing::Now(), timing::Seconds(COLD_GPU_TIMEOUT_SECONDS)) != timing::TimeStatus::Ok)
    {
        return 1;
    }
    while (rhi::GetStatus(device, completion) == rhi::RasterStatus::Pending &&
           deadline.IsExpired(timing::Now()) == false)
    {
        threading::YieldThread();
        static_cast<void>(rhi::PollLifetime(device));
    }
    if (rhi::GetStatus(device, completion) != rhi::RasterStatus::Ready)
    {
        return 1;
    }
    camera.Atmosphere.Clouds.IsEnabled = false;
    material.Emission = {0, 1, 0};
    revisions.Materials = 2;
    if (update(2) == false || (rendererGraph.GetReport().UnrenderedWorldFeatures & cloudLayerBit) != 0)
    {
        return 1;
    }
    const renderer::RenderGraphSceneResourceReport resources = rendererGraph.GetReport().Resources;
    return shouldOmitClouds == false || (resources.CreatedMeshes == 1 && resources.ReusedMeshes == 1) ? 0 : 1;
}

// Replay the Editor's prepared fog-window.world.json with the player's cooked geometry and material conversion.
bool CheckWindow(const char* path,
                 rhi::DeviceHandle device,
                 rhi::SurfaceHandle surface,
                 const renderer::RenderGraphPlan& plan,
                 const renderer::RenderGraphPrograms& programs) noexcept
{
    namespace player = ludus::first_person;
    Array<uint8> bytes;
    player::PlayableSnapshot snapshot;
    ludus::cooked_scene::CookedSceneInputs scene;
    renderer::RenderGraph graph;
    if (path == nullptr || player::ReadPlayerFile(path, player::MAX_PLAYABLE_SNAPSHOT_BYTES, bytes) == false ||
        player::DecodePlayableSnapshot(bytes.AsView(), snapshot) == false)
    {
        std::puts("Failed to read the saved Play snapshot.");
        return false;
    }
    if (scene.Build(snapshot.Scene, snapshot.RasterUnshadowedLightIds.AsView()) == false ||
        snapshot.Atmosphere.Fog.LightRangeMetres == 0 || snapshot.Atmosphere.Fog.SecondBlocker.HalfSizeWorld.X == 0)
    {
        std::puts("The cooked scene is missing its fog light or second blocker.");
        return false;
    }
    if (WaitForGraph(graph, graph.Initialize(device, plan, programs, nullptr, WIDTH, HEIGHT)) == false)
    {
        std::puts("Could not prepare the default graph.");
        return false;
    }
    using Status = rhi::RasterStatus;
    constexpr usize CHANNEL_COUNT = 4;
    using Pixel = StaticArray<uint8, CHANNEL_COUNT>;
    const auto draw = [&](uint64 revision,
                          float32 eyeZ,
                          uint32 width,
                          uint32 height,
                          bool hasFog,
                          Pixel& outPixel,
                          float32 extinction = 0,
                          float32 stride = 0,
                          const ludus::testing::FogProbe* probeOrNull = nullptr) noexcept {
        outPixel = {};
        renderer::ViewDescription view;
        view.Atmosphere = snapshot.Atmosphere;
        if (stride > 0)
        {
            ludus::testing::SetFogPartition(view.Atmosphere, extinction, stride);
        }
        if (probeOrNull != nullptr)
        {
            probeOrNull->Apply(view.Atmosphere);
        }
        if (hasFog == false)
        {
            view.Atmosphere.Fog = {};
        }
        constexpr float32 EYE_HEIGHT = 2;
        constexpr float32 NEAR_METRES = 0.1F;
        constexpr float32 FAR_METRES = 1000;
        constexpr float32 FIELD_OF_VIEW_RADIANS = 1;
        view.CameraPosition = {0, EYE_HEIGHT, eyeZ};
        view.OrthographicCamera = false;
        view.CameraForward = {0, 0, -1};
        if (probeOrNull != nullptr)
        {
            const float32 sine = probeOrNull->Sine;
            view.CameraForward = {0, sine, -std::sqrt(1 - sine * sine)};
            view.CameraPosition.X = probeOrNull->EyeX;
        }
        view.Depth = renderer::DepthConvention::ReverseZ;
        view.InfiniteFar = false;
        math::Matrix4 worldToView;
        math::Matrix4 viewToClip;
        if (math::TryLookAt(view.CameraPosition, view.CameraPosition + view.CameraForward, {0, 1, 0}, worldToView) !=
                math::MathStatus::Success ||
            math::TryPerspectiveReverseZ(FIELD_OF_VIEW_RADIANS,
                                         static_cast<float32>(width) / static_cast<float32>(height),
                                         NEAR_METRES,
                                         FAR_METRES,
                                         viewToClip) != math::MathStatus::Success)
        {
            return false;
        }
        if (probeOrNull != nullptr)
        {
            viewToClip.Columns[2].X = -1.0F / static_cast<float32>(width);
            viewToClip.Columns[2].Y = 1.0F / static_cast<float32>(height);
        }
        view.WorldToClip = viewToClip * worldToView;
        const Status resize = graph.Resize(width, height);
        renderer::RenderGraphReport report;
        if ((resize != Status::Ready && resize != Status::Pending) ||
            WaitForGraph(graph,
                         graph.Update(scene.Meshes.AsView(),
                                      scene.Items.AsView(),
                                      {&view, 1},
                                      revision,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      report,
                                      &scene.Inputs)) == false ||
            graph.GetDrawableSceneRevision() != revision || graph.GetReport().UnrenderedWorldFeatures != 0 ||
            rhi::SetFrameTarget(device, surface, { .Width = width, .Height = height }) != rhi::DeviceStatus::Ready)
        {
            std::printf("Fog update failed at revision %u, resize %u, published %u, missing %u.\n",
                        static_cast<unsigned>(revision),
                        static_cast<unsigned>(resize),
                        static_cast<unsigned>(graph.GetDrawableSceneRevision()),
                        static_cast<unsigned>(graph.GetReport().UnrenderedWorldFeatures));
            return false;
        }
        rhi::SubmissionToken submission;
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect;
        rhi::ReadbackTicket ticket;
        timing::Deadline deadline;
        const Status rendered = graph.Render(surface, width, height, submission);
        if ((rendered != Status::Ready && rendered != Status::Pending) ||
            deadline.Arm(timing::Now(), timing::Seconds(COLD_GPU_TIMEOUT_SECONDS)) != timing::TimeStatus::Ok)
        {
            std::puts("Could not render the saved World.");
            return false;
        }
        Status status = rhi::GetStatus(device, submission);
        while (status == Status::Pending && deadline.IsExpired(timing::Now()) == false)
        {
            threading::YieldThread();
            static_cast<void>(rhi::PollLifetime(device));
            status = rhi::GetStatus(device, submission);
        }
        if (status != Status::Ready || graph.GetExport(0, texture, aspect) != Status::Ready ||
            aspect != rhi::TextureAspect::Color)
        {
            std::printf("Fog color export failed with producer status %u.\n", static_cast<unsigned>(status));
            return false;
        }
        status = rhi::RequestTextureReadback(device,
                                             texture,
                                             { .X = width / 2, .Y = height / 2, .Width = 1, .Height = 1 },
                                             CHANNEL_COUNT,
                                             ticket);
        while (status == Status::Pending && deadline.IsExpired(timing::Now()) == false)
        {
            threading::YieldThread();
            static_cast<void>(rhi::PollLifetime(device));
            status = rhi::GetStatus(device, ticket);
        }
        const bool isRead = status == Status::Ready &&
                            rhi::CopyReadback(device, ticket, outPixel.GetData(), outPixel.GetSize()) == Status::Ready;
        static_cast<void>(rhi::Release(device, ticket));
        std::printf("Fog revision %u, readback status %u, RGB %u %u %u.\n",
                    static_cast<unsigned>(revision),
                    static_cast<unsigned>(status),
                    static_cast<unsigned>(outPixel[0]),
                    static_cast<unsigned>(outPixel[1]),
                    static_cast<unsigned>(outPixel[2]));
        return isRead;
    };
    Pixel window;
    Pixel exterior;
    Pixel returned;
    Pixel clear;
    constexpr float32 EXTERIOR_Z = -5;
    constexpr uint64 RETURN_REVISION = 3;
    constexpr uint64 CLEAR_REVISION = 4;
    const bool hasReplayed = draw(1, 0, WIDTH, HEIGHT, true, window) == true &&
                             draw(2, EXTERIOR_Z, WIDTH / 2, HEIGHT / 2, true, exterior) == true &&
                             draw(RETURN_REVISION, 0, WIDTH, HEIGHT, true, returned) == true &&
                             draw(CLEAR_REVISION, 0, WIDTH, HEIGHT, false, clear) == true && window == returned &&
                             window != clear && window != exterior;
    if (hasReplayed == false)
    {
        return false;
    }
    constexpr float32 CHORD = 7;
    constexpr float32 THIN = 0.00001F;
    constexpr float32 ORDINARY = 0.15F;
    uint64 revision = CLEAR_REVISION;
    for (const float32 extinction : {0.0F, THIN, ORDINARY, 2.0F})
    {
        Pixel first;
        for (const float32 stride : {CHORD, 1.0F, 2.0F})
        {
            Pixel pixel;
            if (draw(++revision, 0, WIDTH, HEIGHT, true, pixel, extinction, stride) == false)
            {
                return false;
            }
            if (stride == CHORD)
            {
                first = pixel;
            }
            if (first[1] > pixel[1] + 1 || pixel[1] > first[1] + 1)
            {
                return false;
            }
        }
    }
    namespace format = ludus::content::render_graph_format;
    if (plan.Passes.GetSize() != 1)
    {
        return false;
    }
    graph.Reset();
    format::Pass pass = plan.Passes[0];
    pass.ToneMappingExposure = 0;
    pass.ToneMappingCurve = format::DisplayCurve::Reinhard;
    pass.Antialiasing = format::SpatialAntialiasing::Off;
    renderer::RenderGraphPlan linear = plan;
    linear.Passes = {&pass, 1};
    if (WaitForGraph(graph, graph.Initialize(device, linear, programs, nullptr, WIDTH, HEIGHT)) == false)
    {
        return false;
    }
    return ludus::testing::CheckFogProbes([&](const ludus::testing::FogProbe& probe) {
        Pixel background;
        Pixel fogged;
        const float32 z = static_cast<float32>(probe.EyeZ);
        if (draw(++revision, z, WIDTH, HEIGHT, false, background, 0, 0, &probe) == false ||
            draw(++revision, z, WIDTH, HEIGHT, true, fogged, 0, 0, &probe) == false)
        {
            return false;
        }
        if (probe.IsHorizon == true)
        {
            return fogged != background;
        }
        const float32 chord = probe.IsClipped == true ? 2.0F : 4.0F;
        const float32 depth = probe.EyeX < probe.EdgeX ? 0 : probe.Extinction * chord;
        const float32 expected = static_cast<float32>(background[1]) * std::exp(-depth);
        return background[1] > 0 && background[1] < 255 && std::abs(static_cast<float32>(fogged[1]) - expected) <= 2;
    });
}

int Run(const char* snapshotOrNull) noexcept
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
    namespace forward = ludus::render_graph_packages::forward_lit;
    namespace deferred = ludus::render_graph_packages::default_with_clouds;
    const rhi::RasterShaderDescription vertex = ludus::shaders::renderer_composite::Vertex();
    const rhi::RasterShaderDescription fragment = ludus::shaders::renderer_composite::Fragment();
    if (snapshotOrNull != nullptr)
    {
        return CheckWindow(snapshotOrNull,
                           device,
                           surface,
                           deferred::MakePlan(),
                           deferred::MakePrograms(vertex, fragment)) == true
                   ? 0
                   : 1;
    }
    if (CheckGraph(device, surface, forward::MakePlan(), forward::MakePrograms(vertex, fragment), true) != 0)
    {
        return 1;
    }
    return CheckGraph(device, surface, deferred::MakePlan(), deferred::MakePrograms(vertex, fragment), false);
}
} // namespace
int main(int argumentCount, char** arguments)
{
    const int result = Run(argumentCount == 2 ? arguments[1] : nullptr);
    ludus::graphics::rhi::Shutdown();
    return result;
}
