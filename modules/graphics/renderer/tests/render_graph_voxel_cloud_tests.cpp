#include "../shaders/renderer_atmosphere_layout.h"
#include "../src/internal/render_graph_atmosphere.h"
#include "recipe_ab_timing.h"
#include "render_graph_cloud_fixture.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/renderer/voxel_cloud.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string_view>

// The voxel cloud prototype (issue 3064, docs/architecture/world-environment.md#voxel-cloud-prototype): its fixture
// and distance field, the equality of the full-step and distance-field marches, its transmittance against a binary64
// reference through the same quantized field, and the opt-in route benchmark against the regional cloud layer.

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace threading = ludus::foundation::threading;
namespace timing = ludus::foundation::time;

namespace
{
using CloudFrame = StaticArray<uint8, PIXEL_BYTES>;
constexpr float64 READBACK_STEP = 1.0 / 255;
constexpr float64 DENSITY_STEPS = 1024;
constexpr float64 DISTANCE_STEPS = 16;
// The fixture's box: 64 x 32 x 64 voxels of 40 m centred 1500 m above the anchor, so x and z span [-1280, 1280] m and
// y spans [860, 2140] m. The shelf (voxel layer 27) is centred at y = 1960 m.
constexpr float32 VOXEL_METRES = 40;
constexpr float32 CENTER_HEIGHT_METRES = 1500;
constexpr float32 SHELF_HEIGHT_METRES = 1960;
constexpr float32 BODY_HEIGHT_METRES = 1300;
constexpr float32 OUTSIDE_EYE_Z_METRES = 2500;
constexpr float32 BACKDROP_BEHIND_METRES = 5000;
constexpr float32 RIDGE_IN_FRONT_METRES = 600;
constexpr math::Vector3 VIEW_WORLD{0, 0, -1};
constexpr math::Vector3 UP_WORLD{0, 1, 0};

renderer::VoxelCloudDescription MakeVoxelCloud(renderer::VoxelCloudMarch march)
{
    renderer::VoxelCloudDescription cloud;
    cloud.IsEnabled = true;
    cloud.March = march;
    cloud.CenterLocal = {0, CENTER_HEIGHT_METRES, 0};
    cloud.VoxelMetres = VOXEL_METRES;
    return cloud;
}

math::Vector3 NormalizeDirection(math::Vector3 value)
{
    math::Vector3 direction;
    REQUIRE(math::TryNormalize(value, direction) == math::MathStatus::Success);
    return direction;
}

void DrawVoxelCloud(CloudBackdropScene& inoutScene, const renderer::VoxelCloudDescription& cloud, CloudFrame& outFrame)
{
    inoutScene.GetCamera().Atmosphere.VoxelCloud = cloud;
    outFrame = inoutScene.Draw({});
}

float64 ReadProbe(const CloudFrame& frame, usize channel)
{
    return frame[GetPixel(WIDTH / 2, HEIGHT / 2) + channel] * READBACK_STEP;
}

/// The fixture's density at a position in voxels from the box's minimum corner, by binary64 trilinear interpolation
/// of the voxel centres with zero outside the grid.
float64 SampleReferenceDensity(const Array<float32>& density, math::Vector3d positionVoxels)
{
    const math::Vector3d grid = positionVoxels - math::Vector3d{0.5, 0.5, 0.5};
    const float64 floorX = std::floor(grid.X);
    const float64 floorY = std::floor(grid.Y);
    const float64 floorZ = std::floor(grid.Z);
    const auto load = [&density](float64 x, float64 y, float64 z) {
        if (x < 0 || y < 0 || z < 0 || x >= renderer::VOXEL_CLOUD_COUNT_X || y >= renderer::VOXEL_CLOUD_COUNT_Y ||
            z >= renderer::VOXEL_CLOUD_COUNT_Z)
        {
            return 0.0;
        }
        return static_cast<float64>(density[renderer::GetVoxelCloudIndex(static_cast<uint32>(x),
                                                                         static_cast<uint32>(y),
                                                                         static_cast<uint32>(z))]);
    };
    const float64 u = grid.X - floorX;
    const float64 v = grid.Y - floorY;
    const float64 w = grid.Z - floorZ;
    float64 result = 0;
    for (const float64 dz : {0.0, 1.0})
    {
        for (const float64 dy : {0.0, 1.0})
        {
            for (const float64 dx : {0.0, 1.0})
            {
                const float64 weight = (dx > 0 ? u : 1 - u) * (dy > 0 ? v : 1 - v) * (dz > 0 ? w : 1 - w);
                result += weight * load(floorX + dx, floorY + dy, floorZ + dz);
            }
        }
    }
    return result;
}

/// Binary64 transmittance of the fixture's quantized field along eye + t * direction for t in [0, maximumMetres], by
/// a midpoint rule of 0.25 m steps over the ray's part inside the box.
float64 IntegrateVoxelTransmittanceReference(const Array<float32>& density,
                                             const renderer::VoxelCloudDescription& cloud,
                                             math::Vector3d eyeWorld,
                                             math::Vector3d directionWorld,
                                             float64 maximumMetres)
{
    constexpr float64 REFERENCE_STEP_METRES = 0.25;
    const float64 voxelMetres = static_cast<float64>(cloud.VoxelMetres);
    const math::Vector3d halfSize = math::Vector3d{static_cast<float64>(renderer::VOXEL_CLOUD_COUNT_X),
                                                   static_cast<float64>(renderer::VOXEL_CLOUD_COUNT_Y),
                                                   static_cast<float64>(renderer::VOXEL_CLOUD_COUNT_Z)} *
                                    (voxelMetres * 0.5);
    const math::Vector3d minimumWorld = ToDouble(cloud.CenterLocal) - halfSize;
    CloudInterval interval;
    if (ClipCloudReference(eyeWorld,
                           directionWorld,
                           minimumWorld,
                           minimumWorld + halfSize * 2,
                           maximumMetres,
                           interval) == false)
    {
        return 1;
    }
    const usize steps = static_cast<usize>(std::ceil((interval.Far - interval.Near) / REFERENCE_STEP_METRES));
    const float64 step = (interval.Far - interval.Near) / static_cast<float64>(steps);
    float64 opticalDepth = 0;
    for (usize index = 0; index < steps; ++index)
    {
        const float64 distance = interval.Near + (static_cast<float64>(index) + 0.5) * step;
        const math::Vector3d positionVoxels = (eyeWorld + directionWorld * distance - minimumWorld) * (1 / voxelMetres);
        opticalDepth += SampleReferenceDensity(density, positionVoxels) * step;
    }
    return std::exp(-static_cast<float64>(cloud.ExtinctionPerMetre) * opticalDepth);
}

/// Binary16 to binary64 for the finite nonnegative values of the atlas.
float64 DecodeHalf(uint16 bits)
{
    constexpr uint32 MANTISSA_BITS = 10;
    constexpr uint32 EXPONENT_MASK = 31;
    constexpr uint32 MANTISSA_MASK = 1023;
    constexpr int32 EXPONENT_BIAS = 15;
    constexpr float64 MANTISSA_SCALE = 1024;
    const uint32 exponent = (uint32{bits} >> MANTISSA_BITS) & EXPONENT_MASK;
    const float64 mantissa = static_cast<float64>(uint32{bits} & MANTISSA_MASK) / MANTISSA_SCALE;
    if (exponent == 0)
    {
        return std::ldexp(mantissa, 1 - EXPONENT_BIAS);
    }
    return std::ldexp(1 + mantissa, static_cast<int32>(exponent) - EXPONENT_BIAS);
}
} // namespace

