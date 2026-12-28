#include "../shaders/renderer_atmosphere_layout.h"
#include "recipe_ab_timing.h"
#include "render_graph_cloud_fixture.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string_view>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace threading = ludus::foundation::threading;
namespace timing = ludus::foundation::time;

namespace
{
constexpr usize CLOUD_RGB_CHANNELS = 3;
constexpr float64 CLOUD_READBACK_STEP = 1.0 / 255;
constexpr float32 DAY_SUN_ELEVATION_SINE = 0.6F;
constexpr float32 TWILIGHT_SUN_ELEVATION_SINE = -0.035F;
using CloudFrame = StaticArray<uint8, PIXEL_BYTES>;

float64 ReadCloudProbe(const CloudFrame& frame, usize channel)
{
    return frame[GetPixel(WIDTH / 2, HEIGHT / 2) + channel] * CLOUD_READBACK_STEP;
}

// Thanks to James F. Blinn, Light Reflection Functions for Simulation of Clouds and Dusty Surfaces,
// SIGGRAPH 1982, §3, for treating angular response independently of geometry and optical thickness.
// https://www.microsoft.com/en-us/research/wp-content/uploads/1982/01/p21-blinn.pdf
float64 EvaluateCloudPhaseReference(float64 asymmetry, float64 cosine)
{
    return (1 - asymmetry * asymmetry) /
           (4 * math::kPi * std::pow(1 + asymmetry * asymmetry - 2 * asymmetry * cosine, 1.5));
}

float64 IntegrateIncidentSkyReference(float64 heightKilometres,
                                      math::Vector3d directionWorld,
                                      float64 asymmetry,
                                      math::Vector3d sunWorld,
                                      usize channel)
{
    // Independently integrate the clear atmosphere along each incident ray. The directions are the declared
    // equal-solid-angle stencil and the discrete phase is renormalized over the whole sphere.
    constexpr usize ELEVATIONS = 4;
    constexpr usize AZIMUTHS = 8;
    float64 weightedRadiance = 0;
    float64 weight = 0;
    for (usize elevation = 0; elevation < ELEVATIONS; ++elevation)
    {
        const float64 y = (2 * static_cast<float64>(elevation) + 1) / ELEVATIONS - 1;
        const float64 horizontal = std::sqrt(1 - y * y);
        for (usize azimuth = 0; azimuth < AZIMUTHS; ++azimuth)
        {
            const float64 phi = math::kPi * (2 * static_cast<float64>(azimuth) + 1) / AZIMUTHS;
            const math::Vector3d incomingWorld{horizontal * std::cos(phi), y, horizontal * std::sin(phi)};
            const float64 phase = EvaluateCloudPhaseReference(asymmetry, math::Dot(directionWorld, incomingWorld));
            weight += phase;
            // All negative elevations in this stencil hit the Earth at the fixture's camera altitude.
            if (y > 0)
            {
                constexpr usize SKY_REFERENCE_VIEW_STEPS = 512;
                constexpr usize SKY_REFERENCE_SUN_STEPS = 256;
                weightedRadiance += phase * IntegrateEarthSky(heightKilometres,
                                                              incomingWorld,
                                                              sunWorld,
                                                              channel,
                                                              SKY_REFERENCE_VIEW_STEPS,
                                                              SKY_REFERENCE_SUN_STEPS)
                                                .Radiance;
            }
        }
    }
    return weightedRadiance / weight;
}
} // namespace

