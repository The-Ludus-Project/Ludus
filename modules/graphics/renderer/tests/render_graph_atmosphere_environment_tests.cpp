// The shared atmospheric lighting environment (issue 3569; docs/decisions/0030-atmospheric-lighting.md; "Shared
// atmospheric environment" in docs/architecture/renderer-systems.md): its key, its reuse and invalidation across
// views and inputs, its failure fallback, the lookup against the per-pixel evaluator it caches, and its GPU cost for
// steady and changing skies.

#include "../shaders/renderer_atmosphere_layout.h"
#include "../src/internal/render_graph_atmosphere.h"
#include "../src/internal/render_graph_deferred.h"
#include "recipe_ab_timing.h"
#include "render_graph_cloud_fixture.h"
#include "render_graph_readback_fixture.h"
#include "renderer_composite.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>

#include <bit>
#include <cmath>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace internal = ludus::graphics::renderer::internal;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;

namespace
{
constexpr float32 ENVIRONMENT_SKY_ILLUMINANCE = 8;
constexpr float32 ENVIRONMENT_NOON_SINE = .9F;
constexpr float32 ENVIRONMENT_EYE_HEIGHT_METRES = CLOUD_CAMERA_HEIGHT_METRES;
constexpr uint32 PROBE_COUNT =
    LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ELEVATIONS * LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_AZIMUTHS;
constexpr uint32 PROBE_ROWS = LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ROWS;
constexpr usize PROBE_CHANNELS = 3;
constexpr usize PROBE_BYTES = usize{PROBE_COUNT} * PROBE_ROWS * TEXEL_BYTES;
constexpr char ENVIRONMENT_SCOPE_NAME[] = "Deferred/AtmosphereEnvironment";
constexpr float32 WALL_METRES = 500;
constexpr float32 WALL_HALF_SIZE_METRES = 20000;

math::Vector3 MakeSunDirection(float32 elevationSine, float32 azimuthRadians = 0)
{
    const float32 horizontal = std::sqrt(1 - elevationSine * elevationSine);
    return {horizontal * std::cos(azimuthRadians), elevationSine, horizontal * std::sin(azimuthRadians)};
}

enum class LightingPackage : uint8
{
    Original,
    Legacy,
    Edited,
};

// An Atmosphere-lit perspective view over the default graph's lit triangle.
struct EnvironmentScene final
{
    GraphGpuFixture Fixture;
    core::UniquePtr<renderer::RenderGraphPackage> Package;
    // A wall 500 m ahead of the camera, wide and tall enough to fill every pose below: views prepare deferred
    // lighting only when they draw geometry.
    StaticArray<math::Vector3, VERTEX_COUNT> Positions{{{-WALL_HALF_SIZE_METRES, -WALL_HALF_SIZE_METRES, -WALL_METRES},
                                                        {WALL_HALF_SIZE_METRES, -WALL_HALF_SIZE_METRES, -WALL_METRES},
                                                        {0, WALL_HALF_SIZE_METRES, -WALL_METRES}}};
    StaticArray<math::Vector3, VERTEX_COUNT> Normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    uint32 MaterialIndex = 0;
    renderer::SceneShaderMaterial Material;
    renderer::SceneShaderInputs Inputs;
    uint64 Revision = 0;

