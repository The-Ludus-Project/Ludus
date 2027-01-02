// Default-graph pixel suite: clustered deferred against forward shading, the forward-lit graph,
// bilinear and spatial upscaling (MetalFX where available) and deferred mesh area lights.

#include "../shaders/probe_volume_layout.h"
#include "../src/internal/raster_mesh_lights.h"
#include "../src/internal/render_graph_metalfx.h"
#include "../src/internal/render_graph_upscale.h"
#include "foliage_fixture.h"
#include "hair_card_coverage_fixture.h"
#include "render_graph_readback_fixture.h"
#include "render_graph_slang_parity.h"
#include "renderer_composite.h"
#include "rg2_forward_lit.h"
#include "rg2_offscreen.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/terrain_layers.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/deferred_layout.h>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/spatial_upscale.h>

#include <cmath>
#include <cstring>
#include <limits>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace packages = ludus::render_graph_packages;
namespace shaders = ludus::shaders;
namespace format = ludus::content::render_graph_format;
namespace threading = ludus::foundation::threading;
namespace timing = ludus::foundation::time;
namespace
{
/// Direct3D 12 publishes a texture upload as Pending and completes it through the queue fence;
/// the other backends return Ready at once. Accept either and wait for Ready.
void RequireTextureReady(rhi::DeviceHandle device, rhi::TextureHandle texture, rhi::RasterStatus created)
{
    REQUIRE((created == rhi::RasterStatus::Ready || created == rhi::RasterStatus::Pending));
    constexpr usize POLL_ATTEMPTS = 10000;
    rhi::RasterStatus status = created;
    for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
    {
        threading::SleepFor(timing::Milliseconds(1));
        status = rhi::GetStatus(device, texture);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
}
/// The Sun's default apparent disk radius, for directional penumbra filtering checks.
constexpr float32 SUN_ANGULAR_RADIUS_RADIANS = renderer::AtmosphereDescription::DEFAULT_SOLAR_RADIUS_RADIANS;
/// Projection of the far oblique cameras: the World viewport's centimetre near plane and a narrow field of view.
constexpr float32 EDITOR_NEAR_PLANE_METERS = .01F;
constexpr float32 EDITOR_FAR_PLANE_METERS = 400;
constexpr float32 EDITOR_VERTICAL_FOV_RADIANS = .2F;
/// The World viewport's perspective camera at eyeWorld looking at targetWorld: its finite reverse-Z projection
/// rewritten to conventional depth (clip z becomes w - z), as RenderGraph draws graphs with ray passes. The default
/// graph keeps reverse-Z; this exercises the conventional depth allowance with a centimetre near plane.
void BuildConventionalEditorCamera(math::Vector3 eyeWorld,
                                   math::Vector3 targetWorld,
                                   renderer::ViewDescription& outCamera)
{
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::ProjectionDescription projection;
    projection.Kind = renderer::ProjectionKind::Perspective;
    REQUIRE(math::TryLookAt(eyeWorld, targetWorld, {0, 0, 1}, projection.WorldToView) == math::MathStatus::Success);
    projection.VerticalFovRadians = EDITOR_VERTICAL_FOV_RADIANS;
    projection.Near = EDITOR_NEAR_PLANE_METERS;
    projection.Far = EDITOR_FAR_PLANE_METERS;
    REQUIRE(renderer::BuildViewDescription(projection, mapping, outCamera) == rhi::RasterStatus::Ready);
    for (math::Vector4& column : outCamera.WorldToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    outCamera.Depth = renderer::DepthConvention::Conventional;
    outCamera.InfiniteFar = false;
    outCamera.OrthographicCamera = false;
    outCamera.CameraPosition = eyeWorld;
    REQUIRE(math::TryNormalize(targetWorld - eyeWorld, outCamera.CameraForward) == math::MathStatus::Success);
}
} // namespace
TEST_CASE("Default raster draws cooked roots with the individual draws' color and depth",
          "[render-graph][foliage][gpu]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(PollAtmosphereGraph(
                fixture,
                fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.Emission = {1, 0, 0};
    material.ShouldRegisterRasterMeshLight = false;
    StaticArray<uint8, TEXEL_BYTES> texel{{255, 255, 255, 255}};
    material.ColorTexture = {texel.GetData(), texel.GetSize(), texel.GetSize(), 1, 1, rhi::RasterFormat::Rgba8Srgb};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    const SharedPtr<const renderer::FoliageStand> stand = MakeSeamStand();
    renderer::RenderGraphItem batch = fixture.Items[0];
    batch.FoliageOrNull = &stand;
    StaticArray<renderer::RenderGraphItem, SEAM_ROOT_COUNT> control{};
    for (usize index = 0; index < SEAM_ROOT_COUNT; ++index)
    {
        control[index].SourceId = index + 1;
        control[index].MeshToWorld.Translation.X = SEAM_ROOT_CENTERS_WORLD[index];
    }
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
    DepthDisplay display(fixture.Device);
    uint64 revision = 0;
    StaticArray<uint8, PIXEL_BYTES> depth{};
    const auto draw = [&](BorrowedView<const renderer::RenderGraphItem> items) {
        ++revision;
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({fixture.Meshes.GetData(), 1},
                                                         items,
                                                         {fixture.Cameras.GetData(), 1},
                                                         revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs,
                                                         revision)) == rhi::RasterStatus::Ready);
        ReadGraphColorFrame(fixture, 0);
        display.Show(fixture.Surface, texture, depth);
    };
    fixture.Cameras[0].DirectLighting = true;
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    for (const bool isMasked : {false, true})
    {
        material.IsAlphaMasked = isMasked;
        material.AlphaCutoff = 0.5F;
        draw({control.GetData(), control.GetSize()});
        REQUIRE(fixture.Pixels[center] > 10);
        REQUIRE(depth[center] != depth[0]);
        const StaticArray<uint8, PIXEL_BYTES> expectedColor = fixture.Pixels;
        const StaticArray<uint8, PIXEL_BYTES> expectedDepth = depth;
        draw({&batch, 1});
        REQUIRE(fixture.Pixels[center] > 10);
        REQUIRE(depth[center] != depth[0]);
        CHECK(fixture.Pixels == expectedColor);
        CHECK(depth == expectedDepth);
    }
    const uint64 accepted = fixture.Graph.GetDrawableSceneRevision();
    const StaticArray<uint8, PIXEL_BYTES> beforeProbes = fixture.Pixels;
    fixture.Cameras[0].DiffuseBounce = renderer::ScreenSpaceDiffuse::DynamicProbes;
    for (const bool isCameraOnly : {false, true})
    {
        renderer::RenderGraphReport report;
        ++revision;
        const usize count = isCameraOnly == true ? 0 : 1;
        REQUIRE(fixture.Graph.Update({fixture.Meshes.GetData(), count},
                                     {&batch, count},
                                     {fixture.Cameras.GetData(), 1},
                                     revision,
                                     renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                     report,
                                     &inputs,
                                     isCameraOnly == true ? accepted : revision) == rhi::RasterStatus::Unsupported);
        CHECK(fixture.Graph.GetLastRejection() == renderer::RenderGraphSceneRejection::Foliage);
        CHECK(fixture.Graph.GetDrawableSceneRevision() == accepted);
        ReadGraphColorFrame(fixture, 0);
        CHECK(fixture.Pixels == beforeProbes);
    }
    fixture.Cameras[0].DiffuseBounce = renderer::ScreenSpaceDiffuse::Off;
    texel[3] = 0;
    draw({&batch, 1});
    CHECK(fixture.Pixels[center] == fixture.Pixels[0]);
    CHECK(depth[center] == depth[0]);
}

TEST_CASE("default clustered deferred matches forward material shading and preserves optional prepass pixels",
          "[render-graph][clustered-deferred][gpu]")
{
    constexpr usize LIGHT_COUNT = 40;
    constexpr usize ENVIRONMENT_TEXEL_COUNT = 2;
    constexpr usize LIGHTING_CASE_COUNT = 5;
    constexpr usize ENVIRONMENT_MAP_CASE = 3;
    // Point and spot lights overflow the cells around the receivers with part of the light list, which those cells
    // store as a mask. The Slang originals read only the overflow tag, so they still evaluate every light.
    constexpr usize OVERFLOW_SUBSET_CASE = 4;
    constexpr usize DISTANT_LIGHT_COUNT = 4;
    // Forward control, deferred, deferred with its depth prepass, and (LUSL L5d wave 2) the deferred graph cooked from
    // the Slang originals of its lit and deferred recipes, which must draw the deferred profile's bytes. Sanitized
    // builds skip the last (SHOULD_DRAW_SLANG_ORIGINALS).
    constexpr usize PROFILE_COUNT = SHOULD_DRAW_SLANG_ORIGINALS == true ? 4 : 3;
    constexpr usize SLANG_PROFILE = 3;
    StaticArray<StaticArray<uint8, PIXEL_BYTES>, LIGHTING_CASE_COUNT> forwardPixels{};
    StaticArray<StaticArray<uint8, PIXEL_BYTES>, LIGHTING_CASE_COUNT> forwardDepthPixels{};
    constexpr usize POLL_ATTEMPTS = 10000;
    StaticArray<StaticArray<uint8, PIXEL_BYTES>, LIGHTING_CASE_COUNT> ordinaryPixels{};
    for (usize profile = 0; profile < PROFILE_COUNT; ++profile)
    {
        const bool shouldUsePrepass = profile == 2;
        GraphGpuFixture fixture;
        const PackageLocation location =
            profile == 0
                ? PackageLocation{LUDUS_RG3_CLUSTERED_FORWARD_DIRECTORY, "rg2_clustered_forward_control.lurgrt"}
            : shouldUsePrepass == true
                ? PackageLocation{LUDUS_RG3_CLUSTERED_ZPREPASS_DIRECTORY, "rg2_clustered_ZPrepass.lurgrt"}
            : profile == SLANG_PROFILE
                ? PackageLocation{LUDUS_RG3_CLUSTERED_SLANG_DIRECTORY, "rg2_clustered_slang.lurgrt"}
                : PackageLocation{LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"};
        const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
        const renderer::RenderGraphPrograms programs =
            package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        REQUIRE(programs.HasClusteredForward == true);
        REQUIRE(programs.HasClusteredDeferred == (profile != 0));
        CHECK(package->GetPlan().Passes.GetSize() == (shouldUsePrepass == true ? usize{2} : usize{1}));
        if (shouldUsePrepass == true)
        {
            CHECK(package->GetPlan().Passes[0].AllowsRepeatedCoverage == 1);
            CHECK(package->GetPlan().Passes[1].AllowsRepeatedCoverage == 1);
        }
        const auto poll = [&](rhi::RasterStatus status) {
            for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
            {
                threading::SleepFor(timing::Milliseconds(1));
                status = fixture.Graph.Poll();
            }
            return status;
        };
        REQUIRE(poll(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
                rhi::RasterStatus::Ready);
        const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
        fixture.Meshes[0].Geometry.Normals = normals.GetData();
        const uint32 materialIndex = 0;
        fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
        constexpr usize MATERIAL_COUNT = 2;
        StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> materials{};
        materials[1].BaseColor = {.2F, .6F, .8F};
        materials[1].Metallic = .5F;
        materials[1].Roughness = .3F;
        materials[1].Emission = {.1F, .02F, .03F};
        const StaticArray<uint8, TEXEL_BYTES> surfaceMap{{140, 120, 150, 200}};
        materials[1].SurfaceTexture =
            {surfaceMap.GetData(), surfaceMap.GetSize(), surfaceMap.GetSize(), 1, 1, rhi::RasterFormat::Rgba8Unorm};
        const StaticArray<uint8, TEXEL_BYTES> emissionMap{{128, 255, 64, 255}};
        materials[1].EmissionTexture =
            {emissionMap.GetData(), emissionMap.GetSize(), emissionMap.GetSize(), 1, 1, rhi::RasterFormat::Rgba8Unorm};
        StaticArray<renderer::RenderGraphItem, MATERIAL_COUNT> items{{fixture.Items[0], fixture.Items[0]}};
        items[1].SourceId = 2;
        items[1].MeshToWorld.Translation = {.2F, 0, -.1F};
        const uint32 secondMaterial = 1;
        items[1].MaterialOverrides = {&secondMaterial, 1};
        renderer::SceneShaderInputs inputs;
        inputs.Materials = {materials.GetData(), materials.GetSize()};
        inputs.Environment = {.02F, .03F, .01F};
        const StaticArray<math::Vector3, ENVIRONMENT_TEXEL_COUNT> environmentPixels{
            {{.01F, .04F, .02F}, {.04F, .01F, .03F}}};
        StaticArray<renderer::DirectLight, LIGHT_COUNT> lights{};
        inputs.Lights = {lights.GetData(), lights.GetSize()};
        uint64 revision = 0;
        uint64 contentRevision = 0;
        const auto update = [&]() {
            renderer::RenderGraphReport report;
            ++revision;
            ++contentRevision;
            return poll(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                             {items.GetData(), items.GetSize()},
                                             {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                             revision,
                                             renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                             report,
                                             &inputs,
                                             contentRevision));
        };
        const auto updateCamera = [&]() {
            renderer::RenderGraphReport report;
            ++revision;
            return poll(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                             {items.GetData(), items.GetSize()},
                                             {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                             revision,
                                             renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                             report,
                                             &inputs,
                                             contentRevision));
        };
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect;
        REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
        renderer::Renderer compositor;
        REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
                rhi::RasterStatus::Ready);
        REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                           shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
        renderer::ViewMapping mapping;
        REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                             {0, 0, WIDTH, HEIGHT},
                                             WIDTH,
                                             HEIGHT,
                                             mapping) == rhi::RasterStatus::Ready);
        DepthDisplay depthDisplay(fixture.Device);
        renderer::Presentation presentation;
        REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
        const auto render = [&]() {
            REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
            REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
            REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
            rhi::SubmissionToken completion;
            REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
            const rhi::RasterStatus confirmed = fixture.Graph.ConfirmSubmission(completion);
            REQUIRE((confirmed == rhi::RasterStatus::Ready || confirmed == rhi::RasterStatus::Pending));
            REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
        };
        const auto finishCubeShadows = [&]() {
            uint32 remaining = fixture.Graph.GetReport().PendingMeshLightShadowFaces;
            while (remaining != 0)
            {
                render();
                const uint32 nextRemaining = fixture.Graph.GetReport().PendingMeshLightShadowFaces;
                REQUIRE(nextRemaining < remaining);
                remaining = nextRemaining;
            }
        };
        {
            // Two times the half-vector tilt gives the light tilt when the view points along the normal.
            constexpr float64 HALF_VECTOR_TILT_DEGREES = .0135;
            constexpr float64 DEGREES_PER_HALF_TURN = 180;
            const float64 halfAngleRadians = HALF_VECTOR_TILT_DEGREES * math::kPi / DEGREES_PER_HALF_TURN;
            const float64 lightAngleRadians = 2 * halfAngleRadians;
            const float64 lightCosine = math::Cos(lightAngleRadians);
            // The sharp metallic lobe needs a low illuminance to keep the linear target below saturation.
            constexpr float32 LIGHT_ILLUMINANCE_LUX = .00004F;
            const renderer::DirectLight highlightLight
            {
                .SourceId = 1,
                .Color = {1, 1, 1},
                .Intensity = LIGHT_ILLUMINANCE_LUX,
                .Direction = {-static_cast<float32>(math::Sin(lightAngleRadians)),
                              0,
                              -static_cast<float32>(lightCosine)},
                .ShouldCastRasterShadows = false,
            };
            const renderer::SceneShaderMaterial originalMaterial = materials[0];
            const math::Vector3 secondItemTranslation = items[1].MeshToWorld.Translation;
            materials[0].BaseColor = {1, 1, 1};
            materials[0].Metallic = 1;
            materials[0].Roughness = ludus::content::scene_format::MIN_ROUGHNESS;
            items[1].MeshToWorld.Translation.X = 2;
            fixture.Cameras[0].OrthographicCamera = true;
            fixture.Cameras[0].CameraForward = {0, 0, -1};
            inputs.Lights = {&highlightLight, 1};
            inputs.Environment = {};
            REQUIRE(update() == rhi::RasterStatus::Ready);
            render();

            const float64 roughness = static_cast<float64>(materials[0].Roughness);
            const float64 alpha = roughness * roughness;
            const float64 alphaSquared = alpha * alpha;
            const float64 halfSine = math::Sin(halfAngleRadians);
            const float64 halfCosine = math::Cos(halfAngleRadians);
            const float64 denominator = halfSine * halfSine + halfCosine * halfCosine * alphaSquared;
            const float64 distribution = alphaSquared / (math::kPi * denominator * denominator);
            const float64 visibility =
                0.5 / (lightCosine + math::Sqrt(lightCosine * lightCosine * (1 - alphaSquared) + alphaSquared));
            // Unit metallic Fresnel and no diffuse. Allow RGBA8 rounding and the deferred roughness storage error.
            constexpr float64 UNORM_MAXIMUM = 255;
            const float64 expectedReflectance = lightCosine * distribution * visibility;
            const float64 expectedCode =
                UNORM_MAXIMUM * static_cast<float64>(LIGHT_ILLUMINANCE_LUX) * expectedReflectance;
            if (profile == 0)
            {
                math::Vector3 reflectance;
                REQUIRE(renderer::EvaluateLitBrdf(materials[0].BaseColor,
                                                  materials[0].Metallic,
                                                  materials[0].Roughness,
                                                  {0, 0, 1},
                                                  {0, 0, 1},
                                                  -highlightLight.Direction,
                                                  reflectance) == rhi::RasterStatus::Ready);
                constexpr float64 CPU_RELATIVE_TOLERANCE = 0.0001;
                CHECK(math::Abs(static_cast<float64>(reflectance.X) / expectedReflectance - 1) <=
                      CPU_RELATIVE_TOLERANCE);
            }
            const float64 centerCode = static_cast<float64>(fixture.Pixels[GetPixel(WIDTH / 2, HEIGHT / 2)]);
            CAPTURE(profile, centerCode, expectedCode);
            CHECK(math::Abs(centerCode - expectedCode) <= 2);

            inputs.Lights = {lights.GetData(), lights.GetSize()};
            materials[0] = originalMaterial;
            items[1].MeshToWorld.Translation = secondItemTranslation;
        }
        for (usize lightingCase = 0; lightingCase < LIGHTING_CASE_COUNT; ++lightingCase)
        {
            const bool hasEnvironmentMap = lightingCase == ENVIRONMENT_MAP_CASE;
            const bool hasOverflowSubset = lightingCase == OVERFLOW_SUBSET_CASE;
            inputs.Environment =
                hasEnvironmentMap == true ? math::Vector3{16, 16, 16} : math::Vector3{.02F, .03F, .01F};
            inputs.EnvironmentWidth = hasEnvironmentMap == true ? 2 : 0;
            inputs.EnvironmentHeight = hasEnvironmentMap == true ? 1 : 0;
            inputs.EnvironmentPixels =
                hasEnvironmentMap == true
                    ? BorrowedView<const math::Vector3>{environmentPixels.GetData(), environmentPixels.GetSize()}
                    : BorrowedView<const math::Vector3>{};
            const bool areDirectional = hasOverflowSubset == false && lightingCase % 2 == 0;
            // Compare the material paths with no inter-object occlusion in the directional cases.
            items[1].MeshToWorld.Translation.Z = areDirectional == true ? 0.0F : -0.1F;
            fixture.Cameras[0].OrthographicCamera = lightingCase >= 2;
            fixture.Cameras[0].WorldToClip.Columns[2].W = lightingCase >= 2 ? 0 : .2F;
            fixture.Cameras[0].WorldToClip.Columns[3].X = .1F;
            for (usize light = 0; light < LIGHT_COUNT; ++light)
            {
                lights[light].SourceId = light + 1;
                lights[light].Color = light + 1 == LIGHT_COUNT ? math::Vector3{0, 0, 1} : math::Vector3{1, 0, 0};
                lights[light].Direction = {0, 0, -1};
                lights[light].Intensity = light + 1 == LIGHT_COUNT ? 0.5F : 0.02F;
                lights[light].Kind =
                    areDirectional == true ? renderer::LightKind::Directional : renderer::LightKind::Point;
                lights[light].Position = {100 + static_cast<float32>(light), 0, 1};
                lights[light].Range = 0.1F;
                lights[light].ShouldCastRasterShadows = true;
                if (hasOverflowSubset == true && light >= DISTANT_LIGHT_COUNT)
                {
                    lights[light].Kind = light % 2 == 0 ? renderer::LightKind::Point : renderer::LightKind::Spot;
                    lights[light].Position = {0, 0, 1};
                    lights[light].Range = 2;
                    lights[light].ShouldCastRasterShadows = light + 1 == LIGHT_COUNT;
                }
            }
            lights[LIGHT_COUNT - 1].Position = {0, 0, 1};
            lights[LIGHT_COUNT - 1].Range = 2;
            fixture.Cameras[0].DirectLighting = false;
            REQUIRE(update() == rhi::RasterStatus::Ready);
            const renderer::RenderGraphSceneResourceReport report = fixture.Graph.GetReport().Resources;
            CHECK(report.DroppedLights == 0);
            // MSVC C4389: compare the unsigned report field with unsigned operands.
            if (hasOverflowSubset == true)
            {
                CHECK(report.OverflowClusters > 0);
            }
            else
            {
                CHECK(report.OverflowClusters == (areDirectional == true ? uint32{512} : uint32{0}));
            }
            render();
            CHECK(fixture.Pixels[GetPixel(WIDTH / 2, HEIGHT / 2) + 2] > 10);
            const StaticArray<uint8, PIXEL_BYTES> clustered = fixture.Pixels;
            StaticArray<uint8, PIXEL_BYTES> depthPixels{};
            depthDisplay.Show(fixture.Surface, texture, depthPixels);
            if (profile == 0)
            {
                forwardDepthPixels[lightingCase] = depthPixels;
            }
            else
            {
                CHECK(depthPixels == forwardDepthPixels[lightingCase]);
            }
            if (profile == 0)
            {
                forwardPixels[lightingCase] = clustered;
            }
            else
            {
                // RGBA16F attributes and depth reconstruction may move a final linear RGBA8 channel by two codes.
                // In the point-light cases the second quad sits behind the first, which blocks part of its sky:
                // only the deferred resolve applies sky visibility, so there it may only be darker.
                for (usize channel = 0; channel < PIXEL_BYTES; ++channel)
                {
                    INFO("profile " << profile << " lighting case " << lightingCase << " byte " << channel);
                    const float32 difference = static_cast<float32>(clustered[channel]) -
                                               static_cast<float32>(forwardPixels[lightingCase][channel]);
                    if (areDirectional == true)
                    {
                        CHECK(math::Abs(difference) <= 2);
                    }
                    else
                    {
                        CHECK(difference <= 2);
                    }
                }
                const renderer::RenderGraphAllocationReport allocation = fixture.Graph.GetAllocationReport();
                CHECK(allocation.DeferredAllocations == 3);
                CHECK(allocation.DeferredAttachmentBytes == uint64{WIDTH} * HEIGHT * 36);
            }
            if (profile == 1)
            {
                ordinaryPixels[lightingCase] = clustered;
            }
            else if (shouldUsePrepass == true || profile == SLANG_PROFILE)
            {
                CHECK(clustered == ordinaryPixels[lightingCase]);
            }
            fixture.Cameras[0].DirectLighting = true;
            REQUIRE(updateCamera() == rhi::RasterStatus::Ready);
            render();
            for (usize channel = 0; channel < PIXEL_BYTES; ++channel)
            {
                CHECK(math::Abs(static_cast<float32>(clustered[channel]) -
                                static_cast<float32>(fixture.Pixels[channel])) <= 1);
            }
            // Cube shadows finish across frames even while a rejected update leaves this scene drawable.
            // Compare the completed image so the existing atlas cannot change the rejection baseline.
            CAPTURE(profile, lightingCase);
            finishCubeShadows();
            // Failed replacement retains the last successfully published scene and pixels.
            const StaticArray<uint8, PIXEL_BYTES> lastDrawable = fixture.Pixels;
            const uint64 lastDrawableRevision = fixture.Graph.GetDrawableSceneRevision();
            if (profile != 0)
            {
                const math::Matrix4 validWorldToClip = fixture.Cameras[0].WorldToClip;
                fixture.Cameras[0].WorldToClip.Columns[0] = {};
                REQUIRE(updateCamera() != rhi::RasterStatus::Ready);
                CHECK(fixture.Graph.GetDrawableSceneRevision() == lastDrawableRevision);
                render();
                CHECK(fixture.Pixels == lastDrawable);
                fixture.Cameras[0].WorldToClip = validWorldToClip;
            }
            lights[LIGHT_COUNT - 1].Color = {0, 1, 0};
            lights[LIGHT_COUNT - 1].SourceId = lights[0].SourceId;
            REQUIRE(update() == rhi::RasterStatus::InvalidDescription);
            CHECK(fixture.Graph.GetDrawableSceneRevision() == lastDrawableRevision);
            render();
            CHECK(fixture.Pixels == lastDrawable);
        }
        if (profile == 1)
        {
            lights[LIGHT_COUNT - 1].SourceId = LIGHT_COUNT;
            lights[LIGHT_COUNT - 1].Color = {0, 0, 1};
            REQUIRE(update() == rhi::RasterStatus::Ready);
            render();
            finishCubeShadows();
            const StaticArray<uint8, PIXEL_BYTES> beforeResize = fixture.Pixels;
#if defined(LUDUS_TEST_DXIL)
            fixture.Cameras[0].DiffuseBounce = renderer::ScreenSpaceDiffuse::DynamicProbes;
            REQUIRE(update() == rhi::RasterStatus::Ready);
            CHECK(fixture.Graph.HasDrawableDynamicDiffuse() == false);
            render();
            finishCubeShadows();
            CHECK(fixture.Pixels == beforeResize);
            fixture.Cameras[0].DiffuseBounce = renderer::ScreenSpaceDiffuse::Off;
#endif
            REQUIRE(fixture.Graph.Resize(WIDTH / 2, HEIGHT / 2) == rhi::RasterStatus::Pending);
            render();
            CHECK(fixture.Pixels == beforeResize);
            REQUIRE(update() == rhi::RasterStatus::Ready);
            CHECK(fixture.Graph.HasPendingResize() == false);
            REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
            REQUIRE(compositor.Release(presentation) == rhi::RasterStatus::Ready);
            REQUIRE(renderer::ResolveViewMapping({WIDTH / 2, HEIGHT / 2, renderer::ScreenFit::Stretch},
                                                 {0, 0, WIDTH, HEIGHT},
                                                 WIDTH,
                                                 HEIGHT,
                                                 mapping) == rhi::RasterStatus::Ready);
            REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
            render();
            CHECK(fixture.Pixels[GetPixel(WIDTH / 2, HEIGHT / 2) + 2] > 10);
            CHECK(fixture.Graph.GetAllocationReport().DeferredAttachmentBytes == uint64{WIDTH / 2} * (HEIGHT / 2) * 36);
        }
        // Mask state must affect material/depth coverage together. The optional depth prepass
        // shares the material's coverage (1393b6229), so it cuts the same holes as the profiles without it.
        CAPTURE(profile);
        lights[LIGHT_COUNT - 1].SourceId = LIGHT_COUNT;
        lights[LIGHT_COUNT - 1].Color = {0, 0, 1};
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        const StaticArray<uint8, PIXEL_BYTES> retained = fixture.Pixels;
        const uint64 retainedRevision = fixture.Graph.GetDrawableSceneRevision();
        StaticArray<uint8, TEXEL_BYTES> coverage{{255, 255, 255, 0}};
        for (renderer::SceneShaderMaterial& material : materials)
        {
            material.IsAlphaMasked = true;
            material.AlphaCutoff = .5F;
            material.ColorTexture =
                {coverage.GetData(), coverage.GetSize(), coverage.GetSize(), 1, 1, rhi::RasterFormat::Rgba8Srgb};
        }
        REQUIRE(update() == rhi::RasterStatus::Ready);
        CHECK(fixture.Graph.GetDrawableSceneRevision() > retainedRevision);
        render();
        CHECK(fixture.Pixels != retained);
        for (usize channel = 0; channel < 3; ++channel)
        {
            CHECK(fixture.Pixels[GetPixel(WIDTH / 2, HEIGHT / 2) + channel] == fixture.Pixels[channel]);
        }
        coverage[3] = 255;
        for (renderer::SceneShaderMaterial& material : materials)
        {
            material.IsAlphaMasked = false;
        }
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[GetPixel(WIDTH / 2, HEIGHT / 2) + 2] > 0);
    }
}