TEST_CASE("Cloud single scattering follows the declared angular phase at matched Sun elevations",
          "[render-graph][atmosphere][cloud-layer][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    constexpr float32 EYE_HEIGHT_METRES = 750;
    constexpr float32 BACKDROP_DISTANCE_METRES = 2500;
    constexpr float32 BACKDROP_RADIANCE = 0.5F;
    constexpr float32 ILLUMINANCE = 4;
    constexpr float32 EXTINCTION_PER_METRE = 0.001F;
    constexpr float32 DIRECTIONAL_ASYMMETRY = 0.4F;
    constexpr float32 VIEW_UP = 0.6F;
    constexpr float32 VIEW_FORWARD = -0.8F;
    constexpr float32 SUN_UP = 0.8F;
    constexpr float32 SUN_HORIZONTAL = 0.6F;
    const math::Vector3 directionWorld{0, VIEW_UP, VIEW_FORWARD};
    const math::Vector3d rayWorld = ToDouble(directionWorld);
    camera.CameraPosition = {0, EYE_HEIGHT_METRES, 0};
    camera.Atmosphere.SolarIlluminance = {ILLUMINANCE, ILLUMINANCE, ILLUMINANCE};
    SetCloudCamera(camera, directionWorld, {0, 1, 0});
    scene.SetBackdrop(directionWorld, BACKDROP_DISTANCE_METRES, {});
    renderer::CloudLayerDescription clouds = MakeCloudLayer(EXTINCTION_PER_METRE);
    clouds.Validation.ShouldUseSingleScatteringOnly = true;
    renderer::CloudLayerDescription absorber = clouds;
    absorber.SingleScatteringAlbedo = 0;
    constexpr usize AZIMUTH_COUNT = 2;
    const StaticArray<math::Vector3, AZIMUTH_COUNT> suns{{{0, SUN_UP, SUN_HORIZONTAL}, {0, SUN_UP, -SUN_HORIZONTAL}}};
    constexpr float64 ENTRY_METRES =
        static_cast<float64>(CLOUD_BASE_METRES - EYE_HEIGHT_METRES) / static_cast<float64>(VIEW_UP);
    const float64 cloudTransmittance =
        std::exp(-static_cast<float64>(EXTINCTION_PER_METRE) * static_cast<float64>(CLOUD_THICKNESS_METRES) /
                 static_cast<float64>(VIEW_UP));
    for (const float32 asymmetry : {0.0F, DIRECTIONAL_ASYMMETRY})
    {
        clouds.PhaseAsymmetry = asymmetry;
        StaticArray<float64, AZIMUTH_COUNT> measuredGreen{};
        StaticArray<float64, AZIMUTH_COUNT> predictedGreen{};
        for (usize index = 0; index < AZIMUTH_COUNT; ++index)
        {
            camera.Atmosphere.DirectionToSunWorld = suns[index];
            scene.SetBackdrop(directionWorld, static_cast<float32>(ENTRY_METRES), {});
            const CloudFrame airToEntry = scene.Draw({});
            scene.SetBackdrop(directionWorld, BACKDROP_DISTANCE_METRES, {});
            const CloudFrame clear = scene.Draw({});
            const CloudFrame attenuated = scene.Draw(absorber);
            const CloudFrame scattered = scene.Draw(clouds);
            scene.SetBackdrop(directionWorld,
                              BACKDROP_DISTANCE_METRES,
                              {BACKDROP_RADIANCE, BACKDROP_RADIANCE, BACKDROP_RADIANCE});
            const CloudFrame clearWithBackdrop = scene.Draw({});
            const CloudFrame throughBackdrop = scene.Draw(absorber);
            for (usize channel = 0; channel < CLOUD_RGB_CHANNELS; ++channel)
            {
                const float64 air =
                    ComputeCloudAirTransmittance(camera.CameraPosition, rayWorld, ENTRY_METRES, channel);
                const CloudReference expected = IntegrateCloudReference(clouds,
                                                                        ToDouble(camera.CameraPosition),
                                                                        rayWorld,
                                                                        ToDouble(suns[index]),
                                                                        channel);
                const float64 cloudRadiance = static_cast<float64>(ILLUMINANCE) * air * expected.Radiance;
                const float64 observed = ReadCloudProbe(scattered, channel) - ReadCloudProbe(attenuated, channel);
                const float64 clearAir = ReadCloudProbe(clear, channel);
                const float64 foregroundAir = ReadCloudProbe(airToEntry, channel);
                const float64 expectedAbsorbed = foregroundAir + cloudTransmittance * (clearAir - foregroundAir);
                const float64 backdropWithoutCloud = ReadCloudProbe(clearWithBackdrop, channel) - clearAir;
                const float64 backdropWithCloud =
                    ReadCloudProbe(throughBackdrop, channel) - ReadCloudProbe(attenuated, channel);
                CAPTURE(index,
                        asymmetry,
                        channel,
                        clearAir,
                        cloudRadiance,
                        observed,
                        cloudTransmittance,
                        backdropWithoutCloud,
                        backdropWithCloud);
                CHECK(math::Abs(observed - cloudRadiance) <= CLOUD_READBACK_STEP + cloudRadiance * 0.03);
                CHECK(math::Abs(backdropWithCloud - cloudTransmittance * backdropWithoutCloud) <=
                      2 * CLOUD_READBACK_STEP);
                CHECK(math::Abs(ReadCloudProbe(attenuated, channel) - expectedAbsorbed) <= 2 * CLOUD_READBACK_STEP);
                if (channel == 1)
                {
                    measuredGreen[index] = observed;
                    predictedGreen[index] = cloudRadiance;
                }
            }
        }
        REQUIRE(measuredGreen[0] > CLOUD_READBACK_STEP);
        const float64 measuredRatio = measuredGreen[1] / measuredGreen[0];
        const float64 predictedRatio = predictedGreen[1] / predictedGreen[0];
        const float64 phaseRatio =
            EvaluateCloudPhaseReference(static_cast<float64>(asymmetry), math::Dot(rayWorld, ToDouble(suns[1]))) /
            EvaluateCloudPhaseReference(static_cast<float64>(asymmetry), math::Dot(rayWorld, ToDouble(suns[0])));
        CAPTURE(asymmetry, phaseRatio, predictedRatio, measuredRatio, measuredGreen);
        CHECK(math::Abs(predictedRatio - phaseRatio) <= 0.001 * phaseRatio);
        CHECK(math::Abs(measuredRatio - predictedRatio) <= 0.12 * predictedRatio);
    }
}

