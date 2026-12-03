#include "../src/internal/static_lighting_corners.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/static_lighting.hpp>
#include <ludus/runtime/resources/scene.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>

namespace
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::scene_format;
namespace resources = ludus::resources;
constexpr usize QUAD_VERTICES = 4;
constexpr usize QUAD_INDICES = 6;
constexpr uint32 SAMPLE_COUNT = 64;
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1e6;
constexpr usize HALF_FRACTION_BITS = 10;
constexpr uint16 HALF_FRACTION_MASK = 0x03ff;
constexpr uint16 HALF_EXPONENT_MASK = 0x1f;
constexpr uint16 HALF_SIGN_MASK = 0x8000;
constexpr int32 HALF_EXPONENT_BIAS = 15;
constexpr uint8 MAX_UNORM8 = 255;

float64 DecodeBinary16(uint16 bits)
{
    const int32 exponent = (bits >> HALF_FRACTION_BITS) & HALF_EXPONENT_MASK;
    const uint16 mantissa = bits & HALF_FRACTION_MASK;
    const float64 fraction = std::ldexp(static_cast<float64>(mantissa), -static_cast<int32>(HALF_FRACTION_BITS));
    const float64 magnitude = exponent == 0 ? std::ldexp(fraction, 1 - HALF_EXPONENT_BIAS)
                                            : std::ldexp(1 + fraction, exponent - HALF_EXPONENT_BIAS);
    return (bits & HALF_SIGN_MASK) != 0 ? -magnitude : magnitude;
}

float64 ReadIrradiance(const rr::StaticLightingChart& chart, usize x, usize y)
{
    const usize texelBytes = rr::GetStaticLightingChartTexelBytes(chart.Format);
    const usize offset = (y * chart.Width + x) * texelBytes;
    if (chart.Format == rhi::RasterFormat::Rgba8Unorm)
    {
        return float64(chart.Pixels[offset]) * float64(chart.Scale.X) / MAX_UNORM8;
    }
    uint16 bits = 0;
    REQUIRE(TryReadLittleEndian({chart.Pixels.GetDataOrNull() + offset, sizeof(bits)}, bits) == true);
    return DecodeBinary16(bits) * float64(chart.Scale.X);
}

struct Barycentric final
{
    float64 U;
    float64 V;
};

struct AtlasPosition final
{
    float64 X;
    float64 Y;
};

AtlasPosition GetAtlasUv(const format::BakeChartLayout& layout, uint32 triangle, const Barycentric& sample)
{
    float32 firstU = 0;
    float32 firstV = 0;
    float32 secondU = 0;
    float32 secondV = 0;
    float32 thirdU = 0;
    float32 thirdV = 0;
    REQUIRE(format::TryGetBakeChartUv(layout, triangle, 0, firstU, firstV) == true);
    REQUIRE(format::TryGetBakeChartUv(layout, triangle, 1, secondU, secondV) == true);
    REQUIRE(format::TryGetBakeChartUv(layout, triangle, 2, thirdU, thirdV) == true);
    const float64 weight = 1 - sample.U - sample.V;
    return {
        float64(firstU) * weight + float64(secondU) * sample.U + float64(thirdU) * sample.V,
        float64(firstV) * weight + float64(secondV) * sample.U + float64(thirdV) * sample.V,
    };
}

AtlasPosition GetBilinearCoordinate(const rr::StaticLightingChart& chart, const AtlasPosition& atlasUv)
{
    return {atlasUv.X * chart.Width - .5, atlasUv.Y * chart.Height - .5};
}

// Independently emulate bilinear hardware sampling at any stored level.
// AtlasPosition and Barycentric are passed by reference: MSVC 14.44 /O2 gave
// SampleChartLod a stale by-value AtlasPosition in the chart mip trial.
float64 SampleLevelIrradiance(const rr::StaticLightingChart& chart, const AtlasPosition& atlasUv)
{
    const AtlasPosition coordinate = GetBilinearCoordinate(chart, atlasUv);
    const float64 x = coordinate.X;
    const float64 y = coordinate.Y;
    // Check both taps on each axis before converting the coordinates to array indices.
    REQUIRE(x >= 0);
    REQUIRE(y >= 0);
    REQUIRE(x < float64(chart.Width) - 1);
    REQUIRE(y < float64(chart.Height) - 1);
    const usize left = static_cast<usize>(std::floor(x));
    const usize lower = static_cast<usize>(std::floor(y));
    const float64 horizontal = x - static_cast<float64>(left);
    const float64 vertical = y - static_cast<float64>(lower);
    const float64 bottom =
        std::lerp(ReadIrradiance(chart, left, lower), ReadIrradiance(chart, left + 1, lower), horizontal);
    const float64 top =
        std::lerp(ReadIrradiance(chart, left, lower + 1), ReadIrradiance(chart, left + 1, lower + 1), horizontal);
    return std::lerp(bottom, top, vertical);
}

float64 SampleIrradiance(const rr::StaticLightingChart& chart, uint32 triangle, const Barycentric& sample)
{
    const uint32 columns = chart.Width / format::BAKE_CHART_TILE_PIXELS;
    const uint32 rows = chart.Height / format::BAKE_CHART_TILE_PIXELS;
    const format::BakeChartLayout layout{chart.Width, chart.Height, columns * rows};
    return SampleLevelIrradiance(chart, GetAtlasUv(layout, triangle, sample));
}

enum class ReceiverCase : uint8
{
    Smooth,
    HardNormal,
    Visibility
};

resources::SceneDefinition MakeReceiver(ReceiverCase receiverCase)
{
    resources::SceneDefinition scene;
    const bool hasBlocker = receiverCase == ReceiverCase::Visibility;
    REQUIRE(scene.Objects.TryResize(hasBlocker == true ? 2 : 1) == true);
    REQUIRE(scene.Meshes.TryResize(scene.Objects.GetSize()) == true);
    REQUIRE(scene.Materials.TryResize(1) == true);
    REQUIRE(scene.Lights.TryResize(1) == true);
    scene.Objects[0].SourceId = 1;
    resources::SceneMesh& receiver = scene.Meshes[0];
    const StaticArray<math::Vector3, QUAD_VERTICES> receiverPositions{
        math::Vector3{-1, -1, 0},
        {1, -1, 0},
        {-1, 1, 0},
        {1, 1, receiverCase == ReceiverCase::HardNormal ? 2.F : 0.F}};
    REQUIRE(receiver.Positions.TryAddRange(receiverPositions) == true);
    REQUIRE(receiver.Normals.TryResize(QUAD_VERTICES, {0, 0, 1}) == true);
    REQUIRE(receiver.Texcoords.TryResize(QUAD_VERTICES) == true);
    const StaticArray<uint32, QUAD_INDICES> indices{0, 1, 2, 1, 3, 2};
    REQUIRE(receiver.Indices.TryAddRange(indices) == true);
    resources::SceneLight& light = scene.Lights[0];
    light.SourceId = 3;
    light.IntensityRgb = {2, 0, 0};
    light.DirectionWorld = {0, 0, -1};
    light.Kind = resources::SceneLightKind::Directional;
    if (receiverCase == ReceiverCase::Smooth)
    {
        light.Kind = resources::SceneLightKind::Point;
        light.PositionWorld = {2, -.4F, 3.5F};
        light.IntensityRgb = {20, 0, 0};
        light.Range = 20;
    }
    if (hasBlocker == true)
    {
        scene.Objects[1].SourceId = 2;
        scene.Objects[1].Mesh = 1;
        resources::SceneMesh& blocker = scene.Meshes[1];
        constexpr usize TRIANGLE_CORNERS = 3;
        const StaticArray<math::Vector3, TRIANGLE_CORNERS> positions{math::Vector3{-1, -1, .25F},
                                                                     {1, -1, .25F},
                                                                     {-1, 1, .25F}};
        REQUIRE(blocker.Positions.TryAddRange(positions) == true);
        REQUIRE(blocker.Normals.TryResize(TRIANGLE_CORNERS, {0, 0, 1}) == true);
        REQUIRE(blocker.Texcoords.TryResize(TRIANGLE_CORNERS) == true);
        const StaticArray<uint32, TRIANGLE_CORNERS> blockerIndices{0, 1, 2};
        REQUIRE(blocker.Indices.TryAddRange(blockerIndices) == true);
    }
    return scene;
}