TEST_CASE("Meshes updated in place draw the same pixels as meshes uploaded whole", "[render-graph][forward-lit][gpu]")
{
    GraphGpuFixture fixture;
    const renderer::RenderGraphPrograms programs =
        packages::rg2_forward_lit::MakePrograms(shaders::renderer_composite::Vertex(),
                                                shaders::renderer_composite::Fragment());
    const auto settle = [&](rhi::RasterStatus status) -> rhi::RasterStatus {
        constexpr usize POLL_ATTEMPTS = 10000;
        for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = fixture.Graph.Poll();
        }
        return status;
    };
    REQUIRE(settle(fixture.Graph.Initialize(fixture.Device,
                                            packages::rg2_forward_lit::MakePlan(),
                                            programs,
                                            nullptr,
                                            WIDTH,
                                            HEIGHT)) == rhi::RasterStatus::Ready);
    // A wall of tiles over the whole view. An edit raises a tile, which changes its shade, or removes it.
    constexpr usize COLUMNS = 48;
    constexpr usize ROWS = 32;
    constexpr usize CORNERS = 4;
    constexpr usize TILE_INDICES = 6;
    Array<math::Vector3> positions;
    Array<math::Vector3> normals;
    Array<uint32> indices;
    REQUIRE(positions.TryResize(COLUMNS * ROWS * CORNERS) == true);
    REQUIRE(normals.TryResize(positions.GetSize()) == true);
    REQUIRE(indices.TryResize(COLUMNS * ROWS * TILE_INDICES) == true);
    const auto writeTile = [&](usize tile, bool isPresent, const math::Vector3& normal) {
        const usize row = tile / COLUMNS;
        const float32 left = -1 + 2 * static_cast<float32>(tile % COLUMNS) / COLUMNS;
        const float32 bottom = -1 + 2 * static_cast<float32>(row) / ROWS;
        const StaticArray<uint32, TILE_INDICES> corners{{0, 1, 2, 0, 2, 3}};
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            const float32 x = corner == 1 || corner == 2 ? 2.0F / COLUMNS : 0.0F;
            const float32 y = corner >= 2 ? 2.0F / ROWS : 0.0F;
            positions[tile * CORNERS + corner] = {left + x, bottom + y, 0.5F};
            normals[tile * CORNERS + corner] = normal;
        }
        for (usize index = 0; index < TILE_INDICES; ++index)
        {
            const uint32 corner = isPresent == true ? corners[index] : 0;
            indices[tile * TILE_INDICES + index] = static_cast<uint32>(tile * CORNERS) + corner;
        }
    };
    for (usize tile = 0; tile < COLUMNS * ROWS; ++tile)
    {
        writeTile(tile, true, {0, 0, 1});
    }
    renderer::RenderGraphMesh& mesh = fixture.Meshes[0];
    mesh.Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    mesh.Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    mesh.MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    renderer::DirectLight light;
    light.SourceId = 1;
    light.Color = {1, 1, 1};
    light.Direction = {0, 0, -1};
    light.Intensity = 1;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    inputs.Lights = {&light, 1};
    renderer::RenderGraphMeshContent content;
    content.Identity = renderer::MakeRenderGraphMeshIdentity();
    content.Revision = 1;
    content.BaseRevision = 1;
    uint64 revision = 0;
    renderer::RenderGraphReport report;
    renderer::Renderer compositor;
    REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
    const auto draw = [&](const renderer::RenderGraphMeshContent& drawn) {
        mesh.Content = drawn;
        ++revision;
        REQUIRE(settle(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                            {fixture.Items.GetData(), fixture.Items.GetSize()},
                                            {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                            revision,
                                            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                            report,
                                            &inputs,
                                            revision)) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus confirmed = fixture.Graph.ConfirmSubmission(completion);
        REQUIRE((confirmed == rhi::RasterStatus::Ready || confirmed == rhi::RasterStatus::Pending));
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    };
    draw(content);
    StaticArray<uint8, PIXEL_BYTES> previous = fixture.Pixels;
    Array<renderer::RenderGraphMeshRange> changedVertices;
    Array<renderer::RenderGraphMeshRange> changedIndices;
    constexpr usize EDITS = 8;
    constexpr usize TILE_STEP = 181;
    for (usize edit = 0; edit < EDITS; ++edit)
    {
        ++content.Revision;
        const usize tile = (COLUMNS * ROWS / 2 + edit * TILE_STEP) % (COLUMNS * ROWS);
        writeTile(tile, edit % 2 == 0, {0.8F, 0, 0.6F});
        REQUIRE(changedVertices.TryAdd(
        {
            .First = static_cast<uint32>(tile * CORNERS),
            .Count = static_cast<uint32>(CORNERS),
            .Revision = content.Revision,
        }) == true);
        REQUIRE(changedIndices.TryAdd(
        {
            .First = static_cast<uint32>(tile * TILE_INDICES),
            .Count = static_cast<uint32>(TILE_INDICES),
            .Revision = content.Revision,
        }) == true);
        content.Vertices = changedVertices.AsView();
        content.Indices = changedIndices.AsView();
        draw(content);
        const StaticArray<uint8, PIXEL_BYTES> updated = fixture.Pixels;
        CHECK(updated != previous);
        // Without an identity the same mesh is uploaded whole.
        draw({});
        CHECK(updated == fixture.Pixels);
        previous = updated;
    }
    CHECK(fixture.Graph.GetReport().Resources.UpdatedMeshes >= EDITS - 1);
}

TEST_CASE("Deferred scenes that share materials and G-buffers draw the same pixels as new ones",
          "[render-graph][clustered-deferred][gpu]")
{
    // Each step replaces the scene. A geometry step moves a triangle inside unchanged scene bounds.
    enum class Step : uint8
    {
        Geometry,
        Bounds, ///< Move the triangle's corner outside the scene bounds, which the light clusters cover.
        Material,
        Light,
    };
    const StaticArray<Step, 9> steps{{Step::Geometry,
                                      Step::Geometry,
                                      Step::Geometry,
                                      Step::Material,
                                      Step::Geometry,
                                      Step::Light,
                                      Step::Geometry,
                                      Step::Bounds,
                                      Step::Geometry}};
    constexpr usize RUN_COUNT = 2; // With revisions, then without them, which prepares every scene whole.
    StaticArray<Array<uint8>, RUN_COUNT> pixels{};
    for (usize run = 0; run < RUN_COUNT; ++run)
    {
        const bool hasRevisions = run == 0;
        GraphGpuFixture fixture;
        const core::UniquePtr<renderer::RenderGraphPackage> package =
            LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
        const renderer::RenderGraphPrograms programs =
            package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        const auto settle = [&fixture](rhi::RasterStatus status) -> rhi::RasterStatus {
            constexpr usize POLL_ATTEMPTS = 10000;
            for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
            {
                threading::SleepFor(timing::Milliseconds(1));
                status = fixture.Graph.Poll();
            }
            return status;
        };
        REQUIRE(
            settle(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
        constexpr usize CORNERS = 7;
        // A wall over the view, and a triangle in front of it whose last corner moves.
        StaticArray<math::Vector3, CORNERS> positions{{{-1, -1, 0.4F},
                                                       {1, -1, 0.4F},
                                                       {1, 1, 0.4F},
                                                       {-1, 1, 0.4F},
                                                       {-0.5F, -0.5F, 0.5F},
                                                       {0.5F, -0.5F, 0.5F},
                                                       {0, 0.5F, 0.5F}}};
        const StaticArray<uint32, 9> indices{{0, 1, 2, 0, 2, 3, 4, 5, 6}};
        StaticArray<math::Vector3, CORNERS> normals{};
        for (math::Vector3& normal : normals)
        {
            normal = {0, 0, 1};
        }
        renderer::RenderGraphMesh& mesh = fixture.Meshes[0];
        mesh.Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
        mesh.Geometry.Normals = normals.GetData();
        const uint32 materialIndex = 0;
        mesh.MaterialBindings = {&materialIndex, 1};
        renderer::SceneShaderMaterial material;
        renderer::DirectLight light;
        light.SourceId = 1;
        light.Color = {1, 1, 1};
        light.Direction = {-0.6F, 0, -0.8F};
        light.Intensity = 1;
        light.ShouldCastRasterShadows = true;
        renderer::SceneShaderInputs inputs;
        inputs.Materials = {&material, 1};
        inputs.Lights = {&light, 1};
        inputs.Environment = {0.02F, 0.03F, 0.01F};
        renderer::Renderer compositor;
        REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
                rhi::RasterStatus::Ready);
        REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                           shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
        renderer::ViewMapping mapping;
        REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                             {0, 0, WIDTH, HEIGHT},
                                             WIDTH,
                                             HEIGHT,
                                             mapping) == rhi::RasterStatus::Ready);
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect;
        REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
        renderer::Presentation presentation;
        REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
        renderer::RenderGraphSceneRevisions revisions{1, 1, 1, 1, 1};
        renderer::RenderGraphReport report;
        uint64 sceneRevision = 0;
        for (const Step step : steps)
        {
            if (step == Step::Material)
            {
                material.BaseColor = {0.2F, 0.6F, 0.8F};
                ++revisions.Materials;
            }
            else if (step == Step::Light)
            {
                light.Color = {1, 0.5F, 0.25F};
                ++revisions.Lights;
            }
            else
            {
                positions[CORNERS - 1].X += 0.1F;
                positions[CORNERS - 1].Z += step == Step::Bounds ? 0.2F : 0.0F;
                ++revisions.Geometry;
            }
            ++sceneRevision;
            REQUIRE(settle(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                sceneRevision,
                                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                report,
                                                &inputs,
                                                sceneRevision,
                                                hasRevisions == true ? revisions
                                                                     : renderer::RenderGraphSceneRevisions{})) ==
                    rhi::RasterStatus::Ready);
            CHECK(fixture.Graph.GetAllocationReport().DeferredAllocations == 3);
            REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
            REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
            REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
            rhi::SubmissionToken completion;
            REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
            const rhi::RasterStatus confirmed = fixture.Graph.ConfirmSubmission(completion);
            REQUIRE((confirmed == rhi::RasterStatus::Ready || confirmed == rhi::RasterStatus::Pending));
            REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
            for (const uint8 value : fixture.Pixels)
            {
                REQUIRE(pixels[run].TryAdd(value) == true);
            }
        }
        const renderer::RenderGraphSceneResourceReport resources = fixture.Graph.GetReport().Resources;
        const uint64 reusedTargets = fixture.Graph.GetAllocationReport().ReusedDeferredTargets;
        if (hasRevisions == true)
        {
            // The first scene, the changed material, light and bounds each need a new one.
            constexpr usize CREATED = 4;
            CHECK(resources.CreatedMaterials == CREATED);
            CHECK(resources.ReusedMaterials == steps.GetSize() - CREATED);
            // Only the changed material asks for new G-buffers.
            CHECK(reusedTargets == steps.GetSize() - 2);
        }
        else
        {
            CHECK(resources.CreatedMaterials == steps.GetSize());
            CHECK(resources.ReusedMaterials == 0);
            CHECK(reusedTargets == 0);
        }
    }
    CHECK(pixels[0] == pixels[1]);
    // Every step shows, so an image that a later scene failed to replace would differ.
    for (usize step = 1; step < steps.GetSize(); ++step)
    {
        CAPTURE(step);
        CHECK(std::memcmp(pixels[0].GetData() + step * PIXEL_BYTES,
                          pixels[0].GetData() + (step - 1) * PIXEL_BYTES,
                          PIXEL_BYTES) != 0);
    }
}

TEST_CASE("A Display-only glow follows its item's scale without new geometry, shadow maps or mesh lights",
          "[render-graph][clustered-deferred][gpu]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const auto settle = [&fixture](rhi::RasterStatus status) -> rhi::RasterStatus {
        constexpr usize POLL_ATTEMPTS = 10000;
        for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = fixture.Graph.Poll();
        }
        return status;
    };
    REQUIRE(settle(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    // Two lamps of one black, emissive material: only their glow reaches the camera.
    constexpr usize LAMP_COUNT = 2;
    const StaticArray<math::Vector3, 3> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    renderer::RenderGraphMesh& mesh = fixture.Meshes[0];
    mesh.Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    mesh.MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {};
    material.Emission = {0.6F, 0.4F, 0.2F};
    material.IsEmissionTwoSided = true;
    material.IsEmissionDisplayOnly = true;
    StaticArray<renderer::RenderGraphItem, LAMP_COUNT> lamps{};
    for (usize lamp = 0; lamp < LAMP_COUNT; ++lamp)
    {
        lamps[lamp] = fixture.Items[0];
        lamps[lamp].SourceId = lamp + 1;
        lamps[lamp].MeshToWorld.Translation = {lamp == 0 ? -0.5F : 0.5F, 0, 0};
    }
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    renderer::Renderer compositor;
    REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
    renderer::RenderGraphSceneRevisions revisions{1, 1, 1, 1, 1};
    uint64 sceneRevision = 0;
    const auto update = [&]() {
        renderer::RenderGraphReport report;
        ++sceneRevision;
        return settle(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                           {lamps.GetData(), lamps.GetSize()},
                                           {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                           sceneRevision,
                                           renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                           report,
                                           &inputs,
                                           sceneRevision,
                                           revisions));
    };
    const auto render = [&]() {
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus confirmed = fixture.Graph.ConfirmSubmission(completion);
        REQUIRE((confirmed == rhi::RasterStatus::Ready || confirmed == rhi::RasterStatus::Pending));
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    };
    const usize linked = GetPixel(WIDTH / 4, HEIGHT / 2);
    const usize constant = GetPixel(WIDTH * 3 / 4, HEIGHT / 2);
    REQUIRE(update() == rhi::RasterStatus::Ready);
    render();
    const StaticArray<uint8, PIXEL_BYTES> authored = fixture.Pixels;
    REQUIRE(authored[linked] > 0);
    REQUIRE(authored[linked] == authored[constant]);
    const renderer::RenderGraphSceneResourceReport before = fixture.Graph.GetReport().Resources;
    const uint64 shadowRevision = fixture.Graph.GetSkyVisibilityReport().Revision;
    uint8 previous = authored[linked];
    for (const float32 scale : {0.5F, 0.2F, 0.0F})
    {
        CAPTURE(scale);
        lamps[0].DisplayEmissionScale = scale;
        ++revisions.Lights;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[linked] < previous);
        CHECK(fixture.Pixels[constant] == authored[constant]);
        previous = fixture.Pixels[linked];
    }
    CHECK(previous == 0);
    // A rejected scale keeps the drawable scene.
    for (const float32 scale : {-0.5F, 1.5F, std::numeric_limits<float32>::quiet_NaN()})
    {
        lamps[0].DisplayEmissionScale = scale;
        ++revisions.Lights;
        CHECK(update() == rhi::RasterStatus::InvalidDescription);
        render();
        CHECK(fixture.Pixels[linked] == previous);
    }
    // The full scale restores every pixel.
    lamps[0].DisplayEmissionScale = 1;
    ++revisions.Lights;
    REQUIRE(update() == rhi::RasterStatus::Ready);
    render();
    CHECK(fixture.Pixels == authored);
    const renderer::RenderGraphSceneResourceReport after = fixture.Graph.GetReport().Resources;
    CHECK(after.CreatedMeshes == before.CreatedMeshes);
    CHECK(after.MeshLightPolygons == 0);
    CHECK(after.MeshLightShadowCasters == 0);
    CHECK(after.MeshLightBytes == before.MeshLightBytes);
    CHECK(fixture.Graph.GetSkyVisibilityReport().Revision == shadowRevision);
    // A whole scene preparation applies the same scale as the light-only update.
    lamps[0].DisplayEmissionScale = 0.5F;
    ++revisions.Lights;
    REQUIRE(update() == rhi::RasterStatus::Ready);
    render();
    const StaticArray<uint8, PIXEL_BYTES> dimmed = fixture.Pixels;
    ++revisions.Instances;
    ++revisions.Materials;
    REQUIRE(update() == rhi::RasterStatus::Ready);
    render();
    CHECK(fixture.Pixels == dimmed);
    // Physical emission lights the scene through mesh lights, so the scale leaves it alone.
    material.IsEmissionDisplayOnly = false;
    ++revisions.Materials;
    REQUIRE(update() == rhi::RasterStatus::Ready);
    render();
    CHECK(fixture.Pixels[linked] == authored[linked]);
}

TEST_CASE("forward-lit reuses immutable assets and preserves the drawable scene on rejection",
          "[render-graph][forward-lit][gpu]")
{
    GraphGpuFixture fixture;
    const renderer::RenderGraphPrograms programs =
        packages::rg2_forward_lit::MakePrograms(shaders::renderer_composite::Vertex(),
                                                shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPlan plan = packages::rg2_forward_lit::MakePlan();
    rhi::RasterStatus initialized = fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT);
    for (usize attempt = 0; attempt < 10000 && initialized == rhi::RasterStatus::Pending; ++attempt)
    {
        threading::SleepFor(timing::Milliseconds(1));
        initialized = fixture.Graph.Poll();
    }
    REQUIRE(initialized == rhi::RasterStatus::Ready);
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.Emission = {1, 0, 0};
    const StaticArray<uint8, TEXEL_BYTES> white{{255, 255, 255, 255}};
    material.ColorTexture = {white.GetData(), white.GetSize(), white.GetSize(), 1, 1, rhi::RasterFormat::Rgba8Unorm};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    renderer::RenderGraphReport report;
    const auto update = [&](uint64 revision) {
        rhi::RasterStatus status = fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                        {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                        {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                        revision,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report,
                                                        &inputs,
                                                        revision);
        for (usize attempt = 0; attempt < 10000 && status == rhi::RasterStatus::Pending; ++attempt)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = fixture.Graph.Poll();
        }
        return status;
    };
    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.CreatedMeshes == 1);
    CHECK(fixture.Graph.GetReport().Resources.CreatedTextures == 1);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
    renderer::Renderer compositor;
    REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
    const auto render = [&]() {
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus confirmed = fixture.Graph.ConfirmSubmission(completion);
        REQUIRE((confirmed == rhi::RasterStatus::Ready || confirmed == rhi::RasterStatus::Pending));
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    };
    render();
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CHECK(fixture.Pixels[center] > 200);
    CHECK(fixture.Pixels[center + 1] < 10);
    material.Emission = {0, 1, 0};
    REQUIRE(update(2) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.CreatedMeshes == 1);
    CHECK(fixture.Graph.GetReport().Resources.CreatedTextures == 1);
    CHECK(fixture.Graph.GetReport().Resources.ReusedMeshes == 1);
    CHECK(fixture.Graph.GetReport().Resources.ReusedTextures == 1);
    render();
    CHECK(fixture.Pixels[center] < 10);
    CHECK(fixture.Pixels[center + 1] > 200);
    fixture.Meshes[0].Geometry.Normals = nullptr;
    CHECK(update(3) != rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    render();
    CHECK(fixture.Pixels[center + 1] > 200);
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    material.Emission = {};
    renderer::DirectLight light;
    light.SourceId = 1;
    light.Color = {0, 0, 1};
    light.Direction = {0, 0, -1};
    light.Intensity = 1;
    inputs.Lights = {&light, 1};
    REQUIRE(update(4) == rhi::RasterStatus::Ready);
    render();
    CHECK(fixture.Pixels[center] < 10);
    CHECK(fixture.Pixels[center + 2] > 10);
    CHECK(fixture.Graph.GetReport().Resources.CreatedMeshes == 1);
    CHECK(fixture.Graph.GetReport().Resources.CreatedTextures == 1);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_FORWARD_DIRECTORY, "rg2_forward_lit.lurgrt"});
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    CHECK(decoded.ForwardVertex.Inputs.GetSize() == format::FORWARD_INPUT_COUNT);
    CHECK(decoded.ForwardFragment.Bindings.GetSize() == programs.ForwardFragment.Bindings.GetSize());
    CHECK(decoded.ForwardSurfaceChartFragment.Bindings.GetSize() == decoded.ForwardFragment.Bindings.GetSize() + 1);
    for (const rhi::RasterBinding& binding : decoded.ForwardFragment.Bindings)
    {
        CHECK(binding.Binding != renderer::BAKE_TEXTURE_BINDING);
    }

    namespace scene_format = ludus::content::scene_format;
    scene_format::BakeChartLayout layout;
    REQUIRE(scene_format::TryMakeBakeChartLayout(1, layout) == true);
    constexpr usize CHART_BYTES =
        scene_format::BAKE_CHART_TILE_PIXELS * scene_format::BAKE_CHART_TILE_PIXELS * scene_format::TEXEL_BYTES;
    StaticArray<uint8, CHART_BYTES> chartPixels{};
    for (usize offset = 0; offset < chartPixels.GetSize(); offset += scene_format::TEXEL_BYTES)
    {
        chartPixels[offset] = 255;
    }
    renderer::SceneSurfaceChart chart;
    chart.SourceId = fixture.Items[0].SourceId;
    chart.MeshToWorld = fixture.Items[0].MeshToWorld;
    chart.Scale = {3, 0, 0};
    chart.Irradiance = {chartPixels.GetData(),
                        chartPixels.GetSize(),
                        layout.Width * scene_format::TEXEL_BYTES,
                        layout.Width,
                        layout.Height,
                        rhi::RasterFormat::Rgba8Unorm};
    inputs.SurfaceCharts = {&chart, 1};
    inputs.BakedLightIds = {&light.SourceId, 1};
    REQUIRE(update(5) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.SurfaceChartDraws == 1);
    render();
    CHECK(fixture.Pixels[center] > 64);
    CHECK(fixture.Pixels[center] > fixture.Pixels[center + 2]);
    const uint8 bakedBlue = fixture.Pixels[center + 2];

    // A mismatched placement must switch the draw to the realtime program, even with a chart bound.
    chart.MeshToWorld.Translation.X += 1;
    REQUIRE(update(6) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.SurfaceChartDraws == 0);
    render();
    CHECK(fixture.Pixels[center] < 10);
    CHECK(fixture.Pixels[center + 2] > bakedBlue);
}

TEST_CASE("default clustered deferred adds the baked probe volume to GI Probe Receivers only",
          "[render-graph][clustered-deferred][probe-gi][gpu]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasClusteredDeferred == true);
    // The engine default connects Baked Lighting, so its package carries the probe G-buffer.
    const rhi::ShaderDescription& probeArtifact = programs.DeferredProbeGBufferFragment.Artifact;
    REQUIRE((probeArtifact.Msl.empty() == false || probeArtifact.Spirv.IsEmpty() == false ||
             probeArtifact.Wgsl.empty() == false || probeArtifact.Dxil.IsEmpty() == false));
    constexpr usize POLL_ATTEMPTS = 10000;
    const auto poll = [&](rhi::RasterStatus status) {
        for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = fixture.Graph.Poll();
        }
        return status;
    };
    REQUIRE(poll(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    fixture.Items[0].Material.Color = {1, 1, 1, 1};
    fixture.Cameras[0].CameraPosition = {0, 0, 2};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {1, 1, 1};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};

    // Eight valid probes with red irradiance on every face and unoccluded depth faces enclose the receiver.
    renderer::GiProbeGrid grid;
    grid.OriginWorld = {-10, -10, -10};
    grid.Spacing = 20;
    grid.Counts = {2, 2, 2};
    constexpr uint32 PROBE_COUNT = 8;
    constexpr uint32 ATLAS_WIDTH = LUDUS_GI_PROBE_ATLAS_WIDTH;
    constexpr uint32 PROBE_TEXELS = LUDUS_GI_PROBE_TEXELS;
    constexpr uint32 ATLAS_HEIGHT = (PROBE_COUNT * PROBE_TEXELS + ATLAS_WIDTH - 1) / ATLAS_WIDTH;
    REQUIRE(renderer::HasGiProbeAtlasExtent(grid, ATLAS_WIDTH, ATLAS_HEIGHT) == true);
    Array<uint8> atlasPixels;
    REQUIRE(atlasPixels.TryResize(usize{ATLAS_WIDTH} * ATLAS_HEIGHT * TEXEL_BYTES, 0) == true);
    constexpr uint32 AMBIENT_CUBE_TEXELS = LUDUS_GI_PROBE_FACES;
    for (uint32 probe = 0; probe < PROBE_COUNT; ++probe)
    {
        for (uint32 texel = 0; texel < PROBE_TEXELS; ++texel)
        {
            const usize offset = (usize{probe} * PROBE_TEXELS + texel) * TEXEL_BYTES;
            constexpr uint8 FULL_UNORM = 255;
            atlasPixels[offset] = FULL_UNORM;
            atlasPixels[offset + 1] = texel < AMBIENT_CUBE_TEXELS ? 0 : FULL_UNORM;
            atlasPixels[offset + 2] = texel < AMBIENT_CUBE_TEXELS ? 0 : FULL_UNORM;
            atlasPixels[offset + TEXEL_BYTES - 1] = FULL_UNORM;
        }
    }
    inputs.ProbeVolume.Grid = grid;
    inputs.ProbeVolume.IrradianceScale = 2;
    inputs.ProbeVolume.Atlas = {atlasPixels.GetData(),
                                atlasPixels.GetSize(),
                                usize{ATLAS_WIDTH} * TEXEL_BYTES,
                                ATLAS_WIDTH,
                                ATLAS_HEIGHT,
                                rhi::RasterFormat::Rgba8Unorm};
    uint64 receiverId = fixture.Items[0].SourceId;
    inputs.ProbeReceiverIds = {&receiverId, 1};
    renderer::RenderGraphReport report;
    const auto update = [&](uint64 revision) {
        return poll(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                         {fixture.Items.GetData(), fixture.Items.GetSize()},
                                         {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                         revision,
                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                         report,
                                         &inputs,
                                         revision));
    };
    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.ProbeReceiverDraws == 1);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
    renderer::Renderer compositor;
    REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
    const auto render = [&]() {
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus confirmed = fixture.Graph.ConfirmSubmission(completion);
        REQUIRE((confirmed == rhi::RasterStatus::Ready || confirmed == rhi::RasterStatus::Pending));
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    };
    render();
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    // Without lights, environment or emission, only the probe term lights the white receiver.
    CHECK(fixture.Pixels[center] > 100);
    CHECK(fixture.Pixels[center + 1] < 10);
    CHECK(fixture.Pixels[center + 2] < 10);

    // The bounce keeps the lit profile's hemispherical diffuse weight up to grazing views. The staged default writes
    // clamped linear RGBA8, and unclamped probe irradiance is the unit atlas value times its scale.
    uint64 revision = 1;
    const renderer::ViewDescription facingCamera = fixture.Cameras[0];
    fixture.Cameras[0].OrthographicCamera = true;
    for (const float32 viewCosine : {1.0F, .5F, .2F, .1F})
    {
        fixture.Cameras[0].CameraForward = {math::Sqrt(1 - viewCosine * viewCosine), 0, -viewCosine};
        REQUIRE(update(++revision) == rhi::RasterStatus::Ready);
        render();
        constexpr float32 DIELECTRIC_F0 = .04F;
        constexpr float32 CODE_SCALE = 255;
        // Declared before measuring: half-float G-buffer storage and the RGBA8 target.
        constexpr float32 CODE_TOLERANCE = 2;
        const float32 expectedCodes = CODE_SCALE * inputs.ProbeVolume.IrradianceScale / math::kPiF *
                                      (1 - DIELECTRIC_F0) * renderer::ComputeLitDiffuseTransmission(viewCosine);
        CAPTURE(viewCosine, fixture.Pixels[center], expectedCodes);
        CHECK(math::Abs(static_cast<float32>(fixture.Pixels[center]) - expectedCodes) <= CODE_TOLERANCE);
    }
    fixture.Cameras[0] = facingCamera;

    // A draw that is not a receiver keeps the realtime G-buffer and stays dark.
    receiverId = fixture.Items[0].SourceId + 1;
    REQUIRE(update(++revision) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.ProbeReceiverDraws == 0);
    render();
    CHECK(fixture.Pixels[center] < 10);

    // A receiver list with an atlas that does not match its grid is rejected.
    receiverId = fixture.Items[0].SourceId;
    inputs.ProbeVolume.Atlas.Height = ATLAS_HEIGHT + 1;
    CHECK(update(++revision) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Graph.GetReport().Resources.ProbeReceiverDraws == 0);
}

