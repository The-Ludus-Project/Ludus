// Default-graph atmosphere pixel suite: the clear-sky, orbital and celestial resolves against independent
// quadrature, the solar disk, cloud layers and auroral curtains, the LUSL atmosphere recipes against their Slang
// original, and Atmosphere reflections of a blocked sunset horizon. Split from
// render_graph_default_render_tests.cpp so neither translation unit is the MSVC ASan build's long pole.

#include "../shaders/renderer_atmosphere_layout.h"
#include "../src/internal/atmosphere_sky_tables.h"
#include "../src/internal/raster_mesh_lights.h"
#include "../src/internal/render_graph_atmosphere.h"
#include "baseline_renderer_atmosphere_cloud_shadow.h"
#include "baseline_renderer_atmosphere_deferred.h"
#include "baseline_renderer_atmosphere_display.h"
#include "baseline_renderer_atmosphere_multiple.h"
#include "baseline_renderer_atmosphere_sky.h"
#include "baseline_renderer_atmosphere_transmittance.h"
#include "earth_sky_quadrature.hpp"
#include "orbital_atmosphere_probes.hpp"
#include "recipe_ab_timing.h"
#include "render_graph_cloud_fixture.h"
#include "render_graph_readback_fixture.h"
#include "render_graph_slang_parity.h"
#include "renderer_atmosphere_display.h"
#include "renderer_atmosphere_display_slots.h"
#include "renderer_composite.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/deferred_layout.h>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>

#include <cmath>
#include <new>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace threading = ludus::foundation::threading;
namespace timing = ludus::foundation::time;