rr::StaticLightingChart RunBake(rr::StaticLightingBake& inoutBake,
                                const resources::SceneDefinition& scene,
                                bool shouldSampleChartCorners,
                                float64& outMilliseconds)
{
    rr::StaticLightingBakeDescription description;
    description.SceneRevision = 1;
    description.DependencyRevision = 1;
    description.AnalyticLightIds = {&scene.Lights[0].SourceId, 1};
    description.MaxDepth = 2;
    description.SamplesPerTriangle = SAMPLE_COUNT;
    description.ShouldSampleChartCorners = shouldSampleChartCorners;
    const uint64 start = time::NowTicks();
    rhi::RasterStatus status = inoutBake.Initialize(scene, description);
    while (status == rhi::RasterStatus::Pending)
    {
        status = inoutBake.Step(SAMPLE_COUNT);
    }
    outMilliseconds = static_cast<float64>(time::NowTicks() - start) / NANOSECONDS_PER_MILLISECOND;
    REQUIRE(status == rhi::RasterStatus::Ready);
    rr::StaticLightingChart chart;
    REQUIRE(inoutBake.GetChart(0, chart) == rhi::RasterStatus::Ready);
    rr::StaticLightingBakeProgress progress;
    inoutBake.GetProgress(progress);
    CHECK(progress.CompletedSamples == progress.TotalSamples);
    return chart;
}

// Direct-only analytic receiver. Black surfaces absorb every subsequent path.
float64 EvaluatePointReference(const resources::SceneLight& light, math::Vector3d positionWorld)
{
    const float64 dx = float64(light.PositionWorld.X) - positionWorld.X;
    const float64 dy = float64(light.PositionWorld.Y) - positionWorld.Y;
    const float64 height = float64(light.PositionWorld.Z);
    const float64 squaredDistance = dx * dx + dy * dy + height * height;
    const float64 squaredRange = float64(light.Range) * float64(light.Range);
    const float64 window = 1 - (squaredDistance / squaredRange) * (squaredDistance / squaredRange);
    return float64(light.IntensityRgb.X) * height * window * window / (squaredDistance * std::sqrt(squaredDistance));
}
} // namespace

TEST_CASE("Level-zero signed charts keep the smooth and high-contrast Yuksel fixtures continuous",
          "[static-lighting][corner-chart]")
{
    constexpr usize CORNERS = rr::internal::BAKE_CORNERS_PER_TRIANGLE;
    constexpr usize WIDTH = usize{2} * format::BAKE_CHART_TILE_PIXELS;
    constexpr usize HEIGHT = format::BAKE_CHART_TILE_PIXELS;
    constexpr usize BYTES = WIDTH * HEIGHT * rr::internal::CORNER_CHART_TEXEL_BYTES;
    constexpr uint32 INTERVALS = 256;
    const format::BakeChartLayout layout{WIDTH, HEIGHT, 2};
    const math::Vector3 scale{1, 1, 1};
    for (const bool isHighContrast : {false, true})
    {
        StaticArray<uint8, BYTES> pixels{};
        StaticArray<rr::internal::ReferenceSum, CORNERS> first{};
        StaticArray<rr::internal::ReferenceSum, CORNERS> second{};
        first[0].Value.X = isHighContrast == true ? 1.F : .2F;
        first[1].Value.X = isHighContrast == true ? 0.F : .6F;
        first[2].Value.X = isHighContrast == true ? 0.F : .4F;
        second[0].Value.X = first[1].Value.X;
        second[1].Value.X = isHighContrast == true ? 0.F : .8F;
        second[2].Value.X = first[2].Value.X;
        rr::internal::EncodeStaticLightingCornerTile(layout, 0, first, 1, scale, pixels);
        rr::internal::EncodeStaticLightingCornerTile(layout, 1, second, 1, scale, pixels);
        rr::StaticLightingChart chart;
        chart.Width = WIDTH;
        chart.Height = HEIGHT;
        chart.Pixels = pixels;
        chart.Scale = scale;
        chart.Format = rhi::RasterFormat::Rgba16Float;
        if (isHighContrast == true)
        {
            CHECK(ReadIrradiance(chart, 2, 2) == -1);
            // Clamping only the fourth texel would introduce a 0.25 midpoint jump.
            CHECK(SampleIrradiance(chart, 0, {.5, .5}) == 0);
        }
        for (uint32 index = 0; index <= INTERVALS; ++index)
        {
            const float64 fraction = float64(index) / INTERVALS;
            const float64 diagonal = SampleIrradiance(chart, 0, {1 - fraction, fraction});
            const float64 axial = SampleIrradiance(chart, 1, {0, fraction});
            const float64 exact = std::lerp(float64(first[1].Value.X), float64(first[2].Value.X), fraction);
            CHECK(diagonal == axial);
            CHECK(std::abs(diagonal - exact) <= .5 / 1024);
        }
        CHECK(ReadIrradiance(chart, 0, 0) == ReadIrradiance(chart, 1, 1));
        CHECK(ReadIrradiance(chart, 3, 3) == ReadIrradiance(chart, 2, 2));
    }
}