TEST_CASE("default clustered deferred draws baked surface charts and omits the baked lights' live diffuse once",
          "[render-graph][clustered-deferred][surface-chart][gpu]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasClusteredDeferred == true);
    // The engine default connects Baked Lighting, so its package carries the chart G-buffer beside the probe one.
    const auto hasArtifact = [](const rhi::ShaderDescription& artifact) {
        return artifact.Msl.empty() == false || artifact.Spirv.IsEmpty() == false || artifact.Wgsl.empty() == false ||
               artifact.Dxil.IsEmpty() == false;
    };
    REQUIRE(hasArtifact(programs.DeferredSurfaceChartGBufferFragment.Artifact) == true);
    // The forward chart fragment belongs to the forward-lit profile only.
    CHECK(hasArtifact(programs.ForwardSurfaceChartFragment.Artifact) == false);
    constexpr usize POLL_ATTEMPTS = 10000;
    const auto poll = [&](rhi::RasterStatus status) {
        for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = fixture.Graph.Poll();
        }
        return status;
    };
    REQUIRE(poll(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    fixture.Cameras[0].CameraPosition = {0, 0, 2};
    // The charted draw covers the centre; an uncharted copy beside it sees the same light in realtime. The copy is
    // drawn first, so the resolve must still find the chart material's baked-light flags.
    constexpr usize ITEM_COUNT = 2;
    constexpr float32 REALTIME_OFFSET_X = .6F;
    StaticArray<renderer::RenderGraphItem, ITEM_COUNT> items{{fixture.Items[0], fixture.Items[0]}};
    items[0].SourceId = fixture.Items[0].SourceId + 1;
    items[0].MeshToWorld.Translation.X = REALTIME_OFFSET_X;
    items[1].SourceId = fixture.Items[0].SourceId;
    for (renderer::RenderGraphItem& item : items)
    {
        item.Material.Color = {1, 1, 1, 1};
    }
    constexpr float32 ROUGHNESS = .5F;
    renderer::SceneShaderMaterial material;
    material.BaseColor = {1, 1, 1};
    material.Roughness = ROUGHNESS;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    // A blue directional light along the view axis: at the centre its half vector is the normal.
    renderer::DirectLight light;
    light.SourceId = 1;
    light.Color = {0, 0, 1};
    light.Direction = {0, 0, -1};
    light.Intensity = 1;
    inputs.Lights = {&light, 1};

    namespace scene_format = ludus::content::scene_format;
    scene_format::BakeChartLayout layout;
    REQUIRE(scene_format::TryMakeBakeChartLayout(1, layout) == true);
    constexpr usize CHART_BYTES =
        scene_format::BAKE_CHART_TILE_PIXELS * scene_format::BAKE_CHART_TILE_PIXELS * scene_format::TEXEL_BYTES;
    StaticArray<uint8, CHART_BYTES> chartPixels{};
    for (usize offset = 0; offset < chartPixels.GetSize(); offset += scene_format::TEXEL_BYTES)
    {
        chartPixels[offset] = 255;
    }
    // Red chart irradiance, distinct from the light's colour, so the two terms read in separate channels.
    constexpr float32 CHART_IRRADIANCE = 3;
    StaticArray<renderer::SceneSurfaceChart, ITEM_COUNT> charts{};
    charts[1].SourceId = items[1].SourceId;
    charts[1].MeshToWorld = items[1].MeshToWorld;
    charts[1].Scale = {CHART_IRRADIANCE, 0, 0};
    charts[1].Irradiance = {chartPixels.GetData(),
                            chartPixels.GetSize(),
                            layout.Width * scene_format::TEXEL_BYTES,
                            layout.Width,
                            layout.Height,
                            rhi::RasterFormat::Rgba8Unorm};
    inputs.SurfaceCharts = {charts.GetData(), charts.GetSize()};
    inputs.BakedLightIds = {&light.SourceId, 1};
    renderer::RenderGraphReport report;
    const auto update = [&](uint64 revision) {
        return poll(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                         {items.GetData(), items.GetSize()},
                                         {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                         revision,
                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                         report,
                                         &inputs,
                                         revision));
    };
    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.SurfaceChartDraws == 1);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
    renderer::Renderer compositor;
    REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
    const auto render = [&]() {
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus confirmed = fixture.Graph.ConfirmSubmission(completion);
        REQUIRE((confirmed == rhi::RasterStatus::Ready || confirmed == rhi::RasterStatus::Pending));
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    };
    render();
    // The staged default writes clamped linear RGBA8. At normal incidence with a white dielectric, ShadeMaterial's
    // diffuse weight is (1 - F0) / pi and the GGX lobe at its peak is F0 / (4 pi alpha^2), alpha = roughness^2.
    constexpr float32 DIELECTRIC_F0 = .04F;
    constexpr float32 CODE_SCALE = 255;
    const float32 diffuseCodes = CODE_SCALE * (1 - DIELECTRIC_F0) / math::kPiF;
    const float32 alphaSquared = ROUGHNESS * ROUGHNESS * ROUGHNESS * ROUGHNESS;
    const float32 specularCodes = CODE_SCALE * DIELECTRIC_F0 / (4 * math::kPiF * alphaSquared);
    // Half-float G-buffer storage and the RGBA8 target may move a channel by a few codes.
    constexpr float32 CODE_TOLERANCE = 3;
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CAPTURE(fixture.Pixels[center], fixture.Pixels[center + 2], diffuseCodes, specularCodes);
    // The chart supplies the diffuse once; the baked light keeps only its live specular there.
    CHECK(math::Abs(static_cast<float32>(fixture.Pixels[center]) - CHART_IRRADIANCE * diffuseCodes) <= CODE_TOLERANCE);
    CHECK(math::Abs(static_cast<float32>(fixture.Pixels[center + 2]) - specularCodes) <= CODE_TOLERANCE);
    // The uncharted draw shades the same light's live diffuse and has no chart term.
    constexpr uint32 REALTIME_PIXEL_X = static_cast<uint32>(WIDTH * (1 + REALTIME_OFFSET_X) / 2);
    const usize realtime = GetPixel(REALTIME_PIXEL_X, HEIGHT / 2);
    CAPTURE(fixture.Pixels[realtime], fixture.Pixels[realtime + 2]);
    CHECK(fixture.Pixels[realtime] < CODE_TOLERANCE);
    CHECK(static_cast<float32>(fixture.Pixels[realtime + 2]) > diffuseCodes / 2);

    // An additive bounce chart leaves the direct diffuse live while keeping the chart term.
    inputs.BakedLightIds = {};
    constexpr uint64 BOUNCE_ONLY_REVISION = 2;
    REQUIRE(update(BOUNCE_ONLY_REVISION) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.SurfaceChartDraws == 1);
    render();
    CHECK(math::Abs(static_cast<float32>(fixture.Pixels[center]) - CHART_IRRADIANCE * diffuseCodes) <= CODE_TOLERANCE);
    CHECK(math::Abs(static_cast<float32>(fixture.Pixels[center + 2]) - (diffuseCodes + specularCodes)) <=
          CODE_TOLERANCE);

    // A mismatched placement returns the draw to the realtime G-buffer: no chart term and the live diffuse back.
    charts[1].MeshToWorld.Translation.Y += 1;
    constexpr uint64 MISMATCHED_PLACEMENT_REVISION = BOUNCE_ONLY_REVISION + 1;
    REQUIRE(update(MISMATCHED_PLACEMENT_REVISION) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.SurfaceChartDraws == 0);
    render();
    CHECK(fixture.Pixels[center] < CODE_TOLERANCE);
    CHECK(math::Abs(static_cast<float32>(fixture.Pixels[center + 2]) - (diffuseCodes + specularCodes)) <=
          CODE_TOLERANCE);

    // A chart table that does not match the draw list is rejected and keeps the last drawable scene.
    charts[1].MeshToWorld = items[1].MeshToWorld;
    inputs.SurfaceCharts = {charts.GetData(), 1};
    CHECK(update(MISMATCHED_PLACEMENT_REVISION + 1) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == MISMATCHED_PLACEMENT_REVISION);
}

TEST_CASE("bilinear GPU sampling matches pixel centers and clamps source edges", "[render-graph][gpu][bilinear]")
{
    GraphGpuFixture fixture;
    constexpr usize SOURCE_BYTES = 16;
    constexpr usize CHANNEL_COUNT = 4;
    const StaticArray<uint8, SOURCE_BYTES> pixels{{255, 0, 0, 0, 0, 255, 0, 64, 0, 0, 255, 128, 255, 255, 255, 255}};
    rhi::TextureDescription sourceDescription;
    sourceDescription.Width = 2;
    sourceDescription.Height = 2;
    rhi::TextureHandle source;
    const rhi::RasterStatus sourceStatus = rhi::CreateTexture(fixture.Device,
                                                              sourceDescription,
                                                              {{pixels.GetData(), pixels.GetSize()}, 2 * CHANNEL_COUNT},
                                                              source);
    RequireTextureReady(fixture.Device, source, sourceStatus);
    renderer::RenderGraphProgramCache cache;
    REQUIRE(cache.Initialize(fixture.Device) == rhi::RasterStatus::Ready);
    renderer::internal::RenderGraphUpscaleProgram program;
    REQUIRE(program.Initialize(cache,
                               shaders::renderer_composite::Vertex(),
                               shaders::renderer_composite::Fragment(),
                               true) == rhi::RasterStatus::Ready);
    renderer::internal::RenderGraphUpscalePass upscale;
    REQUIRE(upscale.Initialize(program, source) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(fixture.Device, source) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(upscale.Draw({}) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    // Independent CPU reference: pixel centers map to source texel coordinates u*2-0.5,
    // with edge clamping. The four source colors make red/green/blue orientation observable.
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        const float32 positionY = (static_cast<float32>(y) + .5F) * 2 / static_cast<float32>(HEIGHT) - .5F;
        const float32 weightY = positionY < 0 ? 0 : positionY > 1 ? 1 : positionY;
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            const float32 positionX = (static_cast<float32>(x) + .5F) * 2 / static_cast<float32>(WIDTH) - .5F;
            const float32 weightX = positionX < 0 ? 0 : positionX > 1 ? 1 : positionX;
            for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
            {
                const float32 top = static_cast<float32>(pixels[channel]) * (1 - weightX) +
                                    static_cast<float32>(pixels[CHANNEL_COUNT + channel]) * weightX;
                const float32 bottom = static_cast<float32>(pixels[2 * CHANNEL_COUNT + channel]) * (1 - weightX) +
                                       static_cast<float32>(pixels[3 * CHANNEL_COUNT + channel]) * weightX;
                const int32 expected = static_cast<int32>(top * (1 - weightY) + bottom * weightY + .5F);
                const int32 actual = fixture.Pixels[(static_cast<usize>(y) * WIDTH + x) * CHANNEL_COUNT + channel];
                REQUIRE(actual >= expected - 1);
                REQUIRE(actual <= expected + 1);
            }
        }
    }
}

namespace
{
void CheckSpatialGraphCameraEdits(format::Technique technique)
{
    GraphGpuFixture fixture;
    if (technique != format::Technique::BilinearUpscale)
    {
        rhi::SpatialUpscaleCapabilities capabilities;
        REQUIRE(rhi::GetSpatialUpscaleCapabilities(fixture.Device, capabilities) == rhi::RasterStatus::Ready);
        if (capabilities.IsMetalFxSpatialSupported == false)
        {
            SKIP("MetalFX Spatial unsupported on this device");
        }
    }
    constexpr usize UPSCALE_RESOURCE_COUNT = 3;
    constexpr usize UPSCALE_PASS_COUNT = 2;
    const StaticArray<format::Resource, UPSCALE_RESOURCE_COUNT> resources{
        {{WIDTH / 2, HEIGHT / 2, format::Aspect::Color, 0, 0, 0},
         {WIDTH / 2, HEIGHT / 2, format::Aspect::Depth, 0, 0, 0},
         {WIDTH, HEIGHT, format::Aspect::Color, 2, 1, 0}}};
    StaticArray<format::Pass, UPSCALE_PASS_COUNT> passes{{packages::rg2_offscreen::PASSES[0],
                                                          {technique,
                                                           0,
                                                           2,
                                                           format::ABSENT,
                                                           format::Load::Clear,
                                                           format::Store::Store,
                                                           format::Load::Discard,
                                                           format::Store::Discard,
                                                           0}}};
    passes[1].SceneData = 0;
    passes[1].SourceColor = 0;
    const StaticArray<format::Camera, TABLE_COUNT> cameras{{{2}}};
    renderer::RenderGraphPlan plan = packages::rg2_offscreen::MakePlan();
    plan.Description.ResourceCount = UPSCALE_RESOURCE_COUNT;
    plan.Description.PassCount = UPSCALE_PASS_COUNT;
    plan.Resources = {resources.GetData(), resources.GetSize()};
    plan.Passes = {passes.GetData(), passes.GetSize()};
    plan.Cameras = {cameras.GetData(), cameras.GetSize()};
    plan.PassNames = {};
    fixture.Items[0].Material.Color = {.25F, .5F, .75F, 1};
    REQUIRE(fixture.Graph.Initialize(fixture.Device,
                                     plan,
                                     packages::rg2_offscreen::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                           shaders::renderer_composite::Fragment())) ==
            rhi::RasterStatus::Ready);
    fixture.Update(1);
    fixture.Render();
    const StaticArray<uint8, PIXEL_BYTES> before = fixture.Pixels;
    bool hasInterpolatedEdge = false;
    for (usize pixel = 0; pixel < PIXEL_BYTES; pixel += TEXEL_BYTES)
    {
        hasInterpolatedEdge = hasInterpolatedEdge == true || (fixture.Pixels[pixel] > 0 && fixture.Pixels[pixel] < 64);
    }
    CHECK(hasInterpolatedEdge == true);
    fixture.Cameras[0].WorldToClip.Columns[3].X = .2F;
    fixture.Update(2);
    fixture.Render();
    bool hasChanged = false;
    for (usize index = 0; index < PIXEL_BYTES; ++index)
    {
        hasChanged = hasChanged == true || before[index] != fixture.Pixels[index];
    }
    CHECK(hasChanged == true);
}

} // namespace

TEST_CASE("spatial graph executes rendered scene color and responds to camera edits", "[render-graph][gpu][bilinear]")
{
    CheckSpatialGraphCameraEdits(format::Technique::BilinearUpscale);
}