namespace
{
void SetOrbitalCamera(renderer::ViewDescription& inoutCamera,
                      math::Vector3 directionWorld,
                      math::Vector3 upWorld,
                      float32 fieldOfView,
                      bool shouldCenterOnPixel = false)
{
    constexpr float32 TARGET_OFFSET_METRES = 10000;
    constexpr float32 NEAR_METRES = 1000;
    constexpr float32 FAR_METRES = 2000000;
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    REQUIRE(math::TryLookAt(inoutCamera.CameraPosition,
                            inoutCamera.CameraPosition + directionWorld * TARGET_OFFSET_METRES,
                            upWorld,
                            worldToView) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(fieldOfView,
                                         static_cast<float32>(WIDTH) / HEIGHT,
                                         NEAR_METRES,
                                         FAR_METRES,
                                         viewToClip) == math::MathStatus::Success);
    for (math::Vector4& column : viewToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    if (shouldCenterOnPixel == true)
    {
        // Align the optical axis with the central pixel centre of the even-sized export.
        viewToClip.Columns[2].X = -1.0F / WIDTH;
        viewToClip.Columns[2].Y = 1.0F / HEIGHT;
    }
    inoutCamera.CameraForward = directionWorld;
    inoutCamera.WorldToClip = viewToClip * worldToView;
}

} // namespace

TEST_CASE("Clear-sky resolve matches scene-linear quadrature for sky and opaque transport",
          "[render-graph][atmosphere][gpu][reference-compute]")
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
    material.BaseColor = {};
    material.Emission = {0.25F, 0.1F, 0.05F};
    material.ShouldRegisterRasterMeshLight = false;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.OrthographicCamera = true;
    const float32 altitude = GENERATE(0.0F, 2000.0F);
    const float32 solarElevation = GENERATE(1.0F, 0.10F, -0.04F);
    camera.CameraPosition = {0, altitude, 0};
    camera.WorldToClip.Columns[3].Y = -altitude;
    fixture.Items[0].MeshToWorld.Translation.Y = altitude;
    uint64 revision = 0;
    uint64 contentRevision = 1;
    const auto update = [&]() {
        renderer::RenderGraphReport report;
        return PollAtmosphereGraph(fixture,
                                   fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                        {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                        {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                        ++revision,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report,
                                                        &inputs,
                                                        contentRevision));
    };
    REQUIRE(update() == rhi::RasterStatus::Ready);
    ReadAtmosphereFrame(fixture);
    const usize covered = GetPixel(WIDTH / 2, HEIGHT / 2);
    const usize sky = GetPixel(2, 2);
    const StaticArray<uint8, PIXEL_BYTES> original = fixture.Pixels;
    REQUIRE(original[covered] > 0);
    constexpr usize CHANNEL_COUNT = 3;
    camera.CameraForward = {0, 0, -1};
    camera.Atmosphere.IsEnabled = true;
    constexpr float32 SKY_ILLUMINANCE = 4;
    camera.Atmosphere.SolarIlluminance = {SKY_ILLUMINANCE, SKY_ILLUMINANCE, SKY_ILLUMINANCE};
    camera.Atmosphere.DirectionToSunWorld = {std::sqrt(1 - solarElevation * solarElevation), solarElevation, 0};
    REQUIRE(update() == rhi::RasterStatus::Ready);
    ReadAtmosphereFrame(fixture);
    // The RT1 reference evaluates the same tables on the CPU (ResolveAtmosphereEnvironment).
    const float64 heightKilometres = static_cast<float64>(altitude / 1000);
    renderer::internal::AtmosphereSkyTables cpuTables;
    REQUIRE(cpuTables.TryBuild(heightKilometres, static_cast<float64>(solarElevation), false) == true);
    for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
    {
        const math::Vector3d sunWorld{static_cast<float64>(camera.Atmosphere.DirectionToSunWorld.X),
                                      static_cast<float64>(solarElevation),
                                      0};
        const float64 expected =
            static_cast<float64>(SKY_ILLUMINANCE) *
            IntegrateEarthSky(static_cast<float64>(altitude) / 1000, {0, 0, -1}, sunWorld, channel).Radiance;
        const float64 actual = static_cast<float64>(fixture.Pixels[sky + channel]) / 255;
        INFO("altitude " << altitude << " solar cosine " << solarElevation << " channel " << channel);
        // RGBA8 fixture disables ToneMap, so only 8-bit quantization and LUT
        // interpolation separate this comparison from scene-linear transport.
        CHECK(math::Abs(actual - expected) <= 1.5 / 255 + 0.08 * expected);
        const math::Vector3d cpuRadiance = cpuTables.SampleSky({0, 0, -1}, {0, 1, 0}, sunWorld);
        const float64 cpu = static_cast<float64>(SKY_ILLUMINANCE) *
                            (channel == 0 ? cpuRadiance.X : (channel == 1 ? cpuRadiance.Y : cpuRadiance.Z));
        // Only 8-bit quantization and the GPU tables' half-precision texels separate the two.
        CHECK(math::Abs(actual - cpu) <= 1.5 / 255 + 0.02 * cpu);
        CHECK(fixture.Pixels[covered + channel] == original[covered + channel]);
    }
    if (altitude == 0 && solarElevation == 1)
    {
        // Zenith looking into the Sun. Independent optical depth integration
        // checks disk attenuation and the conversion from lux to disk radiance.
        constexpr float32 DISK_ILLUMINANCE = 0.02F;
        constexpr float32 DISK_RADIUS = 0.15F;
        constexpr float64 TOP_KILOMETRES = 100;
        constexpr usize STEPS = 4096;
        constexpr StaticArray<float64, CHANNEL_COUNT> LIMB_EXPONENT{{0.397, 0.503, 0.652}};
        camera.CameraForward = {0, 1, 0};
        camera.Atmosphere.SolarIlluminance = {DISK_ILLUMINANCE, DISK_ILLUMINANCE, DISK_ILLUMINANCE};
        camera.Atmosphere.SolarAngularRadiusRadians = DISK_RADIUS;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        const uint64 drawableRevision = fixture.Graph.GetDrawableSceneRevision();
        const StaticArray<uint8, PIXEL_BYTES> disk = fixture.Pixels;
        camera.Atmosphere.SolarAngularRadiusRadians = 0;
        CHECK(update() == rhi::RasterStatus::InvalidDescription);
        CHECK(fixture.Graph.GetDrawableSceneRevision() == drawableRevision);
        ReadAtmosphereFrame(fixture);
        CHECK(fixture.Pixels == disk);
        camera.Atmosphere.SolarAngularRadiusRadians = DISK_RADIUS;
        const float64 diskSine = std::sin(static_cast<float64>(DISK_RADIUS));
        const float64 step = TOP_KILOMETRES / STEPS;
        for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
        {
            float64 depth = 0;
            for (usize sample = 0; sample < STEPS; ++sample)
            {
                depth += ComputeEarthExtinction((static_cast<float64>(sample) + 0.5) * step, channel) * step;
            }
            const float64 peakRadiance = (1 + 0.5 * LIMB_EXPONENT[channel]) / (math::kPi * diskSine * diskSine);
            const float64 expected =
                static_cast<float64>(DISK_ILLUMINANCE) *
                (std::exp(-depth) * peakRadiance + IntegrateEarthSky(0, {0, 1, 0}, {0, 1, 0}, channel).Radiance);
            const float64 actual = static_cast<float64>(fixture.Pixels[sky + channel]) / 255;
            CHECK(math::Abs(actual - expected) <= 2.0 / 255);
        }
    }
    if (altitude == 0 && solarElevation == 1)
    {
        camera.CameraForward = {0, 0, -1};
        camera.Atmosphere.SolarIlluminance = {SKY_ILLUMINANCE, SKY_ILLUMINANCE, SKY_ILLUMINANCE};
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        const uint8 singleScatteringBlue = fixture.Pixels[sky + 2];
        camera.Atmosphere.ShouldLightScene = true;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        constexpr usize BLUE_CHANNEL = 2;
        const float64 higherOrderBlue = static_cast<float64>(SKY_ILLUMINANCE) * IntegrateEarthBlueHigherOrders();
        const float64 observedBlue =
            (static_cast<float64>(fixture.Pixels[sky + BLUE_CHANNEL]) - singleScatteringBlue) / 255;
        CHECK(observedBlue > 0);
        CHECK(math::Abs(observedBlue - higherOrderBlue) <= 2.0 / 255 + 0.20 * higherOrderBlue);
        // The reference's multiple-scattered sky matches the raster's.
        renderer::internal::AtmosphereSkyTables cpuMultiple;
        REQUIRE(cpuMultiple.TryBuild(0, 1, true) == true);
        const math::Vector3d cpuSky = cpuMultiple.SampleSky({0, 0, -1}, {0, 1, 0}, {0, 1, 0});
        const StaticArray<float64, CHANNEL_COUNT> cpuChannels{{cpuSky.X, cpuSky.Y, cpuSky.Z}};
        for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
        {
            const float64 expectedSky = static_cast<float64>(SKY_ILLUMINANCE) * cpuChannels[channel];
            CHECK(math::Abs(static_cast<float64>(fixture.Pixels[sky + channel]) / 255 - expectedSky) <=
                  1.5 / 255 + 0.02 * expectedSky);
        }

        camera.Atmosphere.SolarIlluminance = {};
        constexpr float32 CAMERA_HEIGHT_METRES = 2;
        camera.CameraPosition.Y = CAMERA_HEIGHT_METRES;
        camera.WorldToClip.Columns[3].Y = -CAMERA_HEIGHT_METRES;
        fixture.Items[0].MeshToWorld.Translation.Y = CAMERA_HEIGHT_METRES;
        ++contentRevision;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        const StaticArray<uint8, PIXEL_BYTES> nearPixels = fixture.Pixels;
        CHECK(nearPixels[covered] == original[covered]);

        // Exercise both the short daylight segment and the full quadrature against independent extinction.
        const float32 distanceMetres = GENERATE(3000.0F, 5000.0F);
        CAPTURE(distanceMetres);
        constexpr float32 FAR_PLANE_METRES = 10000;
        camera.CameraPosition.Z = distanceMetres + fixture.Positions[0].Z;
        camera.WorldToClip.Columns[2].Z = -1 / FAR_PLANE_METRES;
        camera.WorldToClip.Columns[3].Z = camera.CameraPosition.Z / FAR_PLANE_METRES;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        const StaticArray<uint8, PIXEL_BYTES> farPixels = fixture.Pixels;
        for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
        {
            constexpr usize STEPS = 1024;
            constexpr float64 GROUND = 6360;
            const float64 stepKilometres = static_cast<float64>(distanceMetres) / (1000 * STEPS);
            float64 depth = 0;
            for (usize sample = 0; sample < STEPS; ++sample)
            {
                const float64 distance = (static_cast<float64>(sample) + 0.5) * stepKilometres;
                constexpr float64 RADIUS = GROUND + static_cast<float64>(CAMERA_HEIGHT_METRES) / 1000;
                const float64 height = std::sqrt(RADIUS * RADIUS + distance * distance) - GROUND;
                depth += ComputeEarthExtinction(height, channel) * stepKilometres;
            }
            CHECK(farPixels[covered + channel] < nearPixels[covered + channel]);
            CHECK(math::Abs(farPixels[covered + channel] - nearPixels[covered + channel] * std::exp(-depth)) <= 1.5);
        }

        camera.Atmosphere.SolarIlluminance = {SKY_ILLUMINANCE, SKY_ILLUMINANCE, SKY_ILLUMINANCE};
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        CHECK(fixture.Pixels[covered + 2] > farPixels[covered + 2]);

        // A second directional light comes before the Sun in the packed list.
        // Linking the Sun attenuates only its contribution and leaves the disk-free sky unchanged.
        constexpr usize LIGHT_COUNT = 2;
        constexpr float32 SOLAR_COSINE = 0.1F;
        constexpr float32 DIRECT_ILLUMINANCE = 0.4F;
        const math::Vector3 sunWorld{0, SOLAR_COSINE, std::sqrt(1 - SOLAR_COSINE * SOLAR_COSINE)};
        StaticArray<renderer::DirectLight, LIGHT_COUNT> lights{};
        lights[0].SourceId = 1;
        lights[0].Color = {0, 1, 0};
        lights[0].Intensity = DIRECT_ILLUMINANCE;
        lights[1].SourceId = 2;
        lights[1].Direction = -sunWorld;
        lights[1].Color = {1, 0, 0};
        lights[1].Intensity = DIRECT_ILLUMINANCE;
        inputs.Lights = {lights.GetData(), lights.GetSize()};
        camera.Atmosphere.DirectionToSunWorld = sunWorld;
        camera.Atmosphere.SolarIlluminance = {DIRECT_ILLUMINANCE, 0, 0};
        camera.Atmosphere.SunSourceId = 0;
        material.BaseColor = {0.5F, 0.5F, 0.5F};
        material.Emission = {};
        ++contentRevision;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        const StaticArray<uint8, PIXEL_BYTES> unlinked = fixture.Pixels;
        camera.Atmosphere.SunSourceId = lights[1].SourceId;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        CHECK(fixture.Pixels[covered] < unlinked[covered]);
        CHECK(fixture.Pixels[covered + 1] == unlinked[covered + 1]);
        CHECK(fixture.Pixels[covered + 1] > 0);
        CHECK(fixture.Pixels[sky] == unlinked[sky]);
        const StaticArray<uint8, PIXEL_BYTES> atmosphericLighting = fixture.Pixels;
        inputs.Environment = {1, 1, 1};
        ++contentRevision;
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        CHECK(fixture.Pixels == atmosphericLighting);
        inputs.Lights = {};
        ++contentRevision;
    }
    camera.Atmosphere.IsEnabled = false;
    REQUIRE(update() == rhi::RasterStatus::Ready);
    ReadAtmosphereFrame(fixture);
    CHECK(fixture.Pixels[sky] == original[sky]);
    CHECK(fixture.Pixels[sky + 1] == original[sky + 1]);
    CHECK(fixture.Pixels[sky + 2] == original[sky + 2]);
}

namespace
{
// The scenes of "default deferred sky visibility hides a blocked sunset horizon from Atmosphere reflections", drawn
// with the default graph at `location`. Appends the digest of every frame it reads to inoutFrames.
void DrawSunsetReflectionScenes(const PackageLocation& location, Array<uint64>& inoutFrames)
{
    constexpr usize QUAD_VERTEX_COUNT = 4;
    constexpr usize QUAD_INDEX_COUNT = 6;
    constexpr usize SCENE_COUNT = 2;
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(PollAtmosphereGraph(
                fixture,
                fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    // A glossy wall facing the orthographic camera (+Z), whose reflections leave horizontally towards +Z, where the
    // Sun sets. A low panel 1.1 m in front of it, beyond the camera's depth range, hides the horizon up to about 24
    // degrees but leaves the dim sky above open, as an arcade's opposite wall does.
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> wallPositions{
        {{-1, -1, .5F}, {1, -1, .5F}, {1, 1, .5F}, {-1, 1, .5F}}};
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> wallNormals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> panelPositions{
        {{-3, -.5F, 1.6F}, {3, -.5F, 1.6F}, {3, .5F, 1.6F}, {-3, .5F, 1.6F}}};
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> panelNormals{{{0, 0, -1}, {0, 0, -1}, {0, 0, -1}, {0, 0, -1}}};
    const StaticArray<uint32, QUAD_INDEX_COUNT> quadIndices{{0, 1, 2, 0, 2, 3}};
    StaticArray<renderer::RenderGraphMesh, SCENE_COUNT> meshes{{fixture.Meshes[0], fixture.Meshes[0]}};
    meshes[0].Geometry = {wallPositions.GetData(), wallPositions.GetSize(), quadIndices.GetData(), QUAD_INDEX_COUNT};
    meshes[0].Geometry.Normals = wallNormals.GetData();
    meshes[1].Geometry = {panelPositions.GetData(), panelPositions.GetSize(), quadIndices.GetData(), QUAD_INDEX_COUNT};
    meshes[1].Geometry.Normals = panelNormals.GetData();
    const uint32 materialIndex = 0;
    meshes[0].MaterialBindings = {&materialIndex, 1};
    meshes[1].MaterialBindings = {&materialIndex, 1};
    StaticArray<renderer::RenderGraphItem, SCENE_COUNT> items{{fixture.Items[0], fixture.Items[0]}};
    items[1].SourceId = 2;
    items[1].MeshIndex = 1;
    renderer::SceneShaderMaterial material;
    material.BaseColor = {1, 1, 1};
    material.Metallic = 1;
    material.Roughness = .3F;
    material.ShouldRegisterRasterMeshLight = false;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.OrthographicCamera = true;
    camera.CameraPosition = {0, 0, 1};
    camera.CameraForward = {0, 0, -1};
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = true;
    constexpr float32 SKY_ILLUMINANCE = 4;
    constexpr float32 SOLAR_ELEVATION_SINE = .05F;
    camera.Atmosphere.SolarIlluminance = {SKY_ILLUMINANCE, SKY_ILLUMINANCE, SKY_ILLUMINANCE};
    camera.Atmosphere.DirectionToSunWorld = {0,
                                             SOLAR_ELEVATION_SINE,
                                             std::sqrt(1 - SOLAR_ELEVATION_SINE * SOLAR_ELEVATION_SINE)};
    camera.LightingView = renderer::DeferredLightingView::SkySpecular;
    uint64 revision = 0;
    const auto update = [&](usize itemCount) {
        renderer::RenderGraphReport report;
        ++revision;
        return PollAtmosphereGraph(fixture,
                                   fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                                        {items.GetData(), itemCount},
                                                        {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                        revision,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report,
                                                        &inputs,
                                                        revision));
    };
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    const auto readRed = [&]() {
        // The first frame draws the sky visibility maps; the second reads them.
        ReadAtmosphereFrame(fixture);
        REQUIRE(inoutFrames.TryAdd(ComputeFrameDigest(fixture.Pixels)) == true);
        ReadAtmosphereFrame(fixture);
        REQUIRE(inoutFrames.TryAdd(ComputeFrameDigest(fixture.Pixels)) == true);
        return static_cast<float32>(fixture.Pixels[center]);
    };
    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    const float32 open = readRed();
    REQUIRE(open > 32);
    REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
    const float32 blocked = readRed();
    CAPTURE(open, blocked);
    // The panel hides the bright horizon the reflection points at. Weighting the lobe's visibility by the sky's
    // brightness removes most of it (65 to 6 codes on Metal); counting the open dim sky above as much as the
    // horizon kept a quarter (65 to 16).
    constexpr float32 BLOCKED_FRACTION_LIMIT = .15F;
    CHECK(blocked < open * BLOCKED_FRACTION_LIMIT);
    // Sponza's opaque dirt decal is metal at roughness one. The broad lobe should see the same sky
    // colours as a cosine receiver, even with the dim overhead sky open and the bright horizon hidden.
    // Raise the fixture illuminance for both broad responses so their difference spans several RGBA8 codes.
    constexpr float32 BROAD_SKY_ILLUMINANCE = 64;
    camera.Atmosphere.SolarIlluminance = {BROAD_SKY_ILLUMINANCE, BROAD_SKY_ILLUMINANCE, BROAD_SKY_ILLUMINANCE};
    material.Roughness = 1;
    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    const float32 roughOpen = readRed();
    REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
    const float32 roughBlocked = readRed();

    // At normal incidence the fitted split sum for white metal is 0.45 at roughness one. Match that
    // response with a dielectric's diffuse albedo, compensating for its four percent Fresnel loss.
    constexpr float32 MATCHED_ALBEDO = .45F / .96F;
    material.Metallic = 0;
    material.BaseColor = {MATCHED_ALBEDO, MATCHED_ALBEDO, MATCHED_ALBEDO};
    camera.LightingView = renderer::DeferredLightingView::SkyDiffuse;
    REQUIRE(update(SCENE_COUNT) == rhi::RasterStatus::Ready);
    const float32 diffuseBlocked = readRed();
    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    const float32 diffuseOpen = readRed();
    CAPTURE(roughOpen, roughBlocked, diffuseOpen, diffuseBlocked);
    constexpr float32 QUANTIZATION_CODES = 2;
    CHECK(roughOpen > roughBlocked + QUANTIZATION_CODES);
    CHECK(math::Abs(roughBlocked - diffuseBlocked) <= QUANTIZATION_CODES);
    CHECK(math::Abs(roughOpen - diffuseOpen) <= QUANTIZATION_CODES);
    // The Atmosphere-lit resolve reads its sky lighting from a direction table and reduced RGBA16F target with private
    // float32 depth. The direction rows need all columns even when the view is narrower than the sky table.
    constexpr uint64 SKY_VISIBILITY_TEXEL_BYTES = 4 * sizeof(uint16) + sizeof(float32);
    constexpr uint64 DIVISOR = renderer::SKY_VISIBILITY_RESOLUTION_DIVISOR;
    const renderer::RenderGraphAllocationReport allocation = fixture.Graph.GetAllocationReport();
    CHECK(allocation.DeferredSkyVisibilityAllocations == 2);
    constexpr uint64 GRID_WIDTH = (WIDTH + DIVISOR - 1) / DIVISOR;
    constexpr uint64 COLUMNS =
        GRID_WIDTH < renderer::SKY_VISIBILITY_DIRECTION_COUNT ? renderer::SKY_VISIBILITY_DIRECTION_COUNT : GRID_WIDTH;
    constexpr uint64 ROWS = (HEIGHT + DIVISOR - 1) / DIVISOR + renderer::SKY_VISIBILITY_RADIANCE_ROWS;
    constexpr uint64 DIRECTION_TEXELS =
        uint64{renderer::SKY_VISIBILITY_DIRECTION_COUNT} * renderer::SKY_VISIBILITY_RADIANCE_ROWS;
    CHECK(allocation.DeferredSkyVisibilityAttachmentBytes ==
          (COLUMNS * ROWS + DIRECTION_TEXELS) * SKY_VISIBILITY_TEXEL_BYTES);
}
} // namespace

TEST_CASE("Perspective atmosphere horizon stays aligned through small pitch changes far from the origin",
          "[render-graph][atmosphere][gpu][horizon]")
{
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    camera.Atmosphere.SolarIlluminance = {1, 1, 1};
    camera.Atmosphere.ShouldLightScene = false;
    // Keep the backdrop behind the camera. Moving the anchor and eye together preserves the observer
    // and the off-axis projection, so every sky pixel must match at each pitch.
    constexpr float32 WORLD_OFFSET_METRES = 32768;
    constexpr float32 PITCH_STEP = 0.001F;
    const auto render = [&](float32 offsetMetres, float32 slope) {
        camera.Atmosphere.SurfaceAnchorWorld = {0, offsetMetres, 0};
        camera.CameraPosition = {0, offsetMetres + CLOUD_CAMERA_HEIGHT_METRES, -1};
        SetCloudCamera(camera, {0, slope, -1}, {0, 1, 0});
        return scene.Draw({});
    };
    const StaticArray<uint8, PIXEL_BYTES> level = render(0, 0);
    for (const float32 slope : {-PITCH_STEP, 0.0F, PITCH_STEP})
    {
        CAPTURE(slope);
        const StaticArray<uint8, PIXEL_BYTES> local = render(0, slope);
        if (slope != 0)
        {
            CHECK((local != level));
        }
        const StaticArray<uint8, PIXEL_BYTES> translated = render(WORLD_OFFSET_METRES, slope);
        CHECK((translated == local));
    }
}

TEST_CASE("A floor at the Atmosphere's height keeps its Sun light", "[render-graph][atmosphere][gpu][ground-height]")
{
    // Issue 4121: an Atmosphere and a plane both default to height zero. The resolve rebuilds the floor's height from
    // depth, so rounding puts its pixels on either side of the ground, where a strict sign test cut the Sun raggedly.
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(PollAtmosphereGraph(
                fixture,
                fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    constexpr usize QUAD_VERTEX_COUNT = 4;
    constexpr usize QUAD_INDEX_COUNT = 6;
    constexpr float32 HALF_EXTENT_METRES = 40;
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> positions{{{-HALF_EXTENT_METRES, 0, HALF_EXTENT_METRES},
                                                                   {HALF_EXTENT_METRES, 0, HALF_EXTENT_METRES},
                                                                   {HALF_EXTENT_METRES, 0, -HALF_EXTENT_METRES},
                                                                   {-HALF_EXTENT_METRES, 0, -HALF_EXTENT_METRES}}};
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> normals{{{0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}}};
    const StaticArray<uint32, QUAD_INDEX_COUNT> indices{{0, 1, 2, 0, 2, 3}};
    fixture.Meshes[0].Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {0.5F, 0.5F, 0.5F};
    material.ShouldRegisterRasterMeshLight = false;
    constexpr float32 SOLAR_ILLUMINANCE = 3;
    constexpr float32 SOLAR_SINE = 0.8F;
    const math::Vector3 sunWorld{std::sqrt(1 - SOLAR_SINE * SOLAR_SINE), SOLAR_SINE, 0};
    renderer::DirectLight sun;
    sun.SourceId = 1;
    sun.Direction = -sunWorld;
    sun.Color = {1, 1, 1};
    sun.Intensity = SOLAR_ILLUMINANCE;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    inputs.Lights = {&sun, 1};

    // First-person eyes with the player's near and far planes. How the rebuilt heights round depends on the pose, so
    // several are drawn: a strict sign test darkened 20% to 98% of the floor in each of them on Apple M5.
    struct FloorView final
    {
        math::Vector3 EyeWorld;
        math::Vector3 ForwardWorld;
    };
    constexpr usize VIEW_COUNT = 4;
    const StaticArray<FloorView, VIEW_COUNT> views{{{{0, 1.6F, 0}, {0.3F, 0, -1}},
                                                    {{0, 1.65F, 0}, {0.3F, -0.5F, -1}},
                                                    {{0.37F, 1.6F, 0.185F}, {0, -1.2F, -1}},
                                                    {{3.7F, 1.8F, 1.85F}, {0.3F, -0.5F, -1}}}};
    constexpr float32 FIELD_OF_VIEW_RADIANS = 1;
    constexpr float32 NEAR_METRES = 0.05F;
    constexpr float32 FAR_METRES = 10000;
    math::Matrix4 viewToClip;
    REQUIRE(math::TryPerspectiveReverseZ(FIELD_OF_VIEW_RADIANS,
                                         static_cast<float32>(WIDTH) / HEIGHT,
                                         NEAR_METRES,
                                         FAR_METRES,
                                         viewToClip) == math::MathStatus::Success);
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.OrthographicCamera = false;
    camera.Depth = renderer::DepthConvention::ReverseZ;
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = true;
    camera.Atmosphere.DirectionToSunWorld = sunWorld;
    camera.Atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    uint64 revision = 0;
    const auto draw = [&](float32 groundHeightMetres, float32 sunIntensity) {
        camera.Atmosphere.SurfaceAnchorWorld = {0, groundHeightMetres, 0};
        camera.Atmosphere.SunSourceId = sunIntensity > 0 ? sun.SourceId : 0;
        sun.Intensity = sunIntensity;
        renderer::RenderGraphReport report;
        ++revision;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                         {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                         {&camera, 1},
                                                         revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs,
                                                         revision)) == rhi::RasterStatus::Ready);
        // The first frame draws the sky visibility maps; the second reads them.
        ReadAtmosphereFrame(fixture);
        ReadAtmosphereFrame(fixture);
        Array<uint8> pixels;
        REQUIRE(pixels.TryAddRange({fixture.Pixels.GetData(), fixture.Pixels.GetSize()}) == true);
        return pixels;
    };
    const auto countDifferent = [](const Array<uint8>& first, const Array<uint8>& second) {
        constexpr int32 READBACK_CODES = 2;
        usize count = 0;
        for (uint32 y = 0; y < HEIGHT; ++y)
        {
            for (uint32 x = 0; x < WIDTH; ++x)
            {
                const usize pixel = GetPixel(x, y);
                const int32 difference = static_cast<int32>(first[pixel]) - static_cast<int32>(second[pixel]);
                count += difference > READBACK_CODES || difference < -READBACK_CODES ? 1 : 0;
            }
        }
        return count;
    };
    for (const FloorView& view : views)
    {
        camera.CameraPosition = view.EyeWorld;
        REQUIRE(math::TryNormalize(view.ForwardWorld, camera.CameraForward) == math::MathStatus::Success);
        math::Matrix4 worldToView;
        REQUIRE(
            math::TryLookAt(view.EyeWorld, view.EyeWorld + camera.CameraForward, math::Vector3{0, 1, 0}, worldToView) ==
            math::MathStatus::Success);
        camera.WorldToClip = viewToClip * worldToView;
        // With the ground a metre below the floor no rounding reaches it, and the air changes by less than a code.
        constexpr float32 CLEAR_OF_GROUND_METRES = 1;
        const Array<uint8> lit = draw(-CLEAR_OF_GROUND_METRES, SOLAR_ILLUMINANCE);
        const Array<uint8> ambient = draw(-CLEAR_OF_GROUND_METRES, 0);
        // The Sun reaches every floor pixel; the floor covers at least the lower third of each view.
        const usize floorPixels = countDifferent(lit, ambient);
        REQUIRE(floorPixels > static_cast<usize>(WIDTH) * HEIGHT / 3);
        CAPTURE(view.EyeWorld.X, view.EyeWorld.Y, view.ForwardWorld.Y, floorPixels);
        CHECK(countDifferent(draw(0, SOLAR_ILLUMINANCE), lit) == 0);
        // A floor within the ground tolerance below the ground counts as lying on it.
        constexpr float32 GROUND_TOLERANCE_METRES = LUDUS_ATMOSPHERE_GROUND_TOLERANCE_METRES;
        CHECK(countDifferent(draw(GROUND_TOLERANCE_METRES / 2, SOLAR_ILLUMINANCE), lit) == 0);
        // A floor clearly below the ground receives no Sun.
        static_assert(CLEAR_OF_GROUND_METRES > GROUND_TOLERANCE_METRES);
        CHECK(countDifferent(draw(CLEAR_OF_GROUND_METRES, SOLAR_ILLUMINANCE), ambient) == 0);
    }
}

TEST_CASE("Atmosphere and clouds accept a perspective-flagged view with an affine WorldToClip",
          "[render-graph][atmosphere][gpu][horizon]")
{
    // The default ViewDescription has an identity WorldToClip without OrthographicCamera. Its clip W does not
    // depend on position, so the sky rays come from the full clip-to-eye inverse (installed-SDK consumer).
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    camera.WorldToClip = math::Matrix4::Identity();
    camera.OrthographicCamera = false;
    renderer::CloudLayerDescription clouds;
    clouds.IsEnabled = true;
    scene.Prepare(clouds);
    scene.Prepare({});
}

TEST_CASE("Orbital limb single scattering matches independent Earth shell quadrature",
          "[render-graph][atmosphere][gpu][reference-compute][orbital-limb]")
{
    GraphGpuFixture fixture;
    rhi::DeviceInfo deviceInfo;
    REQUIRE(rhi::GetDeviceInfo(fixture.Device, deviceInfo) == rhi::DeviceStatus::Ready);
    INFO("Native backend " << static_cast<uint32>(deviceInfo.Startup.SelectedBackend) << ", adapter "
                           << deviceInfo.Adapter.Name.GetData());
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(PollAtmosphereGraph(
                fixture,
                fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.CameraPosition = {0, ORBIT_HEIGHT_METRES, 0};
    camera.OrthographicCamera = false;
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.Celestial.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = false;
    const renderer::SceneShaderInputs inputs;
    uint64 revision = 0;
    constexpr usize VIEW_STEPS = 1536;
    constexpr usize SUN_STEPS = 384;
    constexpr usize RGB_CHANNELS = 3;
    constexpr float64 READBACK_STEP = 1.0 / 255;
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    for (const bool isTwilight : {false, true})
    {
        const math::Vector3 sunWorld = GetOrbitalSunDirection(isTwilight);
        const math::Vector3d solarVectorWorld{static_cast<float64>(sunWorld.X),
                                              static_cast<float64>(sunWorld.Y),
                                              static_cast<float64>(sunWorld.Z)};
        const math::Vector3d sunDirectionWorld = solarVectorWorld * (1 / math::Length(solarVectorWorld));
        camera.Atmosphere.DirectionToSunWorld = sunWorld;
        for (const OrbitalProbe& probe : ORBITAL_PROBES)
        {
            const math::Vector3d rayWorld = GetOrbitalProbeDirection(probe.TangentAltitudeKilometres);
            SetOrbitalCamera(camera,
                             {0, static_cast<float32>(rayWorld.Y), static_cast<float32>(rayWorld.Z)},
                             {0, 1, 0},
                             ORBIT_VERTICAL_FOV_RADIANS,
                             true);
            const float32 illuminance = isTwilight == true ? probe.TwilightIlluminance : probe.DayIlluminance;
            camera.Atmosphere.SolarIlluminance = {illuminance, illuminance, illuminance};
            renderer::RenderGraphReport report;
            REQUIRE(PollAtmosphereGraph(fixture,
                                        fixture.Graph.Update({},
                                                             {},
                                                             {&camera, 1},
                                                             ++revision,
                                                             renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                             report,
                                                             &inputs)) == rhi::RasterStatus::Ready);
            ReadAtmosphereFrame(fixture);
            for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
            {
                const EarthSkyIntegral integral = IntegrateEarthSky(ORBIT_ALTITUDE_KILOMETRES,
                                                                    rayWorld,
                                                                    sunDirectionWorld,
                                                                    channel,
                                                                    VIEW_STEPS,
                                                                    SUN_STEPS);
                const float64 expected = integral.Radiance * static_cast<float64>(illuminance);
                const float64 actual = fixture.Pixels[pixel + channel] * READBACK_STEP;
                const float64 absoluteError = math::Abs(actual - expected);
                CAPTURE(isTwilight, probe.TangentAltitudeKilometres, channel, expected, actual, absoluteError);
                if (isTwilight == true && probe.Ray == OrbitalRay::AboveGroundTangent)
                {
                    REQUIRE(integral.ShadowSamples > 0);
                    REQUIRE(integral.ShadowSamples < VIEW_STEPS);
                }
                if (probe.Ray == OrbitalRay::Miss || (isTwilight == true && probe.Ray == OrbitalRay::GroundHit))
                {
                    REQUIRE(expected == 0);
                    INFO("Relative error undefined for zero reference radiance");
                    CHECK(actual == 0);
                }
                else
                {
                    REQUIRE(expected > 0);
                    const float64 relativeError = absoluteError / expected;
                    CAPTURE(relativeError);
                    // Unmapped linear UNORM8 export, nearest code (half a code of quantization).
                    // Allow the orbital shader's 64-step integration and transmittance LUT interpolation.
                    CHECK(expected < 1);
                    CHECK(absoluteError <= 0.5 * READBACK_STEP + 0.04 * expected);
                }
            }
        }
    }
}

TEST_CASE("Celestial boundary composes through ground and orbital atmosphere rays",
          "[render-graph][atmosphere][gpu][reference-compute]")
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
    constexpr float32 LUNAR_PEAK = 0.5F;
    constexpr float32 TEST_DISK_RADIUS = 0.15F;
    constexpr usize BLUE_CHANNEL = 2;
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.Celestial.IsEnabled = true;
    camera.Atmosphere.Celestial.LunarPeakRadiance = {LUNAR_PEAK, LUNAR_PEAK, LUNAR_PEAK};
    camera.Atmosphere.Celestial.LunarAngularRadiusRadians = TEST_DISK_RADIUS;
    const renderer::SceneShaderInputs inputs;
    uint64 revision = 0;
    const auto render = [&]() {
        renderer::RenderGraphReport report;
        INFO("view revision " << (revision + 1) << ", height " << camera.CameraPosition.Y);
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({},
                                                         {},
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs)) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
    };
    const auto pointAtMoon = [&](math::Vector3 directionWorld) {
        camera.CameraForward = directionWorld;
        camera.Atmosphere.DirectionToSunWorld = -directionWorld;
        camera.Atmosphere.Celestial.DirectionToMoonWorld = directionWorld;
    };
    const math::Matrix4 worldToOrthographicClip = camera.WorldToClip;
    camera.OrthographicCamera = true;
    pointAtMoon({0, 1, 0});
    render();
    const uint8 zenith = fixture.Pixels[center + BLUE_CHANNEL];
    CHECK(zenith > 0);
    CHECK(static_cast<float32>(zenith) / 255 < LUNAR_PEAK);

    camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    render();
    CHECK(fixture.Pixels[center + BLUE_CHANNEL] == 0);
    camera.Atmosphere.Celestial.DirectionToSunAtMoonWorld = {0, -1, 0};
    render();
    CHECK(fixture.Pixels[center + BLUE_CHANNEL] == zenith);
    camera.Atmosphere.Celestial.DirectionToSunAtMoonWorld = {};
    pointAtMoon({1, 0, 0});
    render();
    CHECK(fixture.Pixels[center + BLUE_CHANNEL] < zenith);
    pointAtMoon({0, -1, 0});
    render();
    CHECK(fixture.Pixels[center + BLUE_CHANNEL] == 0);

    camera.OrthographicCamera = false;
    constexpr float64 GROUND_KILOMETRES = EARTH_GROUND_RADIUS_KILOMETRES;
    constexpr float64 TOP_KILOMETRES = EARTH_TOP_RADIUS_KILOMETRES;
    constexpr float64 ORBIT_RADIUS_KILOMETRES = GROUND_KILOMETRES + static_cast<float64>(ORBIT_HEIGHT_METRES) / 1000;
    camera.CameraPosition = {0, ORBIT_HEIGHT_METRES, 0};
    const auto makeOrbitRay = [&](float64 impactKilometres, float32 fieldOfView) {
        const math::Vector3 directionWorld{
            static_cast<float32>(impactKilometres / ORBIT_RADIUS_KILOMETRES),
            -static_cast<float32>(std::sqrt(1 - impactKilometres * impactKilometres /
                                                    (ORBIT_RADIUS_KILOMETRES * ORBIT_RADIUS_KILOMETRES))),
            0};
        SetOrbitalCamera(camera, directionWorld, {0, 0, 1}, fieldOfView);
        pointAtMoon(directionWorld);
    };
    constexpr float32 ORACLE_FIELD_OF_VIEW = 0.01F;
    makeOrbitRay(TOP_KILOMETRES + 20, ORACLE_FIELD_OF_VIEW);
    render();
    CHECK(math::Abs(static_cast<float64>(fixture.Pixels[center + BLUE_CHANNEL]) / 255 -
                    static_cast<float64>(LUNAR_PEAK)) <= 1.0 / 255);
    constexpr float64 LIMB_IMPACT_KILOMETRES = GROUND_KILOMETRES + 15;
    makeOrbitRay(LIMB_IMPACT_KILOMETRES, ORACLE_FIELD_OF_VIEW);
    render();
    constexpr usize STEPS = 2048;
    const float64 halfDistance =
        std::sqrt(TOP_KILOMETRES * TOP_KILOMETRES - LIMB_IMPACT_KILOMETRES * LIMB_IMPACT_KILOMETRES);
    const float64 step = 2 * halfDistance / STEPS;
    float64 depth = 0;
    for (usize i = 0; i < STEPS; ++i)
    {
        const float64 distance = (static_cast<float64>(i) + 0.5) * step - halfDistance;
        const float64 altitude =
            std::sqrt(LIMB_IMPACT_KILOMETRES * LIMB_IMPACT_KILOMETRES + distance * distance) - GROUND_KILOMETRES;
        depth += ComputeEarthExtinction(altitude, BLUE_CHANNEL) * step;
    }
    const float64 expected = static_cast<float64>(LUNAR_PEAK) * std::exp(-depth);
    const float64 observed = static_cast<float64>(fixture.Pixels[center + BLUE_CHANNEL]) / 255;
    CHECK(observed > 0);
    CHECK(math::Abs(observed - expected) <= 2.0 / 255 + 0.10 * expected);
    camera.Atmosphere.Celestial.LunarAngularRadiusRadians = 0;
    camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    camera.Atmosphere.SolarIlluminance = {1, 1, 1};
    render();
    CHECK(fixture.Pixels[center + BLUE_CHANNEL] > 0);

    camera.Atmosphere.SolarIlluminance = {};
    camera.Atmosphere.Celestial.LunarAngularRadiusRadians = TEST_DISK_RADIUS;
    makeOrbitRay(GROUND_KILOMETRES - 20, ORACLE_FIELD_OF_VIEW);
    render();
    CHECK(fixture.Pixels[center + BLUE_CHANNEL] == 0);

    camera.Atmosphere.Celestial.LunarAngularRadiusRadians = 0;
    makeOrbitRay(TOP_KILOMETRES + 100, 0.5F);
    render();
    const StaticArray<uint8, PIXEL_BYTES> starless = fixture.Pixels;
    camera.Atmosphere.Celestial.StarRadiance = 1;
    render();
    const StaticArray<uint8, PIXEL_BYTES> stars = fixture.Pixels;
    CHECK(stars != starless);
    render();
    CHECK(fixture.Pixels == stars);

    camera.Atmosphere.Celestial.StarRadiance = 0;
    camera.OrthographicCamera = true;
    camera.CameraPosition = {};
    camera.WorldToClip = worldToOrthographicClip;
    camera.CameraForward = {0, 1, 0};
    camera.Atmosphere.DirectionToSunWorld = {0, -1, 0};
    camera.Atmosphere.Celestial.GalacticNorthWorld = {1, 0, 0};
    camera.Atmosphere.Celestial.GalacticCenterWorld = {0, 1, 0};
    camera.Atmosphere.Celestial.MilkyWayRadiance = 0.045F;
    render();
    const uint8 milkyWay = fixture.Pixels[center + BLUE_CHANNEL];
    CHECK(milkyWay > 0);

    // Pack a planet after a disabled slot and composite it over the galactic band.
    constexpr float32 TEST_BLUE_ILLUMINANCE_LUX = 2e-7F;
    camera.Atmosphere.Celestial.Planets[1] =
    {
        .DirectionWorld = {0, 1, 0},
        .Illuminance = {0, 0, TEST_BLUE_ILLUMINANCE_LUX},
    };
    render();
    CHECK(fixture.Pixels[center + BLUE_CHANNEL] > milkyWay);

    // A new Moon masks both the planet and the Milky Way.
    camera.Atmosphere.Celestial.DirectionToMoonWorld = camera.CameraForward;
    camera.Atmosphere.DirectionToSunWorld = {1, 1, 0};
    camera.Atmosphere.Celestial.LunarAngularRadiusRadians = TEST_DISK_RADIUS;
    render();
    CHECK(fixture.Pixels[center + BLUE_CHANNEL] == 0);

    camera.Atmosphere.Celestial.LunarAngularRadiusRadians = 0;
    camera.Atmosphere.DirectionToSunWorld = {0, -1, 0};
    camera.Atmosphere.Celestial.GalacticNorthWorld = camera.CameraForward;
    camera.Atmosphere.Celestial.GalacticCenterWorld = {1, 0, 0};
    camera.Atmosphere.Celestial.Planets[1].DirectionWorld = {1, 0, 0};
    render();
    CHECK(fixture.Pixels[center + BLUE_CHANNEL] == 0);

    camera.CameraForward = {0, -1, 0};
    camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    camera.Atmosphere.Celestial.GalacticNorthWorld = {1, 0, 0};
    camera.Atmosphere.Celestial.GalacticCenterWorld = camera.CameraForward;
    camera.Atmosphere.Celestial.Planets[1].DirectionWorld = camera.CameraForward;
    render();
    CHECK(fixture.Pixels[center + BLUE_CHANNEL] == 0);
}

TEST_CASE("The resolved solar disk darkens toward its limb and preserves authored illuminance",
          "[render-graph][atmosphere][gpu][reference-compute]")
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

    constexpr float32 NEAR_METRES = 1000;
    constexpr float32 FAR_METRES = 2000000;
    constexpr float64 AVERAGE_RADIANCE = 0.4;
    constexpr float64 WIDE_ANGULAR_RADIUS = 0.5;
    const float64 radius =
        GENERATE_COPY(static_cast<float64>(renderer::AtmosphereDescription::DEFAULT_SOLAR_RADIUS_RADIANS),
                      WIDE_ANGULAR_RADIUS);
    const float64 diskSine = std::sin(radius);
    const float64 authoredIlluminance = AVERAGE_RADIANCE * math::kPi * diskSine * diskSine;
    const float32 illuminance = static_cast<float32>(authoredIlluminance);
    // Point away from the planet. Every ray sees the solar boundary in vacuum.
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.CameraPosition = {0, ORBIT_HEIGHT_METRES, 0};
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.Celestial.IsEnabled = true;
    camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    camera.Atmosphere.SolarIlluminance = {illuminance, illuminance, illuminance};
    camera.Atmosphere.SolarAngularRadiusRadians = static_cast<float32>(radius);
    camera.OrthographicCamera = false;
    const float64 halfHeight = 2 * std::tan(radius);
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    REQUIRE(math::TryLookAt(camera.CameraPosition,
                            camera.CameraPosition + math::Vector3{0, 1, 0},
                            {0, 0, 1},
                            worldToView) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(static_cast<float32>(2 * std::atan(halfHeight)),
                                         static_cast<float32>(WIDTH) / HEIGHT,
                                         NEAR_METRES,
                                         FAR_METRES,
                                         viewToClip) == math::MathStatus::Success);
    for (math::Vector4& column : viewToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    camera.WorldToClip = viewToClip * worldToView;
    const renderer::SceneShaderInputs inputs;
    renderer::RenderGraphReport report;
    REQUIRE(PollAtmosphereGraph(fixture,
                                fixture.Graph.Update({},
                                                     {},
                                                     {&camera, 1},
                                                     1,
                                                     renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                     report,
                                                     &inputs)) == rhi::RasterStatus::Ready);
    ReadAtmosphereFrame(fixture);

    constexpr usize CHANNEL_COUNT = 3;
    constexpr usize NEAR_LIMB_OFFSET_PIXELS = 13;
    constexpr float64 UNORM_SCALE = 255;
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    const usize nearLimb = GetPixel(WIDTH / 2 + NEAR_LIMB_OFFSET_PIXELS, HEIGHT / 2);
    const usize outside = GetPixel(WIDTH - 1, HEIGHT / 2);
    constexpr StaticArray<float64, CHANNEL_COUNT> LIMB_EXPONENT{{0.397, 0.503, 0.652}};
    const float64 pixelWidth = 2 * halfHeight / HEIGHT;
    const float64 limbX = (static_cast<float64>(NEAR_LIMB_OFFSET_PIXELS) + 0.5) * pixelWidth;
    const float64 limbY = 0.5 * pixelWidth;
    const float64 limbTangentSquared = limbX * limbX + limbY * limbY;
    const float64 limbSineSquared = limbTangentSquared / (1 + limbTangentSquared);
    const float64 limbMu = std::sqrt(1 - limbSineSquared / (diskSine * diskSine));
    for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
    {
        INFO("radius " << radius << " channel " << channel);
        CHECK(fixture.Pixels[center + channel] > fixture.Pixels[nearLimb + channel]);
        CHECK(fixture.Pixels[outside + channel] == 0);
        const float64 centerRadiance = fixture.Pixels[center + channel] / UNORM_SCALE;
        const float64 expectedCenter = AVERAGE_RADIANCE * (1 + 0.5 * LIMB_EXPONENT[channel]);
        CHECK(math::Abs(centerRadiance - expectedCenter) <= 1 / UNORM_SCALE);
        const float64 limbRadiance = fixture.Pixels[nearLimb + channel] / UNORM_SCALE;
        const float64 expectedLimb = expectedCenter * std::pow(limbMu, LIMB_EXPONENT[channel]);
        CHECK(math::Abs(limbRadiance - expectedLimb) <= 1 / UNORM_SCALE);

        // Integrate the readback over the projection plane. Each pixel's
        // solid angle times its cosine to the Sun gives the projected measure.
        float64 measuredIlluminance = 0;
        for (usize row = 0; row < HEIGHT; ++row)
        {
            const float64 y = (static_cast<float64>(row) + 0.5 - HEIGHT * 0.5) * pixelWidth;
            for (usize column = 0; column < WIDTH; ++column)
            {
                const float64 x = (static_cast<float64>(column) + 0.5 - WIDTH * 0.5) * pixelWidth;
                const float64 distanceSquared = 1 + x * x + y * y;
                const float64 radiance = fixture.Pixels[GetPixel(column, row) + channel] / UNORM_SCALE;
                measuredIlluminance += radiance * pixelWidth * pixelWidth / (distanceSquared * distanceSquared);
            }
        }
        // Allow discretization at the filtered limb and RGBA8 rounding.
        constexpr float64 ILLUMINANCE_RELATIVE_TOLERANCE = 0.025;
        CHECK(math::Abs(measuredIlluminance / authoredIlluminance - 1) <= ILLUMINANCE_RELATIVE_TOLERANCE);
    }
}

TEST_CASE("Cloud layer composes analytic transmittance, single scattering and its two-stream field with the clear sky",
          "[render-graph][atmosphere][cloud-layer][gpu][reference-compute]")
{
    GraphGpuFixture fixture;
    rhi::DeviceInfo deviceInfo;
    REQUIRE(rhi::GetDeviceInfo(fixture.Device, deviceInfo) == rhi::DeviceStatus::Ready);
    INFO("Native backend " << static_cast<uint32>(deviceInfo.Startup.SelectedBackend) << ", adapter "
                           << deviceInfo.Adapter.Name.GetData());
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(PollAtmosphereGraph(
                fixture,
                fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    struct CloudProbe final
    {
        const char* Name;
        math::Vector3 EyeWorld;
        math::Vector3 TargetWorld;
        float32 ExtinctionPerMetre;
    };
    constexpr float32 CLOUD_MIDDLE_METRES = CLOUD_BASE_METRES + CLOUD_THICKNESS_METRES / 2;
    constexpr float32 NEAR_HORIZON_METRES = 30000;
    constexpr float32 FAR_HORIZON_METRES = 60000;
    constexpr StaticArray<CloudProbe, 4> PROBES{{
        {"zenith", {0, CLOUD_CAMERA_HEIGHT_METRES, 0}, {0, CLOUD_MIDDLE_METRES, 0}, 0.001F},
        {"oblique", {0, CLOUD_CAMERA_HEIGHT_METRES, 0}, {0, CLOUD_MIDDLE_METRES, -CLOUD_MIDDLE_METRES}, 0.001F},
        {"horizon at 30 km",
         {0, CLOUD_CAMERA_HEIGHT_METRES, CLOUD_HALF_SIZE_METRES + NEAR_HORIZON_METRES},
         {0, CLOUD_MIDDLE_METRES, 0},
         0.0002F},
        {"horizon at 60 km",
         {0, CLOUD_CAMERA_HEIGHT_METRES, CLOUD_HALF_SIZE_METRES + FAR_HORIZON_METRES},
         {0, CLOUD_MIDDLE_METRES, 0},
         0.0002F},
    }};
    constexpr float32 DAY_SUN_COMPONENT = 0.70710678F;
    constexpr float32 SUNSET_ELEVATION_SINE = 0.1F;
    const StaticArray<math::Vector3, 2> suns{
        {{DAY_SUN_COMPONENT, DAY_SUN_COMPONENT, 0},
         {std::sqrt(1 - SUNSET_ELEVATION_SINE * SUNSET_ELEVATION_SINE), SUNSET_ELEVATION_SINE, 0}}};
    // The sunset Sun is brighter so that its dim, reddened probes stay well above the readback's quantization.
    constexpr StaticArray<float32, 2> SOLAR_ILLUMINANCE{{8, 24}};
    constexpr usize RGB_CHANNELS = 3;
    constexpr float64 READBACK_STEP = 1.0 / 255;
    constexpr usize AIR_STEPS = 2048;
    constexpr usize AIR_SOLAR_STEPS = 256;
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = false;
    const renderer::SceneShaderInputs inputs;
    uint64 revision = 0;
    const auto update = [&]() {
        renderer::RenderGraphReport report;
        return PollAtmosphereGraph(fixture,
                                   fixture.Graph.Update({},
                                                        {},
                                                        {&camera, 1},
                                                        ++revision,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report,
                                                        &inputs));
    };
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    for (const CloudProbe& probe : PROBES)
    {
        for (usize sunIndex = 0; sunIndex < suns.GetSize(); ++sunIndex)
        {
            const math::Vector3 sunWorld = suns[sunIndex];
            camera.CameraPosition = probe.EyeWorld;
            math::Vector3 directionWorld;
            REQUIRE(math::TryNormalize(probe.TargetWorld - probe.EyeWorld, directionWorld) ==
                    math::MathStatus::Success);
            SetCloudCamera(camera,
                           directionWorld,
                           math::Abs(directionWorld.Y) > 0.9F ? math::Vector3{0, 0, -1} : math::Vector3{0, 1, 0});
            const float32 solarIlluminance = SOLAR_ILLUMINANCE[sunIndex];
            camera.Atmosphere.DirectionToSunWorld = sunWorld;
            camera.Atmosphere.SolarIlluminance = {solarIlluminance, solarIlluminance, solarIlluminance};
            camera.Atmosphere.Clouds = {};
            REQUIRE(update() == rhi::RasterStatus::Ready);
            ReadAtmosphereFrame(fixture);
            const StaticArray<uint8, PIXEL_BYTES> clear = fixture.Pixels;

            // An empty layer reproduces the clear sky exactly.
            camera.Atmosphere.Clouds = MakeCloudLayer(probe.ExtinctionPerMetre);
            camera.Atmosphere.Clouds.Density = 0;
            REQUIRE(update() == rhi::RasterStatus::Ready);
            ReadAtmosphereFrame(fixture);
            CHECK(fixture.Pixels == clear);

            for (const float32 albedo : {0.0F, 0.99F})
            {
                camera.Atmosphere.Clouds = MakeCloudLayer(probe.ExtinctionPerMetre);
                camera.Atmosphere.Clouds.SingleScatteringAlbedo = albedo;
                REQUIRE(update() == rhi::RasterStatus::Ready);
                ReadAtmosphereFrame(fixture);
                const math::Vector3d eyeWorld = ToDouble(probe.EyeWorld);
                const math::Vector3d rayWorld = ToDouble(directionWorld) * (1 / math::Length(ToDouble(directionWorld)));
                const math::Vector3d sunDirectionWorld = ToDouble(sunWorld) * (1 / math::Length(ToDouble(sunWorld)));
                const math::Vector3d eyeKilometres{eyeWorld.X / CLOUD_METRES_PER_KILOMETRE,
                                                   EARTH_GROUND_RADIUS_KILOMETRES +
                                                       eyeWorld.Y / CLOUD_METRES_PER_KILOMETRE,
                                                   eyeWorld.Z / CLOUD_METRES_PER_KILOMETRE};
                for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
                {
                    const CloudReference cloud = IntegrateCloudReference(camera.Atmosphere.Clouds,
                                                                         eyeWorld,
                                                                         rayWorld,
                                                                         sunDirectionWorld,
                                                                         channel);
                    REQUIRE(cloud.IsHit == true);
                    const EarthSkyIntegral air =
                        IntegrateEarthSkySegment(eyeKilometres,
                                                 rayWorld,
                                                 sunDirectionWorld,
                                                 channel,
                                                 cloud.EntryMetres / CLOUD_METRES_PER_KILOMETRE,
                                                 AIR_STEPS,
                                                 AIR_SOLAR_STEPS);
                    const float64 illuminance = static_cast<float64>(solarIlluminance);
                    const float64 clearRadiance = clear[pixel + channel] * READBACK_STEP;
                    const float64 airRadiance = illuminance * air.Radiance;
                    const float64 cloudRadiance = illuminance * cloud.Radiance;
                    const float64 expected = airRadiance + air.Transmittance * cloudRadiance +
                                             cloud.Transmittance * math::Max(clearRadiance - airRadiance, 0.0);
                    const float64 actual = fixture.Pixels[pixel + channel] * READBACK_STEP;
                    const float64 absoluteError = math::Abs(actual - expected);
                    CAPTURE(probe.Name,
                            sunIndex,
                            albedo,
                            channel,
                            clearRadiance,
                            airRadiance,
                            air.Transmittance,
                            cloudRadiance,
                            cloud.Transmittance,
                            expected,
                            actual,
                            absoluteError);
                    REQUIRE(expected < 1);
                    // Half a code of rounding in each of the two readbacks, plus the shader's 32 view steps, the
                    // transmittance table's interpolation and its 16-step air segment in front of the layer.
                    CHECK(absoluteError <= READBACK_STEP + 0.03 * expected);
                }
            }
        }
    }
    // Invalid layer fields reject the update and keep the drawable scene.
    const uint64 drawableRevision = fixture.Graph.GetDrawableSceneRevision();
    camera.Atmosphere.Clouds.ThicknessMetres = 0;
    CHECK(update() == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == drawableRevision);
    camera.Atmosphere.Clouds = MakeCloudLayer(1);
    camera.Atmosphere.Clouds.PhaseAsymmetry = 1;
    CHECK(update() == rhi::RasterStatus::InvalidDescription);
    camera.Atmosphere.Clouds = MakeCloudLayer(1);
    camera.Atmosphere.Clouds.AxisXWorld = {0, 1, 0};
    CHECK(update() == rhi::RasterStatus::InvalidDescription);
}

TEST_CASE("Cloud layer attenuates opaque surfaces from its entry to their depth",
          "[render-graph][atmosphere][cloud-layer][gpu][reference-compute]")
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
    // A large emissive triangle facing the camera; without sunlight the air and the cloud only attenuate it.
    constexpr float32 TRIANGLE_HALF_SIZE_METRES = 50;
    fixture.Positions = {{{-TRIANGLE_HALF_SIZE_METRES, -TRIANGLE_HALF_SIZE_METRES, 0},
                          {TRIANGLE_HALF_SIZE_METRES, -TRIANGLE_HALF_SIZE_METRES, 0},
                          {0, TRIANGLE_HALF_SIZE_METRES, 0}}};
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {};
    material.Emission = {0.5F, 0.25F, 0.75F};
    material.ShouldRegisterRasterMeshLight = false;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    // Inside the layer's height range, 500 m outside its +Z side, looking at it.
    constexpr float32 EYE_HEIGHT_METRES = CLOUD_BASE_METRES + CLOUD_THICKNESS_METRES / 2;
    constexpr float32 OUTSIDE_METRES = 500;
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.CameraPosition = {0, EYE_HEIGHT_METRES, CLOUD_HALF_SIZE_METRES + OUTSIDE_METRES};
    SetCloudCamera(camera, {0, 0, -1}, {0, 1, 0});
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = true;
    camera.Atmosphere.SolarIlluminance = {};
    camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    uint64 revision = 0;
    uint64 contentRevision = 1;
    const auto update = [&]() {
        renderer::RenderGraphReport report;
        return PollAtmosphereGraph(fixture,
                                   fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                        {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                        {&camera, 1},
                                                        ++revision,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report,
                                                        &inputs,
                                                        contentRevision));
    };
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    constexpr usize RGB_CHANNELS = 3;
    // Half the light survives 500 m of cloud.
    constexpr float64 INSIDE_METRES = 500;
    const float32 extinction = static_cast<float32>(std::log(2.0) / INSIDE_METRES);
    constexpr float32 NEAR_SURFACE_METRES = 300;
    constexpr float32 INSIDE_SURFACE_METRES = OUTSIDE_METRES + static_cast<float32>(INSIDE_METRES);
    for (const float32 surfaceDistance : {NEAR_SURFACE_METRES, INSIDE_SURFACE_METRES})
    {
        fixture.Items[0].MeshToWorld.Translation = {0, EYE_HEIGHT_METRES, camera.CameraPosition.Z - surfaceDistance};
        ++contentRevision;
        camera.Atmosphere.Clouds = {};
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        const StaticArray<uint8, PIXEL_BYTES> clear = fixture.Pixels;
        REQUIRE(clear[pixel] > 0);
        camera.Atmosphere.Clouds = MakeCloudLayer(extinction);
        REQUIRE(update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        const float64 cloudTransmittance =
            surfaceDistance > OUTSIDE_METRES
                ? std::exp(-static_cast<float64>(extinction) * static_cast<float64>(surfaceDistance - OUTSIDE_METRES))
                : 1;
        for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
        {
            CAPTURE(surfaceDistance, channel, clear[pixel + channel], fixture.Pixels[pixel + channel]);
            if (cloudTransmittance == 1)
            {
                CHECK(fixture.Pixels[pixel + channel] == clear[pixel + channel]);
            }
            else
            {
                // One code: rounding of the two readbacks.
                CHECK(math::Abs(static_cast<float64>(fixture.Pixels[pixel + channel]) -
                                static_cast<float64>(clear[pixel + channel]) * cloudTransmittance) <= 1);
            }
        }
    }
}

namespace
{
// Two-region fixtures (CloudLayerTestField), the nonuniform-transmittance and two-region order controls of #1319.
// Thanks to William Dungan Jr., A Terrain and Cloud Computer Image Generation Model, SIGGRAPH '79, pp. 143-150,
// "Atmospheric Attenuation", for attenuation as the exponential of the summed optical depth along the eye ray
// (https://www.academia.edu/94793484/A_terrain_and_cloud_computer_image_generation_model), and to Robert A. Drebin,
// Loren Carpenter and Pat Hanrahan, Volume Rendering, SIGGRAPH '88, pp. 65-74, for front-to-back compositing of
// colored, absorbing material along the eye ray (https://www.cs.ucdavis.edu/~ma/ECS276/readings/papers/p65-drebin.pdf).
// The fixtures check the order-dependent consequence of that compositing in Ludus's layer.
/// Premultiplied source radiance and transmittance of a view segment through the layer.
struct CloudRegionsReference final
{
    float64 Radiance = 0;
    float64 Transmittance = 1;
    float64 EntryMetres = 0;
    bool IsHit = false;
};

/// Independent binary64 integral of a CloudLayerTestField along a view ray clipped at maximumMetres, without
/// sunlight: a dense midpoint rule of extinction * source * transmittance and of the optical depth. It does not
/// split steps at the regions' plane, so it checks the shader's exact split rule rather than repeating it.
CloudRegionsReference IntegrateCloudRegionsReference(const renderer::CloudLayerDescription& clouds,
                                                     usize channel,
                                                     math::Vector3d eyeWorld,
                                                     math::Vector3d directionWorld,
                                                     float64 maximumMetres)
{
    constexpr usize VIEW_STEPS = 65536;
    const float64 halfX = static_cast<float64>(clouds.SizeXMetres) * 0.5;
    const float64 halfZ = static_cast<float64>(clouds.SizeZMetres) * 0.5;
    const float64 base = static_cast<float64>(clouds.BaseHeightMetres);
    const math::Vector3d minimumWorld{-halfX, base, -halfZ};
    const math::Vector3d maximumWorld{halfX, base + static_cast<float64>(clouds.ThicknessMetres), halfZ};
    CloudRegionsReference result;
    CloudInterval view;
    if (ClipCloudReference(eyeWorld, directionWorld, minimumWorld, maximumWorld, maximumMetres, view) == false)
    {
        return result;
    }
    const renderer::CloudLayerTestField& field = clouds.TestField;
    const math::Vector3d normal =
        ToDouble(field.SplitNormalLocal) * (1 / math::Length(ToDouble(field.SplitNormalLocal)));
    const float64 density = static_cast<float64>(clouds.Density);
    const float64 step = (view.Far - view.Near) / static_cast<float64>(VIEW_STEPS);
    float64 opticalDepth = 0;
    for (usize sample = 0; sample < VIEW_STEPS; ++sample)
    {
        const float64 distance = view.Near + (static_cast<float64>(sample) + 0.5) * step;
        const math::Vector3d pointWorld = eyeWorld + directionWorld * distance;
        const bool isNegative = math::Dot(pointWorld, normal) < static_cast<float64>(field.SplitOffsetMetres);
        const renderer::CloudLayerTestRegion& region = field.Regions[isNegative == true ? 0 : 1];
        const float64 extinction = density * static_cast<float64>(region.ExtinctionPerMetre);
        const float64 middleDepth = opticalDepth + extinction * step * 0.5;
        result.Radiance += extinction * GetCloudChannel(region.SourceRadiance, channel) * std::exp(-middleDepth) * step;
        opticalDepth += extinction * step;
    }
    result.Transmittance = std::exp(-opticalDepth);
    result.EntryMetres = view.Near;
    result.IsHit = true;
    return result;
}

} // namespace

TEST_CASE("Cloud layer transmittance through two extinction regions is exp(-s1 d1 - s2 d2) at opaque depths",
          "[render-graph][atmosphere][cloud-layer][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    camera.CameraPosition = {0,
                             CLOUD_REGION_EYE_HEIGHT_METRES,
                             CLOUD_REGION_HALF_DEPTH_METRES + CLOUD_REGION_GAP_METRES};
    constexpr float32 FRONT_EXTINCTION = 0.001F;
    constexpr float32 BACK_EXTINCTION = 0.0025F;
    const renderer::CloudLayerDescription clouds =
        MakeCloudRegions({ .FrontPerMetre = FRONT_EXTINCTION, .BackPerMetre = BACK_EXTINCTION });
    renderer::CloudLayerDescription empty = clouds;
    empty.Density = 0;
    constexpr float32 BACKDROP_EMISSION = 0.95F;
    // Head-on, and 36.87 degrees off it in the XZ plane, which lengthens every path by 1.25.
    constexpr float32 OBLIQUE_SINE = 0.6F;
    constexpr float32 OBLIQUE_COSINE = 0.8F;
    struct CloudView final
    {
        const char* Name;
        math::Vector3 DirectionWorld;
    };
    const StaticArray<CloudView, 2> views{{{"head-on", {0, 0, -1}}, {"oblique", {OBLIQUE_SINE, 0, -OBLIQUE_COSINE}}}};
    // Backdrop depths along the view's Z, from the camera: in front of the layer, inside the front region, inside the
    // back region, and behind both.
    constexpr float32 REGION_METRES = CLOUD_REGION_HALF_DEPTH_METRES;
    constexpr float32 INSIDE_METRES = REGION_METRES / 2;
    constexpr StaticArray<float32, 4> DEPTHS_Z{{CLOUD_REGION_GAP_METRES - INSIDE_METRES,
                                                CLOUD_REGION_GAP_METRES + INSIDE_METRES,
                                                CLOUD_REGION_GAP_METRES + REGION_METRES + INSIDE_METRES,
                                                CLOUD_REGION_GAP_METRES + 2 * REGION_METRES + INSIDE_METRES}};
    constexpr usize RGB_CHANNELS = 3;
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    float64 worstError = 0;
    for (const CloudView& view : views)
    {
        SetCloudCamera(camera, view.DirectionWorld, {0, 1, 0});
        const float64 zCosine = -static_cast<float64>(view.DirectionWorld.Z);
        for (const float32 depthZ : DEPTHS_Z)
        {
            const float32 distance = depthZ / static_cast<float32>(zCosine);
            scene.SetBackdrop(view.DirectionWorld, distance, {BACKDROP_EMISSION, BACKDROP_EMISSION, BACKDROP_EMISSION});
            const StaticArray<uint8, PIXEL_BYTES> clear = scene.Draw({});
            REQUIRE(clear[pixel] > 0);
            // An empty layer with the test field reproduces the clear frame exactly at every depth.
            CHECK(scene.Draw(empty) == clear);
            const StaticArray<uint8, PIXEL_BYTES>& clouded = scene.Draw(clouds);
            // Path lengths in each region along Z, clipped to the backdrop, then along the ray.
            const float64 frontZ = math::Clamp(static_cast<float64>(depthZ - CLOUD_REGION_GAP_METRES),
                                               0.0,
                                               static_cast<float64>(REGION_METRES));
            const float64 backZ = math::Clamp(static_cast<float64>(depthZ - CLOUD_REGION_GAP_METRES - REGION_METRES),
                                              0.0,
                                              static_cast<float64>(REGION_METRES));
            const float64 expected = std::exp(-static_cast<float64>(FRONT_EXTINCTION) * frontZ / zCosine -
                                              static_cast<float64>(BACK_EXTINCTION) * backZ / zCosine);
            const CloudRegionsReference reference = IntegrateCloudRegionsReference(
                clouds,
                0,
                ToDouble(camera.CameraPosition),
                ToDouble(view.DirectionWorld) * (1 / math::Length(ToDouble(view.DirectionWorld))),
                static_cast<float64>(distance));
            // The reference's midpoint rule misplaces at most half a step of optical depth where the ray crosses
            // the plane: |s1 - s2| * step / 2, about 1e-5 with 65536 steps.
            CHECK(math::Abs(reference.Transmittance - expected) <= 1e-5);
            for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
            {
                const float64 clearCode = clear[pixel + channel];
                const float64 observed = static_cast<float64>(clouded[pixel + channel]) / clearCode;
                const float64 codeError =
                    math::Abs(static_cast<float64>(clouded[pixel + channel]) - clearCode * expected);
                worstError = math::Max(worstError, codeError);
                CAPTURE(view.Name, depthZ, distance, channel, clearCode, frontZ, backZ, expected, observed, codeError);
                if (expected == 1)
                {
                    CHECK(clouded[pixel + channel] == clear[pixel + channel]);
                }
                else
                {
                    // One code: half a code of rounding in each of the two readbacks. The shader's step split makes
                    // the piecewise-constant transmittance exact up to float32 rounding.
                    CHECK(codeError <= 1);
                }
            }
        }
    }
    UNSCOPED_INFO("Worst two-region transmittance error in readback codes: " << worstError);
    CHECK(worstError <= 1);

    // An invalid test field rejects the update.
    renderer::CloudLayerDescription invalid = clouds;
    invalid.TestField.SplitNormalLocal = {};
    camera.Atmosphere.Clouds = invalid;
    renderer::RenderGraphReport report;
    CHECK(PollAtmosphereGraph(
              scene.Fixture,
              scene.Fixture.Graph.Update({scene.Fixture.Meshes.GetData(), scene.Fixture.Meshes.GetSize()},
                                         {scene.Fixture.Items.GetData(), scene.Fixture.Items.GetSize()},
                                         {&camera, 1},
                                         ++scene.Revision,
                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                         report,
                                         &scene.Inputs,
                                         scene.ContentRevision)) == rhi::RasterStatus::InvalidDescription);
}

TEST_CASE("Cloud layer composes two emitting regions front to back and keeps their total transmittance",
          "[render-graph][atmosphere][cloud-layer][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    camera.CameraPosition = {0,
                             CLOUD_REGION_EYE_HEIGHT_METRES,
                             CLOUD_REGION_HALF_DEPTH_METRES + CLOUD_REGION_GAP_METRES};
    const math::Vector3 directionWorld{0, 0, -1};
    SetCloudCamera(camera, directionWorld, {0, 1, 0});
    // Region A is dense and red, region B thin and blue; both regions are equally deep along the ray, so swapping
    // their coefficients reverses their order on the same ray.
    constexpr float32 A_EXTINCTION = 0.002F;
    constexpr float32 B_EXTINCTION = 0.0005F;
    const math::Vector3 sourceA{0.8F, 0.2F, 0.1F};
    const math::Vector3 sourceB{0.1F, 0.3F, 0.9F};
    constexpr float32 BACKDROP_EMISSION = 0.5F;
    const math::Vector3 backdrop{BACKDROP_EMISSION, BACKDROP_EMISSION, BACKDROP_EMISSION};
    // 300 m behind the layer's far face.
    constexpr float32 BEHIND_METRES = CLOUD_REGION_GAP_METRES + 3 * CLOUD_REGION_HALF_DEPTH_METRES + 300;
    const math::Vector3d eyeWorld = ToDouble(camera.CameraPosition);
    const math::Vector3d rayWorld = ToDouble(directionWorld);
    constexpr usize RGB_CHANNELS = 3;
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    constexpr float64 READBACK_STEP = 1.0 / 255;

    const auto makeOrder = [&](bool isAFront, bool hasSources) {
        renderer::CloudLayerDescription clouds =
            isAFront == true ? MakeCloudRegions({ .FrontPerMetre = A_EXTINCTION, .BackPerMetre = B_EXTINCTION })
                             : MakeCloudRegions({ .FrontPerMetre = B_EXTINCTION, .BackPerMetre = A_EXTINCTION });
        if (hasSources == true)
        {
            clouds.TestField.Regions[CLOUD_FRONT_REGION].SourceRadiance = isAFront == true ? sourceA : sourceB;
            clouds.TestField.Regions[CLOUD_BACK_REGION].SourceRadiance = isAFront == true ? sourceB : sourceA;
        }
        return clouds;
    };
    // The isolated region: the other region's extinction and source are removed.
    const auto isolate = [](renderer::CloudLayerDescription clouds, usize region) {
        clouds.TestField.Regions[1 - region] = {};
        return clouds;
    };

    scene.SetBackdrop(directionWorld, BEHIND_METRES, backdrop);
    const StaticArray<uint8, PIXEL_BYTES> clear = scene.Draw({});
    StaticArray<StaticArray<float64, RGB_CHANNELS>, 2> transmittances{};
    StaticArray<StaticArray<float64, RGB_CHANNELS>, 2> radiances{};
    float64 worstError = 0;
    for (const bool isAFront : {true, false})
    {
        const renderer::CloudLayerDescription clouds = makeOrder(isAFront, true);
        const renderer::CloudLayerDescription absorber = makeOrder(isAFront, false);
        // Background transmittance alone: the regions without their sources in front of the emissive backdrop.
        scene.SetBackdrop(directionWorld, BEHIND_METRES, backdrop);
        const StaticArray<uint8, PIXEL_BYTES> attenuated = scene.Draw(absorber);
        // Cloud radiance alone: the regions with their sources in front of a black backdrop.
        scene.SetBackdrop(directionWorld, BEHIND_METRES, {});
        const StaticArray<uint8, PIXEL_BYTES> emitted = scene.Draw(clouds);
        // Both together.
        scene.SetBackdrop(directionWorld, BEHIND_METRES, backdrop);
        const StaticArray<uint8, PIXEL_BYTES> composed = scene.Draw(clouds);
        const usize order = isAFront == true ? 0 : 1;
        for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
        {
            const float64 maximum = static_cast<float64>(BEHIND_METRES);
            const CloudRegionsReference front = IntegrateCloudRegionsReference(isolate(clouds, CLOUD_FRONT_REGION),
                                                                               channel,
                                                                               eyeWorld,
                                                                               rayWorld,
                                                                               maximum);
            const CloudRegionsReference back = IntegrateCloudRegionsReference(isolate(clouds, CLOUD_BACK_REGION),
                                                                              channel,
                                                                              eyeWorld,
                                                                              rayWorld,
                                                                              maximum);
            const CloudRegionsReference whole =
                IntegrateCloudRegionsReference(clouds, channel, eyeWorld, rayWorld, maximum);
            REQUIRE(whole.IsHit == true);
            const float64 cloudRadiance = front.Radiance + front.Transmittance * back.Radiance;
            const float64 cloudTransmittance = front.Transmittance * back.Transmittance;
            // The independent whole-ray integral agrees with the order rule.
            // Half a reference step of optical depth at the plane, as in the transmittance case.
            CHECK(math::Abs(whole.Radiance - cloudRadiance) <= 1e-5);
            CHECK(math::Abs(whole.Transmittance - cloudTransmittance) <= 1e-5);
            const float64 airTransmittance =
                ComputeCloudAirTransmittance(camera.CameraPosition, rayWorld, whole.EntryMetres, channel);
            const float64 expectedEmitted = airTransmittance * cloudRadiance;
            const float64 clearRadiance = clear[pixel + channel] * READBACK_STEP;
            const float64 expectedAttenuated = clearRadiance * cloudTransmittance;
            const float64 expectedComposed = expectedAttenuated + expectedEmitted;
            const float64 actualEmitted = emitted[pixel + channel] * READBACK_STEP;
            const float64 actualAttenuated = attenuated[pixel + channel] * READBACK_STEP;
            const float64 actualComposed = composed[pixel + channel] * READBACK_STEP;
            const float64 emittedError = math::Abs(actualEmitted - expectedEmitted);
            const float64 attenuatedError = math::Abs(actualAttenuated - expectedAttenuated);
            const float64 composedError = math::Abs(actualComposed - expectedComposed);
            worstError = math::Max(worstError, math::Max(emittedError, math::Max(attenuatedError, composedError)));
            CAPTURE(isAFront,
                    channel,
                    front.Radiance,
                    front.Transmittance,
                    back.Radiance,
                    back.Transmittance,
                    airTransmittance,
                    clearRadiance,
                    expectedEmitted,
                    actualEmitted,
                    expectedAttenuated,
                    actualAttenuated,
                    expectedComposed,
                    actualComposed);
            REQUIRE(expectedComposed < 1);
            // Half a code of rounding in each readback compared: the cloud radiance has one, the attenuated and
            // composed backdrops also carry the clear frame's.
            CHECK(emittedError <= READBACK_STEP);
            CHECK(attenuatedError <= READBACK_STEP);
            CHECK(composedError <= 1.5 * READBACK_STEP);
            transmittances[order][channel] = actualAttenuated;
            radiances[order][channel] = actualEmitted;
        }
    }
    UNSCOPED_INFO("Worst two-region order error: " << worstError);
    // Reversing the regions changes the cloud color as predicted, red to blue, but not the background's attenuation.
    CHECK(radiances[0][0] > radiances[1][0]);
    CHECK(radiances[0][2] < radiances[1][2]);
    for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
    {
        CHECK(math::Abs(transmittances[0][channel] - transmittances[1][channel]) <= READBACK_STEP);
    }
}

TEST_CASE("Auroral curtains animate, attenuate and respect opaque depth in the deferred atmosphere",
          "[render-graph][atmosphere][aurora][gpu][reference-compute]")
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

    renderer::ViewDescription& camera = fixture.Cameras[0];
    constexpr float32 EYE_HEIGHT_METRES = 2;
    constexpr float32 LOOK_SLOPE = 0.32F;
    camera.CameraPosition = {0, EYE_HEIGHT_METRES, 0};
    math::Vector3 directionWorld;
    REQUIRE(math::TryNormalize(math::Vector3{0, LOOK_SLOPE, -1}, directionWorld) == math::MathStatus::Success);
    SetCloudCamera(camera, directionWorld, {0, 1, 0});
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = true;
    camera.Atmosphere.DirectionToSunWorld = {0, -1, 0};
    renderer::AuroraLayerDescription& aurora = camera.Atmosphere.Aurora;
    aurora.AxisXWorld = {-1, 0, 0};
    // Keep the narrower green band above quantization in the linear RGBA8 readback.
    constexpr float32 EMISSION_PER_METRE = 0.000005F;
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {};
    material.Emission = {0.25F, 0, 0};
    material.ShouldRegisterRasterMeshLight = false;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    uint64 revision = 0;
    const auto capture = [&](bool hasOpaqueSurface) {
        renderer::RenderGraphReport report;
        const BorrowedView<const renderer::RenderGraphMesh> meshes =
            hasOpaqueSurface == true ? BorrowedView<const renderer::RenderGraphMesh>{fixture.Meshes.GetData(), 1}
                                     : BorrowedView<const renderer::RenderGraphMesh>{};
        const BorrowedView<const renderer::RenderGraphItem> items =
            hasOpaqueSurface == true ? BorrowedView<const renderer::RenderGraphItem>{fixture.Items.GetData(), 1}
                                     : BorrowedView<const renderer::RenderGraphItem>{};
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update(meshes,
                                                         items,
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs)) == rhi::RasterStatus::Ready);
        REQUIRE(report.UnrenderedWorldFeatures == 0);
        ReadAtmosphereFrame(fixture);
    };