TEST_CASE("A compact modulated cloud follows its layer frame and converges over view step budgets",
          "[render-graph][atmosphere][cloud-layer][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    constexpr float32 EXTINCTION_PER_METRE = 0.006F;
    constexpr float32 LAYER_EXTENT_METRES = 800;
    constexpr float32 BACKDROP_RADIANCE = 0.95F;
    constexpr float32 FULL_RAY_METRES = 1500;
    constexpr float32 CLIPPED_RAY_METRES = 850;
    const math::Vector3 directionWorld{0, 0, -1};
    renderer::CloudLayerDescription clouds = MakeCloudLayer(EXTINCTION_PER_METRE);
    clouds.SizeXMetres = LAYER_EXTENT_METRES;
    clouds.SizeZMetres = LAYER_EXTENT_METRES;
    clouds.SingleScatteringAlbedo = 0;
    clouds.Validation.ShouldUseSmoothDensity = true;
    constexpr math::Vector3 TRANSLATION_WORLD{768, 0, -512};
    constexpr usize BUDGET_COUNT = 3;
    constexpr StaticArray<uint32, BUDGET_COUNT> BUDGETS{{8, LUDUS_CLOUD_LAYER_STEPS, 64}};
    constexpr usize PROBE_COUNT = 5;
    // Central, inside the envelope, grazing, completely outside, and an off-axis ray cut by opaque depth.
    constexpr StaticArray<float32, PROBE_COUNT> CAMERA_X_METRES{{0, 135, 285, 330, 135}};
    StaticArray<float64, BUDGET_COUNT> worstError{};
    for (usize index = 0; index < PROBE_COUNT; ++index)
    {
        const math::Vector3 eyeLocal{CAMERA_X_METRES[index],
                                     CLOUD_BASE_METRES + CLOUD_THICKNESS_METRES * 0.7F,
                                     CLOUD_REGION_HALF_DEPTH_METRES + CLOUD_REGION_GAP_METRES};
        const float32 distanceMetres = index == PROBE_COUNT - 1 ? CLIPPED_RAY_METRES : FULL_RAY_METRES;
        const float64 expected = IntegrateCloudDensityReference(clouds,
                                                                ToDouble(eyeLocal),
                                                                ToDouble(directionWorld),
                                                                static_cast<float64>(distanceMetres));
        StaticArray<float64, BUDGET_COUNT> untranslated{};
        for (const math::Vector3 anchorWorld : {math::Vector3{}, TRANSLATION_WORLD})
        {
            camera.Atmosphere.SurfaceAnchorWorld = anchorWorld;
            camera.CameraPosition = eyeLocal + anchorWorld;
            SetCloudCamera(camera, directionWorld, {0, 1, 0});
            scene.SetBackdrop(directionWorld,
                              distanceMetres,
                              {BACKDROP_RADIANCE, BACKDROP_RADIANCE, BACKDROP_RADIANCE});
            const CloudFrame clear = scene.Draw({});
            for (usize budget = 0; budget < BUDGET_COUNT; ++budget)
            {
                clouds.Validation.ViewSteps = BUDGETS[budget];
                const CloudFrame shaded = scene.Draw(clouds);
                renderer::CloudLayerDescription skipped = clouds;
                skipped.Validation.ShouldSkipEmptySpace = true;
                CHECK(scene.Draw(skipped) == shaded);
                const float64 actual = ReadCloudProbe(shaded, 1) / ReadCloudProbe(clear, 1);
                worstError[budget] = math::Max(worstError[budget], math::Abs(actual - expected));
                CAPTURE(index, budget, anchorWorld.X, expected, actual);
                CHECK(math::Abs(actual - expected) <= 2 * CLOUD_READBACK_STEP);
                if (anchorWorld.X == 0)
                {
                    untranslated[budget] = actual;
                }
                else
                {
                    CHECK(math::Abs(untranslated[budget] - actual) <= 2 * CLOUD_READBACK_STEP);
                }
                if (expected == 1)
                {
                    CHECK(shaded == clear);
                }
            }
        }
    }
    UNSCOPED_INFO("Worst transmittance error at 8, 32, 64 steps: " << worstError[0] << ", " << worstError[1] << ", "
                                                                   << worstError[2]);
    CHECK(worstError[1] <= worstError[0] + CLOUD_READBACK_STEP);
    CHECK(worstError[2] <= worstError[0] + CLOUD_READBACK_STEP);
}