TEST_CASE("bilinear graphs sharing a program cache draw the private pass pixels with one upscale pipeline",
          "[render-graph][gpu][bilinear][managed-pipeline]")
{
    GraphGpuFixture fixture;
    constexpr usize UPSCALE_RESOURCE_COUNT = 3;
    constexpr usize UPSCALE_PASS_COUNT = 2;
    const StaticArray<format::Resource, UPSCALE_RESOURCE_COUNT> resources{
        {{WIDTH / 2, HEIGHT / 2, format::Aspect::Color, 0, 0, 0},
         {WIDTH / 2, HEIGHT / 2, format::Aspect::Depth, 0, 0, 0},
         {WIDTH, HEIGHT, format::Aspect::Color, 2, 1, 0}}};
    StaticArray<format::Pass, UPSCALE_PASS_COUNT> passes{{packages::rg2_offscreen::PASSES[0],
                                                          {format::Technique::BilinearUpscale,
                                                           0,
                                                           2,
                                                           format::ABSENT,
                                                           format::Load::Clear,
                                                           format::Store::Store,
                                                           format::Load::Discard,
                                                           format::Store::Discard,
                                                           0}}};
    passes[1].SceneData = 0;
    passes[1].SourceColor = 0;
    const StaticArray<format::Camera, TABLE_COUNT> cameras{{{2}}};
    renderer::RenderGraphPlan plan = packages::rg2_offscreen::MakePlan();
    plan.Description.ResourceCount = UPSCALE_RESOURCE_COUNT;
    plan.Description.PassCount = UPSCALE_PASS_COUNT;
    plan.Resources = {resources.GetData(), resources.GetSize()};
    plan.Passes = {passes.GetData(), passes.GetSize()};
    plan.Cameras = {cameras.GetData(), cameras.GetSize()};
    plan.PassNames = {};
    fixture.Items[0].Material.Color = {.25F, .5F, .75F, 1};
    const renderer::RenderGraphPrograms programs =
        packages::rg2_offscreen::MakePrograms(shaders::renderer_composite::Vertex(),
                                              shaders::renderer_composite::Fragment());
    const auto draw = [&](renderer::RenderGraph& inoutGraph, StaticArray<uint8, PIXEL_BYTES>& outPixels) {
        renderer::RenderGraphReport report;
        REQUIRE(inoutGraph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                  {fixture.Items.GetData(), fixture.Items.GetSize()},
                                  {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                  1,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  report) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(inoutGraph.Render(fixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(outPixels)) == true);
    };
    const auto getReport = [](const renderer::RenderGraph& graph) {
        renderer::RenderGraphPipelineReport report;
        REQUIRE(graph.GetPipelineReport(report) == rhi::RasterStatus::Ready);
        return report;
    };
    // The private-cache graph is the unshared pass: its own shaders, layout and pipeline.
    StaticArray<uint8, PIXEL_BYTES> unshared{};
    REQUIRE(fixture.Graph.Initialize(fixture.Device, plan, programs) == rhi::RasterStatus::Ready);
    draw(fixture.Graph, unshared);
    CHECK(getReport(fixture.Graph).Upscale.SharedRequests == 0);
    fixture.Graph.Reset();

    renderer::RenderGraphProgramCache cache;
    REQUIRE(cache.Initialize(fixture.Device) == rhi::RasterStatus::Ready);
    renderer::RenderGraph active;
    REQUIRE(active.Initialize(fixture.Device, plan, programs, nullptr, 0, 0, nullptr, &cache) ==
            rhi::RasterStatus::Ready);
    StaticArray<uint8, PIXEL_BYTES> activePixels{};
    draw(active, activePixels);
    // A candidate generation prepared beside the active graph joins its upscale pipeline.
    renderer::RenderGraph candidate;
    REQUIRE(candidate.Initialize(fixture.Device, plan, programs, nullptr, 0, 0, nullptr, &cache) ==
            rhi::RasterStatus::Ready);
    StaticArray<uint8, PIXEL_BYTES> candidatePixels{};
    draw(candidate, candidatePixels);
    const renderer::RenderGraphPipelineReport activeReport = getReport(active);
    const renderer::RenderGraphPipelineReport candidateReport = getReport(candidate);
    CHECK(activeReport.Upscale.Requests == 1);
    CHECK(activeReport.Upscale.SharedRequests == 0);
    CHECK(activeReport.Upscale.ReadyRequests == 1);
    CHECK(candidateReport.Upscale.Requests == 1);
    CHECK(candidateReport.Upscale.SharedRequests == 1);
    CHECK(candidateReport.Upscale.ReadyRequests == 1);
    CHECK(activeReport.Upscale.PrewarmSeconds == candidateReport.Upscale.PrewarmSeconds);
    CHECK(cache.GetReport().CreatedEntries == 1);
    CHECK(cache.GetReport().SharedLeases == 1);
    // Sharing changes no pixel: the same artifacts, layout and fixed state draw the same image.
    bool isActiveEqual = true;
    bool isCandidateEqual = true;
    for (usize index = 0; index < PIXEL_BYTES; ++index)
    {
        isActiveEqual = isActiveEqual == true && activePixels[index] == unshared[index];
        isCandidateEqual = isCandidateEqual == true && candidatePixels[index] == unshared[index];
    }
    CHECK(isActiveEqual == true);
    CHECK(isCandidateEqual == true);
    candidate.Reset();
    active.Reset();
}

// The trusted Vulkan validation workflow requires [render-graph] cases to execute without skips.
// Platform-specific MetalFX cases remain in the full GPU suite and macOS qualification.
TEST_CASE("MetalFX graph executes rendered scene color and responds to camera edits",
          "[render-graph-metalfx][gpu][metalfx]")
{
    const format::Technique technique =
        GENERATE(format::Technique::MetalFxSpatialUpscale, format::Technique::MetalFxSpatialPerceptualUpscale);
    CheckSpatialGraphCameraEdits(technique);
}

TEST_CASE("MetalFX preserves constant RGB through its private output and surface copy",
          "[render-graph-metalfx][gpu][metalfx]")
{
    const rhi::SpatialUpscaleColorProcessing mode =
        GENERATE(rhi::SpatialUpscaleColorProcessing::Linear, rhi::SpatialUpscaleColorProcessing::Perceptual);
    GraphGpuFixture fixture;
    rhi::SpatialUpscaleCapabilities capabilities;
    REQUIRE(rhi::GetSpatialUpscaleCapabilities(fixture.Device, capabilities) == rhi::RasterStatus::Ready);
    if (capabilities.IsMetalFxSpatialSupported == false)
    {
        SKIP("MetalFX Spatial unsupported on this device");
    }
    constexpr uint32 SOURCE_WIDTH = WIDTH / 2;
    constexpr uint32 SOURCE_HEIGHT = HEIGHT / 2;
    constexpr usize SOURCE_BYTES = static_cast<usize>(SOURCE_WIDTH) * SOURCE_HEIGHT * TEXEL_BYTES;
    StaticArray<uint8, SOURCE_BYTES> pixels{};
    for (usize pixel = 0; pixel < SOURCE_BYTES; pixel += TEXEL_BYTES)
    {
        pixels[pixel] = 64;
        pixels[pixel + 1] = 128;
        pixels[pixel + 2] = 192;
        pixels[pixel + TEXEL_BYTES - 1] = 255;
    }
    rhi::TextureDescription sourceDescription;
    sourceDescription.Width = SOURCE_WIDTH;
    sourceDescription.Height = SOURCE_HEIGHT;
    rhi::TextureHandle source;
    const rhi::RasterStatus sourceStatus =
        rhi::CreateTexture(fixture.Device,
                           sourceDescription,
                           {{pixels.GetData(), pixels.GetSize()}, SOURCE_WIDTH * TEXEL_BYTES},
                           source);
    RequireTextureReady(fixture.Device, source, sourceStatus);
    renderer::RenderGraphProgramCache cache;
    REQUIRE(cache.Initialize(fixture.Device) == rhi::RasterStatus::Ready);
    renderer::internal::RenderGraphUpscaleProgram program;
    REQUIRE(program.Initialize(cache,
                               shaders::renderer_composite::Vertex(),
                               shaders::renderer_composite::Fragment(),
                               true) == rhi::RasterStatus::Ready);
    renderer::internal::RenderGraphMetalFxPass pass;
    REQUIRE(pass.Initialize(fixture.Device, {SOURCE_WIDTH, SOURCE_HEIGHT, WIDTH, HEIGHT, mode}, source, {}, &program) ==
            rhi::RasterStatus::Ready);
    REQUIRE(pass.Poll() == rhi::RasterStatus::Ready);
    REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(pass.Draw() == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    for (usize pixel = 0; pixel < PIXEL_BYTES; pixel += TEXEL_BYTES)
    {
        for (usize channel = 0; channel < TEXEL_BYTES - 1; ++channel)
        {
            const int32 actual = fixture.Pixels[pixel + channel];
            const int32 expected = pixels[channel];
            CHECK(actual >= expected - 2);
            CHECK(actual <= expected + 2);
        }
    }
    REQUIRE(rhi::Destroy(fixture.Device, source) == rhi::RasterStatus::Ready);
}

TEST_CASE("default deferred mesh area lights illuminate a receiver with CPU checked radiance", "[mesh-area][gpu]")
{
    constexpr usize SCENE_COUNT = 2;
    constexpr usize POLL_ATTEMPTS = 10000;
    StaticArray<uint8, PIXEL_BYTES> ordinary{};
    for (const bool shouldUsePrepass : {false, true})
    {
        GraphGpuFixture fixture;
        const PackageLocation location =
            shouldUsePrepass == true
                ? PackageLocation{LUDUS_RG3_CLUSTERED_ZPREPASS_DIRECTORY, "rg2_clustered_ZPrepass.lurgrt"}
                : PackageLocation{LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"};
        const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
        const renderer::RenderGraphPrograms programs =
            package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        const auto poll = [&](rhi::RasterStatus status) {
            for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
            {
                threading::SleepFor(timing::Milliseconds(1));
                status = fixture.Graph.Poll();
            }
            return status;
        };
        REQUIRE(poll(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
                rhi::RasterStatus::Ready);
        // This package exports an offscreen target; explicitly present it before reading the surface.
        rhi::TextureHandle outputTexture;
        rhi::TextureAspect outputAspect;
        REQUIRE(fixture.Graph.GetExportAllocation(0, outputTexture, outputAspect) == rhi::RasterStatus::Ready);
        renderer::Renderer compositor;
        REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
                rhi::RasterStatus::Ready);
        REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                           shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
        renderer::ViewMapping mapping;
        REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                             {0, 0, WIDTH, HEIGHT},
                                             WIDTH,
                                             HEIGHT,
                                             mapping) == rhi::RasterStatus::Ready);
        renderer::Presentation presentation;
        REQUIRE(compositor.PreparePresentation(outputTexture, mapping, presentation) == rhi::RasterStatus::Ready);
        const auto render = [&]() {
            REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
            REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
            REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
            rhi::SubmissionToken completion;
            REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
            const rhi::RasterStatus status = fixture.Graph.ConfirmSubmission(completion);
            REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending));
            REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
        };
        const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
        const StaticArray<uint32, INDEX_COUNT> reversed{{0, 2, 1}};
        StaticArray<renderer::RenderGraphMesh, SCENE_COUNT> meshes{{fixture.Meshes[0], fixture.Meshes[0]}};
        const uint32 receiverMaterial = 0;
        const uint32 emitterMaterial = 1;
        meshes[0].Geometry.Normals = normals.GetData();
        meshes[1].Geometry.Normals = normals.GetData();
        meshes[1].Geometry.Indices = reversed.GetData();
        meshes[0].MaterialBindings = {&receiverMaterial, 1};
        meshes[1].MaterialBindings = {&emitterMaterial, 1};
        StaticArray<renderer::RenderGraphItem, SCENE_COUNT> items{{fixture.Items[0], fixture.Items[0]}};
        items[1].SourceId = 2;
        items[1].MeshIndex = 1;
        items[1].MeshToWorld.Translation = {.8F, 0, .3F};
        StaticArray<renderer::SceneShaderMaterial, SCENE_COUNT> materials{};
        materials[1].BaseColor = {};
        materials[1].Emission = {.7F, .2F, 0};
        renderer::SceneShaderInputs inputs;
        inputs.Materials = {materials.GetData(), materials.GetSize()};
        fixture.Cameras[0].OrthographicCamera = true;
        uint64 revision = 0;
        uint64 contentRevision = 0;
        const auto update = [&](bool hasSceneChanges = true) {
            renderer::RenderGraphReport report;
            ++revision;
            if (hasSceneChanges == true)
            {
                ++contentRevision;
            }
            return poll(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                             {items.GetData(), items.GetSize()},
                                             {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                             revision,
                                             renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                             report,
                                             &inputs,
                                             contentRevision));
        };
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Graph.GetReport().Resources.MeshLightPolygons == 1);
        const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
        CHECK(fixture.Pixels[center] > 0);
        CHECK(fixture.Pixels[center + 1] > 0);
        CHECK(fixture.Pixels[center + 2] == 0);
        Array<math::Vector4> words;
        uint32 recordCount = 0;
        REQUIRE(renderer::internal::AppendRasterMeshLights(meshes[1].Geometry,
                                                           items[1].MeshToWorld,
                                                           materials[1],
                                                           words,
                                                           recordCount) == rhi::RasterStatus::Ready);
        const math::Vector3 positionWorld{1.F / WIDTH, -1.F / HEIGHT, .5F};
        const math::Vector3 expected = renderer::internal::EvaluateRasterMeshLight({words.GetData(), words.GetSize()},
                                                                                   positionWorld,
                                                                                   {0, 0, 1},
                                                                                   {0, 0, 1},
                                                                                   {.5F, .5F, .5F},
                                                                                   0,
                                                                                   1);
        CHECK(math::Abs(float32(fixture.Pixels[center]) - expected.X * 255) <= 2);
        CHECK(math::Abs(float32(fixture.Pixels[center + 1]) - expected.Y * 255) <= 2);
        if (shouldUsePrepass == true)
        {
            CHECK(fixture.Pixels == ordinary);
        }
        else
        {
            ordinary = fixture.Pixels;
        }
        // Isolate the dielectric highlight on a black receiver. At half film the wet ramp takes 0.94
        // roughness to 0.625, matching the dry control. Only F0 changes, from 0.04 to 0.02.
        if (shouldUsePrepass == false)
        {
            renderer::ViewDescription& camera = fixture.Cameras[0];
            const renderer::SceneShaderMaterial dryReceiver = materials[0];
            const math::Vector3 originalEmission = materials[1].Emission;
            materials[0].BaseColor = {};
            for (const bool shouldUseWorkLight : {false, true})
            {
                camera.ShouldShowWorkLight = shouldUseWorkLight;
                // With reverse depth the orthographic work light starts at Z = 1 and points toward the receiver.
                camera.Depth = renderer::DepthConvention::ReverseZ;
                materials[1].Emission = shouldUseWorkLight == true ? math::Vector3{} : math::Vector3{400, 0, 0};
                materials[0].Roughness = 0.625F;
                camera.Rain.Wetness = 0;
                REQUIRE(update() == rhi::RasterStatus::Ready);
                render();
                const float32 dryRed = fixture.Pixels[center];
                materials[0].Roughness = 0.94F;
                camera.Rain.Wetness = 0.5F;
                REQUIRE(update() == rhi::RasterStatus::Ready);
                render();
                const float32 wetRed = fixture.Pixels[center];
                CAPTURE(shouldUseWorkLight, dryRed, wetRed);
                CHECK(dryRed > 12);
                CHECK(dryRed < 250);
                CHECK(math::Abs(dryRed - 2 * wetRed) <= 4);
            }
            camera.Rain = {};
            camera.Depth = renderer::DepthConvention::Conventional;
            camera.ShouldShowWorkLight = false;
            materials[0] = dryReceiver;
            materials[1].Emission = originalEmission;
        }
        // Keep the camera, exposure and geometry fixed. The lens is directly visible off to the right.
        const usize lens = GetPixel(WIDTH * 9 / 10, HEIGHT / 2);
        const math::Vector3 glow = materials[1].Emission;
        materials[1].IsEmissionTwoSided = true;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        const uint8 physicalLensRed = fixture.Pixels[lens];
        const uint8 physicalReceiverRed = fixture.Pixels[center];
        REQUIRE(physicalLensRed > 32);

        materials[1].IsEmissionDisplayOnly = true;
        materials[1].Emission = {};
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        const uint8 darkLensRed = fixture.Pixels[lens];
        const uint8 darkReceiverRed = fixture.Pixels[center];

        materials[1].Emission = glow;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[lens] == physicalLensRed);
        CHECK(fixture.Pixels[lens] > darkLensRed);
        CHECK(fixture.Pixels[center] == darkReceiverRed);
        CHECK(physicalReceiverRed > darkReceiverRed);
        CHECK(fixture.Graph.GetReport().Resources.MeshLightPolygons == 0);
        CHECK(fixture.Graph.GetReport().Resources.MeshLightShadowCasters == 0);
        CHECK(fixture.Graph.GetReport().PendingMeshLightShadowFaces == 0);

        renderer::DirectLight spot;
        spot.Kind = renderer::LightKind::Spot;
        spot.SourceId = 1;
        spot.Position = {0, 0, 1.5F};
        spot.Direction = {0, 0, -1};
        spot.Intensity = 2;
        spot.Range = 4;
        spot.InnerCos = .95F;
        spot.OuterCos = .8F;
        spot.ShouldCastRasterShadows = false;
        inputs.Lights = {&spot, 1};
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[lens] == physicalLensRed);
        CHECK(fixture.Pixels[center] > darkReceiverRed);
        CHECK(fixture.Graph.GetReport().Resources.MeshLightPolygons == 0);

        inputs.Lights = {};
        materials[1].IsEmissionDisplayOnly = false;
        materials[1].IsEmissionTwoSided = false;
        // Exercise the specular table on rough and smooth metals, then change only the camera.
        for (const float32 roughness : {.2F, .8F})
        {
            materials[0].Metallic = 1;
            materials[0].Roughness = roughness;
            REQUIRE(update() == rhi::RasterStatus::Ready);
            render();
            const math::Vector3 metalExpected =
                renderer::internal::EvaluateRasterMeshLight({words.GetData(), words.GetSize()},
                                                            positionWorld,
                                                            {0, 0, 1},
                                                            {0, 0, 1},
                                                            {.5F, .5F, .5F},
                                                            1,
                                                            roughness);
            CHECK(math::Abs(float32(fixture.Pixels[center]) - metalExpected.X * 255) <= 2);
            CHECK(math::Abs(float32(fixture.Pixels[center + 1]) - metalExpected.Y * 255) <= 2);
        }
        materials[0] = {};
        REQUIRE(update() == rhi::RasterStatus::Ready);
        const renderer::RenderGraphSceneResourceReport beforeCamera = fixture.Graph.GetReport().Resources;
        fixture.Cameras[0].CameraForward = {.3F, 0, -1};
        REQUIRE(update(false) == rhi::RasterStatus::Ready);
        render();
        math::Vector3 viewWorld;
        REQUIRE(math::TryNormalize(-fixture.Cameras[0].CameraForward, viewWorld) == math::MathStatus::Success);
        const math::Vector3 cameraExpected =
            renderer::internal::EvaluateRasterMeshLight({words.GetData(), words.GetSize()},
                                                        positionWorld,
                                                        {0, 0, 1},
                                                        viewWorld,
                                                        {.5F, .5F, .5F},
                                                        0,
                                                        1);
        CHECK(math::Abs(float32(fixture.Pixels[center]) - cameraExpected.X * 255) <= 2);
        // A grazing camera keeps the diffuse light that the CPU check keeps.
        constexpr float32 GRAZING_COSINE = .1F;
        viewWorld = {math::Sqrt(1 - GRAZING_COSINE * GRAZING_COSINE), 0, GRAZING_COSINE};
        fixture.Cameras[0].CameraForward = -viewWorld;
        REQUIRE(update(false) == rhi::RasterStatus::Ready);
        render();
        const math::Vector3 grazingExpected =
            renderer::internal::EvaluateRasterMeshLight({words.GetData(), words.GetSize()},
                                                        positionWorld,
                                                        {0, 0, 1},
                                                        viewWorld,
                                                        {.5F, .5F, .5F},
                                                        0,
                                                        1);
        CHECK(math::Abs(float32(fixture.Pixels[center]) - grazingExpected.X * 255) <= 2);
        CHECK(fixture.Graph.GetReport().Resources.CreatedMeshes == beforeCamera.CreatedMeshes);
        CHECK(fixture.Graph.GetReport().Resources.MeshLightBytes == beforeCamera.MeshLightBytes);
        fixture.Cameras[0].CameraForward = {0, 0, -1};
        // A perspective camera hundreds of metres from the origin with a centimetre near plane makes WorldToClip
        // itself ill-conditioned, as in the Sample project's Bistro. The resolve must still reconstruct the receiver.
        constexpr float32 FAR_OFFSET_METERS = 300;
        constexpr float32 NEAR_PLANE_METERS = .01F;
        constexpr float32 FAR_PLANE_METERS = 100;
        // One metre above the receiver plane at z = 0.5, looking down -z.
        constexpr float32 EYE_HEIGHT_METERS = 1.5F;
        const math::Vector3 offsetWorld{FAR_OFFSET_METERS, 0, FAR_OFFSET_METERS};
        const renderer::ViewDescription originCamera = fixture.Cameras[0];
        const StaticArray<renderer::RenderGraphItem, SCENE_COUNT> originItems = items;
        // A brighter emitter keeps the checked signal well above the comparison tolerance.
        constexpr float32 FAR_EMISSION_SCALE = 8;
        const math::Vector3 originEmission = materials[1].Emission;
        materials[1].Emission = originEmission * FAR_EMISSION_SCALE;
        for (renderer::RenderGraphItem& item : items)
        {
            item.MeshToWorld.Translation = item.MeshToWorld.Translation + offsetWorld;
        }
        const math::Vector3 eyeWorld = offsetWorld + math::Vector3{0, 0, EYE_HEIGHT_METERS};
        // Unit x/y scale; w is the distance below the eye, and conventional depth maps near/far to 0/1.
        const float32 depthScale = FAR_PLANE_METERS / (FAR_PLANE_METERS - NEAR_PLANE_METERS);
        renderer::ViewDescription& farCamera = fixture.Cameras[0];
        farCamera.OrthographicCamera = false;
        farCamera.Depth = renderer::DepthConvention::Conventional;
        farCamera.CameraPosition = eyeWorld;
        farCamera.WorldToClip.Columns[0] = {1, 0, 0, 0};
        farCamera.WorldToClip.Columns[1] = {0, 1, 0, 0};
        farCamera.WorldToClip.Columns[2] = {0, 0, -depthScale, -1};
        farCamera.WorldToClip.Columns[3] = {-eyeWorld.X,
                                            -eyeWorld.Y,
                                            depthScale * (eyeWorld.Z - NEAR_PLANE_METERS),
                                            eyeWorld.Z};
        math::Matrix4 directInverse;
        CHECK(math::TryInverse(farCamera.WorldToClip, directInverse) == math::MathStatus::IllConditioned);
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        Array<math::Vector4> farWords;
        uint32 farRecords = 0;
        REQUIRE(renderer::internal::AppendRasterMeshLights(meshes[1].Geometry,
                                                           items[1].MeshToWorld,
                                                           materials[1],
                                                           farWords,
                                                           farRecords) == rhi::RasterStatus::Ready);
        const math::Vector3 farPositionWorld = offsetWorld + positionWorld;
        math::Vector3 farViewWorld;
        REQUIRE(math::TryNormalize(eyeWorld - farPositionWorld, farViewWorld) == math::MathStatus::Success);
        const math::Vector3 farExpected =
            renderer::internal::EvaluateRasterMeshLight({farWords.GetData(), farWords.GetSize()},
                                                        farPositionWorld,
                                                        {0, 0, 1},
                                                        farViewWorld,
                                                        {.5F, .5F, .5F},
                                                        0,
                                                        1);
        CHECK(farExpected.X * 255 > 16);
        CHECK(math::Abs(float32(fixture.Pixels[center]) - farExpected.X * 255) <= 2);
        CHECK(math::Abs(float32(fixture.Pixels[center + 1]) - farExpected.Y * 255) <= 2);
        materials[1].Emission = originEmission;
        items = originItems;
        fixture.Cameras[0] = originCamera;
        // A fanned 64-segment disk merges into one 64-corner record. The resolve streams its edges and must match
        // the CPU check, which fans the record into clip-safe pieces, on rough dielectrics and glossy metals.
        constexpr usize DISK_SEGMENTS = 64;
        // Centered 0.55 m from the checked receiver point in world space, close enough without covering it.
        constexpr float32 DISK_RADIUS = .45F;
        constexpr float32 DISK_CENTER_X = -.25F;
        StaticArray<math::Vector3, DISK_SEGMENTS + 1> diskPositions{};
        StaticArray<math::Vector3, DISK_SEGMENTS + 1> diskNormals{};
        StaticArray<uint32, DISK_SEGMENTS * INDEX_COUNT> diskIndices{};
        diskPositions[0] = {DISK_CENTER_X, 0, .5F};
        diskNormals[0] = {0, 0, 1};
        for (usize segment = 0; segment < DISK_SEGMENTS; ++segment)
        {
            const float32 angle = static_cast<float32>(segment) * 2 * math::kPiF / static_cast<float32>(DISK_SEGMENTS);
            diskPositions[segment + 1] = {DISK_CENTER_X + DISK_RADIUS * math::Cos(angle),
                                          DISK_RADIUS * math::Sin(angle),
                                          .5F};
            diskNormals[segment + 1] = {0, 0, 1};
            diskIndices[segment * INDEX_COUNT] = 0;
            diskIndices[segment * INDEX_COUNT + 1] = static_cast<uint32>(1 + (segment + 1) % DISK_SEGMENTS);
            diskIndices[segment * INDEX_COUNT + 2] = static_cast<uint32>(1 + segment);
        }
        const renderer::RenderGraphMesh triangleEmitter = meshes[1];
        meshes[1].Geometry = {diskPositions.GetData(),
                              diskPositions.GetSize(),
                              diskIndices.GetData(),
                              diskIndices.GetSize()};
        meshes[1].Geometry.Normals = diskNormals.GetData();
        Array<math::Vector4> diskWords;
        uint32 diskRecords = 0;
        REQUIRE(renderer::internal::AppendRasterMeshLights(meshes[1].Geometry,
                                                           items[1].MeshToWorld,
                                                           materials[1],
                                                           diskWords,
                                                           diskRecords) == rhi::RasterStatus::Ready);
        REQUIRE(diskRecords == 1);
        for (const float32 metallic : {0.F, 1.F})
        {
            materials[0].Metallic = metallic;
            materials[0].Roughness = metallic == 1 ? .3F : 1;
            REQUIRE(update() == rhi::RasterStatus::Ready);
            render();
            CHECK(fixture.Graph.GetReport().Resources.MeshLightPolygons == 1);
            const math::Vector3 diskExpected =
                renderer::internal::EvaluateRasterMeshLight({diskWords.GetData(), diskWords.GetSize()},
                                                            positionWorld,
                                                            {0, 0, 1},
                                                            {0, 0, 1},
                                                            {.5F, .5F, .5F},
                                                            metallic,
                                                            materials[0].Roughness);
            CHECK(diskExpected.X * 255 > 4);
            CHECK(math::Abs(float32(fixture.Pixels[center]) - diskExpected.X * 255) <= 2);
            CHECK(math::Abs(float32(fixture.Pixels[center + 1]) - diskExpected.Y * 255) <= 2);
        }
        materials[0] = {};
        meshes[1] = triangleEmitter;
        // Emission edits replace the immutable light generation, with no invented analytic source.
        materials[1].Emission = {};
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[center] == 0);
        CHECK(fixture.Pixels[center + 1] == 0);
        // Back-side emission contributes only when explicitly authored two-sided.
        materials[1].Emission = {.7F, .2F, 0};
        meshes[1].Geometry.Indices = fixture.Indices.GetData();
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[center] == 0);
        materials[1].IsEmissionTwoSided = true;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[center] > 0);
        // Retain every emitter contribution at the Staircase2 triangle count. Splitting
        // constant radiance across coincident triangles leaves the receiver integral unchanged.
        constexpr usize EMITTER_TRIANGLES = 336;
        Array<uint32> repeatedIndices;
        REQUIRE(repeatedIndices.TryResize(EMITTER_TRIANGLES * INDEX_COUNT) == true);
        for (usize index = 0; index < repeatedIndices.GetSize(); ++index)
        {
            repeatedIndices[index] = fixture.Indices[index % INDEX_COUNT];
        }
        const StaticArray<uint8, PIXEL_BYTES> singleEmitter = fixture.Pixels;
        meshes[1].Geometry.Indices = repeatedIndices.GetData();
        meshes[1].Geometry.IndexCount = repeatedIndices.GetSize();
        materials[1].Emission = materials[1].Emission / static_cast<float32>(EMITTER_TRIANGLES);
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Graph.GetReport().Resources.MeshLightPolygons == EMITTER_TRIANGLES);
        CHECK(math::Abs(float32(fixture.Pixels[center]) - float32(singleEmitter[center])) <= 2);
        CHECK(math::Abs(float32(fixture.Pixels[center + 1]) - float32(singleEmitter[center + 1])) <= 2);
        meshes[1].Geometry.Indices = fixture.Indices.GetData();
        meshes[1].Geometry.IndexCount = fixture.Indices.GetSize();
        materials[1].Emission = {.7F, .2F, 0};
        REQUIRE(update() == rhi::RasterStatus::Ready);
        render();
        const StaticArray<uint8, PIXEL_BYTES> lastDrawable = fixture.Pixels;
        const uint64 lastRevision = fixture.Graph.GetDrawableSceneRevision();
        // Too many emitter triangles rejects preparation and preserves the drawable generation.
        constexpr usize EXCESS_TRIANGLES = renderer::MAX_RASTER_MESH_LIGHT_POLYGONS + 1;
        Array<uint32> excessIndices;
        REQUIRE(excessIndices.TryResize(EXCESS_TRIANGLES * INDEX_COUNT) == true);
        for (usize index = 0; index < excessIndices.GetSize(); ++index)
        {
            excessIndices[index] = reversed[index % INDEX_COUNT];
        }
        meshes[1].Geometry.Indices = excessIndices.GetData();
        meshes[1].Geometry.IndexCount = excessIndices.GetSize();
        CHECK(update() == rhi::RasterStatus::CapacityExceeded);
        CHECK(fixture.Graph.GetDrawableSceneRevision() == lastRevision);
        render();
        CHECK(fixture.Pixels == lastDrawable);
        meshes[1].Geometry.Indices = reversed.GetData();
        meshes[1].Geometry.IndexCount = reversed.GetSize();
        renderer::DirectLight proxy;
        proxy.SourceId = 1;
        proxy.Kind = renderer::LightKind::AreaOneSided;
        inputs.Lights = {&proxy, 1};
        CHECK(update() == rhi::RasterStatus::Unsupported);
        CHECK(fixture.Graph.GetDrawableSceneRevision() == lastRevision);
        render();
        CHECK(fixture.Pixels == lastDrawable);
    }
}