    capture(false);
    const StaticArray<uint8, PIXEL_BYTES> clear = fixture.Pixels;
    aurora.IsEnabled = true;
    aurora.EmissionPerMetre = 0;
    capture(false);
    CHECK(fixture.Pixels == clear);

    aurora.EmissionPerMetre = EMISSION_PER_METRE;
    capture(false);
    const StaticArray<uint8, PIXEL_BYTES> first = fixture.Pixels;
    const usize middle = GetPixel(WIDTH / 2, HEIGHT / 2);
    CHECK(first[middle + 1] > clear[middle + 1]);
    CHECK(first[middle + 1] > first[middle]);
    CHECK(first[middle + 1] > first[middle + 2]);

    aurora.TimeSeconds = renderer::AuroraLayerDescription::LOOP_SECONDS / 4;
    capture(false);
    CHECK(fixture.Pixels != first);
    aurora.TimeSeconds = renderer::AuroraLayerDescription::LOOP_SECONDS;
    capture(false);
    CHECK(fixture.Pixels == first);

    // A black cloud cuts the view to the aurora. It is lit by neither the Sun nor the aurora.
    camera.Atmosphere.Clouds = MakeCloudLayer(renderer::CloudLayerDescription::DEFAULT_EXTINCTION_PER_METRE);
    camera.Atmosphere.Clouds.SingleScatteringAlbedo = 0;
    capture(false);
    CHECK(fixture.Pixels[middle + 1] < first[middle + 1]);
    camera.Atmosphere.Clouds = {};