TEST_CASE("The voxel cloud fixture is deterministic, quantized, and its distance field is exact",
          "[atmosphere][voxel-cloud]")
{
    Array<float32> density;
    Array<float32> distance;
    Array<float32> repeatDensity;
    Array<float32> repeatDistance;
    REQUIRE(density.TryResize(renderer::VOXEL_CLOUD_VOXEL_COUNT) == true);
    REQUIRE(distance.TryResize(renderer::VOXEL_CLOUD_VOXEL_COUNT) == true);
    REQUIRE(repeatDensity.TryResize(renderer::VOXEL_CLOUD_VOXEL_COUNT) == true);
    REQUIRE(repeatDistance.TryResize(renderer::VOXEL_CLOUD_VOXEL_COUNT) == true);
    REQUIRE(renderer::BuildVoxelCloudField(renderer::VoxelCloudFixture::Cumulus,
                                           {density.GetData(), density.GetSize()},
                                           {distance.GetData(), distance.GetSize()}) == true);
    REQUIRE(renderer::BuildVoxelCloudField(renderer::VoxelCloudFixture::Cumulus,
                                           {repeatDensity.GetData(), repeatDensity.GetSize()},
                                           {repeatDistance.GetData(), repeatDistance.GetSize()}) == true);
    // A view of another size is rejected without writing.
    REQUIRE(renderer::BuildVoxelCloudField(renderer::VoxelCloudFixture::Cumulus,
                                           {density.GetData(), density.GetSize() - 1},
                                           {distance.GetData(), distance.GetSize()}) == false);

    Array<usize> occupied;
    usize shelfOnly = 0;
    for (usize index = 0; index < renderer::VOXEL_CLOUD_VOXEL_COUNT; ++index)
    {
        REQUIRE(density[index] == repeatDensity[index]);
        REQUIRE(distance[index] == repeatDistance[index]);
        REQUIRE(density[index] >= 0);
        REQUIRE(density[index] <= 1);
        const float64 densitySteps = static_cast<float64>(density[index]) * DENSITY_STEPS;
        const float64 distanceSteps = static_cast<float64>(distance[index]) * DISTANCE_STEPS;
        REQUIRE(std::floor(densitySteps) == densitySteps);
        REQUIRE(std::floor(distanceSteps) == distanceSteps);
        REQUIRE((density[index] > 0) == (distance[index] == 0));
        if (density[index] > 0)
        {
            REQUIRE(occupied.TryAdd(index) == true);
        }
    }
    // The shelf is one voxel thick: occupied voxels of layer 27 away from the tower have empty layers above and below.
    constexpr uint32 SHELF_LAYER = 27;
    for (uint32 z = 0; z < renderer::VOXEL_CLOUD_COUNT_Z; ++z)
    {
        for (uint32 x = 0; x < renderer::VOXEL_CLOUD_COUNT_X; ++x)
        {
            if (density[renderer::GetVoxelCloudIndex(x, SHELF_LAYER, z)] > 0 &&
                density[renderer::GetVoxelCloudIndex(x, SHELF_LAYER - 1, z)] == 0 &&
                density[renderer::GetVoxelCloudIndex(x, SHELF_LAYER + 1, z)] == 0)
            {
                ++shelfOnly;
            }
        }
    }
    INFO("Occupied voxels: " << occupied.GetSize() << ", one-voxel shelf columns: " << shelfOnly);
    CHECK(occupied.GetSize() > renderer::VOXEL_CLOUD_VOXEL_COUNT / 50);
    CHECK(occupied.GetSize() < renderer::VOXEL_CLOUD_VOXEL_COUNT / 2);
    constexpr usize MINIMUM_SHELF_COLUMNS = 500;
    CHECK(shelfOnly >= MINIMUM_SHELF_COLUMNS);

    // Brute-force distances for a stride of voxels.
    constexpr usize CHECK_STRIDE = 997;
    for (usize index = 0; index < renderer::VOXEL_CLOUD_VOXEL_COUNT; index += CHECK_STRIDE)
    {
        constexpr usize layer = usize{renderer::VOXEL_CLOUD_COUNT_X} * renderer::VOXEL_CLOUD_COUNT_Z;
        const auto toVoxel = [](usize value) {
            const usize x = value % renderer::VOXEL_CLOUD_COUNT_X;
            const usize y = value / layer;
            const usize z = value / renderer::VOXEL_CLOUD_COUNT_X % renderer::VOXEL_CLOUD_COUNT_Z;
            return math::Vector3d{static_cast<float64>(x), static_cast<float64>(y), static_cast<float64>(z)};
        };
        const math::Vector3d voxel = toVoxel(index);
        float64 nearestSquared = 1e30;
        for (const usize other : occupied)
        {
            const math::Vector3d offset = toVoxel(other) - voxel;
            nearestSquared = math::Min(nearestSquared, math::Dot(offset, offset));
        }
        const float64 expected = math::Min(std::floor(std::sqrt(nearestSquared) * DISTANCE_STEPS) / DISTANCE_STEPS,
                                           static_cast<float64>(renderer::VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS));
        CAPTURE(index);
        REQUIRE(static_cast<float64>(distance[index]) == expected);
    }

    // The atlas stores both values exactly in half precision at the documented texels.
    Array<uint8> atlas;
    REQUIRE(atlas.TryResize(renderer::internal::VOXEL_CLOUD_ATLAS_BYTES) == true);
    REQUIRE(renderer::internal::TryEncodeVoxelCloudAtlas(renderer::VoxelCloudFixture::Cumulus,
                                                         {atlas.GetData(), atlas.GetSize()}) == true);
    for (uint32 y = 0; y < renderer::VOXEL_CLOUD_COUNT_Y; ++y)
    {
        for (uint32 z = 0; z < renderer::VOXEL_CLOUD_COUNT_Z; ++z)
        {
            for (uint32 x = 0; x < renderer::VOXEL_CLOUD_COUNT_X; ++x)
            {
                const usize column =
                    usize{y % LUDUS_VOXEL_CLOUD_ATLAS_SLICES_PER_ROW} * renderer::VOXEL_CLOUD_COUNT_X + x;
                const usize row = usize{y / LUDUS_VOXEL_CLOUD_ATLAS_SLICES_PER_ROW} * renderer::VOXEL_CLOUD_COUNT_Z + z;
                const usize offset = row * renderer::internal::VOXEL_CLOUD_ATLAS_ROW_BYTES +
                                     column * renderer::internal::VOXEL_CLOUD_ATLAS_TEXEL_BYTES;
                const auto read = [&atlas, offset](usize channel) {
                    const usize byte = offset + channel * sizeof(uint16);
                    return DecodeHalf(static_cast<uint16>(atlas[byte] | (uint32{atlas[byte + 1]} << 8U)));
                };
                const usize index = renderer::GetVoxelCloudIndex(x, y, z);
                REQUIRE(read(0) == static_cast<float64>(density[index]));
                REQUIRE(read(1) == static_cast<float64>(distance[index]));
            }
        }
    }
}