TEST_CASE("Incident sky adds the expected cloud single scattering in daytime and twilight",
          "[render-graph][atmosphere][cloud-layer][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    // A camera inside the layer makes the clear-air entry segment zero. Looking at the sky with atmosphere
    // surface lighting disabled provides a sky table with single scattering for the independent integral.
    camera.Atmosphere.ShouldLightScene = false;
    camera.CameraPosition = {0, CLOUD_REGION_EYE_HEIGHT_METRES, 0};
    const math::Vector3 directionWorld{0, 0, -1};
    const math::Vector3d rayWorld = ToDouble(directionWorld);
    SetCloudCamera(camera, directionWorld, {0, 1, 0});
    scene.SetBackdrop({0, 0, 1}, CLOUD_REGION_GAP_METRES, {});
    constexpr float32 EXTINCTION_PER_METRE = 0.0015F;
    constexpr float32 SKY_PHASE_ASYMMETRY = 0.25F;
    renderer::CloudLayerDescription clouds = MakeCloudLayer(EXTINCTION_PER_METRE);
    clouds.SizeZMetres = 2 * CLOUD_REGION_HALF_DEPTH_METRES;
    clouds.PhaseAsymmetry = SKY_PHASE_ASYMMETRY;
    clouds.Validation.ShouldUseSingleScatteringOnly = true;
    const float64 transmittance =
        std::exp(-static_cast<float64>(EXTINCTION_PER_METRE) * static_cast<float64>(CLOUD_REGION_HALF_DEPTH_METRES));
    const float64 scatteringWeight = (1 - transmittance) * static_cast<float64>(clouds.SingleScatteringAlbedo);
    constexpr math::Vector3 CONSTANT_SKY{0.2F, 0.4F, 0.6F};
    clouds.Validation.ConstantSkyRadiance = CONSTANT_SKY;
    const CloudFrame constant = scene.Draw(clouds);
    clouds.Validation.ConstantSkyRadiance = {};
    const CloudFrame dark = scene.Draw(clouds);
    for (usize channel = 0; channel < CLOUD_RGB_CHANNELS; ++channel)
    {
        const float64 observed = ReadCloudProbe(constant, channel) - ReadCloudProbe(dark, channel);
        CHECK(math::Abs(observed - GetCloudChannel(CONSTANT_SKY, channel) * scatteringWeight) <= CLOUD_READBACK_STEP);
    }
    REQUIRE(ReadCloudProbe(dark, 1) == 0);

    constexpr float32 DAY_ILLUMINANCE = 5;
    constexpr float32 TWILIGHT_ILLUMINANCE = 15;
    for (const float32 sunUp : {DAY_SUN_ELEVATION_SINE, TWILIGHT_SUN_ELEVATION_SINE})
    {
        const float32 illuminance = sunUp > 0 ? DAY_ILLUMINANCE : TWILIGHT_ILLUMINANCE;
        const math::Vector3 sunWorld{std::sqrt(1 - sunUp * sunUp), sunUp, 0};
        camera.Atmosphere.DirectionToSunWorld = sunWorld;
        camera.Atmosphere.SolarIlluminance = {illuminance, illuminance, illuminance};
        const CloudFrame clear = scene.Draw({});
        renderer::CloudLayerDescription absorber = clouds;
        absorber.SingleScatteringAlbedo = 0;
        const CloudFrame attenuated = scene.Draw(absorber);
        const CloudFrame sunOnly = scene.Draw(clouds);
        clouds.Validation.AtmosphereSkyStrength = 1;
        const CloudFrame withSky = scene.Draw(clouds);
        clouds.Validation.AtmosphereSkyStrength = 0;
        if (sunUp < 0)
        {
            CHECK(sunOnly == attenuated);
            CHECK(ReadCloudProbe(withSky, 2) > ReadCloudProbe(sunOnly, 2));
        }
        for (usize channel = 0; channel < CLOUD_RGB_CHANNELS; ++channel)
        {
            const float64 expectedSky =
                scatteringWeight * static_cast<float64>(illuminance) *
                IntegrateIncidentSkyReference(static_cast<float64>(CLOUD_REGION_EYE_HEIGHT_METRES) /
                                                  CLOUD_METRES_PER_KILOMETRE,
                                              rayWorld,
                                              static_cast<float64>(SKY_PHASE_ASYMMETRY),
                                              ToDouble(sunWorld),
                                              channel);
            const float64 clearAir = ReadCloudProbe(clear, channel);
            const float64 transmitted = ReadCloudProbe(attenuated, channel);
            const float64 observedSky = ReadCloudProbe(withSky, channel) - ReadCloudProbe(sunOnly, channel);
            CAPTURE(sunUp, channel, clearAir, transmittance, transmitted, expectedSky, observedSky);
            REQUIRE(ReadCloudProbe(withSky, channel) < 1);
            CHECK(math::Abs(transmitted - clearAir * transmittance) <= CLOUD_READBACK_STEP);
            CHECK(math::Abs(observedSky - expectedSky) <= CLOUD_READBACK_STEP + 0.06 * expectedSky);
        }
    }
}