TEST_CASE("Placed corner bakes reduce smooth seams and keep physical discontinuities",
          "[static-lighting][corner-chart]")
{
    for (const ReceiverCase receiverCase : {ReceiverCase::Smooth, ReceiverCase::HardNormal, ReceiverCase::Visibility})
    {
        CAPTURE(static_cast<uint32>(receiverCase));
        const resources::SceneDefinition scene = MakeReceiver(receiverCase);
        rr::StaticLightingBake centroidBake;
        rr::StaticLightingBake cornerBake;
        float64 centroidMs = 0;
        float64 cornerMs = 0;
        const rr::StaticLightingChart centroid = RunBake(centroidBake, scene, false, centroidMs);
        const rr::StaticLightingChart corner = RunBake(cornerBake, scene, true, cornerMs);
        REQUIRE(centroid.Format == rhi::RasterFormat::Rgba8Unorm);
        REQUIRE(corner.Format == rhi::RasterFormat::Rgba16Float);
        CHECK(corner.Pixels.GetSize() == 2 * centroid.Pixels.GetSize());
        const float64 centroidJump = SampleIrradiance(centroid, 1, {0, .5}) - SampleIrradiance(centroid, 0, {.5, .5});
        const float64 cornerJump = SampleIrradiance(corner, 1, {0, .5}) - SampleIrradiance(corner, 0, {.5, .5});
        if (receiverCase == ReceiverCase::Smooth)
        {
            float64 centroidError = 0;
            float64 cornerError = 0;
            constexpr float64 INSET = .02;
            for (const float64 point : {.15, .35, .5, .65, .85})
            {
                const float64 edgeX = 1 - 2 * point;
                const float64 edgeY = 2 * point - 1;
                const float64 exact = EvaluatePointReference(scene.Lights[0], {edgeX, edgeY, 0});
                CHECK(std::abs(SampleIrradiance(corner, 0, {1 - point, point}) -
                               SampleIrradiance(corner, 1, {0, point})) < 1e-12);
                const float64 centroidLeft = SampleIrradiance(centroid, 0, {1 - point - INSET, point});
                const float64 centroidRight = SampleIrradiance(centroid, 1, {INSET, point});
                const float64 cornerLeft = SampleIrradiance(corner, 0, {1 - point - INSET, point});
                const float64 cornerRight = SampleIrradiance(corner, 1, {INSET, point});
                const float64 referenceLeft = EvaluatePointReference(scene.Lights[0], {edgeX - 2 * INSET, edgeY, 0});
                const float64 referenceRight = EvaluatePointReference(scene.Lights[0], {edgeX, edgeY + 2 * INSET, 0});
                centroidError += std::abs(centroidLeft - referenceLeft) + std::abs(centroidRight - referenceRight);
                cornerError += std::abs(cornerLeft - referenceLeft) + std::abs(cornerRight - referenceRight);
                CAPTURE(point,
                        exact,
                        centroidLeft,
                        centroidRight,
                        cornerLeft,
                        cornerRight,
                        referenceLeft,
                        referenceRight);
                CHECK(std::abs(SampleIrradiance(corner, 0, {1 - point, point}) - exact) < .18);
            }
            CHECK(std::abs(centroidJump) > .05);
            CHECK(cornerJump == 0);
            CHECK(cornerError < centroidError);
            WARN("smooth near-edge absolute error sums centroid=" << centroidError << " corners=" << cornerError);
        }
        else if (receiverCase == ReceiverCase::Visibility)
        {
            for (const rr::StaticLightingChart* chart : {&centroid, &corner})
            {
                CHECK(SampleIrradiance(*chart, 0, {.49, .49}) < .005);
                CHECK(std::abs(SampleIrradiance(*chart, 1, {.02, .49}) - 2) < .005);
            }
            CHECK(std::abs(cornerJump - 2) < .005);
        }
        else
        {
            // Second face z=x+y; its unit normal has z=1/sqrt(3).
            constexpr float64 NORMAL_LENGTH_SQUARED = 3;
            const float64 tilted = 2 / std::sqrt(NORMAL_LENGTH_SQUARED);
            for (const rr::StaticLightingChart* chart : {&centroid, &corner})
            {
                CHECK(std::abs(SampleIrradiance(*chart, 0, {.49, .49}) - 2) < .005);
                CHECK(std::abs(SampleIrradiance(*chart, 1, {.02, .49}) - tilted) < .01);
            }
            CHECK(std::abs(cornerJump - (tilted - 2)) < .01);
        }
        WARN("case=" << static_cast<uint32>(receiverCase) << " jump centroid=" << centroidJump
                     << " corners=" << cornerJump << " bytes " << centroid.Pixels.GetSize() << '/'
                     << corner.Pixels.GetSize() << " serial ms " << centroidMs << '/' << cornerMs);
    }
}

TEST_CASE("Scheduled corner chart bytes and progress agree with incremental baking", "[static-lighting][corner-chart]")
{
    const resources::SceneDefinition scene = MakeReceiver(ReceiverCase::Visibility);
    rr::StaticLightingBake serial;
    float64 unusedMilliseconds = 0;
    const rr::StaticLightingChart expected = RunBake(serial, scene, true, unusedMilliseconds);
    rr::StaticLightingBakeDescription description;
    description.SceneRevision = 1;
    description.DependencyRevision = 1;
    description.AnalyticLightIds = {&scene.Lights[0].SourceId, 1};
    description.MaxDepth = 2;
    description.SamplesPerTriangle = SAMPLE_COUNT;
    description.ShouldSampleChartCorners = true;
    threading::JobSystem system;
    REQUIRE(system.Initialize({ .WorkerCount = 2 }) == threading::JobStatus::Ok);
    rr::StaticLightingBake scheduled;
    REQUIRE(scheduled.Submit(system, scene, description) == rhi::RasterStatus::Pending);
    REQUIRE(scheduled.Finish() == rhi::RasterStatus::Ready);
    rr::StaticLightingChart actual;
    REQUIRE(scheduled.GetChart(0, actual) == rhi::RasterStatus::Ready);
    CHECK(actual.Format == expected.Format);
    CHECK(actual.Scale == expected.Scale);
    REQUIRE(actual.Pixels.GetSize() == expected.Pixels.GetSize());
    for (usize i = 0; i < actual.Pixels.GetSize(); ++i)
    {
        CHECK(actual.Pixels[i] == expected.Pixels[i]);
    }
    rr::StaticLightingBakeProgress progress;
    scheduled.GetProgress(progress);
    CHECK(progress.CompletedSamples == progress.TotalSamples);
    CHECK(progress.TotalSamples == SAMPLE_COUNT * (QUAD_INDICES + rr::internal::BAKE_CORNERS_PER_TRIANGLE));
}