TEST_CASE("Voxel cloud descriptions are validated before packing", "[atmosphere][voxel-cloud]")
{
    renderer::ViewDescription camera;
    camera.CameraPosition = {0, BODY_HEIGHT_METRES, OUTSIDE_EYE_Z_METRES};
    camera.Atmosphere.IsEnabled = true;
    renderer::internal::VoxelCloudUniform uniform;
    uniform.Medium.X = 1;
    camera.Atmosphere.VoxelCloud = MakeVoxelCloud(renderer::VoxelCloudMarch::DistanceField);
    REQUIRE(renderer::internal::TryPackVoxelCloud(camera.Atmosphere, camera, uniform) == true);
    CHECK(uniform.AxisXWorld.W == 1);
    CHECK(uniform.CameraLocal.W == 1);
    // The eye in metres from the box's minimum corner (-1280, 860, -1280).
    CHECK(uniform.CameraLocal.X == 1280);
    CHECK(uniform.CameraLocal.Y == BODY_HEIGHT_METRES - 860);
    CHECK(uniform.CameraLocal.Z == OUTSIDE_EYE_Z_METRES + 1280);
    CHECK(uniform.Medium.W == CENTER_HEIGHT_METRES - BODY_HEIGHT_METRES);

    const renderer::internal::VoxelCloudUniform packed = uniform;
    const auto expectRejected = [&](const renderer::VoxelCloudDescription& cloud) {
        camera.Atmosphere.VoxelCloud = cloud;
        CHECK(renderer::internal::TryPackVoxelCloud(camera.Atmosphere, camera, uniform) == false);
        CHECK(uniform.CameraLocal.X == packed.CameraLocal.X);
    };
    renderer::VoxelCloudDescription invalid = MakeVoxelCloud(renderer::VoxelCloudMarch::FullStep);
    invalid.CenterLocal.Y = 0; // The base would sit below the tangent plane.
    expectRejected(invalid);
    invalid = MakeVoxelCloud(renderer::VoxelCloudMarch::FullStep);
    invalid.StepMetres = 1; // Shorter than an eighth of a voxel.
    expectRejected(invalid);
    invalid = MakeVoxelCloud(renderer::VoxelCloudMarch::FullStep);
    invalid.ExtinctionPerMetre = -1;
    expectRejected(invalid);
    invalid = MakeVoxelCloud(renderer::VoxelCloudMarch::FullStep);
    invalid.AxisXWorld = UP_WORLD;
    expectRejected(invalid);

    // Zero extinction and orthographic views omit the cloud.
    renderer::VoxelCloudDescription clear = MakeVoxelCloud(renderer::VoxelCloudMarch::FullStep);
    clear.ExtinctionPerMetre = 0;
    camera.Atmosphere.VoxelCloud = clear;
    REQUIRE(renderer::internal::TryPackVoxelCloud(camera.Atmosphere, camera, uniform) == true);
    CHECK(uniform.AxisXWorld.W == 0);
    camera.Atmosphere.VoxelCloud = MakeVoxelCloud(renderer::VoxelCloudMarch::FullStep);
    camera.OrthographicCamera = true;
    REQUIRE(renderer::internal::TryPackVoxelCloud(camera.Atmosphere, camera, uniform) == true);
    CHECK(uniform.AxisXWorld.W == 0);
    CHECK(uniform.CameraLocal.W == 0);
}