namespace
{
constexpr float32 TRAVERSAL_EYE_GAP_METRES = 500;
constexpr float32 TRAVERSAL_BACKDROP_NEAR_METRES = 1250;
constexpr float32 TRAVERSAL_BACKDROP_FAR_METRES = 1600;
constexpr math::Vector3 TRAVERSAL_VIEW_WORLD{0, 0, -1};
constexpr math::Vector3 TRAVERSAL_BRIGHT_BACKDROP{12, 16, 20};
constexpr float32 TRAVERSAL_EXPOSURE = 0.0625F;

renderer::CloudLayerDescription MakeCloudTraversalField(bool isSparse)
{
    constexpr float32 FOREGROUND_EXTINCTION_PER_METRE = 0.012F;
    constexpr float32 BACKGROUND_EXTINCTION_PER_METRE = 0.003F;
    constexpr float32 SPARSE_REAR_LENGTH_METRES = 100;
    renderer::CloudLayerDescription clouds = MakeCloudRegions(
    {
        .FrontPerMetre = isSparse == true ? 0 : FOREGROUND_EXTINCTION_PER_METRE,
        .BackPerMetre = BACKGROUND_EXTINCTION_PER_METRE,
    });
    if (isSparse == true)
    {
        clouds.TestField.SplitOffsetMetres = SPARSE_REAR_LENGTH_METRES - CLOUD_REGION_HALF_DEPTH_METRES;
    }
    clouds.TestField.Regions[CLOUD_FRONT_REGION].SourceRadiance = {0.5F, 0.25F, 0.125F};
    clouds.TestField.Regions[CLOUD_BACK_REGION].SourceRadiance = {24, 8, 32};
    // Retain some direct scattering so the timing exercises lighting work as well as emitted source.
    clouds.SingleScatteringAlbedo = 0.9F;
    clouds.Validation.ShouldUseSingleScatteringOnly = true;
    return clouds;
}

void SetCloudTraversalCamera(renderer::ViewDescription& inoutCamera, uint32 width, uint32 height)
{
    inoutCamera.CameraPosition = {0,
                                  CLOUD_REGION_EYE_HEIGHT_METRES,
                                  CLOUD_REGION_HALF_DEPTH_METRES + TRAVERSAL_EYE_GAP_METRES};
    inoutCamera.Atmosphere.SolarIlluminance = {2, 2, 2};
    SetCloudCamera(inoutCamera, TRAVERSAL_VIEW_WORLD, {0, 1, 0}, width, height);
}

float64 DecodeCloudTraversalRadiance(uint8 code)
{
    const float64 mapped = static_cast<float64>(math::DecodeSrgb(static_cast<float32>(code * CLOUD_READBACK_STEP)));
    return mapped / ((1 - mapped) * static_cast<float64>(TRAVERSAL_EXPOSURE));
}
} // namespace