namespace
{
// The panel's radiance is unity. This is also the exact outgoing radiance
// of a Lambertian patch uniformly lit from an unobstructed direction with
// incident irradiance PI/albedo. No subsequent bounces enter this fixture.
struct PanelProfile final
{
    float64 CenterX;
    float64 Height;
    bool HasBlocker;
};
constexpr float64 PANEL_HALF_METRES = .02;
constexpr float64 RECEIVER_HALF_Y_METRES = .125;
constexpr float64 BLOCKER_EDGE_X_METRES = .35;
constexpr float64 LEFT_EDGE_X_METRES = -1;
constexpr float64 RIGHT_EDGE_X_METRES = 1;
constexpr uint32 PROFILE_INTERVALS = 160;
constexpr uint32 CHART_QUADRATURE_SIDE = 32;
constexpr uint32 REFERENCE_QUADRATURE_SIDE = 128;
constexpr usize TRIANGLES_PER_STRIP = 2;
constexpr usize PROFILE_TRIANGLE_COUNT = 2 * TRIANGLES_PER_STRIP;
constexpr usize PROFILE_ATLAS_SIDE = usize{2} * format::BAKE_CHART_TILE_PIXELS;
constexpr usize PROFILE_BYTES = PROFILE_ATLAS_SIDE * PROFILE_ATLAS_SIDE * rr::internal::CORNER_CHART_TEXEL_BYTES;

float64 IntegratePanel(const PanelProfile& panel, math::Vector3d positionWorld, uint32 intervals)
{
    const float64 step = 2 * PANEL_HALF_METRES / intervals;
    const float64 heightSquared = panel.Height * panel.Height;
    float64 sum = 0;
    for (uint32 column = 0; column < intervals; ++column)
    {
        const float64 sourceX = panel.CenterX - PANEL_HALF_METRES + (column + .5) * step;
        // The straight blocker edge is halfway between the source and receiver.
        if (panel.HasBlocker == true && (positionWorld.X + sourceX) * .5 < BLOCKER_EDGE_X_METRES)
        {
            continue;
        }
        for (uint32 row = 0; row < intervals; ++row)
        {
            const float64 sourceY = -PANEL_HALF_METRES + (row + .5) * step;
            const float64 dx = sourceX - positionWorld.X;
            const float64 dy = sourceY - positionWorld.Y;
            const float64 distanceSquared = dx * dx + dy * dy + heightSquared;
            sum += heightSquared / (distanceSquared * distanceSquared);
        }
    }
    return sum * step * step;
}

// Thanks to Hanrahan, Salzman and Aupperle, "A Rapid Hierarchical Radiosity
// Algorithm", SIGGRAPH '91, pp. 197–206, https://graphics.stanford.edu/papers/rad/
// for allocating samples where a patch estimate fails. Thanks also to Lischinski,
// Tampieri and Greenberg, "Combining
// Hierarchical Radiosity and Discontinuity Meshing", SIGGRAPH '93, pp. 199–208,
// https://pages.cs.huji.ac.il/danix-lab/cglab/research/hdmr/ for locating subdivisions
// from visibility. This offline comparison only
// changes vertex placement and uses a fixed two-strip budget.
struct ProfileChart final
{
    StaticArray<uint8, PROFILE_BYTES> Pixels{};
    float64 SplitX = 0;
    float32 Scale = 1;
    bool HasSplit = true;
};

ProfileChart EncodePanelProfile(const PanelProfile& panel, float64 splitX, bool shouldUseCorners, bool hasSplit = true)
{
    using rr::internal::ReferenceSum;
    constexpr usize CORNERS = rr::internal::BAKE_CORNERS_PER_TRIANGLE;
    const format::BakeChartLayout layout{PROFILE_ATLAS_SIDE, PROFILE_ATLAS_SIDE, PROFILE_TRIANGLE_COUNT};
    ProfileChart chart;
    chart.SplitX = splitX;
    chart.HasSplit = hasSplit;
    const float64 width = 2 * PANEL_HALF_METRES;
    // Same per-channel scale across layouts. Parallel-plane transfer cannot exceed 1/h^2.
    chart.Scale = static_cast<float32>((width * width) / (panel.Height * panel.Height));
    const usize triangleCount = hasSplit == true ? PROFILE_TRIANGLE_COUNT : TRIANGLES_PER_STRIP;
    for (usize triangle = 0; triangle < triangleCount; ++triangle)
    {
        const float64 left = triangle < TRIANGLES_PER_STRIP ? LEFT_EDGE_X_METRES : splitX;
        const float64 right = hasSplit == true && triangle < TRIANGLES_PER_STRIP ? splitX : RIGHT_EDGE_X_METRES;
        const float64 bottom = -RECEIVER_HALF_Y_METRES;
        const float64 top = RECEIVER_HALF_Y_METRES;
        const StaticArray<math::Vector3d, CORNERS> points =
            triangle % TRIANGLES_PER_STRIP == 0
                ? StaticArray<math::Vector3d, CORNERS>{math::Vector3d{left, bottom}, {right, bottom}, {left, top}}
                : StaticArray<math::Vector3d, CORNERS>{math::Vector3d{right, bottom}, {right, top}, {left, top}};
        const math::Vector3d centroid = (points[0] + points[1] + points[2]) * (1 / float64(CORNERS));
        StaticArray<ReferenceSum, CORNERS> irradiance{};
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            const math::Vector3d site = shouldUseCorners == true ? points[corner] : centroid;
            irradiance[corner].Value.X = static_cast<float32>(IntegratePanel(panel, site, CHART_QUADRATURE_SIDE));
        }
        rr::internal::EncodeStaticLightingCornerTile(layout,
                                                     triangle,
                                                     irradiance,
                                                     1,
                                                     {chart.Scale, 1, 1},
                                                     chart.Pixels);
    }
    return chart;
}

float64 SampleProfile(const ProfileChart& profile, float64 x)
{
    const bool isFirstStrip = profile.HasSplit == false || x < profile.SplitX;
    const float64 left = isFirstStrip == true ? LEFT_EDGE_X_METRES : profile.SplitX;
    const float64 right = profile.HasSplit == true && isFirstStrip == true ? profile.SplitX : RIGHT_EDGE_X_METRES;
    const uint32 first = isFirstStrip == true ? 0U : TRIANGLES_PER_STRIP;
    rr::StaticLightingChart chart;
    chart.Width = PROFILE_ATLAS_SIDE;
    chart.Height = PROFILE_ATLAS_SIDE;
    chart.Format = rhi::RasterFormat::Rgba16Float;
    chart.Pixels = profile.Pixels;
    chart.Scale.X = profile.Scale;
    const float64 horizontal = (x - left) / (right - left);
    return horizontal <= .5 ? SampleIrradiance(chart, first, {horizontal, .5})
                            : SampleIrradiance(chart, first + 1, {horizontal - .5, 1 - horizontal});
}

struct ProfileError final
{
    float64 MeanAbsolute = 0;
    float64 FalseLight = 0;
    float64 Peak = 0;
    float64 PeakX = 0;
    float64 HalfPeakX = RIGHT_EDGE_X_METRES;
};

struct ProfileReference final
{
    StaticArray<float64, PROFILE_INTERVALS + 1> Values{};
    ProfileError Features;
};

ProfileReference MakeReference(const PanelProfile& panel)
{
    ProfileReference profile;
    for (usize index = 0; index <= PROFILE_INTERVALS; ++index)
    {
        const float64 x = std::lerp(LEFT_EDGE_X_METRES, RIGHT_EDGE_X_METRES, float64(index) / PROFILE_INTERVALS);
        const float64 reference = IntegratePanel(panel, {x, 0, 0}, REFERENCE_QUADRATURE_SIDE);
        profile.Values[index] = reference;
        if (reference > profile.Features.Peak)
        {
            profile.Features.Peak = reference;
            profile.Features.PeakX = x;
        }
    }
    for (usize index = 0; index <= PROFILE_INTERVALS; ++index)
    {
        if (profile.Values[index] >= .5 * profile.Features.Peak)
        {
            profile.Features.HalfPeakX =
                std::lerp(LEFT_EDGE_X_METRES, RIGHT_EDGE_X_METRES, float64(index) / PROFILE_INTERVALS);
            break;
        }
    }
    return profile;
}

ProfileError CompareProfile(const ProfileChart& chart, const ProfileReference& reference, bool hasBlocker)
{
    ProfileError error;
    for (usize index = 0; index <= PROFILE_INTERVALS; ++index)
    {
        const float64 x = std::lerp(LEFT_EDGE_X_METRES, RIGHT_EDGE_X_METRES, float64(index) / PROFILE_INTERVALS);
        const float64 expected = reference.Values[index];
        const float64 actual = SampleProfile(chart, x);
        error.MeanAbsolute += std::abs(actual - expected) / reference.Values.GetSize();
        if (expected == 0 && hasBlocker == true)
        {
            error.FalseLight = std::max(error.FalseLight, actual);
        }
        if (actual > error.Peak)
        {
            error.PeakX = x;
            error.Peak = actual;
        }
        if (error.HalfPeakX == RIGHT_EDGE_X_METRES && actual >= .5 * reference.Features.Peak)
        {
            error.HalfPeakX = x;
        }
    }
    return error;
}