    // Opaque geometry nearby overwrites only the pixels it covers.
    constexpr float32 SURFACE_DISTANCE_METRES = 10;
    fixture.Items[0].MeshToWorld.Translation = camera.CameraPosition + directionWorld * SURFACE_DISTANCE_METRES;
    capture(true);
    const StaticArray<uint8, PIXEL_BYTES> obscured = fixture.Pixels;
    aurora.IsEnabled = false;
    capture(true);
    CHECK(obscured[middle] > 0);
    CHECK(obscured[middle + 1] == fixture.Pixels[middle + 1]);
    CHECK(obscured[middle + 1] < first[middle + 1]);

    aurora.IsEnabled = true;
    SetCloudCamera(camera, {0, -LOOK_SLOPE, -1}, {0, 1, 0});
    capture(false);
    const StaticArray<uint8, PIXEL_BYTES> ground = fixture.Pixels;
    aurora.IsEnabled = false;
    capture(false);
    CHECK(fixture.Pixels == ground);
}

namespace
{
// LUSL L5d wave 2: the atmosphere tables and display drawn by renderer_atmosphere.lusl and by its Slang original
// (shaders/renderer_atmosphere.slang).
enum class AtmosphereParityScene : uint8
{
    DaySky,       ///< Ground view across the horizon, single scattering only.
    LitDaySky,    ///< The same view with the multiple-scattering table.
    Night,        ///< Stars, the Milky Way, a planet and a lit Moon.
    Clouds,       ///< A cloud slab above the eye.
    CloudlessSky, ///< Clouds's view without the slab.
    Aurora,       ///< Auroral curtains in the night sky.
    AuroraOff,    ///< Aurora's view without the curtains, a dark night sky.
    Orbit,        ///< An orbital view of the Moon through the limb.
    Count,
};
constexpr usize ATMOSPHERE_PARITY_SCENES = static_cast<usize>(AtmosphereParityScene::Count);
constexpr uint32 ATMOSPHERE_BENCHMARK_WIDTH = 1920;
constexpr uint32 ATMOSPHERE_BENCHMARK_HEIGHT = 1080;

renderer::internal::AtmosphereTableShaders GetSlangAtmosphereShaders() noexcept
{
    return {shaders::baseline_renderer_atmosphere_transmittance::Vertex(),
            shaders::baseline_renderer_atmosphere_transmittance::Fragment(),
            shaders::baseline_renderer_atmosphere_multiple::Fragment(),
            shaders::baseline_renderer_atmosphere_sky::Fragment(),
            shaders::baseline_renderer_atmosphere_display::Fragment(),
            shaders::baseline_renderer_atmosphere_deferred::Fragment(),
            shaders::baseline_renderer_atmosphere_cloud_shadow::Fragment()};
}

// Atmosphere programs prepared while this lives draw the given shaders.
class AtmosphereShaderOverride final
{
public:
    explicit AtmosphereShaderOverride(const renderer::internal::AtmosphereTableShaders& programs) noexcept
    {
        renderer::internal::SetAtmosphereTableShadersForTesting(&programs);
    }
    ~AtmosphereShaderOverride() noexcept
    {
        Reset();
    }
    AtmosphereShaderOverride(const AtmosphereShaderOverride&) = delete;
    AtmosphereShaderOverride& operator=(const AtmosphereShaderOverride&) = delete;
    void Reset() noexcept
    {
        renderer::internal::SetAtmosphereTableShadersForTesting(nullptr);
    }
};

void SetWideCamera(renderer::ViewDescription& inoutCamera,
                   math::Vector3 directionWorld,
                   math::Vector3 upWorld,
                   uint32 width,
                   uint32 height)
{
    constexpr float32 TARGET_OFFSET_METRES = 1000;
    constexpr float32 NEAR_METRES = 1;
    constexpr float32 FAR_METRES = 200000;
    constexpr float32 FIELD_OF_VIEW_RADIANS = 1.2F;
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    REQUIRE(math::TryLookAt(inoutCamera.CameraPosition,
                            inoutCamera.CameraPosition + directionWorld * TARGET_OFFSET_METRES,
                            upWorld,
                            worldToView) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(FIELD_OF_VIEW_RADIANS,
                                         static_cast<float32>(width) / static_cast<float32>(height),
                                         NEAR_METRES,
                                         FAR_METRES,
                                         viewToClip) == math::MathStatus::Success);
    for (math::Vector4& column : viewToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    inoutCamera.OrthographicCamera = false;
    inoutCamera.Depth = renderer::DepthConvention::Conventional;
    inoutCamera.InfiniteFar = false;
    inoutCamera.CameraForward = directionWorld;
    inoutCamera.WorldToClip = viewToClip * worldToView;
}

math::Vector3 Normalize(math::Vector3 value)
{
    math::Vector3 direction;
    REQUIRE(math::TryNormalize(value, direction) == math::MathStatus::Success);
    return direction;
}

// A fresh camera of `scene`, for an export of width by height pixels.
renderer::ViewDescription MakeAtmosphereParityCamera(AtmosphereParityScene scene, uint32 width, uint32 height)
{
    constexpr float32 EYE_HEIGHT_METRES = 2;
    constexpr float32 LOOK_SLOPE = 0.32F;
    constexpr float32 LUNAR_PEAK = 0.5F;
    constexpr float32 LUNAR_RADIUS_RADIANS = 0.15F;
    constexpr float32 MILKY_WAY_RADIANCE = 0.045F;
    constexpr float32 PLANET_ILLUMINANCE_LUX = 2e-7F;
    constexpr float32 CLOUD_EXTINCTION_PER_METRE = 0.002F;
    constexpr float32 AURORA_EMISSION_PER_METRE = 0.000005F;
    constexpr float32 ORBIT_FIELD_OF_VIEW_RADIANS = 0.5F;
    constexpr float64 LIMB_IMPACT_KILOMETRES = EARTH_GROUND_RADIUS_KILOMETRES + 15;
    constexpr float64 ORBIT_RADIUS_KILOMETRES =
        EARTH_GROUND_RADIUS_KILOMETRES + static_cast<float64>(ORBIT_HEIGHT_METRES) / 1000;
    renderer::ViewDescription camera;
    renderer::AtmosphereDescription& atmosphere = camera.Atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.SolarIlluminance = {1, 1, 1};
    atmosphere.DirectionToSunWorld = Normalize({0.3F, 0.25F, -1});
    camera.CameraPosition = {0, EYE_HEIGHT_METRES, 0};
    switch (scene)
    {
        case AtmosphereParityScene::LitDaySky:
            atmosphere.ShouldLightScene = true;
            [[fallthrough]];
        case AtmosphereParityScene::DaySky:
            SetWideCamera(camera, Normalize({0, 0.05F, -1}), {0, 1, 0}, width, height);
            break;
        case AtmosphereParityScene::Night:
            SetWideCamera(camera, Normalize({0, 1, -0.3F}), {0, 0, -1}, width, height);
            atmosphere.SolarIlluminance = {};
            atmosphere.DirectionToSunWorld = Normalize({1, -0.2F, 0});
            atmosphere.Celestial.IsEnabled = true;
            atmosphere.MoonSourceId = 2;
            atmosphere.LunarIlluminance = {1, 2, 4};
            atmosphere.Celestial.StarRadiance = 1;
            atmosphere.Celestial.MilkyWayRadiance = MILKY_WAY_RADIANCE;
            atmosphere.Celestial.GalacticNorthWorld = {1, 0, 0};
            atmosphere.Celestial.GalacticCenterWorld = {0, 1, 0};
            atmosphere.Celestial.Planets[1] =
            {
                .DirectionWorld = Normalize({0.2F, 1, -0.3F}),
                .Illuminance = {0, 0, PLANET_ILLUMINANCE_LUX},
            };
            atmosphere.Celestial.DirectionToMoonWorld = Normalize({-0.3F, 1, -0.4F});
            atmosphere.Celestial.LunarPeakRadiance = {LUNAR_PEAK, LUNAR_PEAK, LUNAR_PEAK};
            atmosphere.Celestial.LunarAngularRadiusRadians = LUNAR_RADIUS_RADIANS;
            atmosphere.Celestial.DirectionToSunAtMoonWorld = Normalize({-1, 0.5F, 0});
            break;
        case AtmosphereParityScene::Clouds:
            atmosphere.Clouds = MakeCloudLayer(CLOUD_EXTINCTION_PER_METRE);
            [[fallthrough]];
        case AtmosphereParityScene::CloudlessSky:
            atmosphere.ShouldLightScene = true;
            atmosphere.DirectionToSunWorld = Normalize({0.3F, 0.8F, -0.5F});
            SetCloudCamera(camera, Normalize({0, LOOK_SLOPE, -1}), {0, 1, 0});
            break;
        case AtmosphereParityScene::Aurora:
            atmosphere.Aurora.IsEnabled = true;
            atmosphere.Aurora.AxisXWorld = {-1, 0, 0};
            atmosphere.Aurora.EmissionPerMetre = AURORA_EMISSION_PER_METRE;
            [[fallthrough]];
        case AtmosphereParityScene::AuroraOff:
            atmosphere.ShouldLightScene = true;
            atmosphere.DirectionToSunWorld = {0, -1, 0};
            SetCloudCamera(camera, Normalize({0, LOOK_SLOPE, -1}), {0, 1, 0});
            break;
        case AtmosphereParityScene::Orbit: {
            atmosphere.ShouldLightScene = true;
            camera.CameraPosition = {0, ORBIT_HEIGHT_METRES, 0};
            const math::Vector3 directionWorld{
                static_cast<float32>(LIMB_IMPACT_KILOMETRES / ORBIT_RADIUS_KILOMETRES),
                -static_cast<float32>(std::sqrt(1 - LIMB_IMPACT_KILOMETRES * LIMB_IMPACT_KILOMETRES /
                                                        (ORBIT_RADIUS_KILOMETRES * ORBIT_RADIUS_KILOMETRES))),
                0};
            SetOrbitalCamera(camera, directionWorld, {0, 0, 1}, ORBIT_FIELD_OF_VIEW_RADIANS);
            // The Moon behind the limb, lit from behind the camera, is seen through the shell's transmittance.
            atmosphere.DirectionToSunWorld = -directionWorld;
            atmosphere.Celestial.IsEnabled = true;
            atmosphere.Celestial.DirectionToMoonWorld = directionWorld;
            atmosphere.Celestial.LunarPeakRadiance = {LUNAR_PEAK, LUNAR_PEAK, LUNAR_PEAK};
            atmosphere.Celestial.LunarAngularRadiusRadians = LUNAR_RADIUS_RADIANS;
            break;
        }
        case AtmosphereParityScene::Count:
            break;
    }
    return camera;
}

using AtmosphereImages = StaticArray<StaticArray<uint8, PIXEL_BYTES>, ATMOSPHERE_PARITY_SCENES>;

// Draw every parity scene with a new default graph, whose atmosphere program uses the shaders in effect.
void RenderAtmosphereScenes(AtmosphereImages& outImages)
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
    const renderer::SceneShaderInputs inputs;
    for (usize scene = 0; scene < ATMOSPHERE_PARITY_SCENES; ++scene)
    {
        INFO("scene " << scene);
        const renderer::ViewDescription camera =
            MakeAtmosphereParityCamera(static_cast<AtmosphereParityScene>(scene), WIDTH, HEIGHT);
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({},
                                                         {},
                                                         {&camera, 1},
                                                         scene + 1,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs)) == rhi::RasterStatus::Ready);
        REQUIRE(report.UnrenderedWorldFeatures == 0);
        ReadAtmosphereFrame(fixture);
        outImages[scene] = fixture.Pixels;
    }
}

usize CountDifferingBytes(const StaticArray<uint8, PIXEL_BYTES>& left, const StaticArray<uint8, PIXEL_BYTES>& right)
{
    usize differing = 0;
    for (usize i = 0; i < PIXEL_BYTES; ++i)
    {
        differing += left[i] != right[i] ? 1 : 0;
    }
    return differing;
}

usize CountLitBytes(const StaticArray<uint8, PIXEL_BYTES>& image)
{
    usize lit = 0;
    for (usize i = 0; i < PIXEL_BYTES; ++i)
    {
        lit += (i % TEXEL_BYTES) != TEXEL_BYTES - 1 && image[i] != 0 ? 1 : 0;
    }
    return lit;
}

// One default graph at the benchmark extent, for the A/B timing of the atmosphere programs.
struct AtmosphereBenchmarkGraph final
{
    explicit AtmosphereBenchmarkGraph(rhi::DeviceHandle device)
        : Device(device), Package(LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"}))
    {
        Programs = Package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        REQUIRE(poll(Graph.Initialize(Device,
                                      Package->GetPlan(),
                                      Programs,
                                      nullptr,
                                      ATMOSPHERE_BENCHMARK_WIDTH,
                                      ATMOSPHERE_BENCHMARK_HEIGHT)) == rhi::RasterStatus::Ready);
        Camera = MakeAtmosphereParityCamera(AtmosphereParityScene::LitDaySky,
                                            ATMOSPHERE_BENCHMARK_WIDTH,
                                            ATMOSPHERE_BENCHMARK_HEIGHT);
    }
    // Move the Sun each frame, so the sky-view table is drawn again with the display.
    void Draw(rhi::SurfaceHandle surface)
    {
        constexpr float32 SUN_STEP_RADIANS = 0.001F;
        ++Revision;
        const float32 angle = SUN_STEP_RADIANS * static_cast<float32>(Revision % 2);
        Camera.Atmosphere.DirectionToSunWorld = Normalize({0.3F + angle, 0.25F, -1});
        renderer::RenderGraphReport report;
        REQUIRE(poll(Graph.Update({},
                                  {},
                                  {&Camera, 1},
                                  Revision,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  report,
                                  &Inputs)) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken submission;
        REQUIRE(Graph.Render(surface, ATMOSPHERE_BENCHMARK_WIDTH, ATMOSPHERE_BENCHMARK_HEIGHT, submission) ==
                rhi::RasterStatus::Ready);
        rhi::RasterStatus status = rhi::GetStatus(Device, submission);
        while (status == rhi::RasterStatus::Pending)
        {
            REQUIRE(rhi::PollLifetime(Device) == rhi::RasterStatus::Ready);
            status = rhi::GetStatus(Device, submission);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    }

    rhi::DeviceHandle Device{};
    core::UniquePtr<renderer::RenderGraphPackage> Package;
    renderer::RenderGraphPrograms Programs{};
    renderer::RenderGraph Graph;
    renderer::ViewDescription Camera{};
    renderer::SceneShaderInputs Inputs{};
    uint64 Revision = 0;

private:
    rhi::RasterStatus poll(rhi::RasterStatus status)
    {
        while (status == rhi::RasterStatus::Pending)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = Graph.Poll();
        }
        return status;
    }
};
} // namespace

TEST_CASE("The LUSL atmosphere recipes render their Slang original's pixels", "[render-graph][atmosphere][gpu][lusl]")
{
    // LUSL L5d wave 2: every scene drawn with renderer_atmosphere_transmittance, _multiple, _sky and _display and with
    // their Slang original (shaders/renderer_atmosphere.slang) on one device; every byte must match. With
    // LUDUS_RENDERER_BENCHMARK set it also times the two programs A/B in 1080p frames.
    namespace display_slots = shaders::renderer_atmosphere_display::slots;
    const rhi::RasterShaderDescription display = shaders::renderer_atmosphere_display::Fragment();
    REQUIRE(display.Bindings.GetSize() == 4);
    for (const rhi::RasterBinding& binding : shaders::baseline_renderer_atmosphere_display::Fragment().Bindings)
    {
        bool isDeclared = false;
        for (const rhi::RasterBinding& candidate : display.Bindings)
        {
            isDeclared = isDeclared || (candidate.Binding == binding.Binding && candidate.Kind == binding.Kind);
        }
        CHECK(isDeclared == true);
    }
    static_assert(display_slots::ATMOSPHERE_VIEW == 0 && display_slots::ATMOSPHERE_TRANSMITTANCE == 1 &&
                  display_slots::ATMOSPHERE_SKY == 2 && display_slots::ATMOSPHERE_MULTIPLE == 3);
    const renderer::internal::AtmosphereTableShaders slangShaders = GetSlangAtmosphereShaders();
    // Keep both sets of readbacks alive without consuming the rendering calls' stack budget under MSVC ASan.
    AtmosphereImages* luslAllocationOrNull = new (std::nothrow) AtmosphereImages{};
    const core::UniquePtr<AtmosphereImages> luslImages(luslAllocationOrNull);
    AtmosphereImages* slangAllocationOrNull = new (std::nothrow) AtmosphereImages{};
    const core::UniquePtr<AtmosphereImages> slangImages(slangAllocationOrNull);
    REQUIRE(luslImages.Get() != nullptr);
    REQUIRE(slangImages.Get() != nullptr);
    RenderAtmosphereScenes(*luslImages);
    {
        const AtmosphereShaderOverride slangOverride(slangShaders);
        RenderAtmosphereScenes(*slangImages);
    }
    for (usize scene = 0; scene < ATMOSPHERE_PARITY_SCENES; ++scene)
    {
        INFO("scene " << scene);
        CHECK(CountDifferingBytes((*luslImages)[scene], (*slangImages)[scene]) == 0);
        // Equality is not vacuous: every scene but the dark aurora control draws radiance.
        if (static_cast<AtmosphereParityScene>(scene) != AtmosphereParityScene::AuroraOff)
        {
            CHECK(CountLitBytes((*luslImages)[scene]) > 0);
        }
    }
    // Each feature reaches the display: multiple scattering, the cloud slab and the aurora change their views.
    const auto image = [&](AtmosphereParityScene scene) -> const StaticArray<uint8, PIXEL_BYTES>& {
        return (*luslImages)[static_cast<usize>(scene)];
    };
    CHECK(CountDifferingBytes(image(AtmosphereParityScene::DaySky), image(AtmosphereParityScene::LitDaySky)) > 0);
    CHECK(CountDifferingBytes(image(AtmosphereParityScene::Clouds), image(AtmosphereParityScene::CloudlessSky)) > 0);
    CHECK(CountDifferingBytes(image(AtmosphereParityScene::Aurora), image(AtmosphereParityScene::AuroraOff)) > 0);

    // And the override reaches the programs: the sky table's fragment in the display stage, whose binding table lacks
    // the sky view, fails the graph or changes the image.
    renderer::internal::AtmosphereTableShaders mutant = slangShaders;
    mutant.Display = shaders::baseline_renderer_atmosphere_sky::Fragment();
    {
        const AtmosphereShaderOverride mutantOverride(mutant);
        GraphGpuFixture fixture;
        const core::UniquePtr<renderer::RenderGraphPackage> package =
            LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
        const renderer::RenderGraphPrograms programs =
            package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        rhi::RasterStatus status = PollAtmosphereGraph(
            fixture,
            fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT));
        const renderer::ViewDescription camera =
            MakeAtmosphereParityCamera(AtmosphereParityScene::DaySky, WIDTH, HEIGHT);
        const renderer::SceneShaderInputs inputs;
        renderer::RenderGraphReport report;
        if (status == rhi::RasterStatus::Ready)
        {
            status = PollAtmosphereGraph(fixture,
                                         fixture.Graph.Update({},
                                                              {},
                                                              {&camera, 1},
                                                              1,
                                                              renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                              report,
                                                              &inputs));
        }
        bool isMutated = status != rhi::RasterStatus::Ready || report.UnrenderedWorldFeatures != 0;
        if (isMutated == false)
        {
            ReadAtmosphereFrame(fixture);
            isMutated = CountDifferingBytes(fixture.Pixels, image(AtmosphereParityScene::DaySky)) > 0;
        }
        CHECK(isMutated == true);
    }

    if (IsRecipeBenchmark() == false)
    {
        return;
    }
    RhiGuard session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = true;
    rhi::StartupInfo failure;
    REQUIRE(rhi::CreateDevice({},
                              { .Width = ATMOSPHERE_BENCHMARK_WIDTH, .Height = ATMOSPHERE_BENCHMARK_HEIGHT },
                              description,
                              device,
                              surface,
                              &failure) == rhi::DeviceStatus::Ready);
    // Each graph creates its atmosphere program on first use, so the Slang graph draws once under the override.
    AtmosphereShaderOverride slangOverride(slangShaders);
    AtmosphereBenchmarkGraph slangGraph(device);
    slangGraph.Draw(surface);
    slangOverride.Reset();
    AtmosphereBenchmarkGraph luslGraph(device);
    StaticArray<AtmosphereBenchmarkGraph*, RECIPE_AB_VARIANTS> graphs{};
    graphs[RECIPE_AB_SLANG] = &slangGraph;
    graphs[RECIPE_AB_LUSL] = &luslGraph;
    RunRecipeAbTiming(device,
                      "atmosphere_sky_and_display",
                      ATMOSPHERE_BENCHMARK_WIDTH,
                      ATMOSPHERE_BENCHMARK_HEIGHT,
                      [&](usize variant) { graphs[variant]->Draw(surface); });
}