    explicit EnvironmentScene(bool shouldEnableGpuTiming = false, LightingPackage lighting = LightingPackage::Original)
        : Fixture({}, { .Width = WIDTH, .Height = HEIGHT }, shouldEnableGpuTiming)
    {
        Package = lighting == LightingPackage::Edited
                      ? LoadPackage({LUDUS_RG3_EDITED_LIGHTING_DIRECTORY, "rg2_edited_lighting.lurgrt"})
                      : LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
        renderer::RenderGraphPrograms programs =
            Package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        if (lighting == LightingPackage::Legacy)
        {
            // Programs from older packages only have the ordinary lighting fragment.
            programs.DeferredAtmosphereLightingFragment = {};
        }
        REQUIRE(PollAtmosphereGraph(
                    Fixture,
                    Fixture.Graph.Initialize(Fixture.Device, Package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
                rhi::RasterStatus::Ready);
        Fixture.Meshes[0].Geometry.Positions = Positions.GetData();
        Fixture.Meshes[0].Geometry.Normals = Normals.GetData();
        Fixture.Meshes[0].MaterialBindings = {&MaterialIndex, 1};
        Material.BaseColor = {1, 1, 1};
        Material.ShouldRegisterRasterMeshLight = false;
        Inputs.Materials = {&Material, 1};
        renderer::ViewDescription& camera = Fixture.Cameras[0];
        camera.CameraPosition = {0, ENVIRONMENT_EYE_HEIGHT_METRES, 2};
        SetCloudCamera(camera, {0, 0, -1}, {0, 1, 0});
        camera.Atmosphere.IsEnabled = true;
        camera.Atmosphere.ShouldLightScene = true;
        camera.Atmosphere.SolarIlluminance = {ENVIRONMENT_SKY_ILLUMINANCE,
                                              ENVIRONMENT_SKY_ILLUMINANCE,
                                              ENVIRONMENT_SKY_ILLUMINANCE};
        camera.Atmosphere.DirectionToSunWorld = MakeSunDirection(ENVIRONMENT_NOON_SINE);
    }
    [[nodiscard]] uint32 GetColorResource() const noexcept
    {
        namespace format = ludus::content::render_graph_format;
        for (const format::Pass& pass : Package->GetPlan().Passes)
        {
            if (pass.Program == format::Technique::ColorAndDepth)
            {
                return pass.Color;
            }
        }
        return format::ABSENT;
    }
    [[nodiscard]] renderer::ViewDescription& GetCamera() noexcept
    {
        return Fixture.Cameras[0];
    }
    rhi::RasterStatus Update()
    {
        renderer::RenderGraphReport report;
        ++Revision;
        return PollAtmosphereGraph(Fixture,
                                   Fixture.Graph.Update({Fixture.Meshes.GetData(), Fixture.Meshes.GetSize()},
                                                        {Fixture.Items.GetData(), Fixture.Items.GetSize()},
                                                        {Fixture.Cameras.GetData(), Fixture.Cameras.GetSize()},
                                                        Revision,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report,
                                                        &Inputs,
                                                        1));
    }
    [[nodiscard]] renderer::RenderGraphAtmosphereEnvironmentReport GetReport() const noexcept
    {
        return Fixture.Graph.GetAtmosphereEnvironmentReport();
    }
};

// Aim the camera along directionWorld from its current position.
void TurnCamera(renderer::ViewDescription& inoutCamera, math::Vector3 directionWorld)
{
    SetCloudCamera(inoutCamera, directionWorld, {0, 1, 0});
}

void WaitForReadback(rhi::DeviceHandle device, rhi::ReadbackTicket readback)
{
    rhi::RasterStatus status = rhi::GetStatus(device, readback);
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
        status = rhi::GetStatus(device, readback);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
}

// The probe columns' environment lookup (Lookup) and per-pixel evaluation (Direct), per linear RGB channel.
struct EnvironmentProbes final
{
    StaticArray<StaticArray<float32, PROBE_COUNT>, PROBE_CHANNELS> Lookup{};
    StaticArray<StaticArray<float32, PROBE_COUNT>, PROBE_CHANNELS> Direct{};
};

// Render one frame and decode the probe target its environment pass wrote (renderer_atmosphere_layout.h,
// LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ROWS).
EnvironmentProbes ReadEnvironmentProbes(EnvironmentScene& inoutScene)
{
    ReadAtmosphereFrame(inoutScene.Fixture);
    rhi::TextureHandle probe;
    REQUIRE(internal::TryGetAtmosphereEnvironmentProbeForTesting(probe) == true);
    rhi::ReadbackTicket readback;
    REQUIRE(rhi::RequestTextureReadback(inoutScene.Fixture.Device,
                                        probe,
                                        { .Width = PROBE_COUNT, .Height = PROBE_ROWS },
                                        usize{PROBE_COUNT} * TEXEL_BYTES,
                                        readback) == rhi::RasterStatus::Pending);
    WaitForReadback(inoutScene.Fixture.Device, readback);
    StaticArray<uint8, PROBE_BYTES> bytes{};
    REQUIRE(rhi::CopyReadback(inoutScene.Fixture.Device, readback, bytes.GetData(), bytes.GetSize()) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(inoutScene.Fixture.Device, readback) == rhi::RasterStatus::Ready);
    EnvironmentProbes probes;
    constexpr uint32 BYTE_BITS = 8;
    for (usize row = 0; row < PROBE_ROWS; ++row)
    {
        for (usize column = 0; column < PROBE_COUNT; ++column)
        {
            const usize offset = (row * PROBE_COUNT + column) * TEXEL_BYTES;
            uint32 bits = 0;
            for (usize byte = 0; byte < TEXEL_BYTES; ++byte)
            {
                bits |= uint32{bytes[offset + byte]} << (byte * BYTE_BITS);
            }
            const float32 value = std::bit_cast<float32>(bits);
            StaticArray<StaticArray<float32, PROBE_COUNT>, PROBE_CHANNELS>& destination =
                row < PROBE_CHANNELS ? probes.Lookup : probes.Direct;
            destination[row % PROBE_CHANNELS][column] = value;
        }
    }
    return probes;
}

bool IsScopeNamed(const rhi::GpuScopeDescription& scope, const char* name) noexcept
{
    usize i = 0;
    for (; name[i] != '\0'; ++i)
    {
        if (i == scope.Name.GetSize() || scope.Name[i] != name[i])
        {
            return false;
        }
    }
    return i < scope.Name.GetSize() && scope.Name[i] == '\0';
}
} // namespace

TEST_CASE("Atmosphere environment keys hold every evaluated input and ignore the view's orientation",
          "[render-graph][atmosphere]")
{
    const internal::AtmosphereEnvironmentInputs clearInputs
    {
        .RadialUpWorld = {0, 1, 0, .002F},
        .SunWorld = {.6F, .8F, 0, 0},
        .Illuminance = {8, 8, 8, 0},
    };
    const auto makeKey = [](const internal::AtmosphereEnvironmentInputs& inputs) {
        internal::AtmosphereEnvironmentKey key;
        REQUIRE(internal::TryMakeAtmosphereEnvironmentKey(inputs, key) == true);
        return key;
    };
    const internal::AtmosphereEnvironmentKey clear = makeKey(clearInputs);
    CHECK(makeKey(clearInputs) == clear);
    CHECK(clear.Format.X == static_cast<float32>(LUDUS_ATMOSPHERE_ENVIRONMENT_WIDTH));
    CHECK(clear.Format.Z == static_cast<float32>(LUDUS_ATMOSPHERE_ENVIRONMENT_VERSION));

    // Each radiance input rebuilds: altitude, local up, the Sun, the illuminance.
    internal::AtmosphereEnvironmentInputs changedInputs = clearInputs;
    changedInputs.RadialUpWorld.W = .5F;
    CHECK((makeKey(changedInputs) == clear) == false);
    changedInputs = clearInputs;
    changedInputs.RadialUpWorld = {.6F, .8F, 0, .002F};
    CHECK((makeKey(changedInputs) == clear) == false);
    changedInputs = clearInputs;
    changedInputs.SunWorld = {.8F, .6F, 0, 0};
    CHECK((makeKey(changedInputs) == clear) == false);
    changedInputs = clearInputs;
    changedInputs.Illuminance.Y = 7;
    CHECK((makeKey(changedInputs) == clear) == false);

    // The lunar table is azimuth-relative, but the environment depends on the full direction and illuminance.
    changedInputs = clearInputs;
    changedInputs.SunWorld = {0, -1, 0, 0};
    const internal::AtmosphereEnvironmentKey night = makeKey(changedInputs);
    changedInputs.Cloud.MoonWorld = {0, .6F, .8F, 1};
    changedInputs.Cloud.LunarIlluminance = {1, 1, 1, 0};
    const internal::AtmosphereEnvironmentKey moonlit = makeKey(changedInputs);
    CHECK((moonlit == night) == false);
    changedInputs.Cloud.MoonWorld.Z *= -1;
    CHECK((makeKey(changedInputs) == moonlit) == false);
    changedInputs.Cloud.MoonWorld.Z *= -1;
    changedInputs.Cloud.LunarIlluminance.Y = 2;
    CHECK((makeKey(changedInputs) == moonlit) == false);

    // A drawn layer enters through its frame, medium, cover and the camera's height in it.
    constexpr float32 BASE_METRES = 1000;
    constexpr float32 TOP_METRES = 1500;
    constexpr float32 EXTINCTION_PER_METRE = .02F;
    constexpr float32 ASYMMETRY = .6F;
    constexpr float32 EYE_METRES = 2;
    internal::AtmosphereEnvironmentInputs overcastInputs = clearInputs;
    internal::CloudLayerUniform& cloud = overcastInputs.Cloud;
    cloud.AxisXWorld = {1, 0, 0, 1};
    cloud.UpWorld = {0, 1, 0, BASE_METRES};
    cloud.AxisZWorld = {0, 0, 1, TOP_METRES};
    cloud.Medium = {0, 0, EXTINCTION_PER_METRE, 0};
    cloud.Phase = {ASYMMETRY, 0, 0, 0};
    cloud.CameraLocal = {0, EYE_METRES, 0, 0};
    const internal::AtmosphereEnvironmentKey overcast = makeKey(overcastInputs);
    CHECK((overcast == clear) == false);
    const auto cloudDiffers = [&](const internal::CloudLayerUniform& changed) {
        internal::AtmosphereEnvironmentInputs inputs = overcastInputs;
        inputs.Cloud = changed;
        return (makeKey(inputs) == overcast) == false;
    };
    internal::CloudLayerUniform changed = cloud;
    changed.Medium.Z = EXTINCTION_PER_METRE / 2;
    CHECK(cloudDiffers(changed) == true);
    changed = cloud;
    changed.Phase.X = ASYMMETRY / 2;
    CHECK(cloudDiffers(changed) == true);
    changed = cloud;
    changed.UpWorld.W = BASE_METRES / 2;
    CHECK(cloudDiffers(changed) == true);
    // Under a flat deck the camera enters only through its height clamped to the layer: walking across or climbing
    // below the base keeps the environment, entering the layer rebuilds it.
    changed = cloud;
    changed.CameraLocal.X = BASE_METRES;
    changed.CameraLocal.Z = -BASE_METRES;
    CHECK(cloudDiffers(changed) == false);
    changed = cloud;
    changed.CameraLocal.Y = EYE_METRES * 2;
    CHECK(cloudDiffers(changed) == false);
    changed.CameraLocal.Y = (BASE_METRES + TOP_METRES) / 2;
    CHECK(cloudDiffers(changed) == true);
    // A weather layer adds its coverage threshold and the curvature of its shell.
    changed = cloud;
    changed.Phase.W = 1;
    CHECK(cloudDiffers(changed) == true);
    internal::AtmosphereEnvironmentInputs weatherInputs = overcastInputs;
    weatherInputs.Cloud = changed;
    const internal::AtmosphereEnvironmentKey weatherKey = makeKey(weatherInputs);
    weatherInputs.Cloud.Weather.X = .5F;
    const internal::AtmosphereEnvironmentKey covered = makeKey(weatherInputs);
    CHECK((covered == weatherKey) == false);
    // The weather map's drift (Weather.zw) moves cells over the observer but not the environment's mean cover.
    weatherInputs.Cloud.Weather.Z = BASE_METRES;
    CHECK(makeKey(weatherInputs) == covered);

    // A nonfinite input preserves the previous key.
    internal::AtmosphereEnvironmentInputs nonfinite = clearInputs;
    nonfinite.SunWorld.X = NAN;
    internal::AtmosphereEnvironmentKey preserved = clear;
    CHECK(internal::TryMakeAtmosphereEnvironmentKey(nonfinite, preserved) == false);
    CHECK(preserved == clear);
}

TEST_CASE("Project lighting edits reach surfaces with and without Atmosphere", "[render-graph][atmosphere][gpu]")
{
    using renderer::DeferredLightingSource;
    using Frame = StaticArray<uint8, PIXEL_BYTES>;
    struct Frames final
    {
        Frame Ordinary{};
        Frame Atmospheric{};
    };
    const auto draw = [](LightingPackage lighting) {
        EnvironmentScene scene(false, lighting);
        const uint32 color = scene.GetColorResource();
        REQUIRE(color != ludus::content::render_graph_format::ABSENT);
        Frames frames;
        scene.GetCamera().Atmosphere.IsEnabled = false;
        REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
        CHECK(scene.Fixture.Graph.GetDrawableLightingSource(color) == DeferredLightingSource::Package);
        ReadAtmosphereFrame(scene.Fixture);
        frames.Ordinary = scene.Fixture.Pixels;
        scene.GetCamera().Atmosphere.IsEnabled = true;
        REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
        CHECK(scene.Fixture.Graph.GetDrawableLightingSource(color) == (lighting == LightingPackage::Legacy
                                                                           ? DeferredLightingSource::Atmosphere
                                                                           : DeferredLightingSource::Package));
        ReadAtmosphereFrame(scene.Fixture);
        frames.Atmospheric = scene.Fixture.Pixels;
        return frames;
    };
    const Frames original = draw(LightingPackage::Original);
    const Frames legacy = draw(LightingPackage::Legacy);
    const Frames edited = draw(LightingPackage::Edited);
    // Allow one quantization step between the built-in and project wrappers.
    for (usize i = 0; i < PIXEL_BYTES; ++i)
    {
        if (std::abs(int{original.Atmospheric[i]} - int{legacy.Atmospheric[i]}) > 1)
        {
            CAPTURE(i, original.Atmospheric[i], legacy.Atmospheric[i]);
            FAIL("Unedited Atmosphere lighting changed");
        }
    }
    const auto checkTint = [](const Frame& before, const Frame& after) {
        constexpr usize CENTER = ((HEIGHT / 2) * WIDTH + WIDTH / 2) * 4;
        // The edited callback compresses the linear signal into three disjoint channel ranges.
        CHECK(after[CENTER] >= 31);
        CHECK(after[CENTER] <= 65);
        CHECK(after[CENTER + 1] >= 126);
        CHECK(after[CENTER + 1] <= 161);
        CHECK(after[CENTER + 2] >= 190);
        CHECK(after[CENTER + 2] <= 225);
        CHECK(std::abs(int{after[CENTER + 2]} - int{before[CENTER + 2]}) > 10);
    };
    checkTint(original.Ordinary, edited.Ordinary);
    checkTint(original.Atmospheric, edited.Atmospheric);
}

TEST_CASE("Atmosphere-lit views share one environment generation per evaluated input set",
          "[render-graph][atmosphere][gpu]")
{
    EnvironmentScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    CHECK(scene.GetReport().LiveGenerations == 0);

    namespace format = ludus::content::render_graph_format;
    const uint32 color = scene.GetColorResource();
    REQUIRE(color != format::ABSENT);
    const renderer::RenderGraph& graph = scene.Fixture.Graph;
    CHECK(graph.GetDrawableLightingSource(color) == renderer::DeferredLightingSource::None);

    // First use builds and draws one generation; later frames read it without drawing.
    REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
    CHECK(graph.GetDrawableLightingSource(color) == renderer::DeferredLightingSource::Package);
    CHECK(graph.GetDrawableLightingSource(format::ABSENT) == renderer::DeferredLightingSource::None);
    renderer::RenderGraphAtmosphereEnvironmentReport report = scene.GetReport();
    CHECK(report.Builds == 1);
    CHECK(report.LiveGenerations == 1);
    CHECK(report.LiveBytes == internal::ATMOSPHERE_ENVIRONMENT_BYTES);
    CHECK(report.Draws == 0);
    ReadAtmosphereFrame(scene.Fixture);
    const StaticArray<uint8, PIXEL_BYTES> held = scene.Fixture.Pixels;
    CHECK(scene.GetReport().Draws == 1);
    ReadAtmosphereFrame(scene.Fixture);
    CHECK(scene.GetReport().Draws == 1);

    // Turning the camera in place prepares a new view generation beside the current one. Both hold the same
    // environment: a hit, with no build or draw.
    constexpr float32 YAW = .1F;
    constexpr float32 PITCH = .05F;
    math::Vector3 turned;
    REQUIRE(math::TryNormalize(math::Vector3{YAW, PITCH, -1}, turned) == math::MathStatus::Success);
    TurnCamera(camera, turned);
    REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
    ReadAtmosphereFrame(scene.Fixture);
    report = scene.GetReport();
    CHECK(report.Builds == 1);
    CHECK(report.Hits >= 1);
    CHECK(report.Draws == 1);
    CHECK(report.LiveGenerations == 1);
    CHECK(report.Retirements == 0);
    TurnCamera(camera, {0, 0, -1});

    // Every radiance input rebuilds. The candidate view's generation is live beside the current view's until the
    // candidate is published, then the current one retires.
    struct Change final
    {
        const char* Name = "";
        void (*Apply)(renderer::ViewDescription& inoutCamera) = nullptr;
    };
    const StaticArray<Change, 5> changes{{
        {"altitude",
         [](renderer::ViewDescription& inoutCamera) {
             constexpr float32 CLIMB_METRES = 300;
             inoutCamera.CameraPosition.Y += CLIMB_METRES;
             TurnCamera(inoutCamera, {0, 0, -1});
         }},
        {"Sun direction",
         [](renderer::ViewDescription& inoutCamera) {
             constexpr float32 DUSK_SINE = .05F;
             inoutCamera.Atmosphere.DirectionToSunWorld = MakeSunDirection(DUSK_SINE);
         }},
        {"illuminance",
         [](renderer::ViewDescription& inoutCamera) {
             inoutCamera.Atmosphere.SolarIlluminance.X = ENVIRONMENT_SKY_ILLUMINANCE / 2;
         }},
        {"cloud layer",
         [](renderer::ViewDescription& inoutCamera) {
             constexpr float32 OVERCAST_EXTINCTION_PER_METRE = .02F;
             inoutCamera.Atmosphere.Clouds = MakeCloudLayer(OVERCAST_EXTINCTION_PER_METRE);
         }},
        {"cloud extinction",
         [](renderer::ViewDescription& inoutCamera) { inoutCamera.Atmosphere.Clouds.ExtinctionPerMetre /= 2; }},
    }};
    for (const Change& change : changes)
    {
        CAPTURE(change.Name);
        const renderer::RenderGraphAtmosphereEnvironmentReport before = scene.GetReport();
        change.Apply(camera);
        REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(scene.Fixture);
        report = scene.GetReport();
        CHECK(report.Builds == before.Builds + 1);
        CHECK(report.Draws == before.Draws + 1);
        CHECK(report.Retirements == before.Retirements + 1);
        CHECK(report.LiveGenerations == 1);
        CHECK(report.PeakGenerations == 2);
        CHECK(report.PeakBytes == 2 * internal::ATMOSPHERE_ENVIRONMENT_BYTES);
        CHECK(report.Failures == 0);
    }

    // Replacement with the same inputs, as after a scene edit, keeps the generation.
    const renderer::RenderGraphAtmosphereEnvironmentReport steady = scene.GetReport();
    REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
    ReadAtmosphereFrame(scene.Fixture);
    report = scene.GetReport();
    CHECK(report.Builds == steady.Builds);
    CHECK(report.Hits == steady.Hits + 1);
    CHECK(report.Draws == steady.Draws);
    CHECK(report.Retirements == steady.Retirements);

    // A generation that cannot be created leaves the view on the per-pixel evaluator. No consumer reads the
    // environment yet (issue 3570), so the frame matches the one drawn while a generation was held.
    camera.Atmosphere.Clouds = {};
    camera.CameraPosition.Y = ENVIRONMENT_EYE_HEIGHT_METRES;
    TurnCamera(camera, {0, 0, -1});
    camera.Atmosphere.SolarIlluminance = {ENVIRONMENT_SKY_ILLUMINANCE,
                                          ENVIRONMENT_SKY_ILLUMINANCE,
                                          ENVIRONMENT_SKY_ILLUMINANCE};
    camera.Atmosphere.DirectionToSunWorld = MakeSunDirection(ENVIRONMENT_NOON_SINE);
    internal::SetAtmosphereEnvironmentFailureForTesting(true);
    const renderer::RenderGraphAtmosphereEnvironmentReport beforeFailure = scene.GetReport();
    const rhi::RasterStatus failed = scene.Update();
    internal::SetAtmosphereEnvironmentFailureForTesting(false);
    REQUIRE(failed == rhi::RasterStatus::Ready);
    ReadAtmosphereFrame(scene.Fixture);
    report = scene.GetReport();
    CHECK(report.Failures == beforeFailure.Failures + 1);
    CHECK(report.LiveGenerations == 0);
    CHECK(report.Draws == beforeFailure.Draws);
    CHECK(scene.Fixture.Pixels == held);
    // The next view generation retries.
    REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
    ReadAtmosphereFrame(scene.Fixture);
    report = scene.GetReport();
    CHECK(report.Builds == beforeFailure.Builds + 1);
    CHECK(report.LiveGenerations == 1);
    CHECK(scene.Fixture.Pixels == held);

    // A World whose Atmosphere does not light the scene, or that has none, holds no environment.
    camera.Atmosphere.ShouldLightScene = false;
    REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
    CHECK(scene.GetReport().LiveGenerations == 0);
    CHECK(graph.GetDrawableLightingSource(color) == renderer::DeferredLightingSource::Package);
    camera.Atmosphere.IsEnabled = false;
    const uint64 builds = scene.GetReport().Builds;
    REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
    ReadAtmosphereFrame(scene.Fixture);
    report = scene.GetReport();
    CHECK(report.LiveGenerations == 0);
    CHECK(report.Builds == builds);
}

TEST_CASE("Atmosphere environment lookups match the per-pixel sky evaluator at the horizon, dusk and overcast",
          "[render-graph][atmosphere][gpu]")
{
    struct Sky final
    {
        const char* Name = "";
        float32 SunSine = 0;
        float32 EyeHeightMetres = ENVIRONMENT_EYE_HEIGHT_METRES;
        float32 CloudExtinctionPerMetre = 0;
    };
    constexpr float32 DUSK_SINE = .035F;
    constexpr float32 TWILIGHT_SINE = -.03F;
    constexpr float32 HIGH_EYE_METRES = 3000;
    constexpr float32 OVERCAST_EXTINCTION_PER_METRE = .02F;
    constexpr usize SKY_COUNT = 6;
    const StaticArray<Sky, SKY_COUNT> skies{{
        {"noon", ENVIRONMENT_NOON_SINE},
        {"dusk", DUSK_SINE},
        {"twilight", TWILIGHT_SINE},
        {"dusk at 3 km", DUSK_SINE, HIGH_EYE_METRES},
        {"overcast", ENVIRONMENT_NOON_SINE, ENVIRONMENT_EYE_HEIGHT_METRES, OVERCAST_EXTINCTION_PER_METRE},
        {"moonlit", -1},
    }};
    // Declared before measurement: the environment repeats the sky table's elevations and filters each half of the
    // horizon separately, so away from the horizon only its azimuth resampling and the cloud's per-texel evaluation
    // differ from the evaluator. Probes within a quarter degree of the horizon may straddle one sky-table row.
    constexpr float32 RELATIVE_TOLERANCE = .03F;
    constexpr float32 HORIZON_RELATIVE_TOLERANCE = .1F;
    // Errors below this fraction of the brightest probe of a channel are not compared relatively.
    constexpr float32 ABSOLUTE_FLOOR_FRACTION = 1e-3F;
    constexpr uint32 HORIZON_ELEVATION_LOW = LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ELEVATIONS / 2 - 1;
    constexpr uint32 HORIZON_ELEVATION_HIGH = LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_ELEVATIONS / 2;
    constexpr float32 UPPER_PROBE_COUNT = static_cast<float32>(PROBE_COUNT) / 2;

    EnvironmentScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    internal::SetAtmosphereEnvironmentProbeForTesting(true);
    // The evaluator's mean red radiance over the probes above the horizon, per sky.
    StaticArray<float32, SKY_COUNT> skyMeans{};
    for (usize skyIndex = 0; skyIndex < skies.GetSize(); ++skyIndex)
    {
        const Sky& sky = skies[skyIndex];
        CAPTURE(sky.Name);
        camera.CameraPosition = {0, sky.EyeHeightMetres, 2};
        TurnCamera(camera, {0, 0, -1});
        camera.Atmosphere.DirectionToSunWorld = MakeSunDirection(sky.SunSine);
        if (sky.SunSine == -1)
        {
            // Retain the Sun's boundary illuminance at midnight. The half-float environment must still
            // resolve moonlight even though the two lights differ by more than five orders of magnitude.
            constexpr float32 SUN_LUX = 100000;
            constexpr float32 MOON_LUX = .25F;
            camera.Atmosphere.SolarIlluminance = {SUN_LUX, SUN_LUX, SUN_LUX};
            camera.Atmosphere.MoonSourceId = 2;
            camera.Atmosphere.LunarIlluminance = {MOON_LUX, MOON_LUX, MOON_LUX};
            camera.Atmosphere.Celestial.DirectionToMoonWorld = {0, .6F, .8F};
        }
        camera.Atmosphere.Clouds = sky.CloudExtinctionPerMetre > 0 ? MakeCloudLayer(sky.CloudExtinctionPerMetre)
                                                                   : renderer::CloudLayerDescription{};
        REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
        const EnvironmentProbes probes = ReadEnvironmentProbes(scene);
        float32 worstRelative = 0;
        float32 worstHorizonRelative = 0;
        for (usize channel = 0; channel < PROBE_CHANNELS; ++channel)
        {
            float32 brightest = 0;
            for (uint32 probe = 0; probe < PROBE_COUNT; ++probe)
            {
                REQUIRE(std::isfinite(probes.Direct[channel][probe]) == true);
                REQUIRE(std::isfinite(probes.Lookup[channel][probe]) == true);
                brightest = math::Max(brightest, probes.Direct[channel][probe]);
            }
            REQUIRE(brightest > 0);
            const float32 floor = brightest * ABSOLUTE_FLOOR_FRACTION;
            for (uint32 probe = 0; probe < PROBE_COUNT; ++probe)
            {
                const float32 direct = probes.Direct[channel][probe];
                const float32 lookup = probes.Lookup[channel][probe];
                const float32 relative = math::Abs(lookup - direct) / math::Max(direct, floor);
                const uint32 elevation = probe / LUDUS_ATMOSPHERE_ENVIRONMENT_PROBE_AZIMUTHS;
                const bool isHorizon = elevation == HORIZON_ELEVATION_LOW || elevation == HORIZON_ELEVATION_HIGH;
                CAPTURE(channel, probe, elevation, direct, lookup, relative);
                if (channel == 0 && elevation >= HORIZON_ELEVATION_HIGH)
                {
                    skyMeans[skyIndex] += direct / UPPER_PROBE_COUNT;
                }
                if (isHorizon == true)
                {
                    worstHorizonRelative = math::Max(worstHorizonRelative, relative);
                    CHECK(relative <= HORIZON_RELATIVE_TOLERANCE);
                }
                else
                {
                    worstRelative = math::Max(worstRelative, relative);
                    CHECK(relative <= RELATIVE_TOLERANCE);
                }
            }
        }
        WARN(sky.Name << ": worst relative error " << worstRelative << " away from the horizon, "
                      << worstHorizonRelative << " within a quarter degree of it; mean sky red " << skyMeans[skyIndex]);
    }
    internal::SetAtmosphereEnvironmentProbeForTesting(false);
    // The overcast case composes the layer: its grey base, not the clear noon sky, fills the upper half.
    constexpr usize NOON = 0;
    constexpr usize OVERCAST = 4;
    constexpr float32 MINIMUM_CLOUD_CHANGE = .25F;
    CHECK(math::Abs(skyMeans[OVERCAST] - skyMeans[NOON]) > MINIMUM_CLOUD_CHANGE * skyMeans[NOON]);
}

TEST_CASE("Atmosphere environment GPU cost for steady and changing skies", "[.benchmark][atmosphere][gpu]")
{
    if (IsRecipeBenchmark() == false)
    {
        SKIP("Set LUDUS_RENDERER_BENCHMARK=1 to measure the atmosphere environment's cost");
    }
    EnvironmentScene scene(true);
    renderer::ViewDescription& camera = scene.GetCamera();
    // One frame's environment scope time, or zero when it did not draw.
    const auto measureFrame = [&]() {
        REQUIRE(rhi::ArmGpuPassTimings(scene.Fixture.Device) == rhi::RasterStatus::Ready);
        ReadAtmosphereFrame(scene.Fixture);
        rhi::GpuPassTimings timings;
        time::Deadline deadline;
        REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
                time::TimeStatus::Ok);
        do
        {
            REQUIRE(rhi::PollLifetime(scene.Fixture.Device) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::GetGpuPassTimings(scene.Fixture.Device, timings) == rhi::RasterStatus::Ready);
        } while ((timings.State == rhi::GpuTimingState::Armed || timings.State == rhi::GpuTimingState::Pending) &&
                 deadline.IsExpired(time::Now()) == false);
        REQUIRE(timings.State == rhi::GpuTimingState::Available);
        float64 nanoseconds = 0;
        for (usize i = 0; i < timings.Count; ++i)
        {
            const rhi::GpuPassTiming& pass = timings.Passes[i];
            if (IsScopeNamed(pass.InnerScope, ENVIRONMENT_SCOPE_NAME) == true &&
                pass.Timing.State == rhi::GpuTimingState::Available)
            {
                nanoseconds += pass.Timing.DurationNanoseconds;
            }
        }
        return nanoseconds;
    };
    REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
    for (uint32 frame = 0; frame < RECIPE_AB_WARMUP_FRAMES; ++frame)
    {
        static_cast<void>(measureFrame());
    }