// Thanks to Stamminger, Slusallek and Seidel, "Bounded Radiosity - Illumination on General Surfaces and Clusters", EG
// '97, https://diglib.eg.org/items/e38949f3-c911-456c-885d-3c29155192e8 for bounding transfer over a whole receiver
// region. For these two unoccluded parallel planes dE/dA = L h^2/r^4; the nearest horizontal separation bounds every
// ray.
float64 BoundPanelIrradiance(const PanelProfile& panel, float64 left, float64 right)
{
    const float64 minimumDx =
        std::max({0., left - (panel.CenterX + PANEL_HALF_METRES), (panel.CenterX - PANEL_HALF_METRES) - right});
    const float64 heightSquared = panel.Height * panel.Height;
    const float64 minimumDistanceSquared = minimumDx * minimumDx + heightSquared;
    const float64 area = (2 * PANEL_HALF_METRES) * (2 * PANEL_HALF_METRES);
    return area * heightSquared / (minimumDistanceSquared * minimumDistanceSquared);
}
} // namespace

TEST_CASE("Offline chart subdivision separates a visibility-aligned split from reconstruction",
          "[static-lighting][corner-chart]")
{
    const PanelProfile occluded{.36, .25, true};
    const PanelProfile smooth{.36, .25, false};
    const float64 alignedX = 2 * BLOCKER_EDGE_X_METRES - occluded.CenterX;
    const ProfileReference shadowReference = MakeReference(occluded);
    const ProfileReference smoothReference = MakeReference(smooth);
    for (const bool shouldUseCorners : {false, true})
    {
        const ProfileError coarse =
            CompareProfile(EncodePanelProfile(occluded, 0, shouldUseCorners, false), shadowReference, true);
        const ProfileError uniform =
            CompareProfile(EncodePanelProfile(occluded, 0, shouldUseCorners), shadowReference, true);
        const ProfileError aligned =
            CompareProfile(EncodePanelProfile(occluded, alignedX, shouldUseCorners), shadowReference, true);
        const ProfileError smoothUniform =
            CompareProfile(EncodePanelProfile(smooth, 0, shouldUseCorners), smoothReference, false);
        const ProfileError smoothAligned =
            CompareProfile(EncodePanelProfile(smooth, alignedX, shouldUseCorners), smoothReference, false);
        CHECK(coarse.HalfPeakX == RIGHT_EDGE_X_METRES);
        if (shouldUseCorners == true)
        {
            CHECK(aligned.FalseLight > uniform.FalseLight);
        }
        else
        {
            CHECK(aligned.MeanAbsolute < uniform.MeanAbsolute);
            CHECK(aligned.FalseLight < uniform.FalseLight);
        }
        WARN("corners=" << shouldUseCorners << " split uniform/aligned, equally packed bytes=" << PROFILE_BYTES
                        << " coarse shadow MAE " << coarse.MeanAbsolute << " shadow MAE " << uniform.MeanAbsolute << '/'
                        << aligned.MeanAbsolute << " half-peak x " << uniform.HalfPeakX << '/' << aligned.HalfPeakX
                        << " reference x " << shadowReference.Features.HalfPeakX << " max false shadow light "
                        << uniform.FalseLight << '/' << aligned.FalseLight << " smooth MAE "
                        << smoothUniform.MeanAbsolute << '/' << smoothAligned.MeanAbsolute);
    }
}

TEST_CASE("A bounded unoccluded panel can reveal a peak missed by fixed receiver probes",
          "[static-lighting][corner-chart]")
{
    const PanelProfile narrow{.36, .1, false};
    const PanelProfile broad{.36, .8, false};
    constexpr float64 SPLIT_TRIGGER_RATIO = 2;
    for (const PanelProfile& panel : {narrow, broad})
    {
        const ProfileReference reference = MakeReference(panel);
        const float64 sparsePeak =
            std::max({IntegratePanel(panel, {LEFT_EDGE_X_METRES, 0, 0}, CHART_QUADRATURE_SIDE),
                      IntegratePanel(panel, {0, 0, 0}, CHART_QUADRATURE_SIDE),
                      IntegratePanel(panel, {RIGHT_EDGE_X_METRES, 0, 0}, CHART_QUADRATURE_SIDE)});
        const uint64 start = time::NowTicks();
        const float64 leftBound = BoundPanelIrradiance(panel, LEFT_EDGE_X_METRES, 0);
        const float64 rightBound = BoundPanelIrradiance(panel, 0, RIGHT_EDGE_X_METRES);
        const uint64 boundNanoseconds = time::NowTicks() - start;
        for (usize index = 0; index <= PROFILE_INTERVALS; ++index)
        {
            CHECK(reference.Values[index] <= (index <= PROFILE_INTERVALS / 2 ? leftBound : rightBound));
        }
        const bool shouldRefine = rightBound > SPLIT_TRIGGER_RATIO * sparsePeak;
        const float64 selectedSplitX = shouldRefine == true ? panel.CenterX : 0.;
        const ProfileError uniform = CompareProfile(EncodePanelProfile(panel, 0, true), reference, false);
        const ProfileError selected = CompareProfile(EncodePanelProfile(panel, selectedSplitX, true), reference, false);
        CHECK(shouldRefine == (panel.Height == narrow.Height));
        if (shouldRefine == true)
        {
            CHECK(reference.Features.Peak > SPLIT_TRIGGER_RATIO * sparsePeak);
            CHECK(std::abs(selected.Peak - reference.Features.Peak) < std::abs(uniform.Peak - reference.Features.Peak));
            CHECK(std::abs(selected.PeakX - reference.Features.PeakX) <
                  std::abs(uniform.PeakX - reference.Features.PeakX));
        }
        WARN("height=" << panel.Height << " sparse/dense/bound peak " << sparsePeak << '/' << reference.Features.Peak
                       << '/' << rightBound << " bound pair ns=" << boundNanoseconds << " reconstructed peak "
                       << uniform.Peak << '/' << selected.Peak << " at x " << uniform.PeakX << '/' << selected.PeakX
                       << " reference peak x=" << reference.Features.PeakX << " mean abs " << uniform.MeanAbsolute
                       << '/' << selected.MeanAbsolute);
    }
}