TEST_CASE("Cloud empty-space skipping preserves clipped HDR background and a bright rear source",
          "[render-graph][atmosphere][cloud-layer][gpu][reference-compute]")
{
    CloudBackdropScene scene(WIDTH, HEIGHT, false, TRAVERSAL_EXPOSURE);
    SetCloudTraversalCamera(scene.GetCamera(), WIDTH, HEIGHT);
    float64 maximumLinearDifference = 0;
    for (const bool isSparse : {true, false})
    {
        renderer::CloudLayerDescription clouds = MakeCloudTraversalField(isSparse);
        for (const float32 depth : {TRAVERSAL_BACKDROP_NEAR_METRES, TRAVERSAL_BACKDROP_FAR_METRES})
        {
            scene.SetBackdrop(TRAVERSAL_VIEW_WORLD, depth, TRAVERSAL_BRIGHT_BACKDROP);
            clouds.Validation.ShouldSkipEmptySpace = false;
            const CloudFrame full = scene.Draw(clouds);
            clouds.Validation.ShouldSkipEmptySpace = true;
            const CloudFrame skipped = scene.Draw(clouds);
            constexpr uint8 MAXIMUM_CODE = 255;
            uint8 highestCode = 0;
            for (usize pixel = 0; pixel < PIXEL_BYTES; pixel += TEXEL_BYTES)
            {
                for (usize channel = 0; channel < CLOUD_RGB_CHANNELS; ++channel)
                {
                    const uint8 fullCode = full[pixel + channel];
                    const uint8 skippedCode = skipped[pixel + channel];
                    highestCode = math::Max(highestCode, math::Max(fullCode, skippedCode));
                    if (fullCode != skippedCode && fullCode < MAXIMUM_CODE && skippedCode < MAXIMUM_CODE)
                    {
                        const float64 difference = math::Abs(DecodeCloudTraversalRadiance(fullCode) -
                                                             DecodeCloudTraversalRadiance(skippedCode));
                        maximumLinearDifference = math::Max(difference, maximumLinearDifference);
                    }
                }
            }
            CAPTURE(isSparse, depth);
            REQUIRE(highestCode < MAXIMUM_CODE);
            CHECK(skipped == full);
            const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
            if (isSparse == true)
            {
                CHECK(DecodeCloudTraversalRadiance(full[center]) > 1);
            }
            else
            {
                renderer::CloudLayerDescription darkBehind = clouds;
                darkBehind.TestField.Regions[CLOUD_BACK_REGION].SourceRadiance = {};
                const CloudFrame dark = scene.Draw(darkBehind);
                CHECK(full[center + 2] > dark[center + 2]);
            }
        }
    }
    UNSCOPED_INFO("Maximum decoded scene-linear difference: " << maximumLinearDifference);
    CHECK(maximumLinearDifference == 0);
}

