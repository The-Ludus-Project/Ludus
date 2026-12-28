#include "render_graph_cloud_fixture.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/views.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;

namespace
{
constexpr math::Vector3 VIEW_WORLD{0, 0, -1};
constexpr float64 READBACK_STEP = 1.0 / 255;
constexpr int32 EYE_HEIGHT = 2;
constexpr float32 WALL = 4;
constexpr int32 LIGHT_INTENSITY = 240;
constexpr int32 RANGE = 16;
constexpr float32 FOG_EXTINCTION = 0.15F;
constexpr float32 ALBEDO = 0.8F;
constexpr usize CHANNELS = 3;

renderer::FogDescription MakeShaft()
{
    return
    {
        .LocalExtinctionPerMetre = FOG_EXTINCTION,
        .Albedo = ALBEDO,
        .Volume = {{0, EYE_HEIGHT, 0}, {WALL, 1, WALL}},
        .LightPositionWorld = {WALL, EYE_HEIGHT, 0},
        .LightIntensity = {LIGHT_INTENSITY, LIGHT_INTENSITY, LIGHT_INTENSITY},
        .LightRangeMetres = RANGE,
    };
}

void SetFogCamera(CloudBackdropScene& inoutScene, float32 z)
{
    renderer::ViewDescription& camera = inoutScene.GetCamera();
    camera.CameraPosition = {0, EYE_HEIGHT, z};
    SetCloudCamera(camera, VIEW_WORLD, {0, 1, 0});
}

// Project all four XZ corners onto the central ray from (4,2,0). The point and every sample
// lie on the blockers' Y midplane. Unlike the GPU, this never casts a box ray.
bool IsInShadow(const renderer::FogBox& box, float64 z)
{
    if (static_cast<float64>(box.HalfSizeWorld.X) == 0)
    {
        return false;
    }
    constexpr float64 LIGHT_X = static_cast<float64>(WALL);
    float64 near = LIGHT_X;
    float64 far = -LIGHT_X;
    for (const float64 xCorner : {-1.0, 1.0})
    {
        for (const float64 zCorner : {-1.0, 1.0})
        {
            const float64 x =
                static_cast<float64>(box.CenterWorld.X) + xCorner * static_cast<float64>(box.HalfSizeWorld.X);
            const float64 projected =
                (static_cast<float64>(box.CenterWorld.Z) + zCorner * static_cast<float64>(box.HalfSizeWorld.Z)) *
                LIGHT_X / (LIGHT_X - x);
            near = math::Min(near, projected);
            far = math::Max(far, projected);
        }
    }
    return near <= z && z <= far;
}

float64 IntegrateShaft(const renderer::FogDescription& fog, float64 eye, float64 receiver)
{
    constexpr usize SAMPLES = 32768;
    const float64 start = math::Min(eye, static_cast<float64>(WALL));
    const float64 end = math::Max(receiver, static_cast<float64>(-WALL));
    const float64 step = (start - end) / SAMPLES;
    float64 sum = 0;
    if (start <= end)
    {
        return 0;
    }
    // Green extinction at 2 m from the independent curved Earth quadrature over a horizontal metre.
    const float64 air = -std::log(ComputeCloudAirTransmittance({0, EYE_HEIGHT, 0}, {0, 0, -1}, 1, 1));
    for (usize i = 0; i < SAMPLES; ++i)
    {
        const float64 z = start - (static_cast<float64>(i) + 0.5) * step;
        if (IsInShadow(fog.Blocker, z) == true || IsInShadow(fog.SecondBlocker, z) == true)
        {
            continue;
        }
        const float64 squared = static_cast<float64>(WALL * WALL) + z * z;
        const float64 distance = std::sqrt(squared);
        const float64 window = 1 - squared * squared / std::pow(RANGE, 4);
        const float64 depth =
            static_cast<float64>(FOG_EXTINCTION) * (start - z + distance) + air * (eye - z + distance);
        sum += std::exp(-depth) * window * window / squared;
    }
    return sum * step * LIGHT_INTENSITY * static_cast<float64>(FOG_EXTINCTION) * static_cast<float64>(ALBEDO) /
           (4 * math::kPi);
}
} // namespace