namespace
{
// Tarini, Yuksel and Lefebvre, Rethinking Texture Mapping (SIGGRAPH 2017,
// §§4.1, 4.3, doi:10.1145/3084873.3084911) motivate checking both the filter
// footprint and surface continuity. Thanks to the authors. This trial keeps
// the engine's existing UVs and replicates edges independently.
constexpr uint32 CHART_MIP_DOWNSAMPLE = 2;
constexpr uint32 CHART_MIP_TEXEL_AREA_RATIO = CHART_MIP_DOWNSAMPLE * CHART_MIP_DOWNSAMPLE;
constexpr uint32 CHART_MIP_COUNT = 2;
constexpr uint32 CHART_MIP_FIXTURE_TILES_PER_ROW = 2;
constexpr uint32 CHART_MIP_FIXTURE_TRIANGLES = CHART_MIP_FIXTURE_TILES_PER_ROW * CHART_MIP_FIXTURE_TILES_PER_ROW;
constexpr uint32 CHART_MIP_FIXTURE_SIDE = CHART_MIP_FIXTURE_TILES_PER_ROW * format::BAKE_CHART_TILE_PIXELS;
constexpr usize CHART_MIP_FIXTURE_BYTES =
    usize{CHART_MIP_FIXTURE_SIDE} * CHART_MIP_FIXTURE_SIDE * rr::internal::CORNER_CHART_TEXEL_BYTES;

bool IsChartFootprintIsolated(const format::BakeChartLayout& layout,
                              uint32 triangle,
                              const rr::StaticLightingChart& level,
                              uint32 divisor)
{
    const uint32 columns = layout.Width / format::BAKE_CHART_TILE_PIXELS;
    const uint32 tileSide = format::BAKE_CHART_TILE_PIXELS / divisor;
    const uint32 tileX = (triangle % columns) * tileSide;
    const uint32 tileY = (triangle / columns) * tileSide;
    // UV is affine over each triangle, so its extrema at the three corners
    // bound every possible four-tap bilinear footprint inside that triangle.
    for (const Barycentric corner : {Barycentric{0, 0}, Barycentric{1, 0}, Barycentric{0, 1}})
    {
        const AtlasPosition coordinate = GetBilinearCoordinate(level, GetAtlasUv(layout, triangle, corner));
        if (coordinate.X < tileX || coordinate.Y < tileY || std::floor(coordinate.X) + 1 >= tileX + tileSide ||
            std::floor(coordinate.Y) + 1 >= tileY + tileSide)
        {
            return false;
        }
    }
    return true;
}

void CookReplicatedChartMip(const rr::StaticLightingChart& source,
                            BorrowedView<uint8> outPixels,
                            rr::StaticLightingChart& outMip)
{
    const uint32 width = source.Width / CHART_MIP_DOWNSAMPLE;
    const uint32 height = source.Height / CHART_MIP_DOWNSAMPLE;
    const usize texelBytes = rr::GetStaticLightingChartTexelBytes(source.Format);
    REQUIRE(outPixels.GetSize() == usize{width} * height * texelBytes);
    // In the admitted 4x4 source tile, each 2x2 reduction block consists
    // of one interior texel and three copies. The caller verifies this
    // precondition. Copying preserves the exact linear box-filter result.
    for (uint32 y = 0; y < height; ++y)
    {
        for (uint32 x = 0; x < width; ++x)
        {
            const usize sourceOffset = (usize{y} * source.Width + x) * CHART_MIP_DOWNSAMPLE * texelBytes;
            const usize outputOffset = (usize{y} * width + x) * texelBytes;
            for (usize channel = 0; channel < texelBytes; ++channel)
            {
                outPixels[outputOffset + channel] = source.Pixels[sourceOffset + channel];
            }
        }
    }
    outMip = source;
    outMip.Width = width;
    outMip.Height = height;
    outMip.Pixels = outPixels;
}

void CheckMipSourceReplication(const rr::StaticLightingChart& chart)
{
    const usize texelBytes = rr::GetStaticLightingChartTexelBytes(chart.Format);
    const usize rowBytes = chart.Width * texelBytes;
    for (uint32 y = 0; y < chart.Height; y += CHART_MIP_DOWNSAMPLE)
    {
        for (uint32 x = 0; x < chart.Width; x += CHART_MIP_DOWNSAMPLE)
        {
            const usize offset = usize{y} * rowBytes + x * texelBytes;
            for (usize channel = 0; channel < texelBytes; ++channel)
            {
                const uint8 value = chart.Pixels[offset + channel];
                REQUIRE(value == chart.Pixels[offset + texelBytes + channel]);
                REQUIRE(value == chart.Pixels[offset + rowBytes + channel]);
                REQUIRE(value == chart.Pixels[offset + rowBytes + texelBytes + channel]);
            }
        }
    }
}

float64 SampleChartLod(const rr::StaticLightingChart& source,
                       const rr::StaticLightingChart& mip,
                       const AtlasPosition& atlasUv,
                       float64 lod)
{
    return std::lerp(SampleLevelIrradiance(source, atlasUv), SampleLevelIrradiance(mip, atlasUv), lod);
}

constexpr float64 DARK_STEP = .25;
constexpr float64 BRIGHT_STEP = .75;
constexpr float64 RAMP_OFFSET = .125;
constexpr float64 RAMP_X_SLOPE = .5;
constexpr float64 RAMP_Y_SLOPE = .25;

constexpr float64 EvaluateRamp(float64 x, float64 y)
{
    return RAMP_OFFSET + RAMP_X_SLOPE * x + RAMP_Y_SLOPE * y;
}

// Exact box average over a footprint centred at (x,y) on the unit receiver.
// x+y=1 divides the two constant triangles; integrate the clipped triangle
// area by inclusion-exclusion over the axis-aligned square footprint.
float64 IntegrateStep(float64 x, float64 y, float64 width)
{
    const float64 distance = (1 - x - y + width) / width;
    const float64 first = std::max(distance, 0.);
    const float64 second = std::max(distance - 1, 0.);
    const float64 third = std::max(distance - 2, 0.);
    const float64 darkAreaFraction = .5 * (first * first - 2 * second * second + third * third);
    return std::lerp(BRIGHT_STEP, DARK_STEP, darkAreaFraction);
}

void EncodeMipFixtureTile(const format::BakeChartLayout& layout,
                          uint32 triangle,
                          math::Vector3 cornerIrradiance,
                          BorrowedView<uint8> outPixels)
{
    constexpr usize CORNERS = rr::internal::BAKE_CORNERS_PER_TRIANGLE;
    StaticArray<rr::internal::ReferenceSum, CORNERS> corners{};
    corners[0].Value.X = cornerIrradiance.X;
    corners[1].Value.X = cornerIrradiance.Y;
    corners[2].Value.X = cornerIrradiance.Z;
    rr::internal::EncodeStaticLightingCornerTile(layout, triangle, corners, 1, {1, 1, 1}, outPixels);
}
} // namespace