TEST_CASE("default deferred sky visibility hides a blocked sunset horizon from Atmosphere reflections",
          "[sky-visibility][atmosphere][gpu]")
{
    // LUSL L5d wave 2: the scenes also draw with the Atmosphere resolve's Slang original (renderer_atmosphere_deferred)
    // and the default graph cooked from the Slang originals of its lit and deferred recipes, whose every frame must
    // match the LUSL recipes' bytes.
    Array<uint64> lusl;
    DrawSunsetReflectionScenes({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"}, lusl);
    if constexpr (SHOULD_DRAW_SLANG_ORIGINALS == true)
    {
        Array<uint64> slang;
        {
            const renderer::internal::AtmosphereTableShaders slangShaders = GetSlangAtmosphereShaders();
            const AtmosphereShaderOverride slangOverride(slangShaders);
            DrawSunsetReflectionScenes({LUDUS_RG3_CLUSTERED_SLANG_DIRECTORY, "rg2_clustered_slang.lurgrt"}, slang);
        }
        CHECK(CountDifferingFrames(lusl, slang) == 0);
    }
}

namespace
{
// Independent binary64 evaluation of CloudLayerWeather's declared coverage map (docs/architecture/
// world-environment.md#weather-driven-cloud-layer): lowbias32 lattice values, quintic-faded value noise in three
// octaves, a logistic remap and the coverage threshold. It shares only the layout constants with the shaders.
struct CloudWeatherCoordinates final
{
    float64 XCells;
    float64 ZCells;
};

float64 HashCloudWeatherLattice(int64 x, int64 z, uint32 octave, uint32 period)
{
    const uint32 mask = period - 1;
    constexpr uint32 HASH_X = 0x8da6b343U;
    constexpr uint32 HASH_Z = 0xd8163841U;
    constexpr uint32 HASH_OCTAVE = 0xcb1ab31fU;
    uint32 value =
        (static_cast<uint32>(x) & mask) * HASH_X ^ (static_cast<uint32>(z) & mask) * HASH_Z ^ octave * HASH_OCTAVE;
    value ^= value >> 16;
    value *= 0x7feb352dU;
    value ^= value >> 15;
    value *= 0x846ca68bU;
    value ^= value >> 16;
    constexpr float64 VALUE_SCALE = 1.0 / 16777216.0;
    return static_cast<float64>(value >> 8) * VALUE_SCALE;
}

float64 HashCloudWeatherReference(int64 x, int64 z, uint32 octave)
{
    return HashCloudWeatherLattice(x, z, octave, static_cast<uint32>(LUDUS_CLOUD_WEATHER_NOISE_PERIOD) << octave);
}

float64 SampleCloudWeatherOctaveReference(CloudWeatherCoordinates point, uint32 octave)
{
    const float64 x = point.XCells;
    const float64 z = point.ZCells;
    const float64 floorX = std::floor(x);
    const float64 floorZ = std::floor(z);
    const auto fade = [](float64 t) { return t * t * t * (t * (t * 6 - 15) + 10); };
    const float64 u = fade(x - floorX);
    const float64 v = fade(z - floorZ);
    const int64 cellX = static_cast<int64>(floorX);
    const int64 cellZ = static_cast<int64>(floorZ);
    const float64 lower = HashCloudWeatherReference(cellX, cellZ, octave) * (1 - u) +
                          HashCloudWeatherReference(cellX + 1, cellZ, octave) * u;
    const float64 upper = HashCloudWeatherReference(cellX, cellZ + 1, octave) * (1 - u) +
                          HashCloudWeatherReference(cellX + 1, cellZ + 1, octave) * u;
    return lower * (1 - v) + upper * v;
}

/// Coverage density in [0, 1] at a layer point given in lattice cells after the displacement.
float64 SampleCloudWeatherReference(CloudWeatherCoordinates point, float64 coverage)
{
    float64 sum = 0;
    float64 weights = 0;
    for (uint32 octave = 0; octave < LUDUS_CLOUD_WEATHER_OCTAVES; ++octave)
    {
        const float64 frequency = std::ldexp(1.0, static_cast<int>(octave));
        sum +=
            SampleCloudWeatherOctaveReference({point.XCells * frequency, point.ZCells * frequency}, octave) / frequency;
        weights += 1 / frequency;
    }
    const float64 uniform = 1 / (1 + std::exp((0.5 - sum / weights) / LUDUS_CLOUD_WEATHER_LOGISTIC_SCALE));
    const float64 threshold = 1 - coverage * (1 + LUDUS_CLOUD_WEATHER_COVERAGE_EDGE);
    return math::Clamp((uniform - threshold) / LUDUS_CLOUD_WEATHER_COVERAGE_EDGE, 0.0, 1.0);
}

// Independent eight-corner weighted sum, including the wrap at each of the tile's three seams.
float64 SampleCloudErosionReference(CloudWeatherCoordinates point, float64 altitudeCells)
{
    constexpr uint32 PERIOD = 16;
    constexpr float64 FREQUENCY = 8;
    const float64 x = point.XCells * FREQUENCY;
    const float64 z = point.ZCells * FREQUENCY;
    const float64 y = altitudeCells * FREQUENCY;
    float64 sum = 0;
    for (int64 i = 0; i < 2; ++i)
    {
        for (int64 j = 0; j < 2; ++j)
        {
            for (int64 k = 0; k < 2; ++k)
            {
                const int64 u = static_cast<int64>(std::floor(x)) + i;
                const int64 v = static_cast<int64>(std::floor(z)) + j;
                const int64 w = static_cast<int64>(std::floor(y)) + k;
                const float64 weight = (1 - std::abs(x - static_cast<float64>(u))) *
                                       (1 - std::abs(z - static_cast<float64>(v))) *
                                       (1 - std::abs(y - static_cast<float64>(w)));
                sum += weight * HashCloudWeatherLattice(u, v, static_cast<uint32>(w) % PERIOD, PERIOD);
            }
        }
    }
    return sum;
}

constexpr float64 GRAZING_FEATURE_METRES = 6000;
constexpr float64 GRAZING_DISTANCE_METRES = 32000;
constexpr float64 GRAZING_Z_METRES = 16000;
constexpr float64 GRAZING_HEIGHT_METRES = 100;
constexpr float64 GRAZING_EXTINCTION = 0.004;
constexpr float64 GRAZING_COVERAGE = 0.1;

// The #1706 grazing control has stratiform weather. Only the detail lattice depends on altitude.
float64 ComputeGrazingTransmission(uint32 steps, float64 offset, float64 displacementMetres, float64 erosion)
{
    constexpr float64 RADIUS_METRES = LUDUS_ATMOSPHERE_GROUND_KILOMETRES * CLOUD_METRES_PER_KILOMETRE;
    const float64 length = GRAZING_DISTANCE_METRES / static_cast<float64>(steps);
    float64 opticalDepth = 0;
    for (uint32 i = 0; i < steps; ++i)
    {
        const float64 x = (static_cast<float64>(i) + offset) * length - GRAZING_FEATURE_METRES;
        const CloudWeatherCoordinates point{(x - displacementMetres) / GRAZING_FEATURE_METRES,
                                            GRAZING_Z_METRES / GRAZING_FEATURE_METRES};
        const float64 base = SampleCloudWeatherReference(point, GRAZING_COVERAGE);
        const float64 height =
            GRAZING_HEIGHT_METRES + (x * x + GRAZING_Z_METRES * GRAZING_Z_METRES) / (2 * RADIUS_METRES);
        const float64 noise = SampleCloudErosionReference(point, height / GRAZING_FEATURE_METRES);
        opticalDepth += length * GRAZING_EXTINCTION * base * (1 - erosion * noise * (1 - base));
    }
    return std::exp(-opticalDepth);
}
} // namespace

TEST_CASE("Weather detail preserves the vertical profile and support across a regional boundary",
          "[cloud-layer][atmosphere][reference-compute]")
{
    constexpr usize COLUMNS = 2048;
    constexpr usize HEIGHTS = 33;
    constexpr float64 COVERAGE = 0.5;
    constexpr float64 EROSION = 0.125;
    constexpr float64 TOP_ROUNDING = LUDUS_CLOUD_WEATHER_TOP_ROUNDING;
    constexpr float64 THICKNESS_METRES = 800;
    constexpr float64 WIND_METRES_PER_SECOND = 10;
    constexpr float64 TRAVEL_SECONDS = 25;
    constexpr float64 WIDTH_CELLS = 8;
    constexpr float64 Z_CELLS = 0.75;
    constexpr float64 SEAM_EPSILON = 1e-8;
    constexpr float64 SEAM_TOLERANCE = 1e-6;
    constexpr float64 MAXIMUM_LOSS = EROSION * 0.25;
    constexpr float64 MAXIMUM_OUTLINE_CHANGE = 0.02;
    const auto noise = [](float64 x) { return SampleCloudErosionReference({x, Z_CELLS}, 0.5); };
    CHECK(std::abs(noise(-SEAM_EPSILON) - noise(SEAM_EPSILON)) < SEAM_TOLERANCE);
    CHECK(std::abs(noise(-SEAM_EPSILON) - noise(2 - SEAM_EPSILON)) < SEAM_TOLERANCE);
    StaticArray<float64, HEIGHTS> initial{};
    for (const float64 seconds : {0.0, TRAVEL_SECONDS, 0.0})
    {
        const float64 travel = seconds * WIND_METRES_PER_SECOND / GRAZING_FEATURE_METRES;
        StaticArray<float64, HEIGHTS> profileLoss{};
        usize changedOutline = 0;
        usize changedSupport = 0;
        float64 peakLoss = 0;
        float64 peakGain = 0;
        for (usize i = 0; i < COLUMNS; ++i)
        {
            // Equal cover at adjacent sample centres. Type crosses 0.5 at the boundary x = 0.
            const float64 type = static_cast<float64>(i) / static_cast<float64>(COLUMNS - 1);
            const CloudWeatherCoordinates point{(type - 0.5) * WIDTH_CELLS - travel, Z_CELLS};
            const float64 column = SampleCloudWeatherReference(point, COVERAGE);
            const float64 top = 1 - type * (1 - column);
            for (usize j = 0; j < HEIGHTS; ++j)
            {
                const float64 height = static_cast<float64>(j) / static_cast<float64>(HEIGHTS - 1);
                const float64 base = column * math::Clamp(1 + (top - height) / TOP_ROUNDING, 0.0, 1.0);
                const float64 detail =
                    SampleCloudErosionReference(point, height * THICKNESS_METRES / GRAZING_FEATURE_METRES);
                const float64 eroded = base * (1 - EROSION * detail * (1 - base));
                if (j == 0 && (base >= 0.5) != (eroded >= 0.5))
                {
                    ++changedOutline;
                }
                if ((base > 0) != (eroded > 0))
                {
                    ++changedSupport;
                }
                peakLoss = math::Max(peakLoss, base - eroded);
                peakGain = math::Max(peakGain, eroded - base);
                profileLoss[j] += (base - eroded) / static_cast<float64>(COLUMNS);
            }
        }
        float64 worstMeanLoss = 0;
        for (const float64 loss : profileLoss)
        {
            worstMeanLoss = math::Max(worstMeanLoss, loss);
        }
        CAPTURE(seconds, changedOutline, changedSupport, peakLoss, peakGain, worstMeanLoss);
        CHECK(changedSupport == 0);
        CHECK(peakGain == 0);
        CHECK(peakLoss > 0);
        CHECK(peakLoss <= MAXIMUM_LOSS);
        CHECK(worstMeanLoss <= MAXIMUM_LOSS);
        CHECK(static_cast<float64>(changedOutline) / static_cast<float64>(COLUMNS) < MAXIMUM_OUTLINE_CHANGE);
        if (seconds == 0)
        {
            if (initial[0] != 0)
            {
                CHECK(profileLoss == initial);
            }
            initial = profileLoss;
        }
        else
        {
            CHECK(profileLoss != initial);
        }
    }
}

TEST_CASE("A coarse weather march misses the grazing feature that survives pointwise erosion",
          "[render-graph][atmosphere][cloud-layer][gpu][reference-compute]")
{
    constexpr float32 THICKNESS_METRES = 800;
    constexpr float32 DETAIL = 0.125F;
    constexpr float32 SKY_RADIANCE = 0.5F;
    constexpr float64 STEP_OFFSET = 0.9375754;
    constexpr uint32 COARSE = 16;
    constexpr uint32 FULL = 32;
    constexpr uint32 REFERENCE_STEPS = 65536;
    constexpr float64 CONVERGENCE = 0.00001;
    constexpr float64 READBACK_TOLERANCE = 0.025;
    constexpr float64 MAXIMUM_RETURN_ERROR = 0.000001;
    constexpr float64 TRAVEL_METRES = 250;
    constexpr float64 CODE_SCALE = 255;
    // Keep the target, projection scales and centre offsets powers of two. A rounding residual in either
    // transverse direction changes the hash and moves every probe, even with an otherwise identical camera.
    constexpr uint32 PROBE_WIDTH = HEIGHT * 2;
    constexpr float32 VERTICAL_SCALE = 32;
    constexpr float32 NEAR_METRES = 1;
    constexpr float32 FAR_METRES = 500000;
    constexpr float32 FIELD_OF_VIEW = 0.05F;
    CloudBackdropScene scene(PROBE_WIDTH, HEIGHT);
    renderer::ViewDescription& camera = scene.GetCamera();
    const math::Vector3 directionWorld{0, 0, -1};
    camera.CameraPosition = {};
    camera.CameraForward = directionWorld;
    camera.OrthographicCamera = false;
    camera.Depth = renderer::DepthConvention::ReverseZ;
    camera.Atmosphere.SurfaceAnchorWorld = {-static_cast<float32>(GRAZING_Z_METRES),
                                            -CLOUD_BASE_METRES - static_cast<float32>(GRAZING_HEIGHT_METRES),
                                            -static_cast<float32>(GRAZING_FEATURE_METRES)};
    REQUIRE(math::TryPerspectiveReverseZ(FIELD_OF_VIEW, 2, NEAR_METRES, FAR_METRES, camera.WorldToClip) ==
            math::MathStatus::Success);
    camera.WorldToClip.Columns[0].X = VERTICAL_SCALE / 2;
    camera.WorldToClip.Columns[1].Y = VERTICAL_SCALE;
    camera.WorldToClip.Columns[2].X = -1.0F / static_cast<float32>(PROBE_WIDTH);
    camera.WorldToClip.Columns[2].Y = 1.0F / static_cast<float32>(HEIGHT);
    const auto draw = [&](const renderer::CloudLayerDescription& clouds) {
        scene.Prepare(clouds);
        ReadGraphColorFrame(scene.Fixture, 0, PROBE_WIDTH);
        return scene.Fixture.Pixels;
    };
    scene.SetBackdrop(directionWorld, static_cast<float32>(GRAZING_DISTANCE_METRES), {0, 1, 0});
    renderer::CloudLayerDescription layer = MakeCloudLayer(static_cast<float32>(GRAZING_EXTINCTION));
    layer.AxisXWorld = directionWorld;
    layer.SizeXMetres = renderer::CloudLayerWeather::MAX_LAYER_SIZE_METRES;
    layer.SizeZMetres = layer.SizeXMetres;
    layer.ThicknessMetres = THICKNESS_METRES;
    layer.SingleScatteringAlbedo = 1;
    layer.Weather.IsEnabled = true;
    layer.Weather.Coverage = static_cast<float32>(GRAZING_COVERAGE);
    layer.Validation.ConstantSkyRadiance = {SKY_RADIANCE, 0, 0};
    const usize pixel = GetPixel(PROBE_WIDTH / 2, HEIGHT / 2);
    const float64 green = draw({})[pixel + 1];
    REQUIRE(green > CODE_SCALE * 0.25);
    for (const float32 erosion : {0.0F, DETAIL})
    {
        layer.Weather.Erosion = erosion;
        float64 initial = 0;
        for (const float64 displacement : {0.0, TRAVEL_METRES, 0.0})
        {
            layer.Weather.DisplacementXMetres = displacement;
            const auto integrate = [&](uint32 steps, float64 offset) {
                return ComputeGrazingTransmission(steps, offset, displacement, static_cast<float64>(erosion));
            };
            const float64 reference = integrate(2 * REFERENCE_STEPS, 0.5);
            CHECK(std::abs(integrate(REFERENCE_STEPS, 0.5) - reference) < CONVERGENCE);
            for (const uint32 steps : {COARSE, FULL})
            {
                layer.Validation.ViewSteps = steps;
                layer.Validation.ShouldEvaluateAllDetail = true;
                const StaticArray<uint8, PIXEL_BYTES> full = draw(layer);
                layer.Validation.ShouldEvaluateAllDetail = false;
                REQUIRE(draw(layer) == full);
                const float64 expected = integrate(steps, STEP_OFFSET);
                const float64 transmission = static_cast<float64>(full[pixel + 1]) / green;
                const float64 radiance = static_cast<float64>(full[pixel]) / CODE_SCALE;
                const float64 error = transmission - reference;
                const float64 radianceError = radiance - static_cast<float64>(SKY_RADIANCE) * (1 - reference);
                CAPTURE(erosion,
                        displacement,
                        steps,
                        expected,
                        reference,
                        transmission,
                        radiance,
                        error,
                        radianceError);
                CHECK(std::abs(transmission - expected) < READBACK_TOLERANCE);
                CHECK(std::abs(radiance - static_cast<float64>(SKY_RADIANCE) * (1 - expected)) < READBACK_TOLERANCE);
                if (displacement == 0 && steps == COARSE)
                {
                    CHECK(expected == 1);
                    CHECK(reference < 0.5);
                }
                if (displacement == 0 && steps == FULL)
                {
                    CHECK(std::abs(expected - reference) < 0.05);
                    if (initial > 0)
                    {
                        CHECK(std::abs(initial - transmission) < MAXIMUM_RETURN_ERROR);
                    }
                    initial = transmission;
                }
            }
        }
    }
}

TEST_CASE("Cloud layer weather reproduces clear sky and the homogeneous layer and follows its advected map",
          "[render-graph][atmosphere][cloud-layer][gpu]")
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
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = false;
    // A zenith Sun and a nadir view from above the layer keep both paths inside one column of the map, where a
    // stratiform layer is homogeneous with the column's coverage density. Looking down keeps the solar disk, which
    // saturates the readback, out of the probed pixel.
    camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    constexpr float32 SOLAR_ILLUMINANCE = 8;
    camera.Atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    constexpr float32 CAMERA_ABOVE_TOP_METRES = 1000;
    constexpr float32 CAMERA_HEIGHT_METRES = CLOUD_BASE_METRES + CLOUD_THICKNESS_METRES + CAMERA_ABOVE_TOP_METRES;
    const math::Vector3 nadirWorld{0, -1, 0};
    const math::Vector3 viewUpWorld{0, 0, -1};
    camera.CameraPosition = {0, CAMERA_HEIGHT_METRES, 0};
    SetCloudCamera(camera, nadirWorld, viewUpWorld);
    const renderer::SceneShaderInputs inputs;
    uint64 revision = 0;
    const auto draw = [&]() {
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({},
                                                         {},
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs)) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        return fixture.Pixels;
    };
    constexpr float32 EXTINCTION_PER_METRE = 0.002F;
    constexpr float64 FEATURE_METRES = 3000;
    const auto makeWeather = [&](float32 coverage, float32 type, float64 displacementX, float64 displacementZ) {
        renderer::CloudLayerDescription clouds = MakeCloudLayer(EXTINCTION_PER_METRE);
        clouds.Weather =
        {
            .IsEnabled = true,
            .Coverage = coverage,
            .Type = type,
            .FeatureSizeMetres = static_cast<float32>(FEATURE_METRES),
            .DisplacementXMetres = displacementX,
            .DisplacementZMetres = displacementZ,
        };
        return clouds;
    };

    camera.Atmosphere.Clouds = {};
    const StaticArray<uint8, PIXEL_BYTES> clear = draw();
    camera.Atmosphere.Clouds = MakeCloudLayer(EXTINCTION_PER_METRE);
    const StaticArray<uint8, PIXEL_BYTES> homogeneous = draw();
    REQUIRE((homogeneous == clear) == false);

    // No coverage is exactly the clear sky. Full coverage is the homogeneous layer for any type and position, up to
    // the weather layer's hashed sample positions within its steps and its curvature, and the weather layer's shade
    // on the air below it (IntegrateShadedAtmosphere), which the validation slab leaves clear and this nadir view sees
    // through the cloud: two readback codes per pixel.
    constexpr float64 DISPLACEMENT_X_METRES = 1234.5;
    constexpr float64 DISPLACEMENT_Z_METRES = -777.25;
    camera.Atmosphere.Clouds = makeWeather(0, 0.5F, DISPLACEMENT_X_METRES, DISPLACEMENT_Z_METRES);
    CHECK(draw() == clear);
    const auto getLargestCodeDifference = [](const StaticArray<uint8, PIXEL_BYTES>& first,
                                             const StaticArray<uint8, PIXEL_BYTES>& second) {
        int32 largest = 0;
        for (usize i = 0; i < PIXEL_BYTES; ++i)
        {
            const int32 difference = static_cast<int32>(first[i]) - static_cast<int32>(second[i]);
            const int32 magnitude = difference < 0 ? -difference : difference;
            largest = magnitude > largest ? magnitude : largest;
        }
        return largest;
    };
    constexpr int32 SAMPLE_CODE_TOLERANCE = 2;
    for (const float32 type : {0.0F, 0.7F, 1.0F})
    {
        camera.Atmosphere.Clouds = makeWeather(1, type, DISPLACEMENT_X_METRES, DISPLACEMENT_Z_METRES);
        CAPTURE(type);
        CHECK(getLargestCodeDifference(draw(), homogeneous) <= SAMPLE_CODE_TOLERANCE);
    }

    // Partial stratiform coverage: the zenith column is a homogeneous layer with the map's density there. Pick a
    // displacement whose column density lies well inside (0, 1) so the comparison exercises the threshold's ramp.
    constexpr float32 PARTIAL_COVERAGE = 0.5F;
    constexpr float64 SEARCH_STEP_CELLS = 0.173;
    constexpr usize SEARCH_LIMIT = 4096;
    constexpr float64 MINIMUM_DENSITY = 0.3;
    constexpr float64 MAXIMUM_DENSITY = 0.7;
    float64 offsetCells = 0;
    float64 density = 0;
    for (usize i = 0; i < SEARCH_LIMIT; ++i)
    {
        offsetCells = static_cast<float64>(i) * SEARCH_STEP_CELLS;
        // The map at the camera's column is sampled at -displacement.
        density = SampleCloudWeatherReference({-offsetCells, 0}, static_cast<float64>(PARTIAL_COVERAGE));
        if (density > MINIMUM_DENSITY && density < MAXIMUM_DENSITY)
        {
            break;
        }
    }
    REQUIRE(density > MINIMUM_DENSITY);
    REQUIRE(density < MAXIMUM_DENSITY);
    const float64 displacementMetres = offsetCells * FEATURE_METRES;
    camera.Atmosphere.Clouds = makeWeather(PARTIAL_COVERAGE, 0, displacementMetres, 0);
    const StaticArray<uint8, PIXEL_BYTES> partial = draw();
    camera.Atmosphere.Clouds = MakeCloudLayer(EXTINCTION_PER_METRE);
    camera.Atmosphere.Clouds.Density = static_cast<float32>(density);
    const StaticArray<uint8, PIXEL_BYTES> expected = draw();
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    constexpr usize RGB_CHANNELS = 3;
    // The binary64 reference and the shader's binary32 map differ by a few units in the last place of the density;
    // one readback code covers them and the readback rounding.
    constexpr int32 CODE_TOLERANCE = 1;
    for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
    {
        const int32 actual = partial[pixel + channel];
        const int32 reference = expected[pixel + channel];
        CAPTURE(channel, density, offsetCells, actual, reference);
        CHECK(actual - reference <= CODE_TOLERANCE);
        CHECK(reference - actual <= CODE_TOLERANCE);
        CHECK(actual != clear[pixel + channel]);
    }

    // Slide a regional boundary under the nadir ray, leaving noise coordinates and coverage unchanged.
    // The interpolated column must reproduce each corresponding uniform intermediate type.
    constexpr float64 SPACING_METRES = 1000;
    constexpr float32 DETAIL = 0.125F;
    constexpr float32 TYPE_QUARTER = 0.25F;
    bool hasTypeEffect = false;
    StaticArray<uint8, RGB_CHANNELS> stratiform{};
    for (const float32 type : {0.0F, TYPE_QUARTER, 0.5F, 1 - TYPE_QUARTER, 1.0F})
    {
        renderer::CloudLayerDescription layer = makeWeather(PARTIAL_COVERAGE, type, displacementMetres, 0);
        layer.Weather.Erosion = DETAIL;
        camera.Atmosphere.Clouds = layer;
        const StaticArray<uint8, PIXEL_BYTES> uniform = draw();
        layer.Weather.Type = 1 - type;
        renderer::CloudWeatherMap& grid = layer.Weather.Map;
        grid.IsEnabled = true;
        grid.SpacingMetres = {SPACING_METRES, SPACING_METRES};
        grid.CenterWorld.X = -static_cast<float64>(type) * SPACING_METRES;
        for (usize i = 0; i < grid.CELL_COUNT; ++i)
        {
            grid.Cells[i].Coverage = PARTIAL_COVERAGE;
            grid.Cells[i].Type = i % grid.SIDE == grid.SIDE - 1 ? 1.0F : 0.0F;
        }
        camera.Atmosphere.Clouds = layer;
        const StaticArray<uint8, PIXEL_BYTES> regional = draw();
        for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
        {
            if (type == 0)
            {
                stratiform[channel] = uniform[pixel + channel];
            }
            hasTypeEffect = hasTypeEffect == true || stratiform[channel] != regional[pixel + channel];
            const int32 difference = static_cast<int32>(regional[pixel + channel]) - uniform[pixel + channel];
            CAPTURE(type, channel, difference);
            CHECK(std::abs(difference) <= CODE_TOLERANCE);
        }
    }
    CHECK(hasTypeEffect == true);

    // Advection: carrying the map by the wind equals moving the camera the opposite way over a still map, and a
    // whole period of travel is the same map.
    constexpr float64 WIND_TRAVEL_METRES = 0.37 * FEATURE_METRES;
    camera.Atmosphere.Clouds = makeWeather(PARTIAL_COVERAGE, 0.6F, WIND_TRAVEL_METRES, 0);
    const StaticArray<uint8, PIXEL_BYTES> carried = draw();
    camera.Atmosphere.Clouds = makeWeather(PARTIAL_COVERAGE, 0.6F, 0, 0);
    camera.CameraPosition.X = static_cast<float32>(-WIND_TRAVEL_METRES);
    SetCloudCamera(camera, nadirWorld, viewUpWorld);
    const StaticArray<uint8, PIXEL_BYTES> moved = draw();
    for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
    {
        CAPTURE(channel);
        const int32 difference =
            static_cast<int32>(carried[pixel + channel]) - static_cast<int32>(moved[pixel + channel]);
        CHECK(difference <= CODE_TOLERANCE);
        CHECK(-difference <= CODE_TOLERANCE);
    }
    camera.CameraPosition.X = 0;
    SetCloudCamera(camera, nadirWorld, viewUpWorld);
    constexpr float64 PERIOD_METRES = renderer::CloudLayerWeather::NOISE_PERIOD_CELLS * FEATURE_METRES;
    camera.Atmosphere.Clouds = makeWeather(PARTIAL_COVERAGE, 0.6F, WIND_TRAVEL_METRES + PERIOD_METRES, 0);
    CHECK(draw() == carried);

    // Looking straight down the tilted layer's up axis keeps local X and Z at zero. In World XZ the entire
    // cloud segment is east of the last map column, even at the base. Only that column contains cloud.
    const math::Vector3 tiltedUpWorld{0.6F, 0.8F, 0};
    camera.Atmosphere.SurfaceUpWorld = tiltedUpWorld;
    camera.Atmosphere.DirectionToSunWorld = tiltedUpWorld;
    camera.CameraPosition = tiltedUpWorld * CAMERA_HEIGHT_METRES;
    SetCloudCamera(camera, -tiltedUpWorld, viewUpWorld);
    camera.Atmosphere.Clouds = {};
    const StaticArray<uint8, PIXEL_BYTES> tiltedClear = draw();
    camera.Atmosphere.Clouds = makeWeather(1, 0, 0, 0);
    const StaticArray<uint8, PIXEL_BYTES> tiltedFull = draw();
    renderer::CloudWeatherMap& tiltedMap = camera.Atmosphere.Clouds.Weather.Map;
    tiltedMap.IsEnabled = true;
    tiltedMap.SpacingMetres = {static_cast<float64>(CLOUD_BASE_METRES) / 2, SPACING_METRES};
    for (usize i = 0; i < tiltedMap.CELL_COUNT; ++i)
    {
        tiltedMap.Cells[i].Coverage = 1;
        tiltedMap.Cells[i].Density = i % tiltedMap.SIDE == tiltedMap.SIDE - 1 ? 1.0F : 0.0F;
    }
    const StaticArray<uint8, PIXEL_BYTES> tiltedRegional = draw();
    for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
    {
        CAPTURE(channel);
        REQUIRE(tiltedFull[pixel + channel] != tiltedClear[pixel + channel]);
        CHECK(tiltedRegional[pixel + channel] == tiltedFull[pixel + channel]);
    }
}