TEST_CASE("Fog clips opaque endpoints and combines overlapping point light shadows once",
          "[render-graph][atmosphere][fog][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    renderer::FogDescription& fog = scene.GetCamera().Atmosphere.Fog;
    float64 maximumError = 0;
    float64 integratedError = 0;
    float64 energy = 0;
    for (const float32 eye : {6.0F, 4.0F, 2.0F})
    {
        SetFogCamera(scene, eye);
        for (const float32 separation : {-1.0F, 0.0F, 0.25F, 0.625F, 1.0F, 4.0F})
        {
            fog = MakeShaft();
            if (separation >= 0)
            {
                const float32 halfWidth = separation == 4 ? 4 : 0.5F;
                fog.Blocker = {{2, EYE_HEIGHT, separation}, {0.05F, 1, halfWidth}};
                fog.SecondBlocker = {{2, EYE_HEIGHT, -separation}, {0.05F, 1, halfWidth}};
            }
            for (const float32 receiver : {4.5F, 3.0F, 1.1F, 0.95F, 0.1F, -0.1F, -1.1F, -3.0F, -5.0F})
            {
                if (eye - receiver <= 1)
                {
                    continue;
                }
                scene.SetBackdrop(VIEW_WORLD, eye - receiver, {});
                const float64 observed = scene.Draw({})[GetPixel(WIDTH / 2, HEIGHT / 2) + 1] * READBACK_STEP;
                const float64 expected = IntegrateShaft(fog, static_cast<float64>(eye), static_cast<float64>(receiver));
                const float64 error = math::Abs(observed - expected);
                CAPTURE(eye, separation, receiver, observed, expected);
                maximumError = math::Max(error, maximumError);
                integratedError += observed - expected;
                energy += expected;
                CHECK(error <= (expected == 0 ? READBACK_STEP : 0.025));
            }
        }
    }
    WARN("Shaft maximum absolute error " << maximumError << ", signed energy fraction " << integratedError / energy);
    CHECK(math::Abs(integratedError) < 0.03 * energy);
}

TEST_CASE("The projected fog light retains its clipped inverse-square core",
          "[render-graph][atmosphere][fog][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    SetFogCamera(scene, 6);
    renderer::ViewDescription& camera = scene.GetCamera();
    constexpr float32 LENGTH = 7.21110255F;
    const math::Vector3 directionWorld = math::Vector3{4, 0, -6} / LENGTH;
    SetCloudCamera(camera, directionWorld, {0, 1, 0});
    scene.SetBackdrop(directionWorld, 9, {});
    camera.Atmosphere.Fog = MakeShaft();
    // Keep the high intensity peak within a raw 8-bit channel. Both light and camera legs
    // together span the same chord at every sample up to the light on the exit face.
    camera.Atmosphere.Fog.LightIntensity = {0.5F, 0.5F, 0.5F};
    constexpr uint32 STEPS = 131072;
    const float64 distance = std::sqrt(52.0);
    const float64 chord = distance * 2 / 3;
    const float64 air = ComputeCloudAirTransmittance(camera.CameraPosition, ToDouble(directionWorld), distance, 1);
    float64 sum = 0;
    for (uint32 i = 0; i < STEPS; ++i)
    {
        const float64 t = (i + 0.5) * chord / STEPS;
        const float64 window = 1 - std::pow(t / RANGE, 4);
        sum += window * window / math::Max(t * t, 0.0001);
    }
    const float64 expected = sum * chord / STEPS * air * std::exp(-0.15 * chord) * 0.15 * 0.8 * 0.5 / (4 * math::kPi);
    for (const bool hasShelter : {false, true})
    {
        if (hasShelter == true)
        {
            // A disjoint shelter selects the general integrator without changing either chord.
            camera.Atmosphere.Fog.Shelter = {{-10, 2, 0}, {1, 1, 1}};
        }
        const float64 observed = scene.Draw({})[GetPixel(WIDTH / 2, HEIGHT / 2) + 1] * READBACK_STEP;
        CAPTURE(hasShelter, observed, expected);
        CHECK(math::Abs(observed - expected) <= 2 * READBACK_STEP);
    }
}