TEST_CASE("The distance-field voxel march equals the full-step march outside, inside and at grazing rays",
          "[render-graph][atmosphere][voxel-cloud][gpu]")
{
    constexpr float32 HDR_EXPOSURE = 0.25F;
    constexpr float32 SUN_ILLUMINANCE = 8;
    constexpr math::Vector3 BACKDROP_RADIANCE{4, 3, 2};
    CloudBackdropScene scene(WIDTH, HEIGHT, false, HDR_EXPOSURE);
    renderer::ViewDescription& camera = scene.GetCamera();
    camera.Atmosphere.SolarIlluminance = {SUN_ILLUMINANCE, SUN_ILLUMINANCE, SUN_ILLUMINANCE};
    struct View final
    {
        const char* Name;
        math::Vector3 EyeWorld;
        math::Vector3 DirectionWorld;
        float32 BackdropMetres;
        bool ShouldShowCloud;
    };
    // A ray 1.2 degrees below the shelf's plane crosses the one-voxel shelf at a grazing angle.
    const math::Vector3 grazingWorld = NormalizeDirection(math::Vector3{0, -0.02F, -1});
    constexpr usize VIEW_COUNT = 6;
    const StaticArray<View, VIEW_COUNT> views{{
        {"outside, through the tower",
         {0, BODY_HEIGHT_METRES, OUTSIDE_EYE_Z_METRES},
         VIEW_WORLD,
         BACKDROP_BEHIND_METRES,
         true},
        {"along the shelf's plane",
         {0, SHELF_HEIGHT_METRES, OUTSIDE_EYE_Z_METRES},
         VIEW_WORLD,
         BACKDROP_BEHIND_METRES,
         true},
        {"grazing the shelf",
         {0, SHELF_HEIGHT_METRES + 20, OUTSIDE_EYE_Z_METRES},
         grazingWorld,
         BACKDROP_BEHIND_METRES,
         true},
        {"inside the volume", {0, BODY_HEIGHT_METRES, 0}, VIEW_WORLD, BACKDROP_BEHIND_METRES, true},
        {"opaque ridge in front",
         {0, BODY_HEIGHT_METRES, OUTSIDE_EYE_Z_METRES},
         VIEW_WORLD,
         RIDGE_IN_FRONT_METRES,
         false},
        {"above the box", {0, 3000, OUTSIDE_EYE_Z_METRES}, VIEW_WORLD, BACKDROP_BEHIND_METRES, false},
    }};
    for (const View& view : views)
    {
        for (const float32 sunUp : {0.8F, 0.05F})
        {
            camera.CameraPosition = view.EyeWorld;
            camera.Atmosphere.DirectionToSunWorld = {std::sqrt(1 - sunUp * sunUp), sunUp, 0};
            SetCloudCamera(camera, view.DirectionWorld, UP_WORLD);
            scene.SetBackdrop(view.DirectionWorld, view.BackdropMetres, BACKDROP_RADIANCE);
            CloudFrame clear;
            CloudFrame disabled;
            CloudFrame full;
            CloudFrame skipped;
            DrawVoxelCloud(scene, {}, clear);
            renderer::VoxelCloudDescription absent = MakeVoxelCloud(renderer::VoxelCloudMarch::DistanceField);
            absent.ExtinctionPerMetre = 0;
            DrawVoxelCloud(scene, absent, disabled);
            DrawVoxelCloud(scene, MakeVoxelCloud(renderer::VoxelCloudMarch::FullStep), full);
            DrawVoxelCloud(scene, MakeVoxelCloud(renderer::VoxelCloudMarch::DistanceField), skipped);
            CAPTURE(view.Name, sunUp);
            CHECK(disabled == clear);
            CHECK(skipped == full);
            const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
            const bool isCenterChanged = full[center] != clear[center] || full[center + 1] != clear[center + 1] ||
                                         full[center + 2] != clear[center + 2];
            CHECK(isCenterChanged == view.ShouldShowCloud);
            if (view.ShouldShowCloud == false && view.BackdropMetres == RIDGE_IN_FRONT_METRES)
            {
                // The ridge covers the probe, which keeps the clear frame's value there.
                CHECK(full[center + 1] == clear[center + 1]);
            }
        }
    }
}