namespace
{
// The directional and mesh-light shadow scenes drawn with the default graph at `location`. Appends the digest of
// every frame it draws to inoutFrames.
void DrawDeferredShadowScenes(const PackageLocation& location, Array<uint64>& inoutFrames)
{
    constexpr usize SCENE_COUNT = 3;
    constexpr usize POLL_ATTEMPTS = 10000;
    constexpr usize WALL_VERTEX_COUNT = 4;
    constexpr usize WALL_INDEX_COUNT = 6;
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasPointShadowFaceRefinement == true);
    const auto poll = [&](rhi::RasterStatus status) {
        for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = fixture.Graph.Poll();
        }
        return status;
    };
    REQUIRE(poll(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    rhi::TextureHandle outputTexture;
    rhi::TextureAspect outputAspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, outputTexture, outputAspect) == rhi::RasterStatus::Ready);
    renderer::Renderer compositor;
    REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(outputTexture, mapping, presentation) == rhi::RasterStatus::Ready);
    const auto render = [&]() {
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus status = fixture.Graph.ConfirmSubmission(completion);
        REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending));
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
        REQUIRE(inoutFrames.TryAdd(ComputeFrameDigest(fixture.Pixels)) == true);
    };
    // The receiver and the downward emitter of the CPU-checked test, plus a vertical wall at x = 0.15 between the
    // receiver's centre and the whole emitter. The orthographic camera looks straight down, so it sees the wall
    // edge-on and the centre pixel still shows the receiver.
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    const StaticArray<uint32, INDEX_COUNT> reversed{{0, 2, 1}};
    const StaticArray<math::Vector3, WALL_VERTEX_COUNT> wallPositions{
        {{.15F, -1, .45F}, {.15F, 1, .45F}, {.15F, 1, 1}, {.15F, -1, 1}}};
    const StaticArray<math::Vector3, WALL_VERTEX_COUNT> wallNormals{{{-1, 0, 0}, {-1, 0, 0}, {-1, 0, 0}, {-1, 0, 0}}};
    const StaticArray<uint32, WALL_INDEX_COUNT> wallIndices{{0, 2, 1, 0, 3, 2}};
    StaticArray<renderer::RenderGraphMesh, SCENE_COUNT> meshes{
        {fixture.Meshes[0], fixture.Meshes[0], fixture.Meshes[0]}};
    const uint32 receiverMaterial = 0;
    const uint32 emitterMaterial = 1;
    meshes[0].Geometry.Normals = normals.GetData();
    meshes[1].Geometry.Normals = normals.GetData();
    meshes[1].Geometry.Indices = reversed.GetData();
    meshes[2].Geometry = {wallPositions.GetData(),
                          wallPositions.GetSize(),
                          wallIndices.GetData(),
                          wallIndices.GetSize()};
    meshes[2].Geometry.Normals = wallNormals.GetData();
    meshes[0].MaterialBindings = {&receiverMaterial, 1};
    meshes[1].MaterialBindings = {&emitterMaterial, 1};
    meshes[2].MaterialBindings = {&receiverMaterial, 1};
    StaticArray<renderer::RenderGraphItem, SCENE_COUNT> items{{fixture.Items[0], fixture.Items[0], fixture.Items[0]}};
    items[1].SourceId = 2;
    items[1].MeshIndex = 1;
    items[1].MeshToWorld.Translation = {.8F, 0, .3F};
    items[2].SourceId = 3;
    items[2].MeshIndex = 2;
    StaticArray<renderer::SceneShaderMaterial, 2> materials{};
    materials[1].BaseColor = {};
    // Bright enough that the lit receiver stands well clear of the shadowed one in eight bits.
    materials[1].Emission = {5.6F, 1.6F, 0};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    fixture.Cameras[0].OrthographicCamera = true;
    uint64 revision = 0;
    const auto update = [&](usize itemCount) {
        renderer::RenderGraphReport report;
        ++revision;
        return poll(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                         {items.GetData(), itemCount},
                                         {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                         revision,
                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                         report,
                                         &inputs,
                                         revision));
    };
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    SECTION("a cooked caster outside the camera still shadows the receiver")
    {
        // Clip the camera to x in [-.1,.1], which leaves every root's wall outside it. The stand draws five walls, so
        // its shadow must match five individual walls, not one: the shadow map keeps the wall nearest the light, whose
        // penumbra lets some light through where the wall at x=.15 alone lets none.
        fixture.Cameras[0].WorldToClip.Columns[0].X = 10;
        // Bright enough that the light left in the penumbra spans several codes in eight bits.
        materials[1].Emission = {90, 26, 0};
        StaticArray<renderer::RenderGraphItem, 2 + SEAM_ROOT_COUNT> scene{};
        scene[0] = items[0];
        scene[1] = items[1];
        const auto draw = [&](usize itemCount) {
            renderer::RenderGraphReport report;
            ++revision;
            REQUIRE(poll(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                              {scene.GetData(), itemCount},
                                              {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                              revision,
                                              renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                              report,
                                              &inputs,
                                              revision)) == rhi::RasterStatus::Ready);
            render();
        };
        draw(2);
        const uint8 lit = fixture.Pixels[center];
        for (usize index = 0; index < SEAM_ROOT_COUNT; ++index)
        {
            renderer::RenderGraphItem& wall = scene[2 + index];
            wall = items[2];
            wall.SourceId = items[2].SourceId + index;
            wall.MeshToWorld.Translation.X = SEAM_ROOT_CENTERS_WORLD[index];
        }
        draw(scene.GetSize());
        const StaticArray<uint8, PIXEL_BYTES> individual = fixture.Pixels;
        REQUIRE(individual[center] < lit / 2);
        const SharedPtr<const renderer::FoliageStand> stand = MakeSeamStand();
        scene[2] = items[2];
        scene[2].FoliageOrNull = &stand;
        draw(SCENE_COUNT);
        // The stand's conservative bounds give the light a slightly longer depth range than the walls' own bounds,
        // which can flip a shadow tap at a penumbra's edge (one pixel on Metal). Losing the wall nearest the light
        // changes 1,861 of the 6,144 pixels.
        constexpr usize MAXIMUM_DIFFERING_PIXELS = 16;
        usize differingPixels = 0;
        for (usize y = 0; y < HEIGHT; ++y)
        {
            for (usize x = 0; x < WIDTH; ++x)
            {
                const usize pixel = GetPixel(x, y);
                if (fixture.Pixels[pixel] != individual[pixel] || fixture.Pixels[pixel + 1] != individual[pixel + 1])
                {
                    ++differingPixels;
                }
            }
        }
        CHECK(fixture.Pixels[center] < lit / 2);
        CHECK(differingPixels <= MAXIMUM_DIFFERING_PIXELS);
    }
    SECTION("mesh lights cast shadows from cached cube faces")
    {
        // Without the wall the receiver is lit; the shadow lookup must not darken it.
        REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
        // Published faces wait for the first frame, which draws all five within its budgets.
        CHECK(fixture.Graph.GetReport().PendingMeshLightShadowFaces == 5);
        CHECK(fixture.Graph.HasPendingShadowMaps() == true);
        render();
        CHECK(fixture.Graph.GetReport().PendingMeshLightShadowFaces == 0);
        CHECK(fixture.Graph.HasPendingShadowMaps() == false);
        const uint8 litRed = fixture.Pixels[center];
        const uint8 litGreen = fixture.Pixels[center + 1];
        CHECK(litRed > 16);
        CHECK(fixture.Graph.GetReport().Resources.MeshLightShadowCasters == 1);
        CHECK(fixture.Graph.GetReport().Resources.UnshadowedMeshLights == 0);
        CHECK(fixture.Graph.GetReport().Resources.MeshLightShadowFaces == 5);
        // A second frame changes nothing: every face was drawn in the first.
        render();
        CHECK(fixture.Pixels[center] == litRed);
        // The wall hides the whole emitter from the centre.
        REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[center] <= 1);
        CHECK(fixture.Pixels[center + 1] <= 1);
        // Removing it restores the lit value.
        REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[center] == litRed);
        CHECK(fixture.Pixels[center + 1] == litGreen);
    }
    SECTION("point and moving spot lights honor raster shadow intent")
    {
        constexpr float32 LIGHT_OFFSET_METRES = 0.8F;
        constexpr float32 RECEIVER_TO_LIGHT_METRES = 0.3F;
        constexpr float32 INNER_COSINE = 0.997F;
        constexpr float32 OUTER_COSINE = 0.99F;
        constexpr usize CONE_PROBE_DELTA_PIXELS = 10;
        materials[1].Emission = {};
        renderer::DirectLight light;
        light.SourceId = 1;
        light.Kind = GENERATE(renderer::LightKind::Point, renderer::LightKind::Spot);
        light.Position = {LIGHT_OFFSET_METRES, 0, LIGHT_OFFSET_METRES};
        light.Direction = {-LIGHT_OFFSET_METRES, 0, -RECEIVER_TO_LIGHT_METRES};
        light.InnerCos = INNER_COSINE;
        light.OuterCos = OUTER_COSINE;
        inputs.Lights = {&light, 1};
        const usize outside = GetPixel(WIDTH / 2, HEIGHT / 2 + CONE_PROBE_DELTA_PIXELS);

        // A ray from the centre of the z=.5 receiver to this light crosses the wall at x=.15, z=.55625.
        light.ShouldCastRasterShadows = false;
        REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
        render();
        REQUIRE(fixture.Pixels[center] > 16);
        CHECK(fixture.Graph.GetReport().Resources.PunctualShadowLights == 0);
        if (light.Kind == renderer::LightKind::Spot)
        {
            CHECK(fixture.Pixels[outside] <= 1);
        }

        light.ShouldCastRasterShadows = true;
        REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Graph.GetReport().Resources.PunctualShadowLights == 1);
        CHECK(fixture.Graph.GetReport().Resources.UnshadowedPunctualLights == 0);
        CHECK(fixture.Pixels[center] <= 1);
        if (light.Kind == renderer::LightKind::Spot)
        {
            CHECK(fixture.Pixels[outside] <= 1);
        }

        // Move the source to the receiver's side of the wall and aim at the same point.
        light.Position.X = -LIGHT_OFFSET_METRES;
        light.Direction.X = LIGHT_OFFSET_METRES;
        REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[center] > 16);
        light.Intensity = 0;
        REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Graph.GetReport().Resources.PunctualShadowLights == 0);
        CHECK(fixture.Pixels[center] <= 1);
        inputs.Lights = {};
        REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[center] <= 1);

        if (light.Kind == renderer::LightKind::Spot)
        {
            // The red spot and green emitter share the atlas with a downward blue directional light.
            // The wall blocks the first two paths to the centre and is edge-on to the last.
            StaticArray<renderer::DirectLight, 2> lights{};
            lights[0] = light;
            lights[0].Intensity = 1;
            lights[0].Position.X = LIGHT_OFFSET_METRES;
            lights[0].Direction.X = -LIGHT_OFFSET_METRES;
            lights[0].Color = {1, 0, 0};
            lights[1].SourceId = 2;
            lights[1].Kind = renderer::LightKind::Directional;
            lights[1].Direction = {0, 0, -1};
            lights[1].Color = {0, 0, 1};
            materials[1].Emission = {0, 5.6F, 0};
            inputs.Lights = lights.AsView();
            REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
            render();
            REQUIRE(fixture.Pixels[center] > 16);
            REQUIRE(fixture.Pixels[center + 1] > 16);
            REQUIRE(fixture.Pixels[center + 2] > 16);
            REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
            render();
            const renderer::RenderGraphSceneResourceReport report = fixture.Graph.GetReport().Resources;
            CHECK(report.DirectionalShadowLights == 1);
            CHECK(report.PunctualShadowLights == 1);
            CHECK(report.MeshLightShadowCasters == 1);
            CHECK(fixture.Pixels[center] <= 1);
            CHECK(fixture.Pixels[center + 1] <= 1);
            CHECK(fixture.Pixels[center + 2] > 16);
        }
    }
    SECTION("point shadow filtering keeps grazing receivers clean across a cube seam")
    {
        // The flat receiver straddles the -X and -Z cube faces. Its smooth shading normal is almost tangent to the
        // light direction, so the old receiver-plane comparison could mistake its own depth for a blocker.
        constexpr math::Vector3 TILTED_NORMAL_WORLD{-.7F, 0, .714F};
        const StaticArray<math::Vector3, VERTEX_COUNT> tiltedNormals{
            {TILTED_NORMAL_WORLD, TILTED_NORMAL_WORLD, TILTED_NORMAL_WORLD}};
        meshes[0].Geometry.Normals = tiltedNormals.GetData();
        renderer::DirectLight light;
        light.SourceId = 1;
        light.Kind = renderer::LightKind::Point;
        light.Position = {1, 0, 1.5F};
        light.Range = 9;
        inputs.Lights = {&light, 1};
        fixture.Cameras[0].LightingView = renderer::DeferredLightingView::ShadowCoverage;
        fixture.Cameras[0].LightingViewSourceId = light.SourceId;
        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        constexpr usize HALF_SIZE_PIXELS = 6;
        constexpr uint8 FULL_VISIBILITY = 255;
        usize selfShadowed = 0;
        for (usize row = HEIGHT / 2 - HALF_SIZE_PIXELS; row <= HEIGHT / 2 + HALF_SIZE_PIXELS; ++row)
        {
            for (usize column = WIDTH / 2 - HALF_SIZE_PIXELS; column <= WIDTH / 2 + HALF_SIZE_PIXELS; ++column)
            {
                selfShadowed += fixture.Pixels[GetPixel(column, row)] < FULL_VISIBILITY ? 1 : 0;
            }
        }
        CHECK(selfShadowed == 0);
    }
    SECTION("a thin offscreen blocker resolves on the finer point face across flashlight turns")
    {
        // At y = .5 the blocker is halfway to the light, well outside the zoomed view. Its projected strip
        // straddles the two central samples of the 504-texel interior but falls between samples at 248.
        constexpr float32 HALF_WIDTH_METRES = .0019F;
        constexpr float32 CAMERA_ZOOM = 24;
        constexpr float32 FULL_VISIBILITY = 255;
        constexpr float32 MAX_ROW_MEAN_ERROR = .035F;
        const StaticArray<math::Vector3, WALL_VERTEX_COUNT> stripWorld{{{-HALF_WIDTH_METRES, .5F, .5F},
                                                                        {HALF_WIDTH_METRES, .5F, .5F},
                                                                        {HALF_WIDTH_METRES, .5F, 1},
                                                                        {-HALF_WIDTH_METRES, .5F, 1}}};
        meshes[2].Geometry.Positions = stripWorld.GetData();
        materials[1].Emission = {};
        StaticArray<renderer::DirectLight, 2> lights{};
        lights[0].SourceId = 1;
        lights[0].Kind = renderer::LightKind::Point;
        lights[0].Position = {0, 1, .75F};
        lights[0].Range = 9;
        lights[1].SourceId = 2;
        lights[1].Kind = renderer::LightKind::Spot;
        lights[1].Intensity = 2 * lights[0].Intensity;
        lights[1].Position = {0, 1, 1};
        lights[1].InnerCos = 1;
        lights[1].OuterCos = .99F;
        inputs.Lights = lights.AsView();
        renderer::ViewDescription& camera = fixture.Cameras[0];
        camera.LightingView = renderer::DeferredLightingView::ShadowCoverage;
        camera.LightingViewSourceId = lights[0].SourceId;
        camera.WorldToClip.Columns[0].X = CAMERA_ZOOM;
        camera.WorldToClip.Columns[1].Y = CAMERA_ZOOM;
        for (const float32 turn : {0.F, 1.F})
        {
            lights[1].Direction = {turn, 0, -1};
            REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
            render();
            REQUIRE(fixture.Graph.GetReport().Resources.PunctualShadowLights == 2);
            float32 error = 0;
            for (usize column = 0; column < WIDTH; ++column)
            {
                const float32 xWorld = ((2 * static_cast<float32>(column) + 1) / WIDTH - 1) / CAMERA_ZOOM;
                const float32 yWorld = -1 / (CAMERA_ZOOM * HEIGHT);
                const float32 xAtBlocker = xWorld * .5F / (1 - yWorld);
                const float32 exact = math::Abs(xAtBlocker) < HALF_WIDTH_METRES ? 0.F : 1.F;
                const float32 visibility =
                    static_cast<float32>(fixture.Pixels[GetPixel(column, HEIGHT / 2)]) / FULL_VISIBILITY;
                error += math::Abs(visibility - exact);
            }
            CHECK(error / WIDTH < MAX_ROW_MEAN_ERROR);
        }
        // Move the point so the visible receiver straddles -Y (refined) and -Z (base). Without the strip,
        // both sides of the seam and the tie must remain fully lit.
        lights[0].Position.Z = 1.5F;
        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        for (usize row = 0; row < HEIGHT; ++row)
        {
            CHECK(fixture.Pixels[GetPixel(WIDTH / 2, row)] == FULL_VISIBILITY);
        }
    }
    SECTION("a magnified point shadow has fractional coverage at the blocker edge")
    {
        // The half-plane caster is behind the camera-visible receiver in clip depth but between that surface and
        // the light. At the centre of the view the caster's straight edge projects onto receiverWorld.x = 0.
        constexpr float32 BLOCKER_DEPTH_WORLD = .75F;
        const StaticArray<math::Vector3, WALL_VERTEX_COUNT> blockerPositionsWorld{{{-1, -1, BLOCKER_DEPTH_WORLD},
                                                                                   {0, -1, BLOCKER_DEPTH_WORLD},
                                                                                   {0, 1, BLOCKER_DEPTH_WORLD},
                                                                                   {-1, 1, BLOCKER_DEPTH_WORLD}}};
        meshes[2].Geometry.Positions = blockerPositionsWorld.GetData();
        materials[1].Emission = {};
        renderer::DirectLight light;
        light.SourceId = 1;
        light.Kind = renderer::LightKind::Point;
        light.Position = {0, 0, 1.5F};
        light.Range = 9;
        inputs.Lights = {&light, 1};
        fixture.Cameras[0].LightingView = renderer::DeferredLightingView::ShadowCoverage;
        fixture.Cameras[0].LightingViewSourceId = light.SourceId;
        constexpr float32 CAMERA_ZOOM = 24;
        fixture.Cameras[0].WorldToClip.Columns[0].X = CAMERA_ZOOM;
        fixture.Cameras[0].WorldToClip.Columns[1].Y = CAMERA_ZOOM;
        REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
        render();
        constexpr usize PROBE_DELTA_PIXELS = 12;
        constexpr uint8 FULL_VISIBILITY = 255;
        const usize probeStart = WIDTH / 2 - PROBE_DELTA_PIXELS;
        const usize probeEnd = WIDTH / 2 + PROBE_DELTA_PIXELS;
        CHECK(fixture.Pixels[GetPixel(probeStart, HEIGHT / 2)] <= 1);
        CHECK(fixture.Pixels[GetPixel(probeEnd, HEIGHT / 2)] == FULL_VISIBILITY);
        usize filtered = 0;
        for (usize column = probeStart; column <= probeEnd; ++column)
        {
            const uint8 pixel = fixture.Pixels[GetPixel(column, HEIGHT / 2)];
            filtered += pixel > 1 && pixel < FULL_VISIBILITY ? 1 : 0;
        }
        CHECK(filtered > 0);
    }
    SECTION("a textured hair card blocks a directional shadow only where its mask passes")
    {
        constexpr usize MATERIAL_COUNT = 3;
        constexpr uint32 CASTER_MATERIAL = MATERIAL_COUNT - 1;
        StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> shadowMaterials{};
        HairCardCoverageFixture coverage;
        coverage.SetMask(shadowMaterials[CASTER_MATERIAL]);
        meshes[2].MaterialBindings = {&CASTER_MATERIAL, 1};
        inputs.Materials = {shadowMaterials.GetData(), shadowMaterials.GetSize()};
        renderer::DirectLight light;
        light.SourceId = 1;
        light.Kind = renderer::LightKind::Directional;
        light.Direction = {-1, 0, -1};
        light.Color = {1, 1, 1};
        light.Intensity = 2;
        inputs.Lights = {&light, 1};
        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        const uint8 lit = fixture.Pixels[center];
        REQUIRE(lit > 32);
        const auto measureShadow = [&](uint8 alpha, float32 cutoff, bool hasExpectedCoverage) {
            coverage.Texture[HairCardCoverageFixture::TEXEL_BYTES - 1] = alpha;
            shadowMaterials[CASTER_MATERIAL].AlphaCutoff = cutoff;
            REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
            render();
            CAPTURE(alpha, cutoff);
            CHECK(fixture.Graph.GetReport().Resources.DirectionalShadowLights == 1);
            const uint8 red = fixture.Pixels[center];
            CHECK(red == (hasExpectedCoverage == true ? 0 : lit));
            return red != lit;
        };
        CHECK(measureShadow(0, HAIR_MASK_CUTOFF, false) == false);
        CHECK(measureShadow(HAIR_MASK_SOLID_ALPHA, HAIR_MASK_CUTOFF, true) == true);
        const bool hasMatchedShadow = measureShadow(HAIR_MASK_MID_ALPHA, HAIR_MASK_CUTOFF, true);
        const bool hasMismatchedShadow = measureShadow(HAIR_MASK_MID_ALPHA, HAIR_MASK_MISMATCHED_CUTOFF, false);
        CHECK(hasMatchedShadow != hasMismatchedShadow);
        const SharedPtr<const renderer::FoliageStand> stand = MakeSeamStand();
        items[2].FoliageOrNull = &stand;
        CHECK(measureShadow(HAIR_MASK_MID_ALPHA, HAIR_MASK_CUTOFF, true) == hasMatchedShadow);
        CHECK(measureShadow(HAIR_MASK_MID_ALPHA, HAIR_MASK_MISMATCHED_CUTOFF, false) == hasMismatchedShadow);
    }
    SECTION("every directional light up to the capacity keeps its own map")
    {
        const bool hasMeshLight = GENERATE(false, true);
        if (hasMeshLight == false)
        {
            materials[1].Emission = {};
        }
        // An Atmosphere's Sun and Moon, plus a third directional light past the two-map capacity. They share one
        // incoming direction. The dim Moon has the lowest source ID: when only that light received a map, the Sun
        // lit the receiver straight through every caster.
        constexpr usize SUN = 0;
        constexpr usize MOON = 1;
        constexpr usize EXTRA = 2;
        constexpr usize DIRECTIONAL_COUNT = 3;
        StaticArray<renderer::DirectLight, DIRECTIONAL_COUNT> lights;
        lights[SUN].SourceId = 9;
        lights[SUN].Kind = renderer::LightKind::Directional;
        lights[SUN].Color = {0, 0, 1};
        lights[SUN].Intensity = 2;
        lights[SUN].Direction = {-1, 0, -1};
        lights[MOON] = lights[SUN];
        lights[MOON].SourceId = 1;
        lights[MOON].Color = {0, 1, 0};
        lights[MOON].Intensity = 0.25F;
        lights[EXTRA] = lights[SUN];
        lights[EXTRA].SourceId = 5;
        lights[EXTRA].Color = {1, 0, 0};
        lights[EXTRA].Intensity = 0.2F;
        inputs.Lights = {lights.GetData(), lights.GetSize()};

        REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
        render();
        const uint8 litBlue = fixture.Pixels[center + 2];
        REQUIRE(litBlue > 32);
        CHECK(fixture.Graph.GetReport().Resources.DirectionalShadowLightSourceId == lights[SUN].SourceId);
        CHECK(fixture.Graph.GetReport().Resources.DirectionalShadowLights == 2);
        CHECK(fixture.Graph.GetReport().Resources.UnshadowedDirectionalLights == 1);

        // Join the wall and receiver as one draw, like a terrain ridge casting onto its own heightfield.
        Array<math::Vector3> combinedPositions;
        REQUIRE(combinedPositions.TryAddRange({fixture.Positions.GetData(), fixture.Positions.GetSize()}) == true);
        REQUIRE(combinedPositions.TryAddRange({wallPositions.GetData(), wallPositions.GetSize()}) == true);
        Array<math::Vector3> combinedNormals;
        REQUIRE(combinedNormals.TryAddRange({normals.GetData(), normals.GetSize()}) == true);
        REQUIRE(combinedNormals.TryAddRange({wallNormals.GetData(), wallNormals.GetSize()}) == true);
        Array<uint32> combinedIndices;
        REQUIRE(combinedIndices.TryAddRange({fixture.Indices.GetData(), fixture.Indices.GetSize()}) == true);
        for (const uint32 index : wallIndices)
        {
            REQUIRE(combinedIndices.TryAdd(index + static_cast<uint32>(VERTEX_COUNT)) == true);
        }
        meshes[0].Geometry = {combinedPositions.GetData(),
                              combinedPositions.GetSize(),
                              combinedIndices.GetData(),
                              combinedIndices.GetSize()};
        meshes[0].Geometry.Normals = combinedNormals.GetData();

        // The wall blocks the Sun and the Moon. Only the light past the capacity still reaches the receiver.
        REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[center + 2] <= 1);
        CHECK(fixture.Pixels[center + 1] <= 1);
        const uint8 unshadowedRed = fixture.Pixels[center];
        CHECK(unshadowedRed > 4);
        const StaticArray<uint8, PIXEL_BYTES> shadowed = fixture.Pixels;
        render();
        CHECK(fixture.Pixels == shadowed);

        lights[SUN].Direction = {};
        CHECK(update(SCENE_COUNT - 1) == rhi::RasterStatus::InvalidDescription);
        render();
        CHECK(fixture.Pixels == shadowed);

        // Excluding the Sun frees its map for the remaining light, and the Sun lights the receiver unshadowed.
        lights[SUN].Direction = {-1, 0, -1};
        lights[SUN].ShouldCastRasterShadows = false;
        REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Graph.GetReport().Resources.DirectionalShadowLightSourceId == lights[MOON].SourceId);
        CHECK(fixture.Graph.GetReport().Resources.DirectionalShadowLights == 2);
        CHECK(fixture.Graph.GetReport().Resources.UnshadowedDirectionalLights == 0);
        CHECK(fixture.Pixels[center + 2] == litBlue);
        CHECK(fixture.Pixels[center + 1] <= 1);
        CHECK(fixture.Pixels[center] <= 1);

        for (renderer::DirectLight& light : lights)
        {
            light.ShouldCastRasterShadows = false;
        }
        REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[center + 2] == litBlue);
        CHECK(fixture.Pixels[center + 1] > 4);
        CHECK(fixture.Pixels[center] == unshadowedRed);
        CHECK(fixture.Graph.GetReport().Resources.DirectionalShadowLightSourceId == 0);
        CHECK(fixture.Graph.GetReport().Resources.DirectionalShadowLights == 0);
    }
    SECTION("a close directional caster shadows a small scene")
    {
        // The orthographic camera sees the larger triangle at the nearer conventional depth. The directional
        // light sees the smaller triangle first. A metre of padding made the normalized comparison bias
        // exceed their separation, even though the caster covers the center of the receiver.
        constexpr float32 RECEIVER_SCALE = 0.16F;
        constexpr float32 CASTER_SCALE = 0.25F;
        constexpr float32 CASTER_HEIGHT_METRES = 0.0004F;
        StaticArray<math::Vector3, VERTEX_COUNT> receiverPositions;
        StaticArray<math::Vector3, VERTEX_COUNT> casterPositions;
        for (usize vertex = 0; vertex < VERTEX_COUNT; ++vertex)
        {
            const math::Vector3 position = fixture.Positions[vertex];
            receiverPositions[vertex] = {position.X * RECEIVER_SCALE, position.Y * RECEIVER_SCALE, position.Z};
            casterPositions[vertex] = {receiverPositions[vertex].X * CASTER_SCALE,
                                       receiverPositions[vertex].Y * CASTER_SCALE,
                                       position.Z + CASTER_HEIGHT_METRES};
        }
        meshes[0].Geometry.Positions = receiverPositions.GetData();
        meshes[1].Geometry = meshes[0].Geometry;
        meshes[1].Geometry.Positions = casterPositions.GetData();
        meshes[1].MaterialBindings = {&receiverMaterial, 1};
        items[1].MeshToWorld = items[0].MeshToWorld;
        fixture.Cameras[0].WorldToClip.Columns[0].X = 1 / RECEIVER_SCALE;
        fixture.Cameras[0].WorldToClip.Columns[1].Y = 1 / RECEIVER_SCALE;
        fixture.Cameras[0].LightingView = renderer::DeferredLightingView::ShadowCoverage;
        renderer::DirectLight light;
        light.SourceId = 1;
        light.Kind = renderer::LightKind::Directional;
        light.Direction = {0, 0, -1};
        light.Color = {1, 1, 1};
        light.Intensity = 1;
        inputs.Lights = {&light, 1};
        fixture.Cameras[0].LightingViewSourceId = light.SourceId;

        REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Graph.GetReport().Resources.DirectionalShadowLights == 1);
        CHECK(static_cast<uint32>(fixture.Pixels[center]) <= 1);
        CHECK(static_cast<uint32>(fixture.Pixels[GetPixel(WIDTH / 2, HEIGHT / 2 + HEIGHT / 8)]) >= 254);
    }
    SECTION("a directional disk widens the shadow edge and keeps the lit level")
    {
        // A receiver quad and the wall at x = 0.15, whose top 0.5 m above the receiver ends the 45 degree light's
        // shadow at x = -0.35. A disk of angular radius r leaves the receivers whose wall-top elevation lies within r
        // of 45 degrees in penumbra: x in [-0.370, -0.330] for r = 0.02, about 19 pixels of the zoomed view.
        materials[1].Emission = {};
        constexpr float32 RECEIVER_HALF_EXTENT_METERS = .6F;
        constexpr float32 RECEIVER_HEIGHT_METERS = .5F;
        constexpr usize QUAD_VERTEX_COUNT = 4;
        constexpr usize QUAD_INDEX_COUNT = 6;
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadPositions{
            {{-RECEIVER_HALF_EXTENT_METERS, -RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {RECEIVER_HALF_EXTENT_METERS, -RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {RECEIVER_HALF_EXTENT_METERS, RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {-RECEIVER_HALF_EXTENT_METERS, RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS}}};
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadNormals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
        const StaticArray<uint32, QUAD_INDEX_COUNT> quadIndices{{0, 1, 2, 0, 2, 3}};
        meshes[0].Geometry = {quadPositions.GetData(),
                              quadPositions.GetSize(),
                              quadIndices.GetData(),
                              quadIndices.GetSize()};
        meshes[0].Geometry.Normals = quadNormals.GetData();
        items[1] = items[2];
        // The view spans x in [-0.45, -0.25] around the edge.
        constexpr float32 ZOOM = 10;
        constexpr float32 EDGE_METERS = -.35F;
        fixture.Cameras[0].WorldToClip.Columns[0].X = ZOOM;
        fixture.Cameras[0].WorldToClip.Columns[1].Y = ZOOM;
        fixture.Cameras[0].WorldToClip.Columns[3].X = -ZOOM * EDGE_METERS;
        // Only the blue light casts. Its otherwise identical green control shows the unoccluded contribution.
        StaticArray<renderer::DirectLight, 2> lights;
        lights[0].SourceId = 1;
        lights[0].Kind = renderer::LightKind::Directional;
        lights[0].Color = {0, 0, 1};
        lights[0].Intensity = 2;
        lights[0].Direction = {-1, 0, -1};
        lights[1] = lights[0];
        lights[1].SourceId = 2;
        lights[1].Color = {0, 1, 0};
        lights[1].ShouldCastRasterShadows = false;
        inputs.Lights = {lights.GetData(), lights.GetSize()};
        const auto countPenumbraColumns = [&]() {
            constexpr float32 PENUMBRA_LOWER_FRACTION = .2F;
            constexpr float32 PENUMBRA_UPPER_FRACTION = .8F;
            uint32 columns = 0;
            for (uint32 x = 0; x < WIDTH; ++x)
            {
                const usize pixel = GetPixel(x, HEIGHT / 2);
                const float32 control = fixture.Pixels[pixel + 1];
                const float32 shadowed = fixture.Pixels[pixel + 2];
                columns += shadowed > PENUMBRA_LOWER_FRACTION * control && shadowed < PENUMBRA_UPPER_FRACTION * control
                               ? 1U
                               : 0U;
            }
            return columns;
        };
        const usize lit = GetPixel(0, HEIGHT / 2);
        const usize shadowed = GetPixel(WIDTH - 1, HEIGHT / 2);
        constexpr float32 CHANNEL_TOLERANCE = 2;
        constexpr uint8 SATURATED_CHANNEL = 250;

        REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
        render();
        REQUIRE(fixture.Pixels[lit + 1] > 32);
        REQUIRE(fixture.Pixels[lit + 1] < SATURATED_CHANNEL);
        CHECK(math::Abs(float32(fixture.Pixels[lit + 2]) - float32(fixture.Pixels[lit + 1])) <= CHANNEL_TOLERANCE);
        CHECK(fixture.Pixels[shadowed + 2] <= 1);
        // A delta light keeps the hard edge of the bilinear comparison.
        constexpr uint32 HARD_EDGE_COLUMNS = 2;
        CHECK(countPenumbraColumns() <= HARD_EDGE_COLUMNS);

        constexpr float32 DISK_RADIUS_RADIANS = .02F;
        lights[0].AngularRadiusRadians = DISK_RADIUS_RADIANS;
        lights[1].AngularRadiusRadians = DISK_RADIUS_RADIANS;
        REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
        render();
        const uint32 penumbraColumns = countPenumbraColumns();
        CAPTURE(penumbraColumns);
        constexpr uint32 MINIMUM_PENUMBRA_COLUMNS = 6;
        CHECK(penumbraColumns >= MINIMUM_PENUMBRA_COLUMNS);
        // The disk keeps the light's illuminance where it is wholly visible and its umbra where it is wholly hidden.
        CHECK(math::Abs(float32(fixture.Pixels[lit + 2]) - float32(fixture.Pixels[lit + 1])) <= CHANNEL_TOLERANCE);
        CHECK(fixture.Pixels[shadowed + 2] <= 1);
        // Visibility falls monotonically across the edge.
        for (uint32 x = 1; x < WIDTH; ++x)
        {
            CAPTURE(x);
            CHECK(float32(fixture.Pixels[GetPixel(x, HEIGHT / 2) + 2]) <=
                  float32(fixture.Pixels[GetPixel(x - 1, HEIGHT / 2) + 2]) + CHANNEL_TOLERANCE);
        }
    }
    SECTION("grazing directional light illuminates its own receiver uniformly")
    {
        materials[1].Emission = {};
        StaticArray<renderer::DirectLight, 2> lights;
        lights[0].SourceId = 1;
        lights[0].Kind = renderer::LightKind::Directional;
        lights[0].Color = {1, 0, 0};
        lights[0].Intensity = 8;
        lights[0].Direction = {-1, -.6F, -.13F};
        // Only the first light casts. Its otherwise identical green control
        // shows the unoccluded contribution at each pixel.
        lights[1] = lights[0];
        lights[1].SourceId = 2;
        lights[1].Color = {0, 1, 0};
        lights[1].ShouldCastRasterShadows = false;
        inputs.Lights = {lights.GetData(), lights.GetSize()};

        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        constexpr uint32 PROBE_RADIUS_PIXELS = 6;
        constexpr float32 MAX_CHANNEL_DIFFERENCE = 2;
        float32 maximumDifference = 0;
        for (uint32 y = HEIGHT / 2 - PROBE_RADIUS_PIXELS; y < HEIGHT / 2 + PROBE_RADIUS_PIXELS; ++y)
        {
            for (uint32 x = WIDTH / 2 - PROBE_RADIUS_PIXELS; x < WIDTH / 2 + PROBE_RADIUS_PIXELS; ++x)
            {
                const usize pixel = GetPixel(x, y);
                REQUIRE(fixture.Pixels[pixel + 1] > 32);
                const float32 difference =
                    math::Abs(float32(fixture.Pixels[pixel]) - float32(fixture.Pixels[pixel + 1]));
                maximumDifference = math::Max(maximumDifference, difference);
            }
        }
        CHECK(maximumDifference <= MAX_CHANNEL_DIFFERENCE);
    }
    SECTION("curved and angular casters keep their lit faces clear and their contact shadows attached")
    {
        // A World Sphere on a 12 m floor under a Sun 40 degrees up. Its map texels are about 1.6 x 1.1 cm, so one
        // comparison spans two or more of the sphere's facets. Extending one facet's plane past the edge it shares
        // with the next puts it in front of the convex surface, which then shadowed itself in specks. Check every pixel
        // of the sphere, a cube and a thin tile against triangle intersections: lit faces match an unshadowed control
        // and the floor stays dark up to the object that rests on it.
        materials[1].Emission = {};
        constexpr usize SEGMENTS = 24;
        constexpr usize RINGS = 12;
        constexpr usize CORNERS_PER_QUAD = 6;
        constexpr usize FLOOR_CORNERS = CORNERS_PER_QUAD;
        constexpr float32 FLOOR_HALF_EXTENT_METERS = 6;
        constexpr float32 RADIUS_METERS = .5F;
        constexpr float32 TILE_THICKNESS_METERS = .06F;
        Array<math::Vector3> positionsWorld;
        Array<math::Vector3> normalsWorld;
        Array<uint32> cornerIndices;
        // Flat-shaded triangles, wound counterclockwise seen from outside the convex shape around interiorWorld.
        const auto addTriangle =
            [&](math::Vector3 first, math::Vector3 second, math::Vector3 third, math::Vector3 interiorWorld) {
                math::Vector3 normalWorld;
                if (math::TryNormalize(math::Cross(second - first, third - first), normalWorld) !=
                    math::MathStatus::Success)
                {
                    return;
                }
                const bool isInward = math::Dot(normalWorld, first - interiorWorld) < 0;
                const StaticArray<math::Vector3, VERTEX_COUNT> corners{
                    {first, isInward == true ? third : second, isInward == true ? second : third}};
                for (const math::Vector3& corner : corners)
                {
                    REQUIRE(cornerIndices.TryAdd(static_cast<uint32>(positionsWorld.GetSize())) == true);
                    REQUIRE(positionsWorld.TryAdd(corner) == true);
                    REQUIRE(normalsWorld.TryAdd(isInward == true ? -normalWorld : normalWorld) == true);
                }
            };
        const auto addQuad = [&](const StaticArray<math::Vector3, WALL_VERTEX_COUNT>& corners,
                                 math::Vector3 interiorWorld) {
            addTriangle(corners[0], corners[1], corners[2], interiorWorld);
            addTriangle(corners[0], corners[2], corners[3], interiorWorld);
        };
        const auto addBox = [&](float32 heightMeters) {
            const math::Vector3 interiorWorld{0, 0, heightMeters * 0.5F};
            constexpr usize AXIS_COUNT = 3;
            const StaticArray<float32, AXIS_COUNT> halfExtents{{RADIUS_METERS, RADIUS_METERS, heightMeters * 0.5F}};
            for (usize axis = 0; axis < AXIS_COUNT; ++axis)
            {
                for (const float32 side : {-1.0F, 1.0F})
                {
                    const auto corner = [&](float32 across, float32 along) {
                        StaticArray<float32, AXIS_COUNT> offset;
                        offset[axis] = side * halfExtents[axis];
                        offset[(axis + 1) % AXIS_COUNT] = across * halfExtents[(axis + 1) % AXIS_COUNT];
                        offset[(axis + 2) % AXIS_COUNT] = along * halfExtents[(axis + 2) % AXIS_COUNT];
                        return interiorWorld + math::Vector3{offset[0], offset[1], offset[2]};
                    };
                    addQuad({{corner(-1, -1), corner(1, -1), corner(1, 1), corner(-1, 1)}}, interiorWorld);
                }
            }
        };
        const auto addSphere = [&]() {
            const math::Vector3 centerWorld{0, 0, RADIUS_METERS};
            const auto corner = [&](usize segment, usize ring) {
                const float32 azimuth = 2 * math::kPiF * static_cast<float32>(segment) / static_cast<float32>(SEGMENTS);
                const float32 polar = math::kPiF * static_cast<float32>(ring) / static_cast<float32>(RINGS);
                return centerWorld + math::Vector3{std::sin(polar) * std::cos(azimuth),
                                                   std::sin(polar) * std::sin(azimuth),
                                                   std::cos(polar)} *
                                         RADIUS_METERS;
            };
            for (usize ring = 0; ring < RINGS; ++ring)
            {
                for (usize segment = 0; segment < SEGMENTS; ++segment)
                {
                    addQuad({{corner(segment, ring),
                              corner(segment, ring + 1),
                              corner(segment + 1, ring + 1),
                              corner(segment + 1, ring)}},
                            centerWorld);
                }
            }
        };
        const auto addFloor = [&]() {
            constexpr float32 EXTENT = FLOOR_HALF_EXTENT_METERS;
            addQuad({{{-EXTENT, -EXTENT, 0}, {EXTENT, -EXTENT, 0}, {EXTENT, EXTENT, 0}, {-EXTENT, EXTENT, 0}}},
                    {0, 0, -1});
        };
        constexpr float32 NO_HIT = 1000;
        // Nearest triangle a ray meets beyond startMeters, by Moller and Trumbore's test. The floor is triangle 0
        // and 1.
        const auto trace =
            [&](math::Vector3 originWorld, math::Vector3 directionWorld, float32 startMeters, usize& outCorner) {
                float32 nearest = NO_HIT;
                for (usize corner = 0; corner < positionsWorld.GetSize(); corner += VERTEX_COUNT)
                {
                    const math::Vector3 edge = positionsWorld[corner + 1] - positionsWorld[corner];
                    const math::Vector3 otherEdge = positionsWorld[corner + 2] - positionsWorld[corner];
                    const math::Vector3 perpendicular = math::Cross(directionWorld, otherEdge);
                    const float32 determinant = math::Dot(edge, perpendicular);
                    if (determinant == 0)
                    {
                        continue;
                    }
                    const math::Vector3 offset = originWorld - positionsWorld[corner];
                    const float32 u = math::Dot(offset, perpendicular) / determinant;
                    const math::Vector3 lateral = math::Cross(offset, edge);
                    const float32 v = math::Dot(directionWorld, lateral) / determinant;
                    const float32 distance = math::Dot(otherEdge, lateral) / determinant;
                    if (u >= 0 && v >= 0 && u + v <= 1 && distance > startMeters && distance < nearest)
                    {
                        nearest = distance;
                        outCorner = corner;
                    }
                }
                return nearest;
            };
        // Only the red light casts. Its otherwise identical green control shows the unoccluded contribution.
        const math::Vector3 lightWorld{-.32374F, .69427F, -.64279F};
        StaticArray<renderer::DirectLight, 2> lights;
        lights[0].SourceId = 1;
        lights[0].Kind = renderer::LightKind::Directional;
        lights[0].Color = {1, 0, 0};
        lights[0].Intensity = 3;
        lights[0].Direction = lightWorld;
        lights[1] = lights[0];
        lights[1].SourceId = 2;
        lights[1].Color = {0, 1, 0};
        lights[1].ShouldCastRasterShadows = false;
        inputs.Lights = {lights.GetData(), lights.GetSize()};
        const StaticArray<uint32, 1> floorMaterial{{0}};
        meshes[0].MaterialBindings = {floorMaterial.GetData(), floorMaterial.GetSize()};
        enum class Shape : uint8
        {
            Sphere,
            Cube,
            Tile
        };
        for (const Shape shape : {Shape::Sphere, Shape::Cube, Shape::Tile})
        {
            positionsWorld.Clear();
            normalsWorld.Clear();
            cornerIndices.Clear();
            addFloor();
            if (shape == Shape::Sphere)
            {
                addSphere();
            }
            else
            {
                addBox(shape == Shape::Cube ? 2 * RADIUS_METERS : TILE_THICKNESS_METERS);
            }
            meshes[0].Geometry = {positionsWorld.GetData(),
                                  positionsWorld.GetSize(),
                                  cornerIndices.GetData(),
                                  cornerIndices.GetSize()};
            meshes[0].Geometry.Normals = normalsWorld.GetData();
            // Toward the lit side, toward the terminator the specks filled, and from above the cast shadow.
            const StaticArray<math::Vector3, 3> eyesWorld{{{0, -4, 1.4F}, {-3.2F, -2.2F, 1.2F}, {-1.4F, 2.6F, 3}}};
            for (const math::Vector3& eyeWorld : eyesWorld)
            {
                renderer::ViewMapping viewMapping;
                REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                                     {0, 0, WIDTH, HEIGHT},
                                                     WIDTH,
                                                     HEIGHT,
                                                     viewMapping) == rhi::RasterStatus::Ready);
                constexpr float32 FIELD_OF_VIEW_RADIANS = .3F;
                const math::Vector3 targetWorld{0, 0, shape == Shape::Tile ? 0 : RADIUS_METERS * 0.5F};
                renderer::ProjectionDescription projection;
                projection.Kind = renderer::ProjectionKind::Perspective;
                REQUIRE(math::TryLookAt(eyeWorld, targetWorld, {0, 0, 1}, projection.WorldToView) ==
                        math::MathStatus::Success);
                projection.VerticalFovRadians = FIELD_OF_VIEW_RADIANS;
                projection.Near = EDITOR_NEAR_PLANE_METERS;
                projection.Far = EDITOR_FAR_PLANE_METERS;
                REQUIRE(renderer::BuildViewDescription(projection, viewMapping, fixture.Cameras[0]) ==
                        rhi::RasterStatus::Ready);
                fixture.Cameras[0].CameraPosition = eyeWorld;
                math::Vector3 forwardWorld;
                math::Vector3 rightWorld;
                REQUIRE(math::TryNormalize(targetWorld - eyeWorld, forwardWorld) == math::MathStatus::Success);
                REQUIRE(math::TryNormalize(math::Cross(forwardWorld, {0, 0, 1}), rightWorld) ==
                        math::MathStatus::Success);
                const math::Vector3 upWorld = math::Cross(rightWorld, forwardWorld);
                REQUIRE(update(1) == rhi::RasterStatus::Ready);
                render();
                REQUIRE(fixture.Graph.GetReport().Resources.DirectionalShadowLights == 1);
                uint32 litPixels = 0;
                uint32 falselyDark = 0;
                uint32 shadowedPixels = 0;
                uint32 falselyLit = 0;
                for (uint32 y = 0; y < HEIGHT; ++y)
                {
                    for (uint32 x = 0; x < WIDTH; ++x)
                    {
                        const float32 halfHeight = std::tan(FIELD_OF_VIEW_RADIANS * 0.5F);
                        const float32 across = ((static_cast<float32>(x) + 0.5F) / WIDTH * 2 - 1) * halfHeight *
                                               (static_cast<float32>(WIDTH) / HEIGHT);
                        const float32 above = (1 - (static_cast<float32>(y) + 0.5F) / HEIGHT * 2) * halfHeight;
                        const math::Vector3 rayWorld = forwardWorld + rightWorld * across + upWorld * above;
                        usize corner = 0;
                        const float32 distance = trace(eyeWorld, rayWorld, 0, corner);
                        if (distance == NO_HIT)
                        {
                            continue;
                        }
                        const math::Vector3 hitWorld = eyeWorld + rayWorld * distance;
                        const usize pixel = GetPixel(x, y);
                        const int32 shadowed = fixture.Pixels[pixel];
                        const int32 control = fixture.Pixels[pixel + 1];
                        constexpr int32 MINIMUM_CONTROL = 24;
                        constexpr int32 CHANNEL_TOLERANCE = 3;
                        if (control < MINIMUM_CONTROL)
                        {
                            continue;
                        }
                        if (corner >= FLOOR_CORNERS)
                        {
                            // Every shape is convex, so a face turned to the light receives it.
                            ++litPixels;
                            falselyDark += shadowed < control - CHANNEL_TOLERANCE ? 1U : 0U;
                            continue;
                        }
                        // Leave out the filtered shadow edge: a floor pixel counts when its neighbourhood of about two
                        // map texels, stretched along the floor, has one visibility.
                        constexpr float32 EDGE_METERS = .05F;
                        constexpr float32 START_METERS = .0001F;
                        uint32 blockedProbes = 0;
                        constexpr uint32 PROBES_PER_SIDE = 3;
                        for (uint32 probe = 0; probe < PROBES_PER_SIDE * PROBES_PER_SIDE; ++probe)
                        {
                            const math::Vector3 probeWorld =
                                hitWorld + math::Vector3{static_cast<float32>(probe % PROBES_PER_SIDE) - 1,
                                                         static_cast<float32>(probe / PROBES_PER_SIDE) - 1,
                                                         0} *
                                               EDGE_METERS;
                            usize blocker = 0;
                            blockedProbes += trace(probeWorld, -lightWorld, START_METERS, blocker) < NO_HIT ? 1U : 0U;
                        }
                        if (blockedProbes == PROBES_PER_SIDE * PROBES_PER_SIDE)
                        {
                            ++shadowedPixels;
                            falselyLit += shadowed > CHANNEL_TOLERANCE ? 1U : 0U;
                        }
                        else if (blockedProbes == 0)
                        {
                            ++litPixels;
                            falselyDark += shadowed < control - CHANNEL_TOLERANCE ? 1U : 0U;
                        }
                    }
                }
                CAPTURE(static_cast<uint32>(shape),
                        eyeWorld.X,
                        eyeWorld.Y,
                        litPixels,
                        shadowedPixels,
                        falselyDark,
                        falselyLit);
                CHECK(litPixels > 0);
                // A receiver beside the terminator can lie on a facet that none of its four texels stores. One such
                // pixel appeared in 99 views with the light turned a few degrees; extending only the casters' planes
                // darkened up to 47.
                constexpr uint32 MAXIMUM_FALSELY_DARK_PIXELS = 2;
                CHECK(falselyDark <= MAXIMUM_FALSELY_DARK_PIXELS);
                CHECK(falselyLit == 0);
            }
        }
    }
    SECTION("far perspective camera keeps steep receivers free of self-shadowing")
    {
        // A conventional camera with a centimetre near plane, as RenderGraph draws ray graphs. Tens of metres above a
        // scene, several texels of the whole-scene map fall in each pixel and the receiver position carries
        // the depth buffer's rounding. A flat receiver under one steep light must stay uniformly lit.
        materials[1].Emission = {};
        constexpr float32 RECEIVER_HALF_EXTENT_METERS = 20;
        constexpr float32 RECEIVER_HEIGHT_METERS = .5F;
        constexpr usize QUAD_VERTEX_COUNT = 4;
        constexpr usize QUAD_INDEX_COUNT = 6;
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadPositions{
            {{-RECEIVER_HALF_EXTENT_METERS, -RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {RECEIVER_HALF_EXTENT_METERS, -RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {RECEIVER_HALF_EXTENT_METERS, RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {-RECEIVER_HALF_EXTENT_METERS, RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS}}};
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadNormals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
        const StaticArray<uint32, QUAD_INDEX_COUNT> quadIndices{{0, 1, 2, 0, 2, 3}};
        meshes[0].Geometry = {quadPositions.GetData(),
                              quadPositions.GetSize(),
                              quadIndices.GetData(),
                              quadIndices.GetSize()};
        meshes[0].Geometry.Normals = quadNormals.GetData();

        // One prepared graph draws every combination. As GENERATE values, each re-ran the whole test case with its
        // cold graph preparation, about 19 s apiece on WARP.
        constexpr usize EYE_HEIGHT_COUNT = 2;
        constexpr usize LIGHT_ANGLE_COUNT = 3;
        constexpr usize DISK_RADIUS_COUNT = 2;
        const StaticArray<float32, EYE_HEIGHT_COUNT> eyeHeightsMeters{{50.0F, 150.0F}};
        const StaticArray<float32, LIGHT_ANGLE_COUNT> lightAnglesDegrees{{30.0F, 60.0F, 80.0F}};
        // The Sun's apparent disk widens the comparison filter; a flat receiver must stay free of acne with it too.
        const StaticArray<float32, DISK_RADIUS_COUNT> diskRadiiRadians{{0.0F, SUN_ANGULAR_RADIUS_RADIANS}};
        constexpr float32 NEAR_PLANE_METERS = .01F;
        constexpr float32 FAR_PLANE_METERS = 400;
        // The view spans the same ten metres of receiver around the centre at every eye height.
        constexpr float32 VIEW_HALF_EXTENT_METERS = 10;
        const float32 depthScale = FAR_PLANE_METERS / (FAR_PLANE_METERS - NEAR_PLANE_METERS);
        constexpr uint32 PROBE_HALF_WIDTH_PIXELS = 24;
        constexpr uint32 PROBE_HALF_HEIGHT_PIXELS = 16;
        constexpr float32 MAX_CHANNEL_DIFFERENCE = 2;
        renderer::ViewDescription& farCamera = fixture.Cameras[0];
        StaticArray<renderer::DirectLight, 2> lights;
        inputs.Lights = {lights.GetData(), lights.GetSize()};
        for (const float32 eyeHeightMeters : eyeHeightsMeters)
        {
            const float32 focal = eyeHeightMeters / VIEW_HALF_EXTENT_METERS;
            const math::Vector3 eyeWorld{0, 0, RECEIVER_HEIGHT_METERS + eyeHeightMeters};
            farCamera.OrthographicCamera = false;
            farCamera.Depth = renderer::DepthConvention::Conventional;
            farCamera.CameraPosition = eyeWorld;
            farCamera.CameraForward = {0, 0, -1};
            farCamera.WorldToClip.Columns[0] = {focal, 0, 0, 0};
            farCamera.WorldToClip.Columns[1] = {0, focal, 0, 0};
            farCamera.WorldToClip.Columns[2] = {0, 0, -depthScale, -1};
            farCamera.WorldToClip.Columns[3] = {0, 0, depthScale * (eyeWorld.Z - NEAR_PLANE_METERS), eyeWorld.Z};
            for (const float32 lightAngleDegrees : lightAnglesDegrees)
            {
                for (const float32 diskRadiusRadians : diskRadiiRadians)
                {
                    // Only the red light casts. Its otherwise identical green control shows the unoccluded
                    // contribution.
                    const float32 lightAngleRadians = math::DegreesToRadians(lightAngleDegrees);
                    lights[0] = {};
                    lights[0].SourceId = 1;
                    lights[0].Kind = renderer::LightKind::Directional;
                    lights[0].Color = {1, 0, 0};
                    lights[0].Intensity = 8;
                    lights[0].Direction = {-std::sin(lightAngleRadians), 0, -std::cos(lightAngleRadians)};
                    lights[0].AngularRadiusRadians = diskRadiusRadians;
                    lights[1] = lights[0];
                    lights[1].SourceId = 2;
                    lights[1].Color = {0, 1, 0};
                    lights[1].ShouldCastRasterShadows = false;

                    REQUIRE(update(1) == rhi::RasterStatus::Ready);
                    render();
                    REQUIRE(fixture.Graph.GetReport().Resources.DirectionalShadowLightSourceId == lights[0].SourceId);
                    float32 maximumDifference = 0;
                    uint32 darkenedPixels = 0;
                    for (uint32 y = HEIGHT / 2 - PROBE_HALF_HEIGHT_PIXELS; y < HEIGHT / 2 + PROBE_HALF_HEIGHT_PIXELS;
                         ++y)
                    {
                        for (uint32 x = WIDTH / 2 - PROBE_HALF_WIDTH_PIXELS; x < WIDTH / 2 + PROBE_HALF_WIDTH_PIXELS;
                             ++x)
                        {
                            const usize pixel = GetPixel(x, y);
                            REQUIRE(fixture.Pixels[pixel + 1] > 32);
                            const float32 difference =
                                math::Abs(float32(fixture.Pixels[pixel]) - float32(fixture.Pixels[pixel + 1]));
                            maximumDifference = math::Max(maximumDifference, difference);
                            darkenedPixels += difference > MAX_CHANNEL_DIFFERENCE ? 1 : 0;
                        }
                    }
                    CAPTURE(eyeHeightMeters, lightAngleDegrees, diskRadiusRadians, darkenedPixels);
                    CHECK(maximumDifference <= MAX_CHANNEL_DIFFERENCE);
                }
            }
        }
    }
    SECTION("oblique far cameras keep a grazing-lit receiver free of reconstruction acne")
    {
        // The resolve rebuilds each receiver from a conventional depth buffer. With a centimetre near plane the
        // rebuilt position is uncertain by centimetres tens of metres away, differently at every pixel and for
        // every camera pose. A grazing light turns that into dithered false shadows unless the comparison
        // allows for it, so sweep sub-pixel poses of a camera that sees the receiver at varying depth.
        materials[1].Emission = {};
        constexpr float32 RECEIVER_HALF_EXTENT_METERS = 40;
        constexpr float32 RECEIVER_HEIGHT_METERS = .5F;
        constexpr usize QUAD_VERTEX_COUNT = 4;
        constexpr usize QUAD_INDEX_COUNT = 6;
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadPositions{
            {{-RECEIVER_HALF_EXTENT_METERS, -RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {RECEIVER_HALF_EXTENT_METERS, -RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {RECEIVER_HALF_EXTENT_METERS, RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {-RECEIVER_HALF_EXTENT_METERS, RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS}}};
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadNormals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
        const StaticArray<uint32, QUAD_INDEX_COUNT> quadIndices{{0, 1, 2, 0, 2, 3}};
        meshes[0].Geometry = {quadPositions.GetData(),
                              quadPositions.GetSize(),
                              quadIndices.GetData(),
                              quadIndices.GetSize()};
        meshes[0].Geometry.Normals = quadNormals.GetData();

        constexpr float32 LIGHT_ANGLE_DEGREES = 75;
        const float32 lightAngleRadians = math::DegreesToRadians(LIGHT_ANGLE_DEGREES);
        // One prepared graph draws every combination, as in the far perspective section above.
        constexpr usize DISK_RADIUS_COUNT = 2;
        constexpr usize EYE_DISTANCE_COUNT = 2;
        // The Sun's apparent disk widens the comparison filter; a flat receiver must stay free of acne with it too.
        const StaticArray<float32, DISK_RADIUS_COUNT> diskRadiiRadians{{0.0F, SUN_ANGULAR_RADIUS_RADIANS}};
        const StaticArray<float32, EYE_DISTANCE_COUNT> eyeDistancesMeters{{50.0F, 120.0F}};
        StaticArray<renderer::DirectLight, 2> lights;
        inputs.Lights = {lights.GetData(), lights.GetSize()};
        constexpr int32 POSE_COUNT = 8;
        // A few millimetres between poses: far below a pixel, enough to change every rounding in the view.
        constexpr float32 POSE_STEP_METERS = .0037F;
        constexpr uint32 PROBE_HALF_WIDTH_PIXELS = 24;
        constexpr uint32 PROBE_HALF_HEIGHT_PIXELS = 16;
        constexpr float32 MAX_CHANNEL_DIFFERENCE = 2;
        for (const float32 diskRadiusRadians : diskRadiiRadians)
        {
            // Only the red light casts. Its otherwise identical green control shows the unoccluded contribution.
            lights[0] = {};
            lights[0].SourceId = 1;
            lights[0].Kind = renderer::LightKind::Directional;
            lights[0].Color = {1, 0, 0};
            lights[0].Intensity = 8;
            lights[0].Direction = {-std::sin(lightAngleRadians), 0, -std::cos(lightAngleRadians)};
            lights[0].AngularRadiusRadians = diskRadiusRadians;
            lights[1] = lights[0];
            lights[1].SourceId = 2;
            lights[1].Color = {0, 1, 0};
            lights[1].ShouldCastRasterShadows = false;
            for (const float32 eyeDistanceMeters : eyeDistancesMeters)
            {
                float32 maximumDifference = 0;
                uint32 darkenedPixels = 0;
                for (int32 pose = 0; pose < POSE_COUNT; ++pose)
                {
                    // Forty-five degrees above the receiver, so depth varies from pixel to pixel.
                    const float32 offset = eyeDistanceMeters * math::Sqrt(0.5F);
                    const math::Vector3 targetWorld{0, 0, RECEIVER_HEIGHT_METERS};
                    const math::Vector3 eyeWorld{static_cast<float32>(pose) * POSE_STEP_METERS,
                                                 -offset,
                                                 RECEIVER_HEIGHT_METERS + offset};
                    BuildConventionalEditorCamera(eyeWorld, targetWorld, fixture.Cameras[0]);

                    REQUIRE(update(1) == rhi::RasterStatus::Ready);
                    render();
                    REQUIRE(fixture.Graph.GetReport().Resources.DirectionalShadowLightSourceId == lights[0].SourceId);
                    for (uint32 y = HEIGHT / 2 - PROBE_HALF_HEIGHT_PIXELS; y < HEIGHT / 2 + PROBE_HALF_HEIGHT_PIXELS;
                         ++y)
                    {
                        for (uint32 x = WIDTH / 2 - PROBE_HALF_WIDTH_PIXELS; x < WIDTH / 2 + PROBE_HALF_WIDTH_PIXELS;
                             ++x)
                        {
                            const usize pixel = GetPixel(x, y);
                            REQUIRE(fixture.Pixels[pixel + 1] > 32);
                            const float32 difference =
                                math::Abs(float32(fixture.Pixels[pixel]) - float32(fixture.Pixels[pixel + 1]));
                            maximumDifference = math::Max(maximumDifference, difference);
                            darkenedPixels += difference > MAX_CHANNEL_DIFFERENCE ? 1 : 0;
                        }
                    }
                }
                CAPTURE(diskRadiusRadians, eyeDistanceMeters, darkenedPixels);
                CHECK(maximumDifference <= MAX_CHANNEL_DIFFERENCE);
            }
        }
    }
    SECTION("oblique far cameras keep an area-lit receiver free of reconstruction acne")
    {
        // The mesh-light cube faces store the receiver itself, and the resolve compares them with the receiver
        // rebuilt from conventional depth. Tens of metres from the camera that position lies centimetres off the
        // surface, differently at every pixel and camera pose, so a comparison that ignores it dithers false
        // shadows over the floor under an area light. Check each pixel against the CPU integral of the unshadowed
        // emitter where its ray meets the receiver, over sub-pixel poses.
        constexpr float32 RECEIVER_HALF_EXTENT_METERS = 40;
        constexpr float32 RECEIVER_HEIGHT_METERS = .5F;
        constexpr float32 EMITTER_HALF_EXTENT_METERS = 1;
        constexpr float32 EMITTER_HEIGHT_METERS = RECEIVER_HEIGHT_METERS + 3;
        // Bright enough that the floor under the emitter reaches most of the eight-bit range.
        constexpr float32 EMITTER_RADIANCE = 13;
        constexpr usize QUAD_VERTEX_COUNT = 4;
        constexpr usize QUAD_INDEX_COUNT = 6;
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadPositions{
            {{-RECEIVER_HALF_EXTENT_METERS, -RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {RECEIVER_HALF_EXTENT_METERS, -RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {RECEIVER_HALF_EXTENT_METERS, RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
             {-RECEIVER_HALF_EXTENT_METERS, RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS}}};
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadNormals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
        const StaticArray<uint32, QUAD_INDEX_COUNT> quadIndices{{0, 1, 2, 0, 2, 3}};
        meshes[0].Geometry = {quadPositions.GetData(),
                              quadPositions.GetSize(),
                              quadIndices.GetData(),
                              quadIndices.GetSize()};
        meshes[0].Geometry.Normals = quadNormals.GetData();
        // A square emitter facing down at the floor's centre.
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> emitterPositions{
            {{-EMITTER_HALF_EXTENT_METERS, -EMITTER_HALF_EXTENT_METERS, EMITTER_HEIGHT_METERS},
             {-EMITTER_HALF_EXTENT_METERS, EMITTER_HALF_EXTENT_METERS, EMITTER_HEIGHT_METERS},
             {EMITTER_HALF_EXTENT_METERS, EMITTER_HALF_EXTENT_METERS, EMITTER_HEIGHT_METERS},
             {EMITTER_HALF_EXTENT_METERS, -EMITTER_HALF_EXTENT_METERS, EMITTER_HEIGHT_METERS}}};
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> emitterNormals{
            {{0, 0, -1}, {0, 0, -1}, {0, 0, -1}, {0, 0, -1}}};
        meshes[1].Geometry = {emitterPositions.GetData(),
                              emitterPositions.GetSize(),
                              quadIndices.GetData(),
                              quadIndices.GetSize()};
        meshes[1].Geometry.Normals = emitterNormals.GetData();
        items[1].MeshToWorld.Translation = {};
        materials[1].Emission = {EMITTER_RADIANCE, 0, 0};
        Array<math::Vector4> words;
        uint32 recordCount = 0;
        REQUIRE(renderer::internal::AppendRasterMeshLights(meshes[1].Geometry,
                                                           items[1].MeshToWorld,
                                                           materials[1],
                                                           words,
                                                           recordCount) == rhi::RasterStatus::Ready);
        // The coplanar square merges into one polygon record, which the CPU check integrates whole.
        REQUIRE(recordCount == 1);
        const renderer::SceneShaderMaterial& receiver = materials[0];

        // One prepared graph checks both distances, as in the far perspective section above.
        constexpr usize EYE_DISTANCE_COUNT = 2;
        const StaticArray<float32, EYE_DISTANCE_COUNT> eyeDistancesMeters{{50.0F, 120.0F}};
        for (const float32 eyeDistanceMeters : eyeDistancesMeters)
        {
            constexpr int32 POSE_COUNT = 8;
            // A few millimetres between poses: far below a pixel, enough to change every rounding in the view.
            constexpr float32 POSE_STEP_METERS = .0037F;
            // Pixels whose ray passes this close to the emitter may show it instead of the floor.
            constexpr float32 EMITTER_MARGIN_METERS = .5F;
            // Checked pixels: well lit by the emitter and clear of eight-bit saturation.
            constexpr float32 MIN_CHECKED_CODE = 24;
            constexpr float32 MAX_CHECKED_CODE = 240;
            constexpr float32 CODE_SCALE = 255;
            // The resolve's float evaluation and eight-bit output differ from the CPU integral by a couple of codes;
            // one shadowed filter tap of nine already darkens a checked pixel by more.
            constexpr float32 MAX_DIFFERENCE_CODES = 3;
            constexpr uint32 MIN_CHECKED_PIXELS = 64;
            // Agreement of the CPU pixel rays with the camera's projection, in normalized device coordinates.
            constexpr float32 MAX_RAY_ERROR_NDC = 1e-3F;
            // The resolve's allowance for a rebuilt receiver: four units in the last place of the stored depth.
            constexpr float32 DEPTH_RELATIVE_UNCERTAINTY = 2.384185791015625e-07F;
            const auto evaluateCode = [&](math::Vector3 positionWorld) {
                math::Vector3 viewWorld;
                REQUIRE(math::TryNormalize(fixture.Cameras[0].CameraPosition - positionWorld, viewWorld) ==
                        math::MathStatus::Success);
                math::Vector3 radiance;
                if (renderer::internal::TryEvaluateRasterMeshLightFar({words.GetData(), words.GetSize()},
                                                                      positionWorld,
                                                                      {0, 0, 1},
                                                                      viewWorld,
                                                                      receiver.BaseColor,
                                                                      receiver.Metallic,
                                                                      receiver.Roughness,
                                                                      radiance) == false)
                {
                    radiance = renderer::internal::EvaluateRasterMeshLight({words.GetData(), words.GetSize()},
                                                                           positionWorld,
                                                                           {0, 0, 1},
                                                                           viewWorld,
                                                                           receiver.BaseColor,
                                                                           receiver.Metallic,
                                                                           receiver.Roughness);
                }
                return radiance.X * CODE_SCALE;
            };
            constexpr usize LATERAL_BOUND_COUNT = 5;
            const float32 tangentY = std::tan(EDITOR_VERTICAL_FOV_RADIANS / 2);
            const float32 tangentX = tangentY * static_cast<float32>(WIDTH) / static_cast<float32>(HEIGHT);
            float32 maximumDarkening = 0;
            // The unshadowed CPU integral bounds the image from above too, which shows the check itself is sound.
            float32 maximumBrightening = 0;
            float32 maximumRayError = 0;
            uint32 darkenedPixels = 0;
            uint32 checkedPixels = 0;
            for (int32 pose = 0; pose < POSE_COUNT; ++pose)
            {
                // Forty-five degrees above the receiver, so depth varies from pixel to pixel.
                const float32 offset = eyeDistanceMeters * math::Sqrt(0.5F);
                const math::Vector3 targetWorld{0, 0, RECEIVER_HEIGHT_METERS};
                const math::Vector3 eyeWorld{static_cast<float32>(pose) * POSE_STEP_METERS,
                                             -offset,
                                             RECEIVER_HEIGHT_METERS + offset};
                renderer::ViewDescription& obliqueCamera = fixture.Cameras[0];
                BuildConventionalEditorCamera(eyeWorld, targetWorld, obliqueCamera);
                // The view basis of math::TryLookAt, for the ray through each pixel centre.
                const math::Vector3 forwardWorld = obliqueCamera.CameraForward;
                math::Vector3 rightWorld;
                REQUIRE(math::TryNormalize(math::Cross(forwardWorld, {0, 0, 1}), rightWorld) ==
                        math::MathStatus::Success);
                const math::Vector3 upWorld = math::Cross(rightWorld, forwardWorld);
                const auto intersectReceiver = [&](math::Vector3 directionWorld) {
                    return eyeWorld + directionWorld * ((RECEIVER_HEIGHT_METERS - eyeWorld.Z) / directionWorld.Z);
                };

                REQUIRE(update(SCENE_COUNT - 1) == rhi::RasterStatus::Ready);
                render();
                REQUIRE(fixture.Graph.GetReport().Resources.MeshLightShadowCasters == 1);
                REQUIRE(fixture.Graph.GetReport().PendingMeshLightShadowFaces == 0);
                for (uint32 y = 0; y < HEIGHT; ++y)
                {
                    for (uint32 x = 0; x < WIDTH; ++x)
                    {
                        const float32 ndcX = (static_cast<float32>(x) + 0.5F) / static_cast<float32>(WIDTH) * 2 - 1;
                        const float32 ndcY = 1 - (static_cast<float32>(y) + 0.5F) / static_cast<float32>(HEIGHT) * 2;
                        const math::Vector3 directionWorld =
                            forwardWorld + rightWorld * (ndcX * tangentX) + upWorld * (ndcY * tangentY);
                        if (directionWorld.Z >= 0)
                        {
                            continue;
                        }
                        const math::Vector3 emitterHitWorld =
                            eyeWorld + directionWorld * ((EMITTER_HEIGHT_METERS - eyeWorld.Z) / directionWorld.Z);
                        if (math::Abs(emitterHitWorld.X) < EMITTER_HALF_EXTENT_METERS + EMITTER_MARGIN_METERS &&
                            math::Abs(emitterHitWorld.Y) < EMITTER_HALF_EXTENT_METERS + EMITTER_MARGIN_METERS)
                        {
                            continue;
                        }
                        const math::Vector3 positionWorld = intersectReceiver(directionWorld);
                        const math::Vector4 positionClip =
                            obliqueCamera.WorldToClip *
                            math::Vector4{positionWorld.X, positionWorld.Y, positionWorld.Z, 1};
                        maximumRayError = math::Max(maximumRayError,
                                                    math::Max(math::Abs(positionClip.X / positionClip.W - ndcX),
                                                              math::Abs(positionClip.Y / positionClip.W - ndcY)));
                        const float32 expectedCode = evaluateCode(positionWorld);
                        if (expectedCode < MIN_CHECKED_CODE || expectedCode > MAX_CHECKED_CODE)
                        {
                            continue;
                        }
                        // The resolve shades a receiver rebuilt from depth, which lies within the depth allowance along
                        // the ray and, tens of metres away, a fraction of a pixel to its side. The unshadowed radiance
                        // over half a pixel around the centre and that allowance bounds the pixel. One unit of view
                        // depth moves the position by directionWorld.
                        const float32 viewDepthMeters = math::Dot(positionWorld - eyeWorld, forwardWorld);
                        const float32 depth = EDITOR_FAR_PLANE_METERS * (viewDepthMeters - EDITOR_NEAR_PLANE_METERS) /
                                              (viewDepthMeters * (EDITOR_FAR_PLANE_METERS - EDITOR_NEAR_PLANE_METERS));
                        const float32 viewDepthPerDepth = viewDepthMeters * viewDepthMeters *
                                                          (EDITOR_FAR_PLANE_METERS - EDITOR_NEAR_PLANE_METERS) /
                                                          (EDITOR_FAR_PLANE_METERS * EDITOR_NEAR_PLANE_METERS);
                        const math::Vector3 uncertaintyWorld =
                            directionWorld * (viewDepthPerDepth * depth * DEPTH_RELATIVE_UNCERTAINTY);
                        const math::Vector3 halfPixelRightWorld = rightWorld * (tangentX / static_cast<float32>(WIDTH));
                        const math::Vector3 halfPixelUpWorld = upWorld * (tangentY / static_cast<float32>(HEIGHT));
                        const StaticArray<math::Vector3, LATERAL_BOUND_COUNT> lateralWorld{
                            {{}, -halfPixelRightWorld, halfPixelRightWorld, -halfPixelUpWorld, halfPixelUpWorld}};
                        float32 lowerCode = expectedCode;
                        float32 upperCode = expectedCode;
                        for (const math::Vector3& sideWorld : lateralWorld)
                        {
                            const math::Vector3 sidePositionWorld = intersectReceiver(directionWorld + sideWorld);
                            for (const float32 along : {-1.0F, 0.0F, 1.0F})
                            {
                                const float32 boundCode = evaluateCode(sidePositionWorld + uncertaintyWorld * along);
                                lowerCode = math::Min(lowerCode, boundCode);
                                upperCode = math::Max(upperCode, boundCode);
                            }
                        }
                        ++checkedPixels;
                        const float32 code = float32(fixture.Pixels[GetPixel(x, y)]);
                        const float32 darkening = lowerCode - code;
                        maximumDarkening = math::Max(maximumDarkening, darkening);
                        maximumBrightening = math::Max(maximumBrightening, code - upperCode);
                        darkenedPixels += darkening > MAX_DIFFERENCE_CODES ? 1 : 0;
                    }
                }
            }
            CAPTURE(eyeDistanceMeters, checkedPixels, darkenedPixels, maximumDarkening, maximumBrightening);
            REQUIRE(maximumRayError <= MAX_RAY_ERROR_NDC);
            REQUIRE(checkedPixels >= MIN_CHECKED_PIXELS * POSE_COUNT);
            CHECK(maximumBrightening <= MAX_DIFFERENCE_CODES);
            CHECK(maximumDarkening <= MAX_DIFFERENCE_CODES);
        }
    }
    SECTION("front-facing geometry stays lit at the shading-normal horizon")
    {
        materials[1].Emission = {};
        constexpr float32 DEPTH_SLOPE = 0.8F;
        const StaticArray<math::Vector3, VERTEX_COUNT> grazingNormals{
            {{-.98F, 0, -.2F}, {-.98F, 0, -.2F}, {-.98F, 0, -.2F}}};
        for (math::Vector3& position : fixture.Positions)
        {
            position.Z += position.X * DEPTH_SLOPE;
        }
        // This front-facing triangle has shading normals that turn away from
        // the camera. Its unoccluded light still reaches the visible surface.
        meshes[0].Geometry.Normals = grazingNormals.GetData();
        renderer::DirectLight light;
        light.SourceId = 1;
        light.Kind = renderer::LightKind::Directional;
        light.Direction = {1, 0, -1};
        light.Intensity = 2;
        inputs.Lights = {&light, 1};

        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[center] > 32);
    }
}
} // namespace

TEST_CASE("default deferred lighting casts directional, punctual, and mesh-light shadows",
          "[mesh-area][mesh-light-shadows][directional-shadows][gpu][deferred-shadow-parity]")
{
    // LUSL L5d wave 2: the scenes also draw with the default graph cooked from the Slang originals of its lit and
    // deferred recipes, whose every frame must match the LUSL recipes' bytes.
    static SectionedParity parity;
    const bool isSlang = GENERATE(false, true);
    if constexpr (SHOULD_DRAW_SLANG_ORIGINALS == false)
    {
        if (isSlang == true)
        {
            return;
        }
    }
    Array<uint64> frames;
    DrawDeferredShadowScenes(
        isSlang == true ? PackageLocation{LUDUS_RG3_CLUSTERED_SLANG_DIRECTORY, "rg2_clustered_slang.lurgrt"}
                        : PackageLocation{LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"},
        frames);
    CheckSectionedParity(parity, isSlang, Move(frames));
}

namespace
{
// The scenes of "default deferred sky visibility keeps environment light out of covered receivers", drawn with the
// default graph at `location`. Appends the digest of every frame it reads to inoutFrames.
void DrawSkyVisibilityScenes(const PackageLocation& location, Array<uint64>& inoutFrames)
{
    constexpr usize POLL_ATTEMPTS = 10000;
    constexpr usize QUAD_VERTEX_COUNT = 4;
    constexpr usize QUAD_INDEX_COUNT = 6;
    constexpr usize SCENE_COUNT = 2;
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const auto poll = [&](rhi::RasterStatus status) {
        for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = fixture.Graph.Poll();
        }
        return status;
    };
    REQUIRE(poll(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    rhi::TextureHandle outputTexture;
    rhi::TextureAspect outputAspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, outputTexture, outputAspect) == rhi::RasterStatus::Ready);
    renderer::Renderer compositor;
    REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(outputTexture, mapping, presentation) == rhi::RasterStatus::Ready);
    const auto render = [&]() {
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus status = fixture.Graph.ConfirmSubmission(completion);
        REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending));
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
        REQUIRE(inoutFrames.TryAdd(ComputeFrameDigest(fixture.Pixels)) == true);
    };
    // A wall facing the orthographic camera (+Z) under the +Y sky, and a horizontal roof at y = 0.1 jutting out
    // towards the camera over its lower half. The camera sees the roof edge-on. The sky above the roof reaches the
    // upper wall in full; under the roof the wall sees only the low sky past the roof's far edge.
    constexpr float32 ROOF_HEIGHT_METERS = .1F;
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> wallPositions{
        {{-1, -1, .5F}, {1, -1, .5F}, {1, 1, .5F}, {-1, 1, .5F}}};
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> wallNormals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> roofPositions{{{-1, ROOF_HEIGHT_METERS, .5F},
                                                                       {1, ROOF_HEIGHT_METERS, .5F},
                                                                       {1, ROOF_HEIGHT_METERS, 1.5F},
                                                                       {-1, ROOF_HEIGHT_METERS, 1.5F}}};
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> roofNormals{{{0, -1, 0}, {0, -1, 0}, {0, -1, 0}, {0, -1, 0}}};
    const StaticArray<uint32, QUAD_INDEX_COUNT> quadIndices{{0, 1, 2, 0, 2, 3}};
    StaticArray<renderer::RenderGraphMesh, SCENE_COUNT> meshes{{fixture.Meshes[0], fixture.Meshes[0]}};
    meshes[0].Geometry = {wallPositions.GetData(), wallPositions.GetSize(), quadIndices.GetData(), QUAD_INDEX_COUNT};
    meshes[0].Geometry.Normals = wallNormals.GetData();
    meshes[1].Geometry = {roofPositions.GetData(), roofPositions.GetSize(), quadIndices.GetData(), QUAD_INDEX_COUNT};
    meshes[1].Geometry.Normals = roofNormals.GetData();
    const uint32 material = 0;
    meshes[0].MaterialBindings = {&material, 1};
    meshes[1].MaterialBindings = {&material, 1};
    StaticArray<renderer::RenderGraphItem, SCENE_COUNT> items{{fixture.Items[0], fixture.Items[0]}};
    items[1].SourceId = 2;
    items[1].MeshIndex = 1;
    StaticArray<renderer::SceneShaderMaterial, 1> materials{};
    materials[0].BaseColor = {1, 1, 1};
    materials[0].Roughness = 1;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    inputs.Environment = {.6F, .6F, .6F};
    fixture.Cameras[0].OrthographicCamera = true;
    uint64 revision = 0;
    const auto update = [&](usize itemCount) {
        renderer::RenderGraphReport report;
        ++revision;
        return poll(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                         {items.GetData(), itemCount},
                                         {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                         revision,
                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                         report,
                                         &inputs,
                                         revision));
    };
    // The identity camera maps world x and y in [-1, 1] across the target, y up.
    const auto getRowPixel = [](float32 worldY) {
        return GetPixel(WIDTH / 2, static_cast<uint32>((1 - worldY) * 0.5F * static_cast<float32>(HEIGHT)));
    };
    constexpr float32 ABOVE_ROOF_METERS = .5F;
    constexpr float32 UNDER_ROOF_METERS = 0;
    const usize above = getRowPixel(ABOVE_ROOF_METERS);
    const usize under = getRowPixel(UNDER_ROOF_METERS);

    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    render();
    CHECK(fixture.Graph.GetReport().Resources.SkyVisibilityMaps == renderer::SKY_VISIBILITY_DIRECTION_COUNT);
    const uint8 openAbove = fixture.Pixels[above];
    const uint8 openUnder = fixture.Pixels[under];
    REQUIRE(openAbove > 32);
    // Nothing occludes the bare wall's sky, so every row receives the same environment light.
    CHECK(math::Abs(static_cast<float32>(openUnder) - static_cast<float32>(openAbove)) <= 1);

    REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
    render();
    CHECK(math::Abs(static_cast<float32>(fixture.Pixels[above]) - static_cast<float32>(openAbove)) <= 1);
    // The roof hides the upper sky the wall faces; before sky visibility the deferred resolve lit it in full.
    const uint8 coveredUnder = fixture.Pixels[under];
    CHECK(static_cast<float32>(coveredUnder) < static_cast<float32>(openUnder) * 0.75F);
    CHECK(coveredUnder > 0);

    SECTION("the sky visibility view shows the covered fraction")
    {
        fixture.Cameras[0].LightingView = renderer::DeferredLightingView::SkyVisibility;
        REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[above] >= 254);
        CHECK(fixture.Pixels[under] < 192);
        CHECK(fixture.Pixels[under] == fixture.Pixels[under + 1]);
        CHECK(fixture.Pixels[under] == fixture.Pixels[under + 2]);

        const uint8 coveredVisibility = fixture.Pixels[under];
        inputs.Environment = {};
        REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[above] >= 254);
        CHECK(fixture.Pixels[under] == coveredVisibility);
    }
    SECTION("term views isolate the environment from emission and lights")
    {
        materials[0].Emission = {0, .5F, 0};
        StaticArray<renderer::DirectLight, 2> lights;
        lights[0].SourceId = 7;
        lights[0].Kind = renderer::LightKind::Directional;
        lights[0].Color = {0, 0, 1};
        lights[0].Intensity = 2;
        lights[0].Direction = {0, 0, -1};
        lights[1] = lights[0];
        lights[1].SourceId = 9;
        lights[1].Color = {1, 0, 0};
        lights[1].ShouldCastRasterShadows = false;
        inputs.Lights = {lights.GetData(), lights.GetSize()};

        fixture.Cameras[0].LightingView = renderer::DeferredLightingView::SkyDiffuse;
        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        // The grey environment alone, without the green emission or either light: its diffuse and specular views add
        // up to the environment-only image.
        const uint8 skyDiffuse = fixture.Pixels[above];
        CHECK(fixture.Pixels[above] == fixture.Pixels[above + 2]);
        CHECK(fixture.Pixels[above + 1] == fixture.Pixels[above + 2]);
        fixture.Cameras[0].LightingView = renderer::DeferredLightingView::SkySpecular;
        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[above] > 0);
        CHECK(math::Abs(static_cast<float32>(skyDiffuse) + static_cast<float32>(fixture.Pixels[above]) -
                        static_cast<float32>(openAbove)) <= 2);

        fixture.Cameras[0].LightingView = renderer::DeferredLightingView::Light;
        fixture.Cameras[0].LightingViewSourceId = lights[0].SourceId;
        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[above] <= 1);
        CHECK(fixture.Pixels[above + 1] <= 1);
        const uint8 isolatedBlue = fixture.Pixels[above + 2];
        CHECK(isolatedBlue > 32);

        fixture.Cameras[0].LightingView = renderer::DeferredLightingView::DirectLights;
        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[above] > 32);
        CHECK(fixture.Pixels[above + 1] <= 1);
        CHECK(fixture.Pixels[above + 2] == isolatedBlue);

        // The mapped light covers the wall and nothing occludes it; the light without a map reads cyan.
        fixture.Cameras[0].LightingView = renderer::DeferredLightingView::ShadowCoverage;
        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[above] >= 254);
        CHECK(fixture.Pixels[above + 1] >= 254);
        CHECK(fixture.Pixels[above + 2] >= 254);
        fixture.Cameras[0].LightingViewSourceId = lights[1].SourceId;
        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels[above] <= 1);
        CHECK(fixture.Pixels[above + 1] >= 254);
        CHECK(fixture.Pixels[above + 2] >= 254);

        // A bright red light dominates: the saturated pixel takes the hue of its category, the second light in
        // source ID order.
        constexpr float32 DOMINANT_INTENSITY = 40;
        lights[1].Intensity = DOMINANT_INTENSITY;
        fixture.Cameras[0].LightingView = renderer::DeferredLightingView::DominantLight;
        REQUIRE(update(1) == rhi::RasterStatus::Ready);
        render();
        const math::Vector3 hue =
            renderer::GetDeferredLightingViewHue(renderer::DEFERRED_LIGHTING_VIEW_FIRST_LIGHT_CATEGORY + 1);
        constexpr float32 CODES_PER_UNIT = 255;
        constexpr float32 HUE_TOLERANCE_CODES = 2;
        CHECK(math::Abs(static_cast<float32>(fixture.Pixels[above]) - hue.X * CODES_PER_UNIT) <= HUE_TOLERANCE_CODES);
        CHECK(math::Abs(static_cast<float32>(fixture.Pixels[above + 1]) - hue.Y * CODES_PER_UNIT) <=
              HUE_TOLERANCE_CODES);
        CHECK(math::Abs(static_cast<float32>(fixture.Pixels[above + 2]) - hue.Z * CODES_PER_UNIT) <=
              HUE_TOLERANCE_CODES);

        // A lighting view outside the enumeration rejects the update and keeps the last image.
        const StaticArray<uint8, PIXEL_BYTES> shown = fixture.Pixels;
        constexpr uint8 INVALID_VIEW = 200;
        fixture.Cameras[0].LightingView = static_cast<renderer::DeferredLightingView>(INVALID_VIEW);
        CHECK(update(1) == rhi::RasterStatus::InvalidDescription);
        render();
        CHECK(fixture.Pixels == shown);
    }
}
} // namespace