TEST_CASE("Fog and cloud extinction share the air segment through a dry window and camera cuts",
          "[render-graph][atmosphere][fog][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    renderer::CloudLayerDescription deck = MakeCloudLayer(0.08F);
    deck.BaseHeightMetres = 1;
    deck.ThicknessMetres = 2;
    deck.SizeZMetres = 4;
    deck.SingleScatteringAlbedo = 0;
    for (const float32 eye : {5.0F, 8.0F, 2.0F, 5.0F})
    {
        SetFogCamera(scene, eye);
        for (const float32 receiver : {4.5F, 3.0F, 0.0F, -5.0F})
        {
            const float32 distance = eye - receiver;
            if (distance <= 1)
            {
                continue;
            }
            const float64 exterior = math::Max(0.0, static_cast<float64>(math::Min(eye, WALL) - receiver));
            const float64 local = math::Min(exterior, static_cast<float64>(math::Min(eye, WALL) + WALL));
            const float64 cloud = math::Max(0.0, static_cast<float64>(2 - math::Max(-2.0F, receiver)));
            scene.SetBackdrop(VIEW_WORLD, distance, {0.8F, 0.8F, 0.8F});
            for (const bool hasHeight : {false, true})
            {
                for (const bool hasLocal : {false, true})
                {
                    camera.Atmosphere.Fog =
                    {
                        .HeightExtinctionPerMetre = hasHeight == true ? 0.1F : 0.0F,
                        .ScaleHeightMetres = EYE_HEIGHT,
                        .LocalExtinctionPerMetre = hasLocal == true ? FOG_EXTINCTION : 0.0F,
                        .Albedo = 0,
                        .Volume = {{0, EYE_HEIGHT, 0}, {WALL, 1, WALL}},
                        .Shelter = {{0, EYE_HEIGHT, 6}, {2, 1, 2}},
                    };
                    for (const bool hasCloud : {false, true})
                    {
                        deck.IsEnabled = hasCloud;
                        const float64 depth =
                            (hasHeight == true ? exterior * 0.1 * std::exp(-1.0) : 0) +
                            (hasLocal == true ? local * static_cast<float64>(FOG_EXTINCTION) : 0) +
                            (hasCloud == true ? cloud * static_cast<float64>(deck.ExtinctionPerMetre) : 0);
                        const StaticArray<uint8, PIXEL_BYTES>& frame = scene.Draw(deck);
                        for (usize channel = 0; channel < CHANNELS; ++channel)
                        {
                            const float64 air = ComputeCloudAirTransmittance(camera.CameraPosition,
                                                                             {0, 0, -1},
                                                                             static_cast<float64>(distance),
                                                                             channel);
                            const float64 expected = 0.8 * std::exp(-depth) * air;
                            const float64 observed = frame[GetPixel(WIDTH / 2, HEIGHT / 2) + channel] * READBACK_STEP;
                            CAPTURE(eye, receiver, hasHeight, hasLocal, hasCloud, expected, observed);
                            CHECK(math::Abs(observed - expected) <= 2 * READBACK_STEP);
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("Fog attenuates cloud emission within the shared view interval",
          "[render-graph][atmosphere][fog][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    SetFogCamera(scene, 5);
    renderer::ViewDescription& camera = scene.GetCamera();
    camera.Atmosphere.Fog = MakeShaft();
    camera.Atmosphere.Fog.LightRangeMetres = 0;
    camera.Atmosphere.Fog.HeightExtinctionPerMetre = 0.1F;
    camera.Atmosphere.Fog.ScaleHeightMetres = EYE_HEIGHT;
    camera.Atmosphere.Fog.Shelter = {{0, EYE_HEIGHT, 6}, {2, 1, 2}};
    renderer::CloudLayerDescription deck = MakeCloudRegions({0.3F, 0.5F});
    deck.BaseHeightMetres = 1;
    deck.ThicknessMetres = 2;
    deck.SizeZMetres = 4;
    // Deliberately cut a step. The near region emits red and the far one green.
    deck.TestField.SplitOffsetMetres = 0.13F;
    deck.TestField.Regions[CLOUD_FRONT_REGION].SourceRadiance = {1, 0, 0};
    deck.TestField.Regions[CLOUD_BACK_REGION].SourceRadiance = {0, 1, 0};
    for (const float32 receiver : {3.0F, 1.0F, -1.0F, -3.0F})
    {
        scene.SetBackdrop(VIEW_WORLD, 5 - receiver, {});
        const StaticArray<uint8, PIXEL_BYTES>& frame = scene.Draw(deck);
        const float64 front = math::Max(0.0, 2.0 - math::Max(0.13, static_cast<float64>(receiver)));
        const float64 back = math::Max(0.0, 0.13 - math::Max(-2.0, static_cast<float64>(receiver)));
        for (usize channel = 0; channel < 2; ++channel)
        {
            const float64 air = -std::log(ComputeCloudAirTransmittance(camera.CameraPosition, {0, 0, -1}, 1, channel));
            const float64 combined = air + static_cast<float64>(FOG_EXTINCTION) + 0.1 * std::exp(-1.0);
            const float64 prefix = std::exp(-air - 2 * combined);
            const float64 expected = channel == 0
                                         ? prefix * 0.3 * (1 - std::exp(-(combined + 0.3) * front)) / (combined + 0.3)
                                         : prefix * std::exp(-(combined + 0.3) * front) * 0.5 *
                                               (1 - std::exp(-(combined + 0.5) * back)) / (combined + 0.5);
            const float64 observed = frame[GetPixel(WIDTH / 2, HEIGHT / 2) + channel] * READBACK_STEP;
            CAPTURE(receiver, channel, observed, expected);
            CHECK(math::Abs(observed - expected) <= 2 * READBACK_STEP);
        }
    }
}

TEST_CASE("Repartitioning a constant fog source preserves radiance and transmission at opaque depth",
          "[render-graph][atmosphere][fog][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    SetFogCamera(scene, 4);
    renderer::ViewDescription& camera = scene.GetCamera();
    constexpr int32 CHORD = 7;
    constexpr int32 ILLUMINANCE = 8;
    constexpr float64 BACKGROUND = 0.25;
    constexpr usize SUN_STEPS = 4096;
    float64 solar = 0;
    REQUIRE(
        ComputeEarthSolarTransmittance({0, EARTH_GROUND_RADIUS_KILOMETRES + EYE_HEIGHT / CLOUD_METRES_PER_KILOMETRE, 0},
                                       {0, 1, 0},
                                       1,
                                       SUN_STEPS,
                                       solar) == true);
    const float64 air = ComputeEarthExtinction(EYE_HEIGHT / CLOUD_METRES_PER_KILOMETRE, 1) / CLOUD_METRES_PER_KILOMETRE;
    camera.Atmosphere.SolarIlluminance = {ILLUMINANCE, ILLUMINANCE, ILLUMINANCE};
    for (const float64 extinction : {0.0, 0.00001, 0.15, 2.0})
    {
        // The light crosses one vertical metre in this box. The point light is off.
        const float64 source = solar * ILLUMINANCE * static_cast<float64>(ALBEDO) * extinction *
                               std::exp(-static_cast<float64>(extinction)) / (4 * math::kPi);
        const float64 expectedT = std::exp(-(extinction + air) * CHORD);
        const float64 expectedL = source * (1 - expectedT) / (extinction + air);
        float64 first = 0;
        for (const float32 stride : {7.0F, 1.0F, 2.0F, 0.0F})
        {
            renderer::FogDescription& fog = camera.Atmosphere.Fog;
            fog = MakeShaft();
            fog.LightRangeMetres = 0;
            fog.LocalExtinctionPerMetre = static_cast<float32>(extinction);
            fog.MinimumLocalStepMetres = stride;
            scene.SetBackdrop(VIEW_WORLD, CHORD, {});
            const float64 observedL = scene.Draw({})[GetPixel(WIDTH / 2, HEIGHT / 2) + 1] * READBACK_STEP;
            scene.SetBackdrop(VIEW_WORLD, CHORD, {BACKGROUND, BACKGROUND, BACKGROUND});
            const float64 observedT =
                (scene.Draw({})[GetPixel(WIDTH / 2, HEIGHT / 2) + 1] * READBACK_STEP - observedL) / BACKGROUND;
            if (stride == CHORD)
            {
                first = observedL;
            }
            CAPTURE(extinction, stride, expectedL, expectedT, observedL, observedT);
            CHECK(math::Abs(observedL - first) <= READBACK_STEP);
            CHECK(math::Abs(observedL - expectedL) <= 2 * READBACK_STEP);
            CHECK(math::Abs(observedT - expectedT) <= READBACK_STEP / BACKGROUND);
        }
    }
}

TEST_CASE("A low Sun and a distant silhouette keep the same foreground fog on sky and surface rays",
          "[render-graph][atmosphere][fog][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    camera.CameraPosition = {0, EYE_HEIGHT, 0};
    constexpr float32 SUN_SINE = 0.05F;
    camera.Atmosphere.DirectionToSunWorld = {std::sqrt(1 - SUN_SINE * SUN_SINE), SUN_SINE, 0};
    camera.Atmosphere.SolarIlluminance = {2, 2, 2};
    constexpr float32 DISTANCE = 500;
    constexpr int32 HALF_WIDTH = 2;
    constexpr int32 LENGTH = 8;
    for (const float32 slope : {-0.002F, 0.0F, 0.002F})
    {
        const math::Vector3 directionWorld{0, slope, -std::sqrt(1 - slope * slope)};
        SetCloudCamera(camera, directionWorld, {0, 1, 0});
        const float64 depth = static_cast<float64>(FOG_EXTINCTION) * LENGTH / -static_cast<float64>(directionWorld.Z);
        const float64 transmission = std::exp(-depth);
        float64 solar = 0;
        REQUIRE(ComputeEarthSolarTransmittance(
                    {0, EARTH_GROUND_RADIUS_KILOMETRES + EYE_HEIGHT / CLOUD_METRES_PER_KILOMETRE, 0},
                    ToDouble(camera.Atmosphere.DirectionToSunWorld),
                    1,
                    4096,
                    solar) == true);
        const float64 lightPath = HALF_WIDTH / static_cast<float64>(camera.Atmosphere.DirectionToSunWorld.X);
        const float64 source = 2 * solar * std::exp(-static_cast<float64>(FOG_EXTINCTION) * lightPath) *
                               static_cast<float64>(ALBEDO) / (4 * math::kPi);
        const float64 expected = source * (1 - transmission);
        for (const bool isSky : {false, true})
        {
            scene.SetBackdrop(isSky == true ? -directionWorld : directionWorld, DISTANCE, {0.4F, 0.4F, 0.4F});
            camera.Atmosphere.Fog = {};
            const StaticArray<uint8, PIXEL_BYTES> clear = scene.Draw({});
            camera.Atmosphere.Fog =
            {
                .LocalExtinctionPerMetre = FOG_EXTINCTION,
                .Albedo = ALBEDO,
                .Volume = {{0, EYE_HEIGHT, -LENGTH / 2}, {HALF_WIDTH, 1, LENGTH / 2}},
            };
            const usize index = GetPixel(WIDTH / 2, HEIGHT / 2) + 1;
            const float64 observed = scene.Draw({})[index] * READBACK_STEP;
            const float64 boundary = clear[index] * READBACK_STEP;
            const float64 altitude = EYE_HEIGHT / CLOUD_METRES_PER_KILOMETRE;
            const math::Vector3d sunWorld = ToDouble(camera.Atmosphere.DirectionToSunWorld);
            const EarthSkyIntegral air =
                isSky == true ? IntegrateEarthSky(altitude, ToDouble(directionWorld), sunWorld, 1)
                              : IntegrateEarthSkySegment({0, EARTH_GROUND_RADIUS_KILOMETRES + altitude, 0},
                                                         ToDouble(directionWorld),
                                                         sunWorld,
                                                         1,
                                                         DISTANCE / CLOUD_METRES_PER_KILOMETRE);
            const float64 expectedL = expected + transmission * 2 * air.Radiance;
            const float64 expectedT = transmission * air.Transmittance;
            const float64 combined = expectedL + (isSky == true ? 0 : 0.4 * expectedT);
            CAPTURE(slope, isSky, boundary, observed, expected, expectedL, expectedT, combined);
            CHECK(math::Abs(observed - combined) <= 2 * READBACK_STEP);
            if (isSky == false)
            {
                scene.SetBackdrop(directionWorld, DISTANCE, {});
                const float64 radiance = scene.Draw({})[index] * READBACK_STEP;
                CHECK(math::Abs(radiance - expectedL) <= 2 * READBACK_STEP);
                CHECK(math::Abs(observed - radiance - 0.4 * expectedT) <= 2 * READBACK_STEP);
                scene.SetBackdrop(directionWorld, DISTANCE, {0.4F, 0.4F, 0.4F});
            }
            REQUIRE(boundary < 1);
            CHECK(math::Abs(observed - boundary * transmission - expected) <= 2 * READBACK_STEP);
            camera.Atmosphere.Fog = {};
            CHECK(scene.Draw({}) == clear);
        }
    }
}