TEST_CASE("A weather layer's view march resolves clouds without grain on long grazing paths",
          "[render-graph][atmosphere][cloud-layer][gpu]")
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
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = false;
    camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    constexpr float32 SOLAR_ILLUMINANCE = 8;
    camera.Atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    const renderer::SceneShaderInputs inputs;
    uint64 revision = 0;
    const auto draw = [&](const renderer::CloudLayerDescription& clouds) {
        camera.Atmosphere.Clouds = clouds;
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({},
                                                         {},
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs)) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        return fixture.Pixels;
    };
    // A wide, half-covered deck whose 3 km features want steps of at most 375 m, opaque within about 100 m.
    constexpr float32 EXTINCTION_PER_METRE = 0.01F;
    constexpr float32 FOOTPRINT_METRES = 400000;
    constexpr float32 FEATURE_METRES = 3000;
    constexpr float32 COVERAGE = 0.5F;
    constexpr float32 TYPE = 0.5F;
    const auto makeWeather = [&](uint32 viewSteps) {
        renderer::CloudLayerDescription clouds = MakeCloudLayer(EXTINCTION_PER_METRE);
        clouds.SizeXMetres = FOOTPRINT_METRES;
        clouds.SizeZMetres = FOOTPRINT_METRES;
        clouds.Weather =
        {
            .IsEnabled = true,
            .Coverage = COVERAGE,
            .Type = TYPE,
            .FeatureSizeMetres = FEATURE_METRES,
        };
        clouds.Validation.ViewSteps = viewSteps;
        return clouds;
    };
    constexpr uint32 DEFAULT_STEPS = 0;
    constexpr uint32 BASE_STEPS = LUDUS_CLOUD_LAYER_STEPS;
    constexpr uint32 MAXIMUM_STEPS = renderer::CloudLayerValidation::MAXIMUM_VIEW_STEPS;

    // A horizontal view from 10 m below the base: the curved layer's base meets the central rows' rays about 11 km
    // out and its top about 80 km out, a path of about 69 km. The uniform 128-step march takes steps of about 540 m
    // there, each over five mean free paths, so one sample per step lights each pixel from a hashed depth in the
    // step. The Sun low behind the camera makes that lighting fall with depth into a cloud. The default march splits
    // the steps that reach a cloud into parts of half a mean free path, so its neighbouring pixels differ by less than
    // half as much as the uniform 128-step march's, and it differs from the 32-step one.
    constexpr float32 BELOW_BASE_METRES = 10;
    constexpr float32 SUN_BEHIND = -0.8F;
    constexpr float32 SUN_UP = 0.6F;
    camera.Atmosphere.DirectionToSunWorld = {SUN_BEHIND, SUN_UP, 0};
    camera.CameraPosition = {0, CLOUD_BASE_METRES - BELOW_BASE_METRES, 0};
    SetCloudCamera(camera, {1, 0, 0}, {0, 1, 0});
    const StaticArray<uint8, PIXEL_BYTES> clear = draw({});
    const StaticArray<uint8, PIXEL_BYTES> grazing = draw(makeWeather(DEFAULT_STEPS));
    const StaticArray<uint8, PIXEL_BYTES> uniform = draw(makeWeather(MAXIMUM_STEPS));
    const StaticArray<uint8, PIXEL_BYTES> coarse = draw(makeWeather(BASE_STEPS));
    constexpr usize RGB_CHANNELS = 3;
    constexpr usize BAND_HALF_ROWS = 4;
    const auto measureGrain = [&](const StaticArray<uint8, PIXEL_BYTES>& pixels) {
        uint64 grain = 0;
        for (usize row = HEIGHT / 2 - BAND_HALF_ROWS; row <= HEIGHT / 2 + BAND_HALF_ROWS; ++row)
        {
            for (usize column = 0; column + 1 < WIDTH; ++column)
            {
                for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
                {
                    const int32 left = pixels[GetPixel(column, row) + channel];
                    const int32 right = pixels[GetPixel(column + 1, row) + channel];
                    grain += static_cast<uint64>(left > right ? left - right : right - left);
                }
            }
        }
        return grain;
    };
    usize cloudyCount = 0;
    usize coarseDifferenceCount = 0;
    for (usize column = 0; column < WIDTH; ++column)
    {
        const usize pixel = GetPixel(column, HEIGHT / 2);
        for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
        {
            cloudyCount += grazing[pixel + channel] != clear[pixel + channel] ? 1 : 0;
            coarseDifferenceCount += grazing[pixel + channel] != coarse[pixel + channel] ? 1 : 0;
        }
    }
    CHECK(cloudyCount > 0);
    CHECK(coarseDifferenceCount > 0);
    const uint64 grazingGrain = measureGrain(grazing);
    const uint64 uniformGrain = measureGrain(uniform);
    CAPTURE(grazingGrain, uniformGrain);
    CHECK(uniformGrain > 0);
    CHECK(grazingGrain * 2 < uniformGrain);

    // A nadir view from above the layer crosses it in 500 m, which needs fewer than 32 steps of at most one part
    // each: the default march is the 32-step one over the whole frame.
    camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    constexpr float32 ABOVE_TOP_METRES = 1000;
    camera.CameraPosition = {0, CLOUD_BASE_METRES + CLOUD_THICKNESS_METRES + ABOVE_TOP_METRES, 0};
    SetCloudCamera(camera, {0, -1, 0}, {0, 0, -1});
    CHECK(draw(makeWeather(DEFAULT_STEPS)) == draw(makeWeather(BASE_STEPS)));
}

TEST_CASE("A curved layer keeps its far deck when the camera rises through the base",
          "[render-graph][atmosphere][cloud-layer][gpu]")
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
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = false;
    camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    constexpr float32 SOLAR_ILLUMINANCE = 8;
    camera.Atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    const renderer::SceneShaderInputs inputs;
    uint64 revision = 0;
    const auto draw = [&](const renderer::CloudLayerDescription& clouds) {
        camera.Atmosphere.Clouds = clouds;
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({},
                                                         {},
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs)) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        return fixture.Pixels;
    };
    // A fully covered curved deck, homogeneous like the layer without weather, wide enough for a ray that dips 10 mrad
    // below the horizontal from the base height to re-enter its base about 127 km out.
    constexpr float32 EXTINCTION_PER_METRE = 0.002F;
    constexpr float32 FOOTPRINT_METRES = 400000;
    constexpr float32 FEATURE_METRES = 3000;
    constexpr float32 FULL_COVERAGE = 1;
    renderer::CloudLayerDescription clouds = MakeCloudLayer(EXTINCTION_PER_METRE);
    clouds.SizeXMetres = FOOTPRINT_METRES;
    clouds.SizeZMetres = FOOTPRINT_METRES;
    clouds.Weather =
    {
        .IsEnabled = true,
        .Coverage = FULL_COVERAGE,
        .FeatureSizeMetres = FEATURE_METRES,
    };

    // From 5 cm above the base a dipping ray leaves the slab within about 5 m, passes under it and re-enters the far
    // deck; from 5 cm below the base it meets only the far deck. Both views must show that deck, so the frames agree
    // to within the thin near piece's few per cent, and the centre pixel is cloud, not clear sky.
    constexpr float32 BASE_OFFSET_METRES = 0.05F;
    constexpr float32 DIP_RADIANS = 0.01F;
    const auto drawFrom = [&](float32 heightMetres, const renderer::CloudLayerDescription& layer) {
        camera.CameraPosition = {0, heightMetres, 0};
        SetCloudCamera(camera, {1, -DIP_RADIANS, 0}, {0, 1, 0});
        return draw(layer);
    };
    const StaticArray<uint8, PIXEL_BYTES> clear = drawFrom(CLOUD_BASE_METRES - BASE_OFFSET_METRES, {});
    const StaticArray<uint8, PIXEL_BYTES> below = drawFrom(CLOUD_BASE_METRES - BASE_OFFSET_METRES, clouds);
    const StaticArray<uint8, PIXEL_BYTES> above = drawFrom(CLOUD_BASE_METRES + BASE_OFFSET_METRES, clouds);
    constexpr usize RGB_CHANNELS = 3;
    constexpr int32 CHANNEL_TOLERANCE = 4;
    const auto getDifference = [](uint8 left, uint8 right) {
        return left > right ? static_cast<int32>(left - right) : static_cast<int32>(right - left);
    };
    int32 largestDifference = 0;
    for (usize row = 0; row < HEIGHT; ++row)
    {
        for (usize column = 0; column < WIDTH; ++column)
        {
            for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
            {
                const usize index = GetPixel(column, row) + channel;
                const int32 difference = getDifference(below[index], above[index]);
                largestDifference = difference > largestDifference ? difference : largestDifference;
            }
        }
    }
    CAPTURE(largestDifference);
    CHECK(largestDifference <= CHANNEL_TOLERANCE);
    const usize centre = GetPixel(WIDTH / 2, HEIGHT / 2);
    int32 deckDifference = 0;
    for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
    {
        const int32 difference = getDifference(above[centre + channel], clear[centre + channel]);
        deckDifference = difference > deckDifference ? difference : deckDifference;
    }
    CAPTURE(deckDifference);
    CHECK(deckDifference > CHANNEL_TOLERANCE);
}

namespace
{
/// Binary64 transmittance of a homogeneous slab with sharp sides from pointWorld toward the Sun: the box-clipped path
/// length times the extinction.
float64 ComputeCloudShadowReference(const renderer::CloudLayerDescription& clouds,
                                    const math::Vector3d& pointWorld,
                                    const math::Vector3d& sunWorld)
{
    constexpr float64 UNBOUNDED_METRES = 1e7;
    const float64 halfX = static_cast<float64>(clouds.SizeXMetres) * 0.5;
    const float64 halfZ = static_cast<float64>(clouds.SizeZMetres) * 0.5;
    const float64 base = static_cast<float64>(clouds.BaseHeightMetres);
    CloudInterval path;
    if (ClipCloudReference(pointWorld,
                           sunWorld,
                           {-halfX, base, -halfZ},
                           {halfX, base + static_cast<float64>(clouds.ThicknessMetres), halfZ},
                           UNBOUNDED_METRES,
                           path) == false)
    {
        return 1;
    }
    const float64 extinction = static_cast<float64>(clouds.Density) * static_cast<float64>(clouds.ExtinctionPerMetre);
    return std::exp(-extinction * (path.Far - path.Near));
}

/// Binary64 transmittance of a stratiform weather layer toward the Sun: a dense midpoint march of the coverage map
/// (SampleCloudWeatherReference) along the box-clipped light ray, independent of the shader's midpoint mean.
float64 ComputeCloudWeatherShadowReference(const renderer::CloudLayerDescription& clouds,
                                           const math::Vector3d& pointWorld,
                                           const math::Vector3d& sunWorld)
{
    constexpr float64 UNBOUNDED_METRES = 1e7;
    constexpr usize STEPS = 1024;
    const float64 halfX = static_cast<float64>(clouds.SizeXMetres) * 0.5;
    const float64 halfZ = static_cast<float64>(clouds.SizeZMetres) * 0.5;
    const float64 base = static_cast<float64>(clouds.BaseHeightMetres);
    CloudInterval path;
    if (ClipCloudReference(pointWorld,
                           sunWorld,
                           {-halfX, base, -halfZ},
                           {halfX, base + static_cast<float64>(clouds.ThicknessMetres), halfZ},
                           UNBOUNDED_METRES,
                           path) == false)
    {
        return 1;
    }
    const renderer::CloudLayerWeather& weather = clouds.Weather;
    const float64 feature = static_cast<float64>(weather.FeatureSizeMetres);
    const float64 step = (path.Far - path.Near) / static_cast<float64>(STEPS);
    float64 factor = 0;
    for (usize sample = 0; sample < STEPS; ++sample)
    {
        const math::Vector3d samplePoint =
            pointWorld + sunWorld * (path.Near + (static_cast<float64>(sample) + 0.5) * step);
        factor += SampleCloudWeatherReference({(samplePoint.X - weather.DisplacementXMetres) / feature,
                                               (samplePoint.Z - weather.DisplacementZMetres) / feature},
                                              static_cast<float64>(weather.Coverage));
    }
    const float64 extinction = static_cast<float64>(clouds.Density) * static_cast<float64>(clouds.ExtinctionPerMetre);
    return std::exp(-extinction * factor * step);
}
} // namespace

TEST_CASE("A weather layer's near clouds render alike however far the layer runs on behind them",
          "[render-graph][atmosphere][cloud-layer][gpu]")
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
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = false;
    constexpr float32 SUN_BEHIND = -0.8F;
    constexpr float32 SUN_UP = 0.6F;
    camera.Atmosphere.DirectionToSunWorld = {SUN_BEHIND, SUN_UP, 0};
    constexpr float32 SOLAR_ILLUMINANCE = 8;
    camera.Atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    const renderer::SceneShaderInputs inputs;
    uint64 revision = 0;
    const auto draw = [&](const renderer::CloudLayerDescription& clouds) {
        camera.Atmosphere.Clouds = clouds;
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({},
                                                         {},
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs)) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        return fixture.Pixels;
    };
    // A fully covered 2 km deck as dense as a climate's (about 0.045 per metre, opaque within about 150 m), seen
    // horizontally from its middle. The long layer's path runs about 113 km to its top; the short one's ends at its
    // side 20 km out. Both views are opaque within the first few hundred metres, so they show the same near cloud.
    // A march whose steps followed the path's length would take 128 steps of about 880 m on the long path and light
    // each pixel from a hashed depth in parts of several mean free paths; steps that follow the distance from the
    // camera are the same on both paths.
    constexpr float32 EXTINCTION_PER_METRE = 0.045F;
    constexpr float32 THICKNESS_METRES = 2000;
    constexpr float32 LONG_SIZE_METRES = 400000;
    constexpr float32 SHORT_SIZE_METRES = 40000;
    constexpr float32 FEATURE_METRES = 3000;
    constexpr float32 FULL_COVERAGE = 1;
    const auto makeWeather = [&](float32 sizeXMetres) {
        renderer::CloudLayerDescription clouds = MakeCloudLayer(EXTINCTION_PER_METRE);
        clouds.ThicknessMetres = THICKNESS_METRES;
        clouds.SizeXMetres = sizeXMetres;
        clouds.SizeZMetres = LONG_SIZE_METRES;
        clouds.Weather =
        {
            .IsEnabled = true,
            .Coverage = FULL_COVERAGE,
            .FeatureSizeMetres = FEATURE_METRES,
        };
        return clouds;
    };
    camera.CameraPosition = {0, CLOUD_BASE_METRES + THICKNESS_METRES / 2, 0};
    SetCloudCamera(camera, {1, 0, 0}, {0, 1, 0});
    const StaticArray<uint8, PIXEL_BYTES> clear = draw({});
    const StaticArray<uint8, PIXEL_BYTES> longPath = draw(makeWeather(LONG_SIZE_METRES));
    const StaticArray<uint8, PIXEL_BYTES> shortPath = draw(makeWeather(SHORT_SIZE_METRES));
    constexpr usize RGB_CHANNELS = 3;
    usize cloudyCount = 0;
    usize differenceCount = 0;
    for (usize row = 0; row < HEIGHT; ++row)
    {
        for (usize column = 0; column < WIDTH; ++column)
        {
            for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
            {
                const usize index = GetPixel(column, row) + channel;
                cloudyCount += longPath[index] != clear[index] ? 1 : 0;
                differenceCount += longPath[index] != shortPath[index] ? 1 : 0;
            }
        }
    }
    CAPTURE(cloudyCount, differenceCount);
    CHECK(cloudyCount > 0);
    CHECK(differenceCount == 0);
}

TEST_CASE("A weather layer that stops its march in an opaque cloud hides the Sun's disk behind it",
          "[render-graph][atmosphere][cloud-layer][gpu]")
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
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = false;
    camera.Atmosphere.Celestial.IsEnabled = true;
    camera.Atmosphere.DirectionToSunWorld = {0, 1, 0};
    // Dim enough that the cloud stays below the 8-bit white point, while the disk, about 1.5e4 times brighter, still
    // saturates through a thousandth of it.
    constexpr float32 SOLAR_ILLUMINANCE = 0.25F;
    camera.Atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    const renderer::SceneShaderInputs inputs;
    uint64 revision = 0;
    const auto draw = [&](const renderer::CloudLayerDescription& clouds) {
        camera.Atmosphere.Clouds = clouds;
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({},
                                                         {},
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs)) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        return fixture.Pixels;
    };
    // A fully covered deck as dense as a climate's, about 22 optical depths through its 500 m, seen straight up from
    // below with the Sun's disk filling the centre of the 3-degree view. The march stops inside it once the
    // transmittance falls below a thousandth. The disk must not show through: the centre is no brighter than the
    // cloud at the frame's edge, which lies within 1.5 degrees of the Sun, while the clear sky shows the disk there.
    // The weather map leaves the cloud a little uneven across the frame, and a leak only adds light.
    constexpr float32 EXTINCTION_PER_METRE = 0.045F;
    constexpr float32 FEATURE_METRES = 3000;
    constexpr float32 FULL_COVERAGE = 1;
    renderer::CloudLayerDescription clouds = MakeCloudLayer(EXTINCTION_PER_METRE);
    clouds.Weather =
    {
        .IsEnabled = true,
        .Coverage = FULL_COVERAGE,
        .FeatureSizeMetres = FEATURE_METRES,
    };
    constexpr float32 BELOW_BASE_METRES = 500;
    camera.CameraPosition = {0, CLOUD_BASE_METRES - BELOW_BASE_METRES, 0};
    SetCloudCamera(camera, {0, 1, 0}, {0, 0, 1});
    const StaticArray<uint8, PIXEL_BYTES> clear = draw({});
    const StaticArray<uint8, PIXEL_BYTES> cloudy = draw(clouds);
    constexpr usize RGB_CHANNELS = 3;
    constexpr int32 DISK_CODE_STEP = 32;
    constexpr int32 CLOUD_CODE_TOLERANCE = 4;
    const usize centre = GetPixel(WIDTH / 2, HEIGHT / 2);
    const usize edge = GetPixel(0, HEIGHT / 2);
    for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
    {
        CAPTURE(channel,
                clear[centre + channel],
                clear[edge + channel],
                cloudy[centre + channel],
                cloudy[edge + channel]);
        CHECK(static_cast<int32>(clear[centre + channel]) - static_cast<int32>(clear[edge + channel]) > DISK_CODE_STEP);
        const int32 difference =
            static_cast<int32>(cloudy[centre + channel]) - static_cast<int32>(cloudy[edge + channel]);
        CHECK(difference <= CLOUD_CODE_TOLERANCE);
    }
}

TEST_CASE("Cloud layer shadows the linked Sun by the transmittance of independently marched light rays",
          "[render-graph][atmosphere][cloud-layer][cloud-shadow][gpu]")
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
    // A grey receiver facing +Z, below the layer, seen horizontally from 20 m so the view ray stays under the base.
    constexpr float32 TRIANGLE_HALF_SIZE_METRES = 50;
    fixture.Positions = {{{-TRIANGLE_HALF_SIZE_METRES, -TRIANGLE_HALF_SIZE_METRES, 0},
                          {TRIANGLE_HALF_SIZE_METRES, -TRIANGLE_HALF_SIZE_METRES, 0},
                          {0, TRIANGLE_HALF_SIZE_METRES, 0}}};
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {0.5F, 0.5F, 0.5F};
    material.Emission = {};
    material.ShouldRegisterRasterMeshLight = false;
    // The linked Sun lights red through the Atmosphere; an unlinked green light from the same direction is the
    // control that the cloud must leave alone.
    constexpr float32 SOLAR_ILLUMINANCE = 6;
    constexpr usize LIGHT_COUNT = 2;
    StaticArray<renderer::DirectLight, LIGHT_COUNT> lights{};
    lights[0].SourceId = 1;
    lights[0].Color = {1, 0, 0};
    lights[0].Intensity = SOLAR_ILLUMINANCE;
    lights[1].SourceId = 2;
    lights[1].Color = {0, 1, 0};
    lights[1].Intensity = 1;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    inputs.Lights = {lights.GetData(), lights.GetSize()};
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = true;
    camera.Atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, 0, 0};
    uint64 revision = 0;
    uint64 contentRevision = 1;
    const auto draw = [&]() {
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                         {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs,
                                                         contentRevision)) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        // Each section retains several readbacks. Own their bytes outside its stack frame.
        Array<uint8> pixels;
        REQUIRE(pixels.TryAddRange({fixture.Pixels.GetData(), fixture.Pixels.GetSize()}) == true);
        return pixels;
    };
    constexpr float32 RECEIVER_HEIGHT_METRES = 2;
    constexpr float32 VIEW_DISTANCE_METRES = 20;
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    constexpr usize RED = 0;
    constexpr usize GREEN = 1;
    // Place the receiver and the Sun, and return the frames without the Sun's direct light (ambient sky only), with
    // the clear Sun, and the receiver's world point.
    struct ShadowSetup final
    {
        Array<uint8> Ambient;
        Array<uint8> Clear;
        math::Vector3d ReceiverWorld{};
        math::Vector3d SunWorld{};
    };
    const auto setUp = [&](float32 receiverZ, float32 solarElevationSine) {
        ShadowSetup setup;
        const float32 cosine = std::sqrt(1 - solarElevationSine * solarElevationSine);
        const math::Vector3 sunWorld{0, solarElevationSine, cosine};
        lights[0].Direction = -sunWorld;
        lights[1].Direction = -sunWorld;
        camera.Atmosphere.DirectionToSunWorld = sunWorld;
        fixture.Items[0].MeshToWorld.Translation = {0, RECEIVER_HEIGHT_METRES, receiverZ};
        camera.CameraPosition = {0, RECEIVER_HEIGHT_METRES, receiverZ + VIEW_DISTANCE_METRES};
        SetCloudCamera(camera, {0, 0, -1}, {0, 1, 0});
        camera.Atmosphere.Clouds = {};
        ++contentRevision;
        // Unlinked and dark, the red light leaves only the sky's light on the receiver.
        camera.Atmosphere.SunSourceId = 0;
        lights[0].Intensity = 0;
        setup.Ambient = draw();
        lights[0].Intensity = SOLAR_ILLUMINANCE;
        camera.Atmosphere.SunSourceId = lights[0].SourceId;
        ++contentRevision;
        setup.Clear = draw();
        // The direct term must dwarf the readbacks' rounding, also under the 1.7 degree Sun.
        constexpr int32 SMALLEST_DIRECT_CODES = 50;
        REQUIRE(setup.Clear[pixel + RED] > setup.Ambient[pixel + RED] + SMALLEST_DIRECT_CODES);
        REQUIRE(setup.Clear[pixel + RED] < 250);
        setup.ReceiverWorld = {0, static_cast<float64>(RECEIVER_HEIGHT_METRES), static_cast<float64>(receiverZ)};
        setup.SunWorld = {0, static_cast<float64>(solarElevationSine), static_cast<float64>(cosine)};
        return setup;
    };
    // The receiver's red radiance is ambient + direct * T: compare with the reference transmittance. The readbacks
    // round by half a code each; a weather layer adds the shader's midpoint mean along the light ray.
    const auto checkShadow = [&](const ShadowSetup& setup,
                                 const Array<uint8>& shadowed,
                                 // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the value, then its tolerance.
                                 float64 expectedTransmittance,
                                 float64 relativeTolerance) {
        // The cloud also changes the sky's light on the receiver (SampleAtmosphereEnvironment), so the sky-only frame
        // is drawn again under the same layer; the clear frames give the unshadowed direct term.
        camera.Atmosphere.SunSourceId = 0;
        lights[0].Intensity = 0;
        ++contentRevision;
        const float64 ambient = draw()[pixel + RED];
        lights[0].Intensity = SOLAR_ILLUMINANCE;
        camera.Atmosphere.SunSourceId = lights[0].SourceId;
        ++contentRevision;
        const float64 direct =
            static_cast<float64>(setup.Clear[pixel + RED]) - static_cast<float64>(setup.Ambient[pixel + RED]);
        const float64 expected = ambient + direct * expectedTransmittance;
        const float64 actual = shadowed[pixel + RED];
        CAPTURE(ambient, direct, expectedTransmittance, expected, actual);
        constexpr float64 READBACK_CODES = 2;
        CHECK(math::Abs(actual - expected) <= READBACK_CODES + relativeTolerance * direct);
        CHECK(shadowed[pixel + GREEN] == setup.Clear[pixel + GREEN]);
    };
    constexpr float64 EXACT_TOLERANCE = 0.01;

    SECTION("clear sky, thick cloud and a low Sun")
    {
        constexpr float32 DAY_SINE = 0.5F;
        const ShadowSetup day = setUp(0, DAY_SINE);
        // An empty layer is the clear Sun exactly.
        renderer::CloudLayerDescription clouds = MakeCloudLayer(0.002F);
        clouds.Density = 0;
        camera.Atmosphere.Clouds = clouds;
        CHECK(draw() == day.Clear);
        // Thick cloud: a 1 km light path at 2 / km leaves e^-2 of the Sun.
        clouds.Density = 1;
        camera.Atmosphere.Clouds = clouds;
        const Array<uint8> thick = draw();
        const float64 thickTransmittance = ComputeCloudShadowReference(clouds, day.ReceiverWorld, day.SunWorld);
        REQUIRE(thickTransmittance < 0.2);
        checkShadow(day, thick, thickTransmittance, EXACT_TOLERANCE);
        // Moving the camera along its view re-anchors the layer frame but keeps the receiver and its shadow.
        camera.CameraPosition.Z -= VIEW_DISTANCE_METRES / 2;
        SetCloudCamera(camera, {0, 0, -1}, {0, 1, 0});
        const Array<uint8> closer = draw();
        const int32 moved = static_cast<int32>(closer[pixel + RED]) - static_cast<int32>(thick[pixel + RED]);
        CHECK(moved <= 1);
        CHECK(-moved <= 1);

        // A low Sun crosses 5 km of a thinner layer.
        constexpr float32 LOW_SINE = 0.1F;
        const ShadowSetup low = setUp(0, LOW_SINE);
        clouds = MakeCloudLayer(0.0002F);
        camera.Atmosphere.Clouds = clouds;
        const float64 lowTransmittance = ComputeCloudShadowReference(clouds, low.ReceiverWorld, low.SunWorld);
        REQUIRE(lowTransmittance > 0.2);
        REQUIRE(lowTransmittance < 0.6);
        checkShadow(low, draw(), lowTransmittance, EXACT_TOLERANCE);
    }

    SECTION("beyond the cloud shadow map")
    {
        // A 1.7 degree Sun enters the base about 33 km away, past the map's half-width
        // (LUDUS_CLOUD_SHADOW_MAP_SIZE * LUDUS_CLOUD_SHADOW_MAP_TEXEL_METRES / 2). The receiver then takes the
        // mean-cover fallback, exact for a homogeneous layer that covers the whole light ray.
        constexpr float32 LOW_SINE = 0.03F;
        const ShadowSetup low = setUp(0, LOW_SINE);
        renderer::CloudLayerDescription clouds = MakeCloudLayer(0.00005F);
        clouds.SizeXMetres = renderer::CloudLayerDescription::MAX_SIZE_METRES;
        clouds.SizeZMetres = renderer::CloudLayerDescription::MAX_SIZE_METRES;
        camera.Atmosphere.Clouds = clouds;
        const float64 entryMetres = static_cast<float64>(CLOUD_BASE_METRES - RECEIVER_HEIGHT_METRES) *
                                    std::sqrt(1 - static_cast<float64>(LOW_SINE * LOW_SINE)) /
                                    static_cast<float64>(LOW_SINE);
        REQUIRE(entryMetres > LUDUS_CLOUD_SHADOW_MAP_SIZE * LUDUS_CLOUD_SHADOW_MAP_TEXEL_METRES / 2);
        const float64 transmittance = ComputeCloudShadowReference(clouds, low.ReceiverWorld, low.SunWorld);
        REQUIRE(transmittance > 0.2);
        REQUIRE(transmittance < 0.8);
        checkShadow(low, draw(), transmittance, EXACT_TOLERANCE);
    }

    SECTION("footprint edge")
    {
        // The light ray leaves through the layer's +Z side halfway up, so only part of the slab shadows the receiver.
        constexpr float32 DAY_SINE = 0.5F;
        const float32 cotangent = std::sqrt(1 - DAY_SINE * DAY_SINE) / DAY_SINE;
        const float32 receiverZ = CLOUD_HALF_SIZE_METRES -
                                  (CLOUD_BASE_METRES + CLOUD_THICKNESS_METRES / 2 - RECEIVER_HEIGHT_METRES) * cotangent;
        const ShadowSetup edge = setUp(receiverZ, DAY_SINE);
        const renderer::CloudLayerDescription clouds = MakeCloudLayer(0.002F);
        camera.Atmosphere.Clouds = clouds;
        const float64 edgeTransmittance = ComputeCloudShadowReference(clouds, edge.ReceiverWorld, edge.SunWorld);
        const float64 fullTransmittance =
            std::exp(-0.002 * static_cast<float64>(CLOUD_THICKNESS_METRES) / static_cast<float64>(DAY_SINE));
        CHECK(edgeTransmittance > fullTransmittance * 2);
        checkShadow(edge, draw(), edgeTransmittance, EXACT_TOLERANCE);
    }

    SECTION("a compact density profile")
    {
        constexpr float32 DAY_SINE = 0.5F;
        const ShadowSetup day = setUp(0, DAY_SINE);
        renderer::CloudLayerDescription clouds = MakeCloudLayer(0.002F);
        clouds.Validation.ShouldUseSmoothDensity = true;
        camera.Atmosphere.Clouds = clouds;
        constexpr float64 MAXIMUM_DISTANCE_METRES = 5000;
        const float64 transmittance =
            IntegrateCloudDensityReference(clouds, day.ReceiverWorld, day.SunWorld, MAXIMUM_DISTANCE_METRES);
        REQUIRE(transmittance > 0.6);
        REQUIRE(transmittance < 0.8);
        checkShadow(day, draw(), transmittance, EXACT_TOLERANCE);
    }

    SECTION("a moving weather shadow")
    {
        constexpr float32 DAY_SINE = 0.5F;
        const ShadowSetup day = setUp(0, DAY_SINE);
        constexpr float32 FEATURE_METRES = 3000;
        constexpr float32 COVERAGE = 0.5F;
        renderer::CloudLayerDescription clouds = MakeCloudLayer(0.002F);
        clouds.Weather =
        {
            .IsEnabled = true,
            .Coverage = COVERAGE,
            .Type = 0,
            .FeatureSizeMetres = FEATURE_METRES,
            .DisplacementXMetres = 0,
            .DisplacementZMetres = 0,
        };
        // Find two wind displacements whose shadows differ clearly, then compare each with the dense reference.
        constexpr float64 SEARCH_STEP_METRES = 0.173 * static_cast<float64>(FEATURE_METRES);
        constexpr usize SEARCH_LIMIT = 4096;
        constexpr float64 DISTINCT_TRANSMITTANCE = 0.15;
        float64 firstTransmittance = -1;
        float64 firstDisplacement = 0;
        float64 secondTransmittance = -1;
        float64 secondDisplacement = 0;
        for (usize i = 0; i < SEARCH_LIMIT && secondTransmittance < 0; ++i)
        {
            clouds.Weather.DisplacementXMetres = static_cast<float64>(i) * SEARCH_STEP_METRES;
            const float64 transmittance = ComputeCloudWeatherShadowReference(clouds, day.ReceiverWorld, day.SunWorld);
            if (firstTransmittance < 0 && transmittance > 0.25 && transmittance < 0.75)
            {
                firstTransmittance = transmittance;
                firstDisplacement = clouds.Weather.DisplacementXMetres;
            }
            else if (firstTransmittance >= 0 && math::Abs(transmittance - firstTransmittance) > DISTINCT_TRANSMITTANCE)
            {
                secondTransmittance = transmittance;
                secondDisplacement = clouds.Weather.DisplacementXMetres;
            }
        }
        REQUIRE(secondTransmittance >= 0);
        // The shader averages the map at LUDUS_CLOUD_LAYER_SHADOW_STEPS midpoints of the light ray, within readback
        // rounding of the dense march on Apple M5; half a percent of the direct light covers other GPUs' float32.
        constexpr float64 WEATHER_TOLERANCE = 0.005;
        clouds.Weather.DisplacementXMetres = firstDisplacement;
        camera.Atmosphere.Clouds = clouds;
        checkShadow(day, draw(), firstTransmittance, WEATHER_TOLERANCE);
        clouds.Weather.DisplacementXMetres = secondDisplacement;
        camera.Atmosphere.Clouds = clouds;
        checkShadow(day, draw(), secondTransmittance, WEATHER_TOLERANCE);
    }
}