namespace
{
constexpr uint32 FRAME_WIDTH = 1920;
constexpr uint32 FRAME_HEIGHT = 1080;
struct TimingCase final
{
    const char* Name;
    renderer::CloudLayerDescription Clouds;
    float32 SunUp = DAY_SUN_ELEVATION_SINE;
    renderer::FogDescription Fog{};
};

template <usize SAMPLE_COUNT, usize CASE_COUNT>
void MeasureAtmosphere(CloudBackdropScene& inoutScene, const StaticArray<TimingCase, CASE_COUNT>& cases)
{
    using Samples = StaticArray<uint64, SAMPLE_COUNT>;
    StaticArray<Samples, CASE_COUNT> frameNanoseconds{};
    StaticArray<Samples, CASE_COUNT> resolveNanoseconds{};
    StaticArray<uint64, CASE_COUNT> liveBytes{};
    uint64 peakResourceBytes = 0;
    rhi::GpuPassTimings passes;
    const rhi::DeviceHandle device = inoutScene.Fixture.Device;
    constexpr uint64 TIMING_DEADLINE_SECONDS = 60;
    const auto render = [&]() {
        rhi::SubmissionToken submission;
        REQUIRE(inoutScene.Fixture.Graph.Render(inoutScene.Fixture.Surface, FRAME_WIDTH, FRAME_HEIGHT, submission) ==
                rhi::RasterStatus::Ready);
        return submission;
    };
    for (usize sample = 0; sample < SAMPLE_COUNT; ++sample)
    {
        for (usize order = 0; order < CASE_COUNT; ++order)
        {
            const usize index = sample % 2 == 0 ? order : CASE_COUNT - order - 1;
            const float32 sunUp = cases[index].SunUp;
            inoutScene.GetCamera().Atmosphere.DirectionToSunWorld = {std::sqrt(1 - sunUp * sunUp), sunUp, 0};
            inoutScene.GetCamera().Atmosphere.Fog = cases[index].Fog;
            inoutScene.Prepare(cases[index].Clouds);
            // The first frame can fill the shadow atlas and sky tables. Time the same published view after that work.
            const rhi::SubmissionToken warmup = render();
            timing::Deadline deadline;
            REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(TIMING_DEADLINE_SECONDS)) == timing::TimeStatus::Ok);
            rhi::RasterStatus warmupStatus = rhi::GetStatus(device, warmup);
            while (warmupStatus == rhi::RasterStatus::Pending && deadline.IsExpired(timing::Now()) == false)
            {
                threading::YieldThread();
                REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
                warmupStatus = rhi::GetStatus(device, warmup);
            }
            REQUIRE(warmupStatus == rhi::RasterStatus::Ready);
            const rhi::RasterStatus passStatus = rhi::ArmGpuPassTimings(device);
            if (passStatus == rhi::RasterStatus::Unsupported)
            {
                SKIP("[capability-unavailable:timestamp-queries] Per-pass GPU timing is unavailable");
            }
            REQUIRE(passStatus == rhi::RasterStatus::Ready);
            REQUIRE(rhi::ArmGpuTiming(device) == rhi::RasterStatus::Ready);
            static_cast<void>(render());
            rhi::GpuTiming frame;
            REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(TIMING_DEADLINE_SECONDS)) == timing::TimeStatus::Ok);
            do
            {
                REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
                REQUIRE(rhi::GetGpuTiming(device, frame) == rhi::RasterStatus::Ready);
                REQUIRE(rhi::GetGpuPassTimings(device, passes) == rhi::RasterStatus::Ready);
                if (frame.State == rhi::GpuTimingState::Pending || passes.State == rhi::GpuTimingState::Pending)
                {
                    threading::YieldThread();
                }
            } while ((frame.State == rhi::GpuTimingState::Pending || passes.State == rhi::GpuTimingState::Pending) &&
                     deadline.IsExpired(timing::Now()) == false);
            REQUIRE(frame.State == rhi::GpuTimingState::Available);
            REQUIRE(passes.State == rhi::GpuTimingState::Available);
            // A backend can omit other physical operations. The resolve must have one complete timing sample.
            uint64 resolve = 0;
            usize resolvePassCount = 0;
            for (usize passIndex = 0; passIndex < passes.Count; ++passIndex)
            {
                const rhi::GpuPassTiming& pass = passes.Passes[passIndex];
                if (std::string_view{pass.InnerScope.Name.GetData()} == "Deferred/Lighting")
                {
                    REQUIRE(pass.Timing.State == rhi::GpuTimingState::Available);
                    resolve = static_cast<uint64>(pass.Timing.DurationNanoseconds);
                    ++resolvePassCount;
                }
            }
            CAPTURE(sample, index, cases[index].Name, passes.Count, passes.DroppedPasses);
            REQUIRE(resolvePassCount == 1);
            REQUIRE(resolve > 0);
            rhi::StorageUsage storage;
            REQUIRE(rhi::GetStorageUsage(device, storage) == rhi::RasterStatus::Ready);
            peakResourceBytes = math::Max(peakResourceBytes, storage.PeakResourceBytes);
            liveBytes[index] = math::Max(liveBytes[index], storage.ResourceBytes);
            frameNanoseconds[index][sample] = static_cast<uint64>(frame.DurationNanoseconds);
            resolveNanoseconds[index][sample] = resolve;
        }
    }
    WARN("Device peak resource bytes across all cases " << peakResourceBytes);
    // GetMedian sorts each sample array in place. Use the nearest rank for p95.
    constexpr usize P95_INDEX = (SAMPLE_COUNT * 95 + 99) / 100 - 1;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        WARN(cases[index].Name << " frame " << GetMedian(frameNanoseconds[index].GetData(), SAMPLE_COUNT)
                               << " ns, deferred resolve "
                               << GetMedian(resolveNanoseconds[index].GetData(), SAMPLE_COUNT) << " ns");
        WARN(cases[index].Name << " p95 frame " << frameNanoseconds[index][P95_INDEX] << " ns, deferred resolve "
                               << resolveNanoseconds[index][P95_INDEX] << " ns, maximum sampled live bytes "
                               << liveBytes[index]);
    }
}
} // namespace