TEST_CASE("Voxel cloud transmittance matches a binary64 march through the quantized field",
          "[render-graph][atmosphere][voxel-cloud][gpu][reference-compute]")
{
    CloudBackdropScene scene;
    renderer::ViewDescription& camera = scene.GetCamera();
    constexpr float32 EXTINCTION_PER_METRE = 0.001F;
    constexpr float32 BACKDROP_RADIANCE = 0.95F;
    Array<float32> density;
    Array<float32> distance;
    REQUIRE(density.TryResize(renderer::VOXEL_CLOUD_VOXEL_COUNT) == true);
    REQUIRE(distance.TryResize(renderer::VOXEL_CLOUD_VOXEL_COUNT) == true);
    REQUIRE(renderer::BuildVoxelCloudField(renderer::VoxelCloudFixture::Cumulus,
                                           {density.GetData(), density.GetSize()},
                                           {distance.GetData(), distance.GetSize()}) == true);
    struct Probe final
    {
        const char* Name;
        math::Vector3 EyeWorld;
        math::Vector3 DirectionWorld;
        float32 BackdropMetres;
    };
    const math::Vector3 grazingWorld = NormalizeDirection(math::Vector3{0, -0.02F, -1});
    // The ridge at the box's centre clips the ray halfway through the cloud.
    constexpr usize PROBE_COUNT = 5;
    const StaticArray<Probe, PROBE_COUNT> probes{{
        {"through the tower", {0, BODY_HEIGHT_METRES, OUTSIDE_EYE_Z_METRES}, VIEW_WORLD, BACKDROP_BEHIND_METRES},
        {"along the shelf's plane", {0, SHELF_HEIGHT_METRES, OUTSIDE_EYE_Z_METRES}, VIEW_WORLD, BACKDROP_BEHIND_METRES},
        {"grazing the shelf",
         {0, SHELF_HEIGHT_METRES + 20, OUTSIDE_EYE_Z_METRES},
         grazingWorld,
         BACKDROP_BEHIND_METRES},
        {"ridge inside the cloud", {0, BODY_HEIGHT_METRES, OUTSIDE_EYE_Z_METRES}, VIEW_WORLD, OUTSIDE_EYE_Z_METRES},
        {"from inside", {0, BODY_HEIGHT_METRES, 0}, VIEW_WORLD, BACKDROP_BEHIND_METRES},
    }};
    float64 worstError = 0;
    for (const Probe& probe : probes)
    {
        camera.CameraPosition = probe.EyeWorld;
        SetCloudCamera(camera, probe.DirectionWorld, UP_WORLD);
        scene.SetBackdrop(probe.DirectionWorld,
                          probe.BackdropMetres,
                          {BACKDROP_RADIANCE, BACKDROP_RADIANCE, BACKDROP_RADIANCE});
        renderer::VoxelCloudDescription cloud = MakeVoxelCloud(renderer::VoxelCloudMarch::DistanceField);
        cloud.ExtinctionPerMetre = EXTINCTION_PER_METRE;
        cloud.SingleScatteringAlbedo = 0;
        cloud.StepMetres = renderer::VoxelCloudDescription::MINIMUM_STEP_VOXELS * VOXEL_METRES;
        CloudFrame clear;
        CloudFrame shaded;
        DrawVoxelCloud(scene, {}, clear);
        DrawVoxelCloud(scene, cloud, shaded);
        const float64 expected = IntegrateVoxelTransmittanceReference(density,
                                                                      cloud,
                                                                      ToDouble(probe.EyeWorld),
                                                                      ToDouble(probe.DirectionWorld),
                                                                      static_cast<float64>(probe.BackdropMetres));
        const float64 actual = ReadProbe(shaded, 1) / ReadProbe(clear, 1);
        worstError = math::Max(worstError, math::Abs(actual - expected));
        CAPTURE(probe.Name, expected, actual);
        CHECK(expected < 0.98);
        CHECK(math::Abs(actual - expected) <= 2 * READBACK_STEP);
    }
    UNSCOPED_INFO("Worst voxel cloud transmittance error: " << worstError);
}