TEST_CASE("Cloud layer and air dim the Atmosphere's Moon on surfaces as they dim the Sun",
          "[render-graph][atmosphere][cloud-layer][cloud-shadow][gpu]")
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
    // The Sun case's grey receiver facing +Z below the layer, seen horizontally from 20 m.
    constexpr float32 TRIANGLE_HALF_SIZE_METRES = 50;
    fixture.Positions = {{{-TRIANGLE_HALF_SIZE_METRES, -TRIANGLE_HALF_SIZE_METRES, 0},
                          {TRIANGLE_HALF_SIZE_METRES, -TRIANGLE_HALF_SIZE_METRES, 0},
                          {0, TRIANGLE_HALF_SIZE_METRES, 0}}};
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {0.5F, 0.5F, 0.5F};
    material.Emission = {};
    material.ShouldRegisterRasterMeshLight = false;
    // The Atmosphere's Moon lights red from above the air; an unlinked green light from the same direction is the
    // control that the cloud must leave alone. The Sun has no light in the scene.
    constexpr float32 LUNAR_ILLUMINANCE = 6;
    constexpr usize LIGHT_COUNT = 2;
    StaticArray<renderer::DirectLight, LIGHT_COUNT> lights{};
    lights[0].SourceId = 1;
    lights[0].Color = {1, 0, 0};
    lights[0].Intensity = LUNAR_ILLUMINANCE;
    lights[1].SourceId = 2;
    lights[1].Color = {0, 1, 0};
    lights[1].Intensity = 1;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    inputs.Lights = {lights.GetData(), lights.GetSize()};
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = true;
    camera.Atmosphere.SolarIlluminance = {LUNAR_ILLUMINANCE, 0, 0};
    camera.Atmosphere.SunSourceId = 3;
    camera.Atmosphere.LunarIlluminance = {LUNAR_ILLUMINANCE, 0, 0};
    uint64 revision = 0;
    uint64 contentRevision = 1;
    const auto draw = [&]() {
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                         {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs,
                                                         contentRevision)) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        Array<uint8> pixels;
        REQUIRE(pixels.TryAddRange({fixture.Pixels.GetData(), fixture.Pixels.GetSize()}) == true);
        return pixels;
    };
    constexpr float32 RECEIVER_HEIGHT_METRES = 2;
    constexpr float32 VIEW_DISTANCE_METRES = 20;
    constexpr float32 MOON_SINE = 0.5F;
    const float32 moonCosine = std::sqrt(1 - MOON_SINE * MOON_SINE);
    const math::Vector3 moonWorld{0, MOON_SINE, moonCosine};
    const math::Vector3d receiverWorld{0, static_cast<float64>(RECEIVER_HEIGHT_METRES), 0};
    const math::Vector3d wideMoonWorld{0, static_cast<float64>(MOON_SINE), static_cast<float64>(moonCosine)};
    lights[0].Direction = -moonWorld;
    lights[1].Direction = -moonWorld;
    camera.Atmosphere.Celestial.DirectionToMoonWorld = moonWorld;
    fixture.Items[0].MeshToWorld.Translation = {0, RECEIVER_HEIGHT_METRES, 0};
    camera.CameraPosition = {0, RECEIVER_HEIGHT_METRES, VIEW_DISTANCE_METRES};
    SetCloudCamera(camera, {0, 0, -1}, {0, 1, 0});
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    constexpr usize RED = 0;
    constexpr usize GREEN = 1;
    // The frames without the Moon's direct light (sky only) and with the linked Moon under a layer.
    const auto drawAmbient = [&]() {
        // Keep moonlit air and sky in both frames. Remove just the direct light from the input list.
        camera.Atmosphere.MoonSourceId = lights[0].SourceId;
        inputs.Lights = {&lights[1], 1};
        ++contentRevision;
        Array<uint8> ambient = draw();
        inputs.Lights = {lights.GetData(), lights.GetSize()};
        ++contentRevision;
        return ambient;
    };
    // Place the Sun and return the clear sky's frames: sky only and with the linked Moon.
    struct MoonSetup final
    {
        Array<uint8> Ambient;
        Array<uint8> Clear;
    };
    const auto setUp = [&](math::Vector3 sunWorld) {
        camera.Atmosphere.DirectionToSunWorld = sunWorld;
        camera.Atmosphere.Clouds = {};
        MoonSetup setup;
        setup.Ambient = drawAmbient();
        setup.Clear = draw();
        constexpr int32 SMALLEST_DIRECT_CODES = 50;
        REQUIRE(setup.Clear[pixel + RED] > setup.Ambient[pixel + RED] + SMALLEST_DIRECT_CODES);
        REQUIRE(setup.Clear[pixel + RED] < 250);
        return setup;
    };
    // The receiver's red radiance is ambient + direct * T, as in the Sun case.
    const auto checkShadow = [&](const MoonSetup& setup,
                                 const Array<uint8>& shadowed,
                                 // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the value, then its tolerance.
                                 float64 expectedTransmittance,
                                 float64 relativeTolerance) {
        const float64 ambient = drawAmbient()[pixel + RED];
        const float64 direct =
            static_cast<float64>(setup.Clear[pixel + RED]) - static_cast<float64>(setup.Ambient[pixel + RED]);
        const float64 expected = ambient + direct * expectedTransmittance;
        const float64 actual = shadowed[pixel + RED];
        CAPTURE(ambient, direct, expectedTransmittance, expected, actual);
        constexpr float64 READBACK_CODES = 2;
        CHECK(math::Abs(actual - expected) <= READBACK_CODES + relativeTolerance * direct);
        CHECK(shadowed[pixel + GREEN] == setup.Clear[pixel + GREEN]);
    };
    constexpr float64 EXACT_TOLERANCE = 0.01;
    // Thirty degrees below the horizon the Sun lights neither the receiver nor the sky noticeably.
    const math::Vector3 nightSunWorld{0, -MOON_SINE, moonCosine};

    SECTION("a full deck at night leaves exp(-tau / mu) of the moonlight")
    {
        const MoonSetup night = setUp(nightSunWorld);
        // The air dims the linked Moon as it dims the Sun: the unlinked light arrives with its own, larger value.
        camera.Atmosphere.MoonSourceId = 0;
        ++contentRevision;
        const Array<uint8> unlinked = draw();
        // Unlinking also removes the lunar sky. Compare the direct contributions alone.
        CHECK(unlinked[pixel + RED] > night.Clear[pixel + RED] - night.Ambient[pixel + RED]);
        camera.Atmosphere.MoonSourceId = lights[0].SourceId;
        ++contentRevision;
        // A 1 km light path at 1 / km: tau = 0.5 through the deck's thickness, over mu = 0.5.
        const renderer::CloudLayerDescription clouds = MakeCloudLayer(0.001F);
        camera.Atmosphere.Clouds = clouds;
        const Array<uint8> overcast = draw();
        const float64 transmittance =
            std::exp(-static_cast<float64>(clouds.ExtinctionPerMetre) * static_cast<float64>(CLOUD_THICKNESS_METRES) /
                     static_cast<float64>(MOON_SINE));
        CHECK(math::Abs(ComputeCloudShadowReference(clouds, receiverWorld, wideMoonWorld) - transmittance) < 1e-12);
        checkShadow(night, overcast, transmittance, EXACT_TOLERANCE);
        // Without its Moon the deck leaves the unlinked light whole, as it leaves the green control light.
        camera.Atmosphere.MoonSourceId = 0;
        ++contentRevision;
        CHECK(draw()[pixel + RED] > unlinked[pixel + RED] - 2);
    }

    SECTION("a weather deck's moonlit shadow at night follows the cloud shadow map")
    {
        // At night the cloud shadow map follows the Moon, so a broken deck's shadow matches each light ray, not the
        // mean cover.
        const MoonSetup night = setUp(nightSunWorld);
        constexpr float32 FEATURE_METRES = 3000;
        constexpr float32 COVERAGE = 0.5F;
        renderer::CloudLayerDescription clouds = MakeCloudLayer(0.002F);
        clouds.Weather =
        {
            .IsEnabled = true,
            .Coverage = COVERAGE,
            .Type = 0,
            .FeatureSizeMetres = FEATURE_METRES,
            .DisplacementXMetres = 0,
            .DisplacementZMetres = 0,
        };
        constexpr float64 SEARCH_STEP_METRES = 0.173 * static_cast<float64>(FEATURE_METRES);
        constexpr usize SEARCH_LIMIT = 4096;
        constexpr float64 DISTINCT_TRANSMITTANCE = 0.15;
        float64 firstTransmittance = -1;
        float64 firstDisplacement = 0;
        float64 secondTransmittance = -1;
        float64 secondDisplacement = 0;
        for (usize i = 0; i < SEARCH_LIMIT && secondTransmittance < 0; ++i)
        {
            clouds.Weather.DisplacementXMetres = static_cast<float64>(i) * SEARCH_STEP_METRES;
            const float64 transmittance = ComputeCloudWeatherShadowReference(clouds, receiverWorld, wideMoonWorld);
            if (firstTransmittance < 0 && transmittance > 0.25 && transmittance < 0.75)
            {
                firstTransmittance = transmittance;
                firstDisplacement = clouds.Weather.DisplacementXMetres;
            }
            else if (firstTransmittance >= 0 && math::Abs(transmittance - firstTransmittance) > DISTINCT_TRANSMITTANCE)
            {
                secondTransmittance = transmittance;
                secondDisplacement = clouds.Weather.DisplacementXMetres;
            }
        }
        REQUIRE(secondTransmittance >= 0);
        constexpr float64 WEATHER_TOLERANCE = 0.005;
        clouds.Weather.DisplacementXMetres = firstDisplacement;
        camera.Atmosphere.Clouds = clouds;
        checkShadow(night, draw(), firstTransmittance, WEATHER_TOLERANCE);
        clouds.Weather.DisplacementXMetres = secondDisplacement;
        camera.Atmosphere.Clouds = clouds;
        checkShadow(night, draw(), secondTransmittance, WEATHER_TOLERANCE);
    }

    SECTION("a daytime Moon takes the map's mean-cover estimate, exact under a homogeneous deck")
    {
        // The Sun, up on the other side, keeps the map; the Moon's ray still crosses the full deck.
        const MoonSetup day = setUp({0, MOON_SINE, -moonCosine});
        const renderer::CloudLayerDescription clouds = MakeCloudLayer(0.001F);
        camera.Atmosphere.Clouds = clouds;
        const float64 transmittance = ComputeCloudShadowReference(clouds, receiverWorld, wideMoonWorld);
        REQUIRE(transmittance < 0.5);
        checkShadow(day, draw(), transmittance, EXACT_TOLERANCE);
    }
}

TEST_CASE("Moonlight scatters in clear air, aerial perspective and diffuse skylight",
          "[render-graph][atmosphere][moonlight][gpu][reference-compute]")
{
    // Isolate atmospheric light. No disk, clouds, stars, direct lights or solar illuminance.
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    camera.CameraPosition = {0, CLOUD_CAMERA_HEIGHT_METRES, 0};
    constexpr math::Vector3 RAY_WORLD{0, 0, -1};
    SetCloudCamera(camera, RAY_WORLD, {0, 1, 0});
    renderer::AtmosphereDescription& atmosphere = camera.Atmosphere;
    atmosphere.DirectionToSunWorld = {0, -1, 0};
    atmosphere.Celestial.DirectionToMoonWorld = {0, 0.6F, -0.8F};
    constexpr uint64 MOON_SOURCE = 2;
    constexpr math::Vector3 ILLUMINANCE{2, 3, 4};
    atmosphere.LunarIlluminance = ILLUMINANCE;
    constexpr float32 NEAR_METRES = 20;
    constexpr float32 DISTANCE_METRES = 10000;
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    scene.SetBackdrop(-RAY_WORLD, NEAR_METRES, {});
    const StaticArray<uint8, PIXEL_BYTES> moonless = scene.Draw({});
    atmosphere.MoonSourceId = MOON_SOURCE;
    atmosphere.LunarIlluminance = {};
    CHECK(scene.Draw({}) == moonless);
    atmosphere.LunarIlluminance = ILLUMINANCE;
    const StaticArray<uint8, PIXEL_BYTES> sky = scene.Draw({});

    scene.SetBackdrop(RAY_WORLD, DISTANCE_METRES, {});
    camera.LightingView = renderer::DeferredLightingView::AerialPerspective;
    const StaticArray<uint8, PIXEL_BYTES> haze = scene.Draw({});
    constexpr float64 HEIGHT_KILOMETRES = static_cast<float64>(CLOUD_CAMERA_HEIGHT_METRES) / CLOUD_METRES_PER_KILOMETRE;
    constexpr float64 DISTANCE_KILOMETRES = static_cast<float64>(DISTANCE_METRES) / CLOUD_METRES_PER_KILOMETRE;
    constexpr math::Vector3d MOON_WORLD{0, 0.6, -0.8};
    constexpr usize CHANNELS = 3;
    constexpr float64 READBACK_STEP = 1.0 / 255;
    for (usize channel = 0; channel < CHANNELS; ++channel)
    {
        const float64 illuminance = GetCloudChannel(ILLUMINANCE, channel);
        const float64 expectedSky =
            illuminance * IntegrateEarthSky(HEIGHT_KILOMETRES, ToDouble(RAY_WORLD), MOON_WORLD, channel).Radiance;
        const float64 expectedHaze =
            illuminance * IntegrateEarthSkySegment({0, EARTH_GROUND_RADIUS_KILOMETRES + HEIGHT_KILOMETRES, 0},
                                                   ToDouble(RAY_WORLD),
                                                   MOON_WORLD,
                                                   channel,
                                                   DISTANCE_KILOMETRES)
                              .Radiance;
        CAPTURE(channel, expectedSky, expectedHaze, sky[pixel + channel], haze[pixel + channel]);
        REQUIRE(expectedSky < 1);
        REQUIRE(expectedHaze > 2 * READBACK_STEP);
        // Allow the RGBA8 readback and interpolation of the half-precision tables, plus the shorter view march.
        CHECK(math::Abs(sky[pixel + channel] * READBACK_STEP - expectedSky) <= READBACK_STEP + 0.03 * expectedSky);
        CHECK(math::Abs(haze[pixel + channel] * READBACK_STEP - expectedHaze) <= READBACK_STEP + 0.03 * expectedHaze);
        CHECK(moonless[pixel + channel] == 0);
    }

    // The diffuse view excludes direct light and haze. Turning the Moon off must invalidate the environment.
    scene.Material.BaseColor = {1, 1, 1};
    scene.SetBackdrop(RAY_WORLD, NEAR_METRES, {});
    camera.LightingView = renderer::DeferredLightingView::SkyDiffuse;
    constexpr usize BLUE = 2;
    CHECK(scene.Draw({})[pixel + BLUE] > 0);
    atmosphere.MoonSourceId = 0;
    CHECK(scene.Draw({})[pixel + BLUE] == 0);

    atmosphere.DirectionToSunWorld = {0, 1, 0};
    atmosphere.SolarIlluminance = {1, 1, 1};
    camera.LightingView = renderer::DeferredLightingView::Final;
    const StaticArray<uint8, PIXEL_BYTES> day = scene.Draw({});
    atmosphere.MoonSourceId = MOON_SOURCE;
    CHECK(scene.Draw({}) == day);
}

TEST_CASE("Cloud layer scatters the Atmosphere's Moon at night as it scatters the Sun in the sky and before surfaces",
          "[render-graph][atmosphere][cloud-layer][gpu][reference-compute]")
{
    // The Sun is at the nadir, so neither the air nor the layer sees it, and the Atmosphere's Moon stands where the
    // Sun of the composition test stands by day. The layer's moonlit radiance then follows the same independent
    // reference with the Moon's direction and illuminance in place of the Sun's for both air and cloud.
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    constexpr float32 DIAGONAL_COMPONENT = 0.70710678F;
    const math::Vector3 moonWorld{DIAGONAL_COMPONENT, DIAGONAL_COMPONENT, 0};
    const math::Vector3 nightSunWorld{0, -1, 0};
    // Bright enough for the moonlit probes to sit well above the readback's quantization, like the Sun's.
    constexpr float32 LUNAR_ILLUMINANCE = 8;
    constexpr uint64 SUN_SOURCE_ID = 1;
    constexpr uint64 MOON_SOURCE_ID = 2;
    camera.Atmosphere.SunSourceId = SUN_SOURCE_ID;
    camera.Atmosphere.SolarIlluminance = {LUNAR_ILLUMINANCE, LUNAR_ILLUMINANCE, LUNAR_ILLUMINANCE};
    camera.Atmosphere.DirectionToSunWorld = nightSunWorld;
    camera.Atmosphere.LunarIlluminance = {LUNAR_ILLUMINANCE, LUNAR_ILLUMINANCE, LUNAR_ILLUMINANCE};
    camera.Atmosphere.Celestial.DirectionToMoonWorld = moonWorld;
    struct MoonProbe final
    {
        const char* Name;
        math::Vector3 EyeWorld;
        math::Vector3 TargetWorld;
        float32 ExtinctionPerMetre;
        bool HasSurface;
    };
    constexpr float32 CLOUD_MIDDLE_METRES = CLOUD_BASE_METRES + CLOUD_THICKNESS_METRES / 2;
    constexpr float32 HORIZON_METRES = 30000;
    constexpr StaticArray<MoonProbe, 3> PROBES{{
        {"zenith", {0, CLOUD_CAMERA_HEIGHT_METRES, 0}, {0, CLOUD_MIDDLE_METRES, 0}, 0.001F, false},
        {"oblique", {0, CLOUD_CAMERA_HEIGHT_METRES, 0}, {0, CLOUD_MIDDLE_METRES, -CLOUD_MIDDLE_METRES}, 0.001F, false},
        // The deferred resolve composes the layer in front of a black surface beyond it instead of the sky's display.
        {"horizon at 30 km before a surface",
         {0, CLOUD_CAMERA_HEIGHT_METRES, CLOUD_HALF_SIZE_METRES + HORIZON_METRES},
         {0, CLOUD_MIDDLE_METRES, 0},
         0.0002F,
         true},
    }};
    // Beyond the layer's exit along the horizon probe, about 60 km away, and well inside the far plane.
    constexpr float32 SURFACE_METRES = 65000;
    constexpr float32 BEHIND_METRES = 100;
    constexpr usize RGB_CHANNELS = 3;
    constexpr float64 READBACK_STEP = 1.0 / 255;
    constexpr usize AIR_STEPS = 2048;
    constexpr usize AIR_SOLAR_STEPS = 256;
    // Codes by which a moonlit probe must exceed the same layer without the Moon.
    constexpr int32 SMALLEST_MOONLIT_CODES = 20;
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    for (const MoonProbe& probe : PROBES)
    {
        camera.CameraPosition = probe.EyeWorld;
        math::Vector3 directionWorld;
        REQUIRE(math::TryNormalize(probe.TargetWorld - probe.EyeWorld, directionWorld) == math::MathStatus::Success);
        SetCloudCamera(camera,
                       directionWorld,
                       math::Abs(directionWorld.Y) > 0.9F ? math::Vector3{0, 0, -1} : math::Vector3{0, 1, 0});
        // A sky probe keeps the black surface behind the camera.
        scene.SetBackdrop(probe.HasSurface == true ? directionWorld : -directionWorld,
                          probe.HasSurface == true ? SURFACE_METRES : BEHIND_METRES,
                          {});
        camera.Atmosphere.MoonSourceId = MOON_SOURCE_ID;
        const StaticArray<uint8, PIXEL_BYTES> clear = scene.Draw({});
        const renderer::CloudLayerDescription clouds = MakeCloudLayer(probe.ExtinctionPerMetre);
        camera.Atmosphere.MoonSourceId = 0;
        const StaticArray<uint8, PIXEL_BYTES> moonless = scene.Draw(clouds);
        camera.Atmosphere.MoonSourceId = MOON_SOURCE_ID;
        const StaticArray<uint8, PIXEL_BYTES>& moonlit = scene.Draw(clouds);
        const math::Vector3d eyeWorld = ToDouble(probe.EyeWorld);
        const math::Vector3d rayWorld = ToDouble(directionWorld) * (1 / math::Length(ToDouble(directionWorld)));
        const math::Vector3d moonDirectionWorld = ToDouble(moonWorld) * (1 / math::Length(ToDouble(moonWorld)));
        const math::Vector3d eyeKilometres{eyeWorld.X / CLOUD_METRES_PER_KILOMETRE,
                                           EARTH_GROUND_RADIUS_KILOMETRES + eyeWorld.Y / CLOUD_METRES_PER_KILOMETRE,
                                           eyeWorld.Z / CLOUD_METRES_PER_KILOMETRE};
        for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
        {
            const CloudReference cloud =
                IntegrateCloudReference(clouds, eyeWorld, rayWorld, moonDirectionWorld, channel);
            REQUIRE(cloud.IsHit == true);
            const EarthSkyIntegral air = IntegrateEarthSkySegment(eyeKilometres,
                                                                  rayWorld,
                                                                  moonDirectionWorld,
                                                                  channel,
                                                                  cloud.EntryMetres / CLOUD_METRES_PER_KILOMETRE,
                                                                  AIR_STEPS,
                                                                  AIR_SOLAR_STEPS);
            // The Sun and the Moon have the same illuminance, so it scales both the air's and the layer's light.
            const float64 illuminance = static_cast<float64>(LUNAR_ILLUMINANCE);
            const float64 clearRadiance = clear[pixel + channel] * READBACK_STEP;
            const float64 airRadiance = illuminance * air.Radiance;
            const float64 cloudRadiance = illuminance * cloud.Radiance;
            const float64 expected = airRadiance + air.Transmittance * cloudRadiance +
                                     cloud.Transmittance * math::Max(clearRadiance - airRadiance, 0.0);
            const float64 actual = moonlit[pixel + channel] * READBACK_STEP;
            const float64 absoluteError = math::Abs(actual - expected);
            CAPTURE(probe.Name,
                    channel,
                    clearRadiance,
                    airRadiance,
                    air.Transmittance,
                    cloudRadiance,
                    cloud.Transmittance,
                    expected,
                    actual,
                    absoluteError,
                    moonless[pixel + channel]);
            CHECK(airRadiance > 0);
            REQUIRE(expected < 1);
            // Half a code of rounding in each of the two readbacks, plus the shader's 32 view steps, the
            // transmittance table's interpolation and its 16-step air segment in front of the layer, as for the Sun.
            CHECK(absoluteError <= READBACK_STEP + 0.03 * expected);
            CHECK(static_cast<int32>(moonlit[pixel + channel]) >
                  static_cast<int32>(moonless[pixel + channel]) + SMALLEST_MOONLIT_CODES);
        }
    }

    // By day the layer leaves the Moon out, so its pixels are the Moon-free frame's.
    {
        const MoonProbe& probe = PROBES[1];
        camera.CameraPosition = probe.EyeWorld;
        math::Vector3 directionWorld;
        REQUIRE(math::TryNormalize(probe.TargetWorld - probe.EyeWorld, directionWorld) == math::MathStatus::Success);
        SetCloudCamera(camera, directionWorld, {0, 1, 0});
        scene.SetBackdrop(-directionWorld, BEHIND_METRES, {});
        // The Sun is up behind the Moon's half of the sky; the Moon still stands above the layer.
        camera.Atmosphere.DirectionToSunWorld = {-DIAGONAL_COMPONENT, DIAGONAL_COMPONENT, 0};
        const renderer::CloudLayerDescription clouds = MakeCloudLayer(probe.ExtinctionPerMetre);
        camera.Atmosphere.MoonSourceId = 0;
        const StaticArray<uint8, PIXEL_BYTES> moonless = scene.Draw(clouds);
        REQUIRE(moonless[pixel] > 0);
        camera.Atmosphere.MoonSourceId = MOON_SOURCE_ID;
        CHECK(scene.Draw(clouds) == moonless);
    }
}