TEST_CASE("Measure cloud traversal, view-step budgets and skylight in the native graph", "[.benchmark][cloud-layer]")
{
    constexpr usize SAMPLE_COUNT = 7;
    CloudBackdropScene scene(FRAME_WIDTH, FRAME_HEIGHT, true, TRAVERSAL_EXPOSURE);
    SetCloudTraversalCamera(scene.GetCamera(), FRAME_WIDTH, FRAME_HEIGHT);
    scene.SetBackdrop(TRAVERSAL_VIEW_WORLD, TRAVERSAL_BACKDROP_FAR_METRES, TRAVERSAL_BRIGHT_BACKDROP);
    const renderer::CloudLayerDescription sparse = MakeCloudTraversalField(true);
    renderer::CloudLayerDescription sparseSkipping = sparse;
    sparseSkipping.Validation.ShouldSkipEmptySpace = true;
    const renderer::CloudLayerDescription dense = MakeCloudTraversalField(false);
    renderer::CloudLayerDescription denseSkipping = dense;
    denseSkipping.Validation.ShouldSkipEmptySpace = true;
    renderer::CloudLayerDescription smooth = MakeCloudLayer(0.006F);
    smooth.SizeXMetres = 2 * CLOUD_REGION_HALF_DEPTH_METRES;
    smooth.SizeZMetres = 2 * CLOUD_REGION_HALF_DEPTH_METRES;
    smooth.Validation.ShouldUseSmoothDensity = true;
    renderer::CloudLayerDescription smoothCoarse = smooth;
    smoothCoarse.Validation.ViewSteps = 8;
    renderer::CloudLayerDescription smoothFine = smooth;
    smoothFine.Validation.ViewSteps = 64;
    renderer::CloudLayerDescription sunOnly = MakeCloudLayer(0.0015F);
    sunOnly.SizeZMetres = 2 * CLOUD_REGION_HALF_DEPTH_METRES;
    sunOnly.Validation.ShouldUseSingleScatteringOnly = true;
    renderer::CloudLayerDescription skylight = sunOnly;
    skylight.Validation.AtmosphereSkyStrength = 1;
    constexpr usize CASE_COUNT = 12;
    const StaticArray<TimingCase, CASE_COUNT> cases{{
        {"clear", {}},
        {"sparse full", sparse},
        {"sparse skip", sparseSkipping},
        {"dense full", dense},
        {"dense skip", denseSkipping},
        {"smooth 8", smoothCoarse},
        {"smooth 32", smooth},
        {"smooth 64", smoothFine},
        {"day Sun only", sunOnly},
        {"day Sun and sky", skylight},
        {"twilight Sun only", sunOnly, TWILIGHT_SUN_ELEVATION_SINE},
        {"twilight Sun and sky", skylight, TWILIGHT_SUN_ELEVATION_SINE},
    }};
    MeasureAtmosphere<SAMPLE_COUNT>(scene, cases);
}

TEST_CASE("Measure fixed-step fog with clear, lit and overlapping shadow controls", "[.benchmark][fog-cost]")
{
    constexpr usize SAMPLE_COUNT = 20;
    CloudBackdropScene scene(FRAME_WIDTH, FRAME_HEIGHT, true, TRAVERSAL_EXPOSURE);
    scene.GetCamera().CameraPosition = {0, 2, 6};
    scene.GetCamera().Atmosphere.SolarIlluminance = {2, 2, 2};
    SetCloudCamera(scene.GetCamera(), TRAVERSAL_VIEW_WORLD, {0, 1, 0}, FRAME_WIDTH, FRAME_HEIGHT);
    scene.SetBackdrop(TRAVERSAL_VIEW_WORLD, 12, TRAVERSAL_BRIGHT_BACKDROP);
    renderer::FogDescription lit
    {
        .LocalExtinctionPerMetre = 0.15F,
        .Albedo = 0.8F,
        .Volume = {{0, 2, 0}, {4, 2, 4}},
        .LightPositionWorld = {4, 2, 0},
        .LightIntensity = {240, 240, 240},
        .LightRangeMetres = 16,
    };
    renderer::FogDescription narrow = lit;
    narrow.Blocker = {{2, 2, 1}, {0.05F, 2, 0.8F}};
    narrow.SecondBlocker = {{2, 2, -1}, {0.05F, 2, 0.8F}};
    renderer::FogDescription overlap = narrow;
    overlap.SecondBlocker.CenterWorld.Z = 0.5F;
    renderer::FogDescription unlit = narrow;
    unlit.LightRangeMetres = 0;
    renderer::FogDescription height = narrow;
    height.HeightExtinctionPerMetre = 0.01F;
    constexpr usize CASE_COUNT = 6;
    const StaticArray<TimingCase, CASE_COUNT> cases{{
        {"clear", {}},
        {"solar", {}, DAY_SUN_ELEVATION_SINE, unlit},
        {"lit", {}, DAY_SUN_ELEVATION_SINE, lit},
        {"narrow", {}, DAY_SUN_ELEVATION_SINE, narrow},
        {"overlap", {}, DAY_SUN_ELEVATION_SINE, overlap},
        {"height + shaft", {}, DAY_SUN_ELEVATION_SINE, height},
    }};
    MeasureAtmosphere<SAMPLE_COUNT>(scene, cases);
}