TEST_CASE("Chart-aware mip trial isolates packed 4x4 tiles but does not improve minification",
          "[static-lighting][lightmap-minification]")
{
    const bool hasDiscontinuity = GENERATE(false, true);
    const format::BakeChartLayout layout{CHART_MIP_FIXTURE_SIDE, CHART_MIP_FIXTURE_SIDE, CHART_MIP_FIXTURE_TRIANGLES};
    StaticArray<uint8, CHART_MIP_FIXTURE_BYTES> pixels{};
    constexpr uint32 FIRST_TRIANGLE = 0;
    constexpr uint32 SECOND_TRIANGLE = 1;
    constexpr uint32 DARK_CONTROL = 2;
    constexpr uint32 BRIGHT_CONTROL = 3;
    EncodeMipFixtureTile(layout,
                         FIRST_TRIANGLE,
                         hasDiscontinuity == true ? math::Vector3{DARK_STEP, DARK_STEP, DARK_STEP}
                                                  : math::Vector3{static_cast<float32>(EvaluateRamp(0, 0)),
                                                                  static_cast<float32>(EvaluateRamp(1, 0)),
                                                                  static_cast<float32>(EvaluateRamp(0, 1))},
                         pixels);
    EncodeMipFixtureTile(layout,
                         SECOND_TRIANGLE,
                         hasDiscontinuity == true ? math::Vector3{BRIGHT_STEP, BRIGHT_STEP, BRIGHT_STEP}
                                                  : math::Vector3{static_cast<float32>(EvaluateRamp(1, 0)),
                                                                  static_cast<float32>(EvaluateRamp(1, 1)),
                                                                  static_cast<float32>(EvaluateRamp(0, 1))},
                         pixels);
    EncodeMipFixtureTile(layout, DARK_CONTROL, {0, 0, 0}, pixels);
    EncodeMipFixtureTile(layout, BRIGHT_CONTROL, {1, 1, 1}, pixels);
    const rr::StaticLightingChart source
    {
        .Width = layout.Width,
        .Height = layout.Height,
        .Pixels = pixels,
        .Format = rhi::RasterFormat::Rgba16Float,
    };
    CheckMipSourceReplication(source);
    StaticArray<uint8, CHART_MIP_FIXTURE_BYTES / CHART_MIP_TEXEL_AREA_RATIO> mipPixels{};
    rr::StaticLightingChart mip;
    constexpr uint32 TIMED_COOKS = 1000;
    const uint64 start = time::NowTicks();
    for (uint32 cook = 0; cook < TIMED_COOKS; ++cook)
    {
        CookReplicatedChartMip(source, mipPixels, mip);
    }
    const float64 cookMilliseconds = float64(time::NowTicks() - start) / (TIMED_COOKS * NANOSECONDS_PER_MILLISECOND);
    rr::StaticLightingChart nextMip;
    nextMip.Width = mip.Width / CHART_MIP_DOWNSAMPLE;
    nextMip.Height = mip.Height / CHART_MIP_DOWNSAMPLE;
    for (uint32 triangle = 0; triangle < layout.TriangleCount; ++triangle)
    {
        REQUIRE(IsChartFootprintIsolated(layout, triangle, source, 1));
        REQUIRE(IsChartFootprintIsolated(layout, triangle, mip, CHART_MIP_DOWNSAMPLE));
        CHECK(IsChartFootprintIsolated(layout, triangle, nextMip, CHART_MIP_TEXEL_AREA_RATIO) == false);
    }

    constexpr uint32 LOD_INTERVALS = 4;
    constexpr uint32 SAMPLE_INTERVALS = 32;
    constexpr float64 MIN_FOOTPRINT = .125;
    constexpr float64 MAX_FOOTPRINT = .5;
    for (uint32 level = 0; level <= LOD_INTERVALS; ++level)
    {
        const float64 lod = float64(level) / LOD_INTERVALS;
        float64 maxSeam = 0;
        float64 baselineSquaredError = 0;
        float64 candidateSquaredError = 0;
        usize sampleCount = 0;
        for (uint32 row = 0; row <= SAMPLE_INTERVALS; ++row)
        {
            const float64 fraction = float64(row) / SAMPLE_INTERVALS;
            const float64 left =
                SampleChartLod(source, mip, GetAtlasUv(layout, FIRST_TRIANGLE, {1 - fraction, fraction}), lod);
            const float64 right = SampleChartLod(source, mip, GetAtlasUv(layout, SECOND_TRIANGLE, {0, fraction}), lod);
            maxSeam = std::max(maxSeam, std::abs(right - left));
            if (hasDiscontinuity == true)
            {
                CHECK(left == DARK_STEP);
                CHECK(right == BRIGHT_STEP);
            }
            for (uint32 column = 0; column <= SAMPLE_INTERVALS - row; ++column)
            {
                const Barycentric point{float64(column) / SAMPLE_INTERVALS, fraction};
                CHECK(SampleChartLod(source, mip, GetAtlasUv(layout, DARK_CONTROL, point), lod) == 0);
                CHECK(SampleChartLod(source, mip, GetAtlasUv(layout, BRIGHT_CONTROL, point), lod) == 1);
            }

            for (uint32 column = 0; column <= SAMPLE_INTERVALS; ++column)
            {
                for (const float64 width : {MIN_FOOTPRINT, MAX_FOOTPRINT})
                {
                    const float64 x = std::lerp(width * .5, 1 - width * .5, float64(column) / SAMPLE_INTERVALS);
                    const float64 y = std::lerp(width * .5, 1 - width * .5, fraction);
                    const bool isFirstTriangle = x + y <= 1;
                    const AtlasPosition uv = isFirstTriangle == true
                                                 ? GetAtlasUv(layout, FIRST_TRIANGLE, {x, y})
                                                 : GetAtlasUv(layout, SECOND_TRIANGLE, {x + y - 1, 1 - x});
                    const float64 reference =
                        hasDiscontinuity == true ? IntegrateStep(x, y, width) : EvaluateRamp(x, y);
                    // Compare both filters using the same base-level sample at this position.
                    const float64 baseIrradiance = SampleLevelIrradiance(source, uv);
                    const float64 mipIrradiance = SampleLevelIrradiance(mip, uv);
                    const float64 baselineError = baseIrradiance - reference;
                    const float64 candidateError = std::lerp(baseIrradiance, mipIrradiance, lod) - reference;
                    baselineSquaredError += baselineError * baselineError;
                    candidateSquaredError += candidateError * candidateError;
                    ++sampleCount;
                }
            }
        }
        const float64 baselineRmse = std::sqrt(baselineSquaredError / float64(sampleCount));
        const float64 candidateRmse = std::sqrt(candidateSquaredError / float64(sampleCount));
        if (hasDiscontinuity == true)
        {
            CHECK(baselineRmse > 0);
            CHECK(candidateRmse == baselineRmse);
        }
        else
        {
            CHECK(baselineRmse == 0);
            CHECK((candidateRmse > 0) == (level > 0));
            CHECK((maxSeam > 0) == (level > 0));
        }
        WARN("step=" << hasDiscontinuity << " lod=" << lod << " RMSE=" << baselineRmse << '/' << candidateRmse
                     << " seam=" << maxSeam);
    }
    WARN("levels=" << CHART_MIP_COUNT << " atlas bytes=" << source.Pixels.GetSize() << '/'
                   << source.Pixels.GetSize() + mip.Pixels.GetSize() << " additional cook ms=" << cookMilliseconds);
}