    // Steady: the published generation is read without drawing.
    const renderer::RenderGraphAtmosphereEnvironmentReport steadyBefore = scene.GetReport();
    float64 steadyNanoseconds = 0;
    for (uint32 frame = 0; frame < RECIPE_AB_FRAMES; ++frame)
    {
        steadyNanoseconds += measureFrame();
    }
    const renderer::RenderGraphAtmosphereEnvironmentReport steady = scene.GetReport();
    CHECK(steady.Draws == steadyBefore.Draws);
    CHECK(steadyNanoseconds == 0);

    // Changing: the Sun moves every frame, so every frame rebuilds and draws a generation.
    StaticArray<uint64, RECIPE_AB_FRAMES> changing{};
    constexpr float32 SUN_STEP_RADIANS = .01F;
    for (uint32 frame = 0; frame < RECIPE_AB_FRAMES; ++frame)
    {
        camera.Atmosphere.DirectionToSunWorld =
            MakeSunDirection(ENVIRONMENT_NOON_SINE, SUN_STEP_RADIANS * static_cast<float32>(frame + 1));
        REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
        changing[frame] = static_cast<uint64>(measureFrame());
        CHECK(changing[frame] > 0);
    }
    const renderer::RenderGraphAtmosphereEnvironmentReport changed = scene.GetReport();
    CHECK(changed.Builds == steady.Builds + RECIPE_AB_FRAMES);
    CHECK(changed.Draws == steady.Draws + RECIPE_AB_FRAMES);
    const uint64 median = GetMedian(changing.GetData(), changing.GetSize());
    WARN("Atmosphere environment: steady "
         << RECIPE_AB_FRAMES << " frames, " << steadyNanoseconds << " ns environment GPU time, " << steady.Hits
         << " hits, " << steady.Builds << " builds; changing median " << median << " ns per rebuild over "
         << RECIPE_AB_FRAMES << " frames, " << changed.Builds << " builds, " << changed.Retirements
         << " retirements, peak " << changed.PeakGenerations << " generations (" << changed.PeakBytes << " bytes)");
}

TEST_CASE("An upscaled output reports the lighting source of the image it resamples", "[render-graph][atmosphere][gpu]")
{
    namespace format = ludus::content::render_graph_format;
    EnvironmentScene scene;
    REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
    renderer::RenderGraphPlan plan = scene.Package->GetPlan();
    Array<format::Resource> resources;
    Array<format::Pass> passes;
    REQUIRE(resources.TryAddRange(plan.Resources) == true);
    REQUIRE(passes.TryAddRange(plan.Passes) == true);
    const uint32 source = passes[passes.GetSize() - 1].Color;
    const uint32 copy = static_cast<uint32>(resources.GetSize());
    const renderer::DeferredLightingSource original = scene.Fixture.Graph.GetDrawableLightingSource(source);
    REQUIRE(original != renderer::DeferredLightingSource::None);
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
    const renderer::RenderGraphPrograms programs =
        scene.Package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    scene.Fixture.Graph.Reset();
    REQUIRE(PollAtmosphereGraph(
                scene.Fixture,
                scene.Fixture.Graph.Initialize(scene.Fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT)) ==
            rhi::RasterStatus::Ready);
    REQUIRE(scene.Update() == rhi::RasterStatus::Ready);
    CHECK(scene.Fixture.Graph.GetDrawableLightingSource(source) == original);
    CHECK(scene.Fixture.Graph.GetDrawableLightingSource(copy) == original);
}