TEST_CASE("Measure the voxel cloud route against the regional cloud layer", "[.benchmark][voxel-cloud]")
{
    constexpr uint32 FRAME_WIDTH = 1920;
    constexpr uint32 FRAME_HEIGHT = 1080;
    constexpr usize SAMPLE_COUNT = 20;
    constexpr float32 FIELD_OF_VIEW_RADIANS = 1.0F;
    constexpr float32 NEAR_METRES = 0.5F;
    constexpr float32 FAR_METRES = 200000;
    constexpr float32 EXPOSURE = 0.25F;
    CloudBackdropScene scene(FRAME_WIDTH, FRAME_HEIGHT, true, EXPOSURE);
    renderer::ViewDescription& camera = scene.GetCamera();
    camera.Atmosphere.SolarIlluminance = {8, 8, 8};
    // The route: far, approaching, at the boundary, inside, and after the exit, looking along -Z slightly upward.
    constexpr usize STOP_COUNT = 5;
    const StaticArray<const char*, STOP_COUNT> stopNames{{"far", "approach", "boundary", "inside", "exit"}};
    constexpr StaticArray<float32, STOP_COUNT> STOP_Z_METRES{{12000, 4000, 1300, 0, -1400}};
    const math::Vector3 viewWorld = NormalizeDirection(math::Vector3{0, 0.05F, -1});
    // The regional layer as the Dolomites trail's Clear preset sets it, as the cost and authoring baseline.
    renderer::CloudLayerDescription regional;
    regional.IsEnabled = true;
    regional.Weather.IsEnabled = true;
    regional.Weather.Coverage = 0.25F;
    regional.Density = 0.25F;
    regional.Weather.Type = 0.5F;
    struct TimingCase final
    {
        const char* Name;
        bool HasRegionalLayer;
        bool HasVoxelCloud;
        renderer::VoxelCloudMarch March;
    };
    constexpr usize CASE_COUNT = 4;
    const StaticArray<TimingCase, CASE_COUNT> cases{{
        {"clear", false, false, renderer::VoxelCloudMarch::FullStep},
        {"regional layer", true, false, renderer::VoxelCloudMarch::FullStep},
        {"voxel full step", false, true, renderer::VoxelCloudMarch::FullStep},
        {"voxel distance field", false, true, renderer::VoxelCloudMarch::DistanceField},
    }};
    using Samples = StaticArray<uint64, SAMPLE_COUNT>;
    const rhi::DeviceHandle device = scene.Fixture.Device;
    constexpr uint64 TIMING_DEADLINE_SECONDS = 60;
    const auto render = [&]() {
        rhi::SubmissionToken submission;
        REQUIRE(scene.Fixture.Graph.Render(scene.Fixture.Surface, FRAME_WIDTH, FRAME_HEIGHT, submission) ==
                rhi::RasterStatus::Ready);
        return submission;
    };
    const auto getPercentile = [](Samples values, float64 fraction) {
        // Sort a copy and take the nearest-rank percentile.
        for (usize i = 1; i < SAMPLE_COUNT; ++i)
        {
            for (usize j = i; j > 0 && values[j - 1] > values[j]; --j)
            {
                const uint64 swapped = values[j - 1];
                values[j - 1] = values[j];
                values[j] = swapped;
            }
        }
        const usize rank = static_cast<usize>(std::ceil(fraction * SAMPLE_COUNT));
        return values[rank > 0 ? rank - 1 : 0];
    };
    for (usize stop = 0; stop < STOP_COUNT; ++stop)
    {
        camera.CameraPosition = {0, BODY_HEIGHT_METRES, STOP_Z_METRES[stop]};
        math::Matrix4 worldToView;
        math::Matrix4 viewToClip;
        REQUIRE(math::TryLookAt(camera.CameraPosition, camera.CameraPosition + viewWorld, UP_WORLD, worldToView) ==
                math::MathStatus::Success);
        REQUIRE(math::TryPerspectiveReverseZ(FIELD_OF_VIEW_RADIANS,
                                             static_cast<float32>(FRAME_WIDTH) / static_cast<float32>(FRAME_HEIGHT),
                                             NEAR_METRES,
                                             FAR_METRES,
                                             viewToClip) == math::MathStatus::Success);
        for (math::Vector4& column : viewToClip.Columns)
        {
            column.Z = column.W - column.Z;
        }
        camera.Depth = renderer::DepthConvention::Conventional;
        camera.CameraForward = viewWorld;
        camera.WorldToClip = viewToClip * worldToView;
        scene.SetBackdrop(viewWorld, BACKDROP_BEHIND_METRES, {4, 3, 2});
        StaticArray<Samples, CASE_COUNT> frameNanoseconds{};
        StaticArray<Samples, CASE_COUNT> lightingNanoseconds{};
        for (usize sample = 0; sample < SAMPLE_COUNT; ++sample)
        {
            for (usize order = 0; order < CASE_COUNT; ++order)
            {
                const usize index = sample % 2 == 0 ? order : CASE_COUNT - order - 1;
                renderer::VoxelCloudDescription voxel = MakeVoxelCloud(cases[index].March);
                voxel.IsEnabled = cases[index].HasVoxelCloud;
                camera.Atmosphere.VoxelCloud = voxel;
                scene.Prepare(cases[index].HasRegionalLayer == true ? regional : renderer::CloudLayerDescription{});
                const rhi::SubmissionToken warmup = render();
                timing::Deadline deadline;
                REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(TIMING_DEADLINE_SECONDS)) ==
                        timing::TimeStatus::Ok);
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
                rhi::GpuPassTimings passes;
                REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(TIMING_DEADLINE_SECONDS)) ==
                        timing::TimeStatus::Ok);
                do
                {
                    REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
                    REQUIRE(rhi::GetGpuTiming(device, frame) == rhi::RasterStatus::Ready);
                    REQUIRE(rhi::GetGpuPassTimings(device, passes) == rhi::RasterStatus::Ready);
                    if (frame.State == rhi::GpuTimingState::Pending || passes.State == rhi::GpuTimingState::Pending)
                    {
                        threading::YieldThread();
                    }
                } while (
                    (frame.State == rhi::GpuTimingState::Pending || passes.State == rhi::GpuTimingState::Pending) &&
                    deadline.IsExpired(timing::Now()) == false);
                REQUIRE(frame.State == rhi::GpuTimingState::Available);
                REQUIRE(passes.State == rhi::GpuTimingState::Available);
                // The sky draw and the resolve, where both cloud kinds are composed, share the lighting scope.
                uint64 lighting = 0;
                for (usize passIndex = 0; passIndex < passes.Count; ++passIndex)
                {
                    const rhi::GpuPassTiming& pass = passes.Passes[passIndex];
                    if (std::string_view{pass.InnerScope.Name.GetData()} == "Deferred/Lighting" &&
                        pass.Timing.State == rhi::GpuTimingState::Available)
                    {
                        lighting += static_cast<uint64>(pass.Timing.DurationNanoseconds);
                    }
                }
                CAPTURE(stop, index, passes.Count, passes.DroppedPasses);
                REQUIRE(lighting > 0);
                frameNanoseconds[index][sample] = static_cast<uint64>(frame.DurationNanoseconds);
                lightingNanoseconds[index][sample] = lighting;
            }
        }
        for (usize index = 0; index < CASE_COUNT; ++index)
        {
            constexpr float64 MEDIAN = 0.5;
            constexpr float64 NINETY_FIFTH = 0.95;
            WARN(stopNames[stop] << ", " << cases[index].Name << ": lighting median "
                                 << getPercentile(lightingNanoseconds[index], MEDIAN) << " ns, p95 "
                                 << getPercentile(lightingNanoseconds[index], NINETY_FIFTH) << " ns; frame median "
                                 << getPercentile(frameNanoseconds[index], MEDIAN) << " ns, p95 "
                                 << getPercentile(frameNanoseconds[index], NINETY_FIFTH) << " ns");
        }
    }
    // The voxel cloud's storage: the atlas rows of the transmittance texture and the uploaded source, both RGBA16F.
    WARN("Voxel cloud resident bytes: atlas " << renderer::internal::VOXEL_CLOUD_ATLAS_BYTES << " + source "
                                              << renderer::internal::VOXEL_CLOUD_ATLAS_BYTES);
}