TEST_CASE("A chart mip keeps the cooked centroid visibility step identical to the single-mip asset",
          "[static-lighting][lightmap-minification]")
{
    constexpr uint32 TRIANGLE_COUNT = 2;
    constexpr uint32 TILE_SIDE_MIP = format::BAKE_CHART_TILE_PIXELS / CHART_MIP_DOWNSAMPLE;
    constexpr usize MIP_BYTES = usize{TRIANGLE_COUNT} * TILE_SIDE_MIP * TILE_SIDE_MIP * format::TEXEL_BYTES;
    const resources::SceneDefinition scene = MakeReceiver(ReceiverCase::Visibility);
    rr::StaticLightingBake bake;
    float64 bakeMilliseconds = 0;
    const rr::StaticLightingChart source = RunBake(bake, scene, false, bakeMilliseconds);
    REQUIRE(source.Format == rhi::RasterFormat::Rgba8Unorm);
    const format::BakeChartLayout layout{source.Width, source.Height, TRIANGLE_COUNT};
    CheckMipSourceReplication(source);
    StaticArray<uint8, MIP_BYTES> pixels{};
    rr::StaticLightingChart mip;
    const uint64 started = time::NowTicks();
    CookReplicatedChartMip(source, pixels, mip);
    const float64 cookMilliseconds = float64(time::NowTicks() - started) / NANOSECONDS_PER_MILLISECOND;
    constexpr float64 VISIBILITY_IRRADIANCE_TOLERANCE = .005;
    REQUIRE(SampleIrradiance(source, 0, {.5, .5}) < VISIBILITY_IRRADIANCE_TOLERANCE);
    REQUIRE(std::abs(SampleIrradiance(source, 1, {.5, .5}) - 2) < VISIBILITY_IRRADIANCE_TOLERANCE);
    constexpr uint32 STEPS = 16;
    for (uint32 triangle = 0; triangle < TRIANGLE_COUNT; ++triangle)
    {
        REQUIRE(IsChartFootprintIsolated(layout, triangle, mip, CHART_MIP_DOWNSAMPLE));
        for (uint32 index = 0; index <= STEPS; ++index)
        {
            const float64 position = float64(index) / STEPS;
            const AtlasPosition uv = GetAtlasUv(layout, triangle, {1 - position, position});
            CHECK(SampleChartLod(source, mip, uv, position) == SampleLevelIrradiance(source, uv));
        }
    }
    WARN("centroid atlas bytes=" << source.Pixels.GetSize() << '/' << source.Pixels.GetSize() + mip.Pixels.GetSize()
                                 << " bake ms=" << bakeMilliseconds << " extra mip cook ms=" << cookMilliseconds);
}

namespace
{
// Thanks to Ray, Nivoliers, Lefebvre and Lévy, "Invisible Seams", EGSR 2010,
// sections 3 and 4 (doi:10.1111/j.1467-8659.2010.01746.x), for matching
// filter support across aligned chart grids. This control has known affine
// irradiance, so the shared values come directly from the uncut field.
constexpr float64 ALIGNED_RAMP_OFFSET = .25;
constexpr float64 ALIGNED_RAMP_X_SLOPE = .25;
constexpr float64 ALIGNED_RAMP_Y_SLOPE = .125;
constexpr uint32 LEFT_CHART = 0;
constexpr uint32 RIGHT_CHART = 1;

constexpr float64 EvaluateAlignedRamp(float64 x, float64 y)
{
    return ALIGNED_RAMP_OFFSET + ALIGNED_RAMP_X_SLOPE * x + ALIGNED_RAMP_Y_SLOPE * y;
}

enum class SeamFilterSupport : uint8
{
    Replicated,
    Shared
};

void EncodeAlignedRampSupport(const format::BakeChartLayout& layout,
                              float64 firstCenter,
                              float64 lastCenter,
                              SeamFilterSupport support,
                              BorrowedView<uint8> outPixels)
{
    for (const uint32 triangle : {LEFT_CHART, RIGHT_CHART})
    {
        const bool isLeft = triangle == LEFT_CHART;
        const auto sample = [&](float64 u, float64 v) -> float32 {
            // A 90-degree rotation maps the right chart's u to +y and v
            // to -x around (0.5, 0.5). Both support grids have the same phase.
            const float64 x = isLeft == true ? u : 1 - v;
            const float64 y = isLeft == true ? v : u;
            const float64 xSupport = support == SeamFilterSupport::Shared
                                         ? x
                                         : std::clamp(x, isLeft == true ? 0. : .5, isLeft == true ? .5 : 1.);
            return static_cast<float32>(EvaluateAlignedRamp(xSupport, y));
        };
        EncodeMipFixtureTile(
            layout,
            triangle,
            {sample(firstCenter, firstCenter), sample(lastCenter, firstCenter), sample(firstCenter, lastCenter)},
            outPixels);
    }
}
} // namespace

TEST_CASE("Shared filter support stitches a grid-aligned rotated seam at both admitted mips",
          "[static-lighting][lightmap-minification]")
{
    const SeamFilterSupport support = GENERATE(SeamFilterSupport::Replicated, SeamFilterSupport::Shared);
    const format::BakeChartLayout layout{CHART_MIP_FIXTURE_SIDE, CHART_MIP_FIXTURE_SIDE, CHART_MIP_FIXTURE_TRIANGLES};
    StaticArray<uint8, CHART_MIP_FIXTURE_BYTES> pixels{};
    StaticArray<uint8, CHART_MIP_FIXTURE_BYTES> coarseSupport{};
    StaticArray<uint8, CHART_MIP_FIXTURE_BYTES / CHART_MIP_TEXEL_AREA_RATIO> mipPixels{};
    const rr::StaticLightingChart source
    {
        .Width = layout.Width,
        .Height = layout.Height,
        .Pixels = pixels,
        .Format = rhi::RasterFormat::Rgba16Float,
    };
    const uint64 started = time::NowTicks();
    EncodeAlignedRampSupport(layout, 0, 1, support, pixels);
    // At LOD one, the first/last tap centres lie half a level-zero
    // grid spacing beyond the ordinary endpoints. Evaluate the matching
    // supports directly at those centres before packing the reduced tile.
    EncodeAlignedRampSupport(layout, -.5, 1.5, support, coarseSupport);
    rr::StaticLightingChart coarseSource = source;
    coarseSource.Pixels = coarseSupport;
    rr::StaticLightingChart mip;
    CookReplicatedChartMip(coarseSource, mipPixels, mip);
    const float64 cookMilliseconds = float64(time::NowTicks() - started) / NANOSECONDS_PER_MILLISECOND;

    constexpr uint32 POSITIONS = 16;
    constexpr float64 EXPECTED_REPLICATION_ERROR = ALIGNED_RAMP_X_SLOPE / 4;
    const float64 expectedError = support == SeamFilterSupport::Shared ? 0 : EXPECTED_REPLICATION_ERROR;
    for (const float64 lod : {0., .25, .5, .75, 1.})
    {
        for (uint32 index = 0; index <= POSITIONS; ++index)
        {
            const float64 y = float64(index) / POSITIONS;
            const float64 expected = EvaluateAlignedRamp(.5, y);
            const AtlasPosition leftUv = GetAtlasUv(layout, LEFT_CHART, {.5, y});
            const AtlasPosition rightUv = GetAtlasUv(layout, RIGHT_CHART, {y, .5});
            const float64 left = SampleChartLod(source, mip, leftUv, lod);
            const float64 right = SampleChartLod(source, mip, rightUv, lod);
            CHECK(expected - left == expectedError);
            CHECK(right - expected == expectedError);
        }
    }
    WARN("shared support=" << (support == SeamFilterSupport::Shared) << " max error=" << expectedError
                           << " max seam=" << 2 * expectedError << " total atlas bytes="
                           << source.Pixels.GetSize() + mip.Pixels.GetSize() << " cook ms=" << cookMilliseconds);
}