TEST_CASE("default deferred sky visibility keeps environment light out of covered receivers",
          "[sky-visibility][lighting-views][gpu]")
{
    // LUSL L5d wave 2: the scenes also draw with the default graph cooked from the Slang originals of its lit and
    // deferred recipes, whose every frame must match the LUSL recipes' bytes.
    static SectionedParity parity;
    const bool isSlang = GENERATE(false, true);
    if constexpr (SHOULD_DRAW_SLANG_ORIGINALS == false)
    {
        if (isSlang == true)
        {
            return;
        }
    }
    Array<uint64> frames;
    DrawSkyVisibilityScenes(
        isSlang == true ? PackageLocation{LUDUS_RG3_CLUSTERED_SLANG_DIRECTORY, "rg2_clustered_slang.lurgrt"}
                        : PackageLocation{LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"},
        frames);
    CheckSectionedParity(parity, isSlang, Move(frames));
}

TEST_CASE("default deferred samples minified material textures at their mean", "[texture-mips][gpu]")
{
    // A one-texel black and white checker tiled thousands of times across a receiver seen from fifty
    // metres has many checks per pixel. The chain's coarser levels hold the checker's linear mean, so
    // the render must match the same receiver carrying a uniform texture of that mean.
    constexpr usize POLL_ATTEMPTS = 10000;
    constexpr usize QUAD_VERTEX_COUNT = 4;
    constexpr usize QUAD_INDEX_COUNT = 6;
    constexpr usize CHANNEL_COUNT = 4;
    constexpr uint8 CODE_MAXIMUM = 255;
    constexpr uint32 CHECKER_EXTENT = 64;
    // Not a power of two: pixel centres then land at varying texel phases, so level zero alone cannot
    // average the checks by coincidence.
    constexpr float32 CHECKER_REPEATS = 61;
    constexpr float32 RECEIVER_HALF_EXTENT_METERS = 20;
    constexpr float32 RECEIVER_HEIGHT_METERS = .5F;
    constexpr float32 EYE_HEIGHT_METERS = 50;
    constexpr float32 VIEW_HALF_EXTENT_METERS = 10;
    constexpr float32 NEAR_PLANE_METERS = .01F;
    constexpr float32 FAR_PLANE_METERS = 400;
    constexpr uint32 PROBE_HALF_WIDTH_PIXELS = 24;
    constexpr uint32 PROBE_HALF_HEIGHT_PIXELS = 16;
    constexpr float32 MAX_CHANNEL_DIFFERENCE = 2;
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const auto poll = [&](rhi::RasterStatus status) {
        for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = fixture.Graph.Poll();
        }
        return status;
    };
    REQUIRE(poll(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    rhi::TextureHandle outputTexture;
    rhi::TextureAspect outputAspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, outputTexture, outputAspect) == rhi::RasterStatus::Ready);
    renderer::Renderer compositor;
    REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(outputTexture, mapping, presentation) == rhi::RasterStatus::Ready);
    const auto render = [&]() {
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus status = fixture.Graph.ConfirmSubmission(completion);
        REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending));
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    };

    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadPositions{
        {{-RECEIVER_HALF_EXTENT_METERS, -RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
         {RECEIVER_HALF_EXTENT_METERS, -RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
         {RECEIVER_HALF_EXTENT_METERS, RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS},
         {-RECEIVER_HALF_EXTENT_METERS, RECEIVER_HALF_EXTENT_METERS, RECEIVER_HEIGHT_METERS}}};
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadNormals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    const StaticArray<math::Vector2, QUAD_VERTEX_COUNT> quadUvs{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
    const StaticArray<uint32, QUAD_INDEX_COUNT> quadIndices{{0, 1, 2, 0, 2, 3}};
    StaticArray<renderer::RenderGraphMesh, 1> meshes{{fixture.Meshes[0]}};
    meshes[0].Geometry = {quadPositions.GetData(),
                          quadPositions.GetSize(),
                          quadIndices.GetData(),
                          quadIndices.GetSize()};
    meshes[0].Geometry.Normals = quadNormals.GetData();
    meshes[0].Geometry.Texcoords = quadUvs.GetData();
    const uint32 receiverMaterial = 0;
    meshes[0].MaterialBindings = {&receiverMaterial, 1};
    StaticArray<renderer::RenderGraphItem, 1> items{{fixture.Items[0]}};

    Array<uint8> checker;
    REQUIRE(checker.TryResize(usize{CHECKER_EXTENT} * CHECKER_EXTENT * CHANNEL_COUNT) == true);
    for (uint32 y = 0; y < CHECKER_EXTENT; ++y)
    {
        for (uint32 x = 0; x < CHECKER_EXTENT; ++x)
        {
            const uint8 code = ((x + y) & 1) == 0 ? 0 : CODE_MAXIMUM;
            uint8* texel = checker.GetData() + (usize{y} * CHECKER_EXTENT + x) * CHANNEL_COUNT;
            texel[0] = code;
            texel[1] = code;
            texel[2] = code;
            texel[3] = CODE_MAXIMUM;
        }
    }
    const uint8 meanCode =
        static_cast<uint8>(math::Floor(static_cast<float64>(math::EncodeSrgb(0.5F)) * CODE_MAXIMUM + 0.5));
    const StaticArray<uint8, CHANNEL_COUNT> uniform{{meanCode, meanCode, meanCode, CODE_MAXIMUM}};
    StaticArray<renderer::SceneShaderMaterial, 1> materials{};
    materials[0].BaseColor = {1, 1, 1};
    materials[0].UvTransform = {CHECKER_REPEATS, CHECKER_REPEATS, 0, 0};
    materials[0].Sampler.Filter = rhi::RasterFilter::Linear;
    materials[0].Sampler.U = rhi::RasterAddress::Repeat;
    materials[0].Sampler.V = rhi::RasterAddress::Repeat;
    renderer::DirectLight light;
    light.SourceId = 1;
    light.Kind = renderer::LightKind::Directional;
    light.Direction = {0, 0, -1};
    light.Intensity = 2;
    light.ShouldCastRasterShadows = false;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    inputs.Lights = {&light, 1};

    const math::Vector3 eyeWorld{0, 0, RECEIVER_HEIGHT_METERS + EYE_HEIGHT_METERS};
    const float32 focal = EYE_HEIGHT_METERS / VIEW_HALF_EXTENT_METERS;
    const float32 depthScale = FAR_PLANE_METERS / (FAR_PLANE_METERS - NEAR_PLANE_METERS);
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.OrthographicCamera = false;
    camera.Depth = renderer::DepthConvention::Conventional;
    camera.CameraPosition = eyeWorld;
    camera.CameraForward = {0, 0, -1};
    camera.WorldToClip.Columns[0] = {focal, 0, 0, 0};
    camera.WorldToClip.Columns[1] = {0, focal, 0, 0};
    camera.WorldToClip.Columns[2] = {0, 0, -depthScale, -1};
    camera.WorldToClip.Columns[3] = {0, 0, depthScale * (eyeWorld.Z - NEAR_PLANE_METERS), eyeWorld.Z};

    uint64 revision = 0;
    const auto update = [&]() {
        renderer::RenderGraphReport report;
        ++revision;
        return poll(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                         {items.GetData(), items.GetSize()},
                                         {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                         revision,
                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                         report,
                                         &inputs,
                                         revision));
    };
    materials[0]
        .ColorTexture = {uniform.GetData(), uniform.GetSize(), CHANNEL_COUNT, 1, 1, rhi::RasterFormat::Rgba8Srgb};
    REQUIRE(update() == rhi::RasterStatus::Ready);
    render();
    const StaticArray<uint8, PIXEL_BYTES> uniformPixels = fixture.Pixels;
    REQUIRE(uniformPixels[GetPixel(WIDTH / 2, HEIGHT / 2)] > 32);

    materials[0].ColorTexture = {checker.GetData(),
                                 checker.GetSize(),
                                 usize{CHECKER_EXTENT} * CHANNEL_COUNT,
                                 CHECKER_EXTENT,
                                 CHECKER_EXTENT,
                                 rhi::RasterFormat::Rgba8Srgb};
    REQUIRE(update() == rhi::RasterStatus::Ready);
    render();
    float32 maximumDifference = 0;
    uint32 differingPixels = 0;
    for (uint32 y = HEIGHT / 2 - PROBE_HALF_HEIGHT_PIXELS; y < HEIGHT / 2 + PROBE_HALF_HEIGHT_PIXELS; ++y)
    {
        for (uint32 x = WIDTH / 2 - PROBE_HALF_WIDTH_PIXELS; x < WIDTH / 2 + PROBE_HALF_WIDTH_PIXELS; ++x)
        {
            const usize pixel = GetPixel(x, y);
            const float32 difference = math::Abs(float32(fixture.Pixels[pixel]) - float32(uniformPixels[pixel]));
            maximumDifference = math::Max(maximumDifference, difference);
            differingPixels += difference > MAX_CHANNEL_DIFFERENCE ? 1 : 0;
        }
    }
    CAPTURE(differingPixels);
    CHECK(maximumDifference <= MAX_CHANNEL_DIFFERENCE);
}

TEST_CASE("Layered terrain shades alike through forward and deferred graphs and needs terrain-layer programs",
          "[renderer][terrain-layers][gpu]")
{
    namespace scene_format = ludus::content::scene_format;
    constexpr usize POLL_ATTEMPTS = 10000;
    constexpr usize QUAD_VERTEX_COUNT = 4;
    constexpr usize QUAD_INDEX_COUNT = 6;
    constexpr usize PROFILE_COUNT = 2;
    constexpr usize CHANNELS = scene_format::TERRAIN_LAYER_TEXEL_BYTES;
    constexpr uint32 LAYERS = 2;
    constexpr usize TILE = LUDUS_TERRAIN_LAYER_TILE_TEXELS;
    constexpr scene_format::TerrainLayerDimensions DIMENSIONS
    {
        .CellsX = 2,
        .CellsZ = 1,
        .CellsPerPatch = 1,
        .LayerCount = LAYERS,
        .MacroWidth = 1,
        .MacroHeight = 1,
    };
    // The receiver leans, so the second layer blends all three projection planes.
    math::Vector3 normalWorld;
    REQUIRE(math::TryNormalize(math::Vector3{.45F, .35F, .8F}, normalWorld) == math::MathStatus::Success);

    Array<uint8> colorAtlas;
    Array<uint8> surfaceAtlas;
    Array<uint8> tile;
    const usize atlasBytes =
        usize{scene_format::TERRAIN_LAYER_ATLAS_WIDTH} * scene_format::GetTerrainAtlasHeight(LAYERS) * CHANNELS;
    REQUIRE(colorAtlas.TryResize(atlasBytes) == true);
    REQUIRE(surfaceAtlas.TryResize(atlasBytes) == true);
    REQUIRE(tile.TryResize(TILE * TILE * CHANNELS) == true);
    constexpr usize BLOCK_TEXELS = 64;
    for (uint32 layer = 0; layer < LAYERS; ++layer)
    {
        for (const bool isColor : {true, false})
        {
            for (usize texel = 0; texel < TILE * TILE; ++texel)
            {
                const bool isLight = ((texel % TILE / BLOCK_TEXELS + texel / TILE / BLOCK_TEXELS) & 1) == 0;
                const StaticArray<uint8, CHANNELS> color{{static_cast<uint8>(isLight == true ? 200 : 90),
                                                          static_cast<uint8>(layer == 0 ? 180 : 70),
                                                          static_cast<uint8>(isLight == true ? 60 : 150),
                                                          255}};
                const StaticArray<uint8, CHANNELS> surface{{static_cast<uint8>(isLight == true ? 150 : 110),
                                                            static_cast<uint8>(layer == 0 ? 120 : 145),
                                                            static_cast<uint8>(isLight == true ? 120 : 220),
                                                            0}};
                for (usize channel = 0; channel < CHANNELS; ++channel)
                {
                    tile[texel * CHANNELS + channel] = isColor == true ? color[channel] : surface[channel];
                }
            }
            scene_format::WriteTerrainLayerTile(tile.GetData(),
                                                layer,
                                                isColor == true ? colorAtlas.GetData() : surfaceAtlas.GetData());
        }
    }
    const uint32 controlWidth = scene_format::GetTerrainControlWidth(DIMENSIONS);
    const uint32 controlHeight = scene_format::GetTerrainControlHeight(DIMENSIONS);
    Array<uint8> control;
    REQUIRE(control.TryResize(usize{controlWidth} * controlHeight * CHANNELS) == true);
    const auto texelAt = [&](uint32 column, uint32 row) {
        return control.GetData() + (usize{row} * controlWidth + column) * CHANNELS;
    };
    StaticArray<uint8, LUDUS_TERRAIN_CONTROL_HEADER_TEXELS * CHANNELS> header{};
    scene_format::WriteTerrainControlHeader(DIMENSIONS, header);
    for (usize index = 0; index < header.GetSize(); ++index)
    {
        control[index] = header[index];
    }
    for (uint32 layer = 0; layer < LAYERS; ++layer)
    {
        scene_format::TerrainLayerRecord record;
        record.RepeatSteps = LUDUS_TERRAIN_LAYER_REPEAT_STEPS_PER_METRE;
        record.Projection = layer == 0 ? LUDUS_TERRAIN_LAYER_PROJECTION_PLANAR : LUDUS_TERRAIN_LAYER_PROJECTION_CLIFF;
        record.MeanColorSrgb = {{145, 125, 105}};
        record.MeanRoughness = 170;
        scene_format::WriteTerrainLayerRecord(record, layer, texelAt(0, LUDUS_TERRAIN_CONTROL_LAYER_ROW));
    }
    // The patches store the two layers in opposite channels.
    for (uint32 patch = 0; patch < 2; ++patch)
    {
        texelAt(patch, LUDUS_TERRAIN_CONTROL_PALETTE_ROW)[patch] = 1;
        texelAt(patch, LUDUS_TERRAIN_CONTROL_PALETTE_ROW)[1 - patch] = 2;
        for (uint32 sample = 0; sample < 2; ++sample)
        {
            for (uint32 row = 0; row < 2; ++row)
            {
                const uint8 weight = static_cast<uint8>(20 + 100 * (patch + sample));
                uint8* texel = texelAt(patch * 2 + sample, LUDUS_TERRAIN_CONTROL_WEIGHT_ROW + row);
                texel[patch] = weight;
                texel[1 - patch] = static_cast<uint8>(scene_format::TERRAIN_LAYER_WEIGHT_ONE - weight);
            }
        }
    }
    for (usize channel = 0; channel < CHANNELS; ++channel)
    {
        texelAt(0, scene_format::GetTerrainMacroRow(DIMENSIONS))[channel] =
            channel + 1 == CHANNELS ? 255 : LUDUS_TERRAIN_MACRO_NEUTRAL;
    }

    StaticArray<StaticArray<uint8, PIXEL_BYTES>, PROFILE_COUNT> images{};
    for (usize profile = 0; profile < PROFILE_COUNT; ++profile)
    {
        CAPTURE(profile);
        GraphGpuFixture fixture;
        const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(
            profile == 0
                ? PackageLocation{LUDUS_RG3_CLUSTERED_FORWARD_DIRECTORY, "rg2_clustered_forward_control.lurgrt"}
                : PackageLocation{LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
        renderer::RenderGraphPrograms programs =
            package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        REQUIRE(programs.HasTerrainLayers == true);
        const auto poll = [&](renderer::RenderGraph& inoutGraph, rhi::RasterStatus status) {
            for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
            {
                threading::SleepFor(timing::Milliseconds(1));
                status = inoutGraph.Poll();
            }
            return status;
        };
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> positions{
            {{-.9F, -.9F, .5F}, {.9F, -.9F, .5F}, {.9F, .9F, .5F}, {-.9F, .9F, .5F}}};
        const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> normals{
            {normalWorld, normalWorld, normalWorld, normalWorld}};
        const StaticArray<math::Vector2, QUAD_VERTEX_COUNT> uvs{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
        const StaticArray<uint32, QUAD_INDEX_COUNT> indices{{0, 1, 2, 0, 2, 3}};
        fixture.Meshes[0].Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
        fixture.Meshes[0].Geometry.Normals = normals.GetData();
        fixture.Meshes[0].Geometry.Texcoords = uvs.GetData();
        const uint32 materialIndex = 0;
        fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
        fixture.Cameras[0].OrthographicCamera = true;
        fixture.Cameras[0].CameraForward = {0, 0, -1};
        const usize atlasPitch = usize{scene_format::TERRAIN_LAYER_ATLAS_WIDTH} * CHANNELS;
        const uint32 atlasHeight = scene_format::GetTerrainAtlasHeight(LAYERS);
        StaticArray<renderer::SceneShaderMaterial, 1> materials{};
        materials[0].Sampler.Filter = rhi::RasterFilter::Linear;
        materials[0].TerrainColorAtlas = {colorAtlas.GetData(),
                                          colorAtlas.GetSize(),
                                          atlasPitch,
                                          LUDUS_TERRAIN_LAYER_ATLAS_WIDTH,
                                          atlasHeight,
                                          rhi::RasterFormat::Rgba8Srgb};
        materials[0].TerrainSurfaceAtlas = {surfaceAtlas.GetData(),
                                            surfaceAtlas.GetSize(),
                                            atlasPitch,
                                            LUDUS_TERRAIN_LAYER_ATLAS_WIDTH,
                                            atlasHeight,
                                            rhi::RasterFormat::Rgba8Unorm};
        materials[0].TerrainControl = {control.GetData(),
                                       control.GetSize(),
                                       usize{controlWidth} * CHANNELS,
                                       controlWidth,
                                       controlHeight,
                                       rhi::RasterFormat::Rgba8Unorm};
        renderer::DirectLight light;
        light.SourceId = 1;
        light.Kind = renderer::LightKind::Directional;
        light.Direction = {0, 0, -1};
        light.Intensity = 6;
        light.ShouldCastRasterShadows = false;
        renderer::SceneShaderInputs inputs;
        inputs.Materials = {materials.GetData(), materials.GetSize()};
        inputs.Lights = {&light, 1};
        inputs.Environment = {.05F, .06F, .08F};
        const auto update = [&](renderer::RenderGraph& inoutGraph, uint64 revision) {
            renderer::RenderGraphReport report;
            return poll(inoutGraph,
                        inoutGraph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                          {fixture.Items.GetData(), fixture.Items.GetSize()},
                                          {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                          revision,
                                          renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                          report,
                                          &inputs,
                                          revision));
        };
        REQUIRE(poll(fixture.Graph,
                     fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
                rhi::RasterStatus::Ready);
        REQUIRE(update(fixture.Graph, 1) == rhi::RasterStatus::Ready);
        rhi::TextureHandle output;
        rhi::TextureAspect aspect;
        REQUIRE(fixture.Graph.GetExportAllocation(0, output, aspect) == rhi::RasterStatus::Ready);
        renderer::Renderer compositor;
        REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
                rhi::RasterStatus::Ready);
        REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                           shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
        renderer::ViewMapping mapping;
        REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                             {0, 0, WIDTH, HEIGHT},
                                             WIDTH,
                                             HEIGHT,
                                             mapping) == rhi::RasterStatus::Ready);
        renderer::Presentation presentation;
        REQUIRE(compositor.PreparePresentation(output, mapping, presentation) == rhi::RasterStatus::Ready);
        const auto render = [&]() {
            REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
            REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
            REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
            rhi::SubmissionToken completion;
            REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
            const rhi::RasterStatus status = fixture.Graph.ConfirmSubmission(completion);
            REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending));
            REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
        };
        render();
        images[profile] = fixture.Pixels;

        // A control image that contradicts its size is refused, and the accepted terrain stays drawable.
        const uint8 storedCells = control[scene_format::TERRAIN_CONTROL_MAGIC.GetSize()];
        control[scene_format::TERRAIN_CONTROL_MAGIC.GetSize()] = static_cast<uint8>(storedCells + 1);
        CHECK(update(fixture.Graph, 2) != rhi::RasterStatus::Ready);
        CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
        render();
        CHECK(fixture.Pixels == images[profile]);
        control[scene_format::TERRAIN_CONTROL_MAGIC.GetSize()] = storedCells;
        // So is a layer set whose surface atlas has not arrived.
        const rhi::TextureCpuContent surfaceMaps = materials[0].TerrainSurfaceAtlas;
        materials[0].TerrainSurfaceAtlas = {};
        CHECK(update(fixture.Graph, 3) != rhi::RasterStatus::Ready);
        CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
        render();
        CHECK(fixture.Pixels == images[profile]);
        materials[0].TerrainSurfaceAtlas = surfaceMaps;
        CHECK(update(fixture.Graph, 4) == rhi::RasterStatus::Ready);
        render();
        CHECK(fixture.Pixels == images[profile]);

        // Lit programs cooked before terrain layers would draw another surface, so the graph names the cause instead.
        programs.HasTerrainLayers = false;
        renderer::RenderGraph older;
        REQUIRE(poll(older, older.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
                rhi::RasterStatus::Ready);
        CHECK(update(older, 1) == rhi::RasterStatus::Unsupported);
        CHECK(older.GetLastRejection() == renderer::RenderGraphSceneRejection::TerrainLayers);
    }
    int32 largest = 0;
    uint8 lowest = 255;
    uint8 highest = 0;
    for (uint32 y = HEIGHT / 4; y < HEIGHT * 3 / 4; ++y)
    {
        for (uint32 x = WIDTH / 4; x < WIDTH * 3 / 4; ++x)
        {
            for (usize channel = 0; channel + 1 < CHANNELS; ++channel)
            {
                const usize byte = GetPixel(x, y) + channel;
                const int32 difference = int32{images[0][byte]} - int32{images[1][byte]};
                largest = math::Max(largest, difference < 0 ? -difference : difference);
                lowest = math::Min(lowest, images[1][byte]);
                highest = math::Max(highest, images[1][byte]);
            }
        }
    }
    // The G-buffer stores RGBA16F attributes; two codes is this suite's forward and deferred tolerance.
    CHECK(largest <= 2);
    // The comparison covers a varied image.
    CHECK(highest - lowest > 40);
}

TEST_CASE("default clustered deferred output feeds a bilinear pass",
          "[render-graph][clustered-deferred][gpu][bilinear]")
{
    constexpr usize POLL_ATTEMPTS = 10000;
    constexpr usize CORNER_COUNT = 3;
    constexpr uint8 MINIMUM_LIT_CODE = 16;
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const auto poll = [&](rhi::RasterStatus status) {
        for (usize attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = fixture.Graph.Poll();
        }
        return status;
    };

    // The cooked graph, then one pass that copies its image into a second export of the same extent.
    renderer::RenderGraphPlan plan = package->GetPlan();
    Array<format::Resource> resources;
    Array<format::Pass> passes;
    REQUIRE(resources.TryAddRange(plan.Resources) == true);
    REQUIRE(passes.TryAddRange(plan.Passes) == true);
    const uint32 source = passes[passes.GetSize() - 1].Color;
    const uint32 copy = static_cast<uint32>(resources.GetSize());
    REQUIRE(source < copy);
    format::Resource destination = resources[source];
    destination.Backing = copy;
    destination.IsExported = 1;
    format::Pass upscale{format::Technique::BilinearUpscale,
                         passes[passes.GetSize() - 1].Camera,
                         copy,
                         format::ABSENT,
                         format::Load::Clear,
                         format::Store::Store,
                         format::Load::Discard,
                         format::Store::Discard,
                         0};
    upscale.SceneData = 0;
    upscale.SourceColor = source;
    REQUIRE(resources.TryAdd(destination) == true);
    REQUIRE(passes.TryAdd(upscale) == true);
    plan.Description.ResourceCount = static_cast<uint32>(resources.GetSize());
    plan.Description.PassCount = static_cast<uint32>(passes.GetSize());
    plan.Resources = {resources.GetData(), resources.GetSize()};
    plan.Passes = {passes.GetData(), passes.GetSize()};
    plan.PassNames = {};
    REQUIRE(poll(fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);

    const StaticArray<math::Vector3, CORNER_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    const StaticArray<math::Vector3, CORNER_COUNT> positions{{{-.75F, -.5F, .5F}, {.75F, -.5F, .5F}, {0, .75F, .5F}}};
    const StaticArray<uint32, CORNER_COUNT> indices{{0, 1, 2}};
    const uint32 material = 0;
    StaticArray<renderer::RenderGraphMesh, 1> meshes{{fixture.Meshes[0]}};
    meshes[0].Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[0].Geometry.Normals = normals.GetData();
    meshes[0].MaterialBindings = {&material, 1};
    StaticArray<renderer::SceneShaderMaterial, 1> materials{};
    materials[0].BaseColor = {.25F, .5F, .75F};
    renderer::DirectLight light;
    light.SourceId = 1;
    light.Kind = renderer::LightKind::Directional;
    light.Direction = {0, 0, -1};
    light.Intensity = 2;
    light.ShouldCastRasterShadows = false;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    inputs.Lights = {&light, 1};
    renderer::RenderGraphReport report;
    REQUIRE(poll(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                      {fixture.Items.GetData(), 1},
                                      {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                      1,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      report,
                                      &inputs,
                                      1)) == rhi::RasterStatus::Ready);

    renderer::Renderer compositor;
    REQUIRE(compositor.Initialize(fixture.Device, programs.ColorVertex, programs.ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    const auto render = [&](uint32 resource) {
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect;
        REQUIRE(fixture.Graph.GetExportAllocation(resource, texture, aspect) == rhi::RasterStatus::Ready);
        renderer::Presentation presentation;
        REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
        REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        const rhi::RasterStatus status = fixture.Graph.ConfirmSubmission(completion);
        REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending));
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    };
    render(source);
    const StaticArray<uint8, PIXEL_BYTES> shaded = fixture.Pixels;
    REQUIRE(shaded[GetPixel(WIDTH / 2, HEIGHT / 2)] > MINIMUM_LIT_CODE);
    render(copy);
    CHECK(fixture.Pixels == shaded);
}