TEST_CASE("Cloud shadow cost on a sunlit ground that fills a 1080p view",
          "[render-graph][atmosphere][cloud-shadow][gpu][benchmark]")
{
    // LUDUS_RENDERER_BENCHMARK only: variant 0 (printed as "slang") draws without a cloud layer, variant 1 ("lusl")
    // with a weather layer whose shadow every pixel evaluates. The camera looks straight down from below the layer,
    // so view rays never cross it and the difference is the per-pixel shadow.
    if (IsRecipeBenchmark() == false)
    {
        return;
    }
    RhiGuard session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = true;
    rhi::StartupInfo failure;
    REQUIRE(rhi::CreateDevice({},
                              { .Width = ATMOSPHERE_BENCHMARK_WIDTH, .Height = ATMOSPHERE_BENCHMARK_HEIGHT },
                              description,
                              device,
                              surface,
                              &failure) == rhi::DeviceStatus::Ready);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    renderer::RenderGraph graph;
    const auto poll = [&](rhi::RasterStatus status) {
        while (status == rhi::RasterStatus::Pending)
        {
            threading::SleepFor(timing::Milliseconds(1));
            status = graph.Poll();
        }
        return status;
    };
    REQUIRE(poll(graph.Initialize(device,
                                  package->GetPlan(),
                                  programs,
                                  nullptr,
                                  ATMOSPHERE_BENCHMARK_WIDTH,
                                  ATMOSPHERE_BENCHMARK_HEIGHT)) == rhi::RasterStatus::Ready);
    constexpr float32 GROUND_HALF_SIZE_METRES = 100000;
    const StaticArray<math::Vector3, VERTEX_COUNT> positions{{{-GROUND_HALF_SIZE_METRES, 0, GROUND_HALF_SIZE_METRES},
                                                              {GROUND_HALF_SIZE_METRES, 0, GROUND_HALF_SIZE_METRES},
                                                              {0, 0, -GROUND_HALF_SIZE_METRES}}};
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 1, 0}, {0, 1, 0}, {0, 1, 0}}};
    const StaticArray<uint32, INDEX_COUNT> indices{{0, 1, 2}};
    StaticArray<renderer::RenderGraphMesh, TABLE_COUNT> meshes{};
    meshes[0].Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    meshes[0].MaterialBindings = {&materialIndex, 1};
    StaticArray<renderer::RenderGraphItem, TABLE_COUNT> items{};
    items[0].SourceId = 1;
    renderer::SceneShaderMaterial material;
    material.BaseColor = {0.5F, 0.5F, 0.5F};
    material.ShouldRegisterRasterMeshLight = false;
    const math::Vector3 sunWorld = Normalize({0, 0.5F, 0.866F});
    StaticArray<renderer::DirectLight, 1> lights{};
    lights[0].SourceId = 1;
    lights[0].Color = {1, 1, 1};
    lights[0].Intensity = 1;
    lights[0].Direction = -sunWorld;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    inputs.Lights = {lights.GetData(), lights.GetSize()};
    renderer::ViewDescription camera;
    constexpr float32 CAMERA_HEIGHT_METRES = 200;
    constexpr float32 FIELD_OF_VIEW_RADIANS = 1;
    constexpr float32 NEAR_METRES = 1;
    constexpr float32 FAR_METRES = 10000;
    camera.CameraPosition = {0, CAMERA_HEIGHT_METRES, 0};
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    REQUIRE(math::TryLookAt(camera.CameraPosition, {0, 0, 0}, {0, 0, -1}, worldToView) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(FIELD_OF_VIEW_RADIANS,
                                         static_cast<float32>(ATMOSPHERE_BENCHMARK_WIDTH) / ATMOSPHERE_BENCHMARK_HEIGHT,
                                         NEAR_METRES,
                                         FAR_METRES,
                                         viewToClip) == math::MathStatus::Success);
    camera.Depth = renderer::DepthConvention::ReverseZ;
    camera.CameraForward = {0, -1, 0};
    camera.WorldToClip = viewToClip * worldToView;
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = true;
    camera.Atmosphere.SolarIlluminance = {1, 1, 1};
    camera.Atmosphere.DirectionToSunWorld = sunWorld;
    camera.Atmosphere.SunSourceId = lights[0].SourceId;
    renderer::CloudLayerDescription shadowing = MakeCloudLayer(0.002F);
    shadowing.SizeXMetres = renderer::CloudLayerWeather::MAX_LAYER_SIZE_METRES;
    shadowing.SizeZMetres = renderer::CloudLayerWeather::MAX_LAYER_SIZE_METRES;
    shadowing.Weather =
    {
        .IsEnabled = true,
        .Coverage = 0.5F,
        .Type = 0.5F,
        .FeatureSizeMetres = renderer::CloudLayerWeather::DEFAULT_FEATURE_SIZE_METRES,
        .DisplacementXMetres = 0,
        .DisplacementZMetres = 0,
    };
    uint64 revision = 0;
    RunRecipeAbTiming(
        device,
        "cloud_shadow_ground",
        ATMOSPHERE_BENCHMARK_WIDTH,
        ATMOSPHERE_BENCHMARK_HEIGHT,
        [&](usize variant) {
            camera.Atmosphere.Clouds = variant == 0 ? renderer::CloudLayerDescription{} : shadowing;
            renderer::RenderGraphReport report;
            REQUIRE(poll(graph.Update({meshes.GetData(), meshes.GetSize()},
                                      {items.GetData(), items.GetSize()},
                                      {&camera, 1},
                                      ++revision,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      report,
                                      &inputs,
                                      1)) == rhi::RasterStatus::Ready);
            rhi::SubmissionToken submission;
            REQUIRE(graph.Render(surface, ATMOSPHERE_BENCHMARK_WIDTH, ATMOSPHERE_BENCHMARK_HEIGHT, submission) ==
                    rhi::RasterStatus::Ready);
            rhi::RasterStatus status = rhi::GetStatus(device, submission);
            while (status == rhi::RasterStatus::Pending)
            {
                REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
                status = rhi::GetStatus(device, submission);
            }
            REQUIRE(status == rhi::RasterStatus::Ready);
        });
}

namespace
{
/// Binary64 length of a ray from originWorld (anchor at the origin, +Y up) inside the cloud layer's footprint and
/// height range. A curved layer bounds the altitude y + (x^2 + z^2) / (2 R) instead of y, solved as quadratics with
/// the part below the base splitting the interval, of which the first piece counts (renderer_cloud_layer.slang).
float64 ComputeCloudCrossingReference(const renderer::CloudLayerDescription& clouds,
                                      const math::Vector3d& originWorld,
                                      const math::Vector3d& directionWorld,
                                      bool isCurved)
{
    constexpr float64 UNBOUNDED_METRES = 1e7;
    const float64 halfX = static_cast<float64>(clouds.SizeXMetres) * 0.5;
    const float64 halfZ = static_cast<float64>(clouds.SizeZMetres) * 0.5;
    const float64 base = static_cast<float64>(clouds.BaseHeightMetres);
    const float64 top = base + static_cast<float64>(clouds.ThicknessMetres);
    CloudInterval box;
    if (ClipCloudReference(originWorld,
                           directionWorld,
                           {-halfX, isCurved == true ? -UNBOUNDED_METRES : base, -halfZ},
                           {halfX, isCurved == true ? UNBOUNDED_METRES : top, halfZ},
                           UNBOUNDED_METRES,
                           box) == false)
    {
        return 0;
    }
    if (isCurved == false)
    {
        return box.Far - box.Near;
    }
    const float64 curvature = 1 / (2 * EARTH_GROUND_RADIUS_KILOMETRES * CLOUD_METRES_PER_KILOMETRE);
    const float64 a = curvature * (directionWorld.X * directionWorld.X + directionWorld.Z * directionWorld.Z);
    const float64 b =
        directionWorld.Y + 2 * curvature * (originWorld.X * directionWorld.X + originWorld.Z * directionWorld.Z);
    const float64 altitude =
        originWorld.Y + curvature * (originWorld.X * originWorld.X + originWorld.Z * originWorld.Z);
    // Roots of a t^2 + b t + (altitude - level) = 0 with a > 0, or false when the ray stays above the level.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the smaller root, then the larger.
    const auto solve = [&](float64 level, float64& outFirst, float64& outSecond) {
        const float64 c = altitude - level;
        const float64 discriminant = b * b - 4 * a * c;
        if (discriminant < 0)
        {
            return false;
        }
        outFirst = (-b - std::sqrt(discriminant)) / (2 * a);
        outSecond = (-b + std::sqrt(discriminant)) / (2 * a);
        return true;
    };
    float64 near = box.Near;
    float64 far = box.Far;
    float64 first = 0;
    float64 second = 0;
    if (solve(top, first, second) == false)
    {
        return 0;
    }
    near = math::Max(near, first);
    far = math::Min(far, second);
    if (solve(base, first, second) == true)
    {
        if (near < first)
        {
            far = math::Min(far, first);
        }
        else
        {
            near = math::Max(near, second);
        }
    }
    return far > near ? far - near : 0;
}

/// Binary64 horizontal irradiance of the environment at observerWorld for one channel, per unit solar illuminance:
/// a dense cosine quadrature over the upper hemisphere of the declared model (SampleAtmosphereEnvironment). Each
/// direction sees the clear sky from the CPU sky tables through the fraction 1 - cover (1 - exp(-sigma L)) of the
/// layer it crosses, and the rest of it as the deck's two-stream base radiance (N - mu0 exp(-tau / mu0)) / pi, lit
/// by the Sun through a quadrature of the clear air down to the layer's middle height. clouds may be empty.
float64
IntegrateCloudEnvironmentReference(const renderer::CloudLayerDescription& clouds,
                                   const renderer::internal::AtmosphereSkyTables& sky,
                                   // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a point, then a direction.
                                   const math::Vector3d& observerWorld,
                                   const math::Vector3d& sunWorld,
                                   usize channel)
{
    constexpr usize ZENITH_STEPS = 256;
    constexpr usize AZIMUTH_STEPS = 64;
    constexpr usize SOLAR_STEPS = 512;
    const bool hasLayer = clouds.IsEnabled == true;
    const bool isCurved = clouds.Weather.IsEnabled == true;
    const float64 cover = isCurved == true ? static_cast<float64>(clouds.Weather.Coverage) : 1;
    const float64 extinction = static_cast<float64>(clouds.Density) * static_cast<float64>(clouds.ExtinctionPerMetre);
    const float64 depth = extinction * static_cast<float64>(clouds.ThicknessMetres);
    const float64 k = 1 - static_cast<float64>(clouds.PhaseAsymmetry);
    const float64 sunCosine = sunWorld.Y;
    const float64 middleMetres =
        static_cast<float64>(clouds.BaseHeightMetres) + static_cast<float64>(clouds.ThicknessMetres) / 2;
    float64 solarAir = 0;
    const math::Vector3d layerKilometres{0,
                                         EARTH_GROUND_RADIUS_KILOMETRES + middleMetres / CLOUD_METRES_PER_KILOMETRE,
                                         0};
    if (ComputeEarthSolarTransmittance(layerKilometres, sunWorld, channel, SOLAR_STEPS, solarAir) == false)
    {
        solarAir = 0;
    }
    const float64 netFlux = sunCosine / (1 + k * depth);
    const float64 baseRadiance =
        solarAir * math::Max(netFlux - sunCosine * std::exp(-depth / sunCosine), 0.0) / math::kPi;
    const math::Vector3d upWorld{0, 1, 0};
    float64 irradiance = 0;
    for (usize i = 0; i < ZENITH_STEPS; ++i)
    {
        // Uniform in cos^2 so every sample carries the same projected solid angle, pi / (ZENITH * AZIMUTH).
        const float64 cosineSquared = (static_cast<float64>(i) + 0.5) / ZENITH_STEPS;
        const float64 cosine = std::sqrt(cosineSquared);
        const float64 sine = std::sqrt(1 - cosineSquared);
        for (usize j = 0; j < AZIMUTH_STEPS; ++j)
        {
            const float64 azimuth = 2 * math::kPi * (static_cast<float64>(j) + 0.5) / AZIMUTH_STEPS;
            const math::Vector3d directionWorld{sine * std::cos(azimuth), cosine, sine * std::sin(azimuth)};
            const math::Vector3d skyRadiance = sky.SampleSky(directionWorld, upWorld, sunWorld);
            const float64 skyChannel = channel == 0 ? skyRadiance.X : (channel == 1 ? skyRadiance.Y : skyRadiance.Z);
            float64 opacity = 0;
            if (hasLayer == true)
            {
                const float64 crossed = ComputeCloudCrossingReference(clouds, observerWorld, directionWorld, isCurved);
                opacity = crossed > 0 ? cover * (1 - std::exp(-extinction * crossed)) : 0;
            }
            irradiance += (1 - opacity) * skyChannel + opacity * baseRadiance;
        }
    }
    return irradiance * math::kPi / static_cast<float64>(ZENITH_STEPS * AZIMUTH_STEPS);
}
} // namespace

TEST_CASE("Cloud layer lights surfaces under it with its base radiance instead of the clear sky it hides",
          "[render-graph][atmosphere][cloud-layer][cloud-environment][gpu]")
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
    // A grey receiver facing up, seen straight down from 20 m above it: no direct light, so the frame is the
    // environment's irradiance on a horizontal surface times the albedo over pi.
    constexpr float32 TRIANGLE_HALF_SIZE_METRES = 50;
    fixture.Positions = {{{-TRIANGLE_HALF_SIZE_METRES, 0, TRIANGLE_HALF_SIZE_METRES},
                          {TRIANGLE_HALF_SIZE_METRES, 0, TRIANGLE_HALF_SIZE_METRES},
                          {0, 0, -TRIANGLE_HALF_SIZE_METRES}}};
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 1, 0}, {0, 1, 0}, {0, 1, 0}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {0.5F, 0.5F, 0.5F};
    material.Emission = {};
    material.ShouldRegisterRasterMeshLight = false;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    constexpr float32 RECEIVER_HEIGHT_METRES = 2;
    constexpr float32 VIEW_HEIGHT_METRES = 20;
    fixture.Items[0].MeshToWorld.Translation = {0, RECEIVER_HEIGHT_METRES, 0};
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.CameraPosition = {0, RECEIVER_HEIGHT_METRES + VIEW_HEIGHT_METRES, 0};
    SetCloudCamera(camera, {0, -1, 0}, {0, 0, -1});
    constexpr float32 SOLAR_ILLUMINANCE = 16;
    constexpr float32 SUN_COMPONENT = 0.70710678F;
    const math::Vector3 sunWorld{0, SUN_COMPONENT, SUN_COMPONENT};
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = true;
    camera.Atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    camera.Atmosphere.DirectionToSunWorld = sunWorld;
    uint64 revision = 0;
    const auto draw = [&](const renderer::CloudLayerDescription& clouds) {
        camera.Atmosphere.Clouds = clouds;
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                         {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs,
                                                         1)) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        return fixture.Pixels;
    };
    const usize pixel = GetPixel(WIDTH / 2, HEIGHT / 2);
    constexpr usize RGB_CHANNELS = 3;
    const StaticArray<uint8, PIXEL_BYTES> clear = draw({});
    // An empty layer leaves the environment exactly the clear sky.
    renderer::CloudLayerDescription empty = MakeCloudLayer(0.008F);
    empty.Density = 0;
    CHECK(draw(empty) == clear);

    renderer::internal::AtmosphereSkyTables sky;
    const float64 observerKilometres =
        static_cast<float64>(RECEIVER_HEIGHT_METRES + VIEW_HEIGHT_METRES) / CLOUD_METRES_PER_KILOMETRE;
    REQUIRE(sky.TryBuild(observerKilometres, static_cast<float64>(SUN_COMPONENT), true) == true);
    const math::Vector3d observerWorld = ToDouble(camera.CameraPosition);
    const math::Vector3d sunDirectionWorld = ToDouble(sunWorld);
    // The grey receiver turns irradiance into pixels by one scale for every channel (albedo over pi, no tone
    // mapping): take it from the brightest clear channel, blue, against the clear reference. That removes the
    // receiver's BRDF and the renderer's hemisphere quadrature from the comparison. The readbacks round by half a
    // code each; the shader's hemisphere samples and table interpolation add a few percent.
    constexpr usize BLUE = 2;
    const float64 clearBlueReference =
        IntegrateCloudEnvironmentReference({}, sky, observerWorld, sunDirectionWorld, BLUE);
    REQUIRE(clear[pixel + BLUE] > 40);
    REQUIRE(clear[pixel + BLUE] < 250);
    const float64 scale = static_cast<float64>(clear[pixel + BLUE]) / clearBlueReference;
    const auto checkEnvironment = [&](const renderer::CloudLayerDescription& clouds) {
        const StaticArray<uint8, PIXEL_BYTES> clouded = draw(clouds);
        for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
        {
            const float64 cloudReference =
                IntegrateCloudEnvironmentReference(clouds, sky, observerWorld, sunDirectionWorld, channel);
            const float64 expected = scale * cloudReference;
            const float64 actual = clouded[pixel + channel];
            CAPTURE(channel, scale, cloudReference, expected, actual);
            constexpr float64 READBACK_CODES = 1.5;
            constexpr float64 RELATIVE_TOLERANCE = 0.02;
            CHECK(math::Abs(actual - expected) <= READBACK_CODES + RELATIVE_TOLERANCE * expected);
        }
        return clouded;
    };

    SECTION("a thick deck lights the receiver with its grey base")
    {
        renderer::CloudLayerDescription deck = MakeCloudLayer(0.008F);
        deck.SizeXMetres = renderer::CloudLayerDescription::MAX_SIZE_METRES;
        deck.SizeZMetres = renderer::CloudLayerDescription::MAX_SIZE_METRES;
        const StaticArray<uint8, PIXEL_BYTES> overcast = checkEnvironment(deck);
        // The base is grey, the clear sky blue: the overcast receiver's blue-to-red ratio falls toward one.
        const float64 clearRatio = static_cast<float64>(clear[pixel + 2]) / clear[pixel];
        const float64 overcastRatio = static_cast<float64>(overcast[pixel + 2]) / overcast[pixel];
        CHECK(overcastRatio < clearRatio);
    }

    SECTION("partial weather coverage mixes the clear sky and the base by the cover")
    {
        renderer::CloudLayerDescription weather = MakeCloudLayer(0.008F);
        weather.SizeXMetres = renderer::CloudLayerWeather::MAX_LAYER_SIZE_METRES;
        weather.SizeZMetres = renderer::CloudLayerWeather::MAX_LAYER_SIZE_METRES;
        weather.Weather =
        {
            .IsEnabled = true,
            .Coverage = 0.5F,
            .Type = 0,
            .FeatureSizeMetres = renderer::CloudLayerWeather::DEFAULT_FEATURE_SIZE_METRES,
            .DisplacementXMetres = 0,
            .DisplacementZMetres = 0,
        };
        checkEnvironment(weather);
    }
}

TEST_CASE("A weather deck shades the haze and the sky by its mean cover and adds its base's light below it",
          "[render-graph][atmosphere][cloud-layer][cloud-haze][gpu]")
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
    // A black surface 20 km away along a horizontal view, so its pixel is the haze in front of it, and the sky just
    // above it in a corner pixel. The camera sits outside the layer's footprint looking away from it, so no view ray
    // crosses the cloud: what changes is the air's shade, which the declared model applies at every horizontal
    // position (IntegrateShadedAtmosphere).
    constexpr float32 TRIANGLE_HALF_SIZE_METRES = 200;
    fixture.Positions = {{{0, -TRIANGLE_HALF_SIZE_METRES, -TRIANGLE_HALF_SIZE_METRES},
                          {0, -TRIANGLE_HALF_SIZE_METRES, TRIANGLE_HALF_SIZE_METRES},
                          {0, TRIANGLE_HALF_SIZE_METRES, 0}}};
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{-1, 0, 0}, {-1, 0, 0}, {-1, 0, 0}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    // A metal with zero base colour reflects nothing, not even the environment's specular, which the cloud changes.
    renderer::SceneShaderMaterial material;
    material.BaseColor = {};
    material.Metallic = 1;
    material.Emission = {};
    material.ShouldRegisterRasterMeshLight = false;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    constexpr float32 FOOTPRINT_METRES = 40000;
    constexpr float32 CAMERA_X_METRES = 30000;
    constexpr float32 SURFACE_DISTANCE_METRES = 20000;
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.Atmosphere.IsEnabled = true;
    camera.Atmosphere.ShouldLightScene = true;
    constexpr float32 SOLAR_ILLUMINANCE = 6;
    camera.Atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    constexpr float32 SUN_COMPONENT = 0.70710678F;
    camera.Atmosphere.DirectionToSunWorld = {0, SUN_COMPONENT, SUN_COMPONENT};
    uint64 revision = 0;
    const auto draw = [&](float32 eyeHeightMetres, const renderer::CloudLayerDescription& clouds) {
        camera.CameraPosition = {CAMERA_X_METRES, eyeHeightMetres, 0};
        SetCloudCamera(camera, {1, 0, 0}, {0, 1, 0});
        fixture.Items[0].MeshToWorld.Translation = {CAMERA_X_METRES + SURFACE_DISTANCE_METRES, eyeHeightMetres, 0};
        camera.Atmosphere.Clouds = clouds;
        renderer::RenderGraphReport report;
        REQUIRE(PollAtmosphereGraph(fixture,
                                    fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                         {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                         {&camera, 1},
                                                         ++revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &inputs,
                                                         1)) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(fixture);
        return fixture.Pixels;
    };
    // A thick deck reaching 41 km: from inside its height range, nearly all the scattering air either view reaches
    // lies below its top, where the span above is opaque toward the Sun, so the sunlight keeps the uncovered share
    // 1 - c. The sky ray, rising toward the horizon's edge, keeps a little unshaded air above the top.
    const auto makeDeck = [](float32 coverage, float64 displacementX) {
        renderer::CloudLayerDescription deck = MakeCloudLayer(0.002F);
        deck.BaseHeightMetres = 1000;
        deck.ThicknessMetres = 40000;
        deck.SizeXMetres = FOOTPRINT_METRES;
        deck.SizeZMetres = FOOTPRINT_METRES;
        deck.Weather =
        {
            .IsEnabled = true,
            .Coverage = coverage,
            .Type = 0,
            .FeatureSizeMetres = renderer::CloudLayerWeather::DEFAULT_FEATURE_SIZE_METRES,
            .DisplacementXMetres = displacementX,
            .DisplacementZMetres = 0,
        };
        return deck;
    };
    const usize surface = GetPixel(WIDTH / 2, HEIGHT / 2);
    const usize sky = GetPixel(2, 2);
    constexpr usize RGB_CHANNELS = 3;
    constexpr float64 READBACK_CODES = 1.5;
    constexpr float64 RELATIVE_TOLERANCE = 0.03;

    constexpr float32 INSIDE_HEIGHT_METRES = 1500;
    const StaticArray<uint8, PIXEL_BYTES> clear = draw(INSIDE_HEIGHT_METRES, {});
    // The homogeneous validation slab leaves the air clear.
    renderer::CloudLayerDescription slab = makeDeck(1, 0);
    slab.Weather.IsEnabled = false;
    CHECK(draw(INSIDE_HEIGHT_METRES, slab) == clear);
    for (const float32 coverage : {0.5F, 0.25F})
    {
        // A coverage change redraws the cached sky-view table (its key holds the shade's inputs).
        const StaticArray<uint8, PIXEL_BYTES> shaded = draw(INSIDE_HEIGHT_METRES, makeDeck(coverage, 0));
        for (const usize pixel : {surface, sky})
        {
            for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
            {
                const float64 clearCode = clear[pixel + channel];
                const float64 expected = clearCode * (1 - static_cast<float64>(coverage));
                const float64 actual = shaded[pixel + channel];
                CAPTURE(coverage, pixel, channel, clearCode, expected, actual);
                REQUIRE(clearCode > 8);
                CHECK(math::Abs(actual - expected) <= READBACK_CODES + RELATIVE_TOLERANCE * clearCode);
            }
        }
    }
    // The wind moves the map but not the shade: the frame and its sky-view table stay the same.
    constexpr float64 WIND_TRAVEL_METRES = 12345;
    CHECK(draw(INSIDE_HEIGHT_METRES, makeDeck(0.5F, WIND_TRAVEL_METRES)) ==
          draw(INSIDE_HEIGHT_METRES, makeDeck(0.5F, 0)));

    // Below a 1 km deck the air keeps the share S = 1 - c (1 - exp(-tau / mu)) of the Sun and also scatters the
    // base's light, so it is brighter than S times the clear air.
    constexpr float32 BELOW_HEIGHT_METRES = 200;
    constexpr float32 THIN_DECK_METRES = 1000;
    constexpr float32 BELOW_COVERAGE = 0.5F;
    renderer::CloudLayerDescription thinDeck = makeDeck(BELOW_COVERAGE, 0);
    thinDeck.ThicknessMetres = THIN_DECK_METRES;
    const float64 depth = static_cast<float64>(thinDeck.ExtinctionPerMetre) * static_cast<float64>(THIN_DECK_METRES);
    const float64 sunShare =
        1 - static_cast<float64>(BELOW_COVERAGE) * (1 - std::exp(-depth / static_cast<float64>(SUN_COMPONENT)));
    const StaticArray<uint8, PIXEL_BYTES> clearBelow = draw(BELOW_HEIGHT_METRES, {});
    const StaticArray<uint8, PIXEL_BYTES> shadedBelow = draw(BELOW_HEIGHT_METRES, thinDeck);
    for (const usize pixel : {surface, sky})
    {
        for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
        {
            const float64 shadedShare = static_cast<float64>(clearBelow[pixel + channel]) * sunShare;
            CAPTURE(pixel, channel, shadedShare, shadedBelow[pixel + channel]);
            CHECK(static_cast<float64>(shadedBelow[pixel + channel]) > shadedShare + READBACK_CODES);
        }
    }
}
