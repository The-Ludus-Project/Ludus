// Issue #3879: an environment's sun that the importer moved into a directional light lights an open-sky receiver like
// the original image, in the CPU oracle and the GPU reference path tracer. The two Worlds sample different estimators
// of one integral, so they agree statistically, while the two traversals of one World follow the same samples.
#include "import_test_support.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_output.h"
#include "renderer_reference.h"
#include "renderer_reference_reduce.h"
#include "renderer_shadow.h"

#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/environment.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/runtime/resources/scene.h>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace resources = ludus::resources;
namespace rhi = ludus::graphics::rhi;
namespace rr = ludus::graphics::renderer;
namespace scene_cook = ludus::content::scene_cook;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;

constexpr uint32 SKY_WIDTH = 128;
constexpr uint32 SKY_HEIGHT = 64;
/// First row and column, and the extent in texels, of the square sun about 50 degrees above the horizon.
constexpr uint32 SUN_ROW = 13;
constexpr uint32 SUN_COLUMN = 30;
constexpr uint32 SUN_TEXELS = 2;
constexpr math::Vector3 SKY_RADIANCE{0.6F, 0.8F, 1.2F};
constexpr math::Vector3 SUN_RADIANCE{2400, 2100, 1700};
/// Radiance of the sun's second column relative to the first; four equal texels would read as a clipped sun.
constexpr float32 SECOND_COLUMN_SCALE = 0.5F;
constexpr float32 RECEIVER_ALBEDO = 0.5F;

constexpr uint32 CAPTURE_EXTENT = 8;
constexpr usize PIXELS = usize{CAPTURE_EXTENT} * CAPTURE_EXTENT;
constexpr uint32 SAMPLE_COUNT = 1024;
/// Relative tolerance of the image mean between two estimators of one integral, as the directional disk cases use.
constexpr float32 STATISTICAL_TOLERANCE = 0.01F;
/// Relative tolerance of the image mean between two traversals of the same samples.
constexpr float32 PARITY_TOLERANCE = 2e-3F;
constexpr usize REFERENCE_BUDGET = usize{64} << 20;
constexpr uint32 CPU_TILE_PIXELS = 64;

[[nodiscard]] time::Deadline MakeDeadline()
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    return deadline;
}
/// Poll until the operation leaves Pending.
template <typename Poll>
void RequireReady(Status status, const Poll& poll)
{
    const time::Deadline deadline = MakeDeadline();
    while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        status = poll();
    }
    REQUIRE(status == Status::Ready);
}
[[nodiscard]] std::string MakeSunnySky()
{
    std::string bytes = "PF\n" + std::to_string(SKY_WIDTH) + " " + std::to_string(SKY_HEIGHT) + "\n-1\n";
    // PFM rows run from the bottom up.
    for (uint32 row = SKY_HEIGHT; row-- > 0;)
    {
        for (uint32 column = 0; column < SKY_WIDTH; ++column)
        {
            const bool isSun = row - SUN_ROW < SUN_TEXELS && column - SUN_COLUMN < SUN_TEXELS;
            const math::Vector3 radiance = isSun == false         ? SKY_RADIANCE
                                           : column == SUN_COLUMN ? SUN_RADIANCE
                                                                  : SUN_RADIANCE * SECOND_COLUMN_SCALE;
            bytes.append(reinterpret_cast<const char*>(&radiance), sizeof(radiance));
        }
    }
    return bytes;
}
void CookWorld(const std::string& source, bool shouldSeparateSun, resources::SceneDefinition& outScene)
{
    scene_cook::BestEffortOptions options;
    options.EnvironmentFile = "sky.pfm";
    options.ShouldSeparateSun = shouldSeparateSun;
    scene_cook::BestEffortResult result;
    scene_cook::CookError error;
    REQUIRE(scene_cook::ImportObjBestEffort(source, options, result, error) == true);
    REQUIRE(resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), outScene) ==
            resources::Status::Ok);
}
/// The environment and lights of one decoded World, prepared for a capture as the SDK's cooked-scene consumer does.
struct WorldLighting final
{
    rr::EnvironmentMap Environment;
    Array<rr::DirectLight> Lights;
};
void PrepareLighting(rhi::DeviceHandle device, const resources::SceneDefinition& scene, WorldLighting& outLighting)
{
    Array<math::Vector4> pixels;
    for (const math::Vector3& pixel : scene.Environment.Pixels)
    {
        const math::Vector3 scale = scene.Environment.Rgb;
        REQUIRE(pixels.TryAdd({pixel.X * scale.X, pixel.Y * scale.Y, pixel.Z * scale.Z, 1}) == true);
    }
    constexpr uint32 FILTER_WIDTH = 16;
    constexpr uint32 FILTER_SAMPLES = 16;
    const rr::EnvironmentDescription description
    {
        .PixelsOrNull = pixels.GetData(),
        .Width = scene.Environment.Width,
        .Height = scene.Environment.Height,
        .FilterWidth = FILTER_WIDTH,
        .FilterSamples = FILTER_SAMPLES,
        .CpuByteBudget = REFERENCE_BUDGET,
    };
    RequireReady(outLighting.Environment.Initialize(device, description),
                 [&outLighting]() { return outLighting.Environment.GetStatus(); });
    for (const resources::SceneLight& source : scene.Lights)
    {
        rr::DirectLight light;
        light.SourceId = source.SourceId;
        REQUIRE(source.Kind == resources::SceneLightKind::Directional);
        light.Kind = rr::LightKind::Directional;
        light.Direction = source.DirectionWorld;
        light.Intensity = math::Max(source.IntensityRgb.X, math::Max(source.IntensityRgb.Y, source.IntensityRgb.Z));
        light.Color = source.IntensityRgb / light.Intensity;
        light.AngularRadiusRadians = source.AngularRadiusRadians;
        REQUIRE(outLighting.Lights.TryAdd(light) == true);
    }
}
struct ReceiverCapture final
{
    rr::Renderer Renderer;
    rr::MaterialProgram Program;
    rr::Snapshot Snapshot;
};
/// One diffuse square facing the sky, with nothing above it.
[[nodiscard]] Status
PrepareReceiver(rhi::DeviceHandle device, rr::ReferenceTraversal traversal, ReceiverCapture& outCapture)
{
    rr::Renderer& renderer = outCapture.Renderer;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            Status::Ready);
    const rr::ReferenceRenderingOptions options
    {
        .Traversal = traversal,
        .CpuByteBudget = REFERENCE_BUDGET,
        .TilePixels = CPU_TILE_PIXELS,
        .GpuByteBudget = REFERENCE_BUDGET,
    };
    const Status enabled = traversal == rr::ReferenceTraversal::GpuCompute
                               ? renderer.EnableReferenceRendering(shaders::renderer_reference::Compute(),
                                                                   shaders::renderer_reference_reduce::Compute(),
                                                                   options)
                               : renderer.EnableReferenceRendering({}, options);
    if (enabled != Status::Ready)
    {
        return enabled;
    }
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            Status::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == Status::Ready);
    RequireReady(renderer.PrewarmLitProgram(shaders::renderer_lit::Vertex(),
                                            shaders::renderer_lit::Fragment(),
                                            shaders::renderer_lit_shadow::Fragment(),
                                            outCapture.Program),
                 [&renderer, &outCapture]() { return renderer.GetStatus(outCapture.Program); });
    constexpr usize CORNERS = 4;
    constexpr usize INDICES = 6;
    constexpr StaticArray<math::Vector3, CORNERS> POSITIONS{{{-4, 0, 4}, {4, 0, 4}, {4, 0, -4}, {-4, 0, -4}}};
    constexpr StaticArray<math::Vector3, CORNERS> NORMALS{{{0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}}};
    constexpr StaticArray<uint32, INDICES> TRIANGLES{{0, 1, 2, 0, 2, 3}};
    rr::MeshDescription description{POSITIONS.GetData(), CORNERS, TRIANGLES.GetData(), INDICES};
    description.Normals = NORMALS.GetData();
    rr::SceneItem item;
    RequireReady(renderer.CreateMesh(description, item.Geometry),
                 [&renderer, &item]() { return renderer.GetStatus(item.Geometry); });
    rr::LitMaterialDescription material;
    material.Surface.Tint = {RECEIVER_ALBEDO, RECEIVER_ALBEDO, RECEIVER_ALBEDO, 1};
    material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    material.Metallic = 0;
    material.Roughness = 1;
    rr::LightSelection selection;
    RequireReady(renderer.CreateLitMaterial(outCapture.Program, material, item.Surface, selection),
                 [&renderer, &item]() { return renderer.GetStatus(item.Surface); });
    item.SourceId = 1;
    return renderer.CreateSnapshot(&item, 1, outCapture.Snapshot);
}
/// Image mean of the raw linear radiance that leaves the receiver toward the sensor above it.
[[nodiscard]] math::Vector3
CaptureMeanRadiance(ReceiverCapture& inoutCapture, const WorldLighting& lighting, rhi::SurfaceHandle surface)
{
    constexpr float32 PROBE_SPACING_WORLD = 0.25F;
    StaticArray<rr::ReferenceProbeRay, PIXELS> probes;
    for (usize i = 0; i < PIXELS; ++i)
    {
        probes[i].OriginWorld = {(static_cast<float32>(i % CAPTURE_EXTENT) - CAPTURE_EXTENT / 2) * PROBE_SPACING_WORLD,
                                 1,
                                 (static_cast<float32>(i / CAPTURE_EXTENT) - CAPTURE_EXTENT / 2) * PROBE_SPACING_WORLD};
        probes[i].DirectionWorld = {0, -1, 0};
    }
    constexpr uint64 SEED = 3879;
    rr::ReferenceCaptureDescription description;
    description.OrthographicCamera = true;
    description.Width = CAPTURE_EXTENT;
    description.Height = CAPTURE_EXTENT;
    description.TargetSamples = SAMPLE_COUNT;
    description.MaxDepth = 2;
    description.RouletteDepth = 2;
    description.Seed = SEED;
    description.EnvironmentTextureOrNull = &lighting.Environment;
    description.Lights = lighting.Lights.GetData();
    description.LightCount = lighting.Lights.GetSize();
    description.LightSampling = rr::ReferenceLightSampling::SeparateDirectional;
    description.ProbeRays = {probes.GetData(), PIXELS};
    rr::ReferenceCapture capture;
    rr::Renderer& renderer = inoutCapture.Renderer;
    const Status begun = renderer.BeginReferenceCapture(inoutCapture.Snapshot, description, capture);
    REQUIRE((begun == Status::Ready || begun == Status::Pending));
    RequireReady(Status::Pending,
                 [&renderer, capture, surface]() { return renderer.AdvanceReferenceCapture(capture, surface); });
    rr::ReferenceCaptureInfo info;
    REQUIRE(renderer.GetReferenceCaptureInfo(capture, info) == Status::Ready);
    CHECK(info.InvalidContributions == 0);
    StaticArray<rr::ReferencePixel, PIXELS> pixels;
    REQUIRE(renderer.CopyReferencePixels(capture, pixels.GetData(), PIXELS) == Status::Ready);
    REQUIRE(renderer.Release(capture) == Status::Ready);
    math::Vector3 sum{};
    for (const rr::ReferencePixel& pixel : pixels)
    {
        CHECK(pixel.Samples == SAMPLE_COUNT);
        sum = sum + pixel.Radiance;
    }
    return sum / static_cast<float32>(PIXELS);
}
/// Radiance that leaves the receiver under the authored sky: albedo / pi times the cosine-weighted radiance integral.
[[nodiscard]] math::Vector3 ComputeExpectedRadiance() noexcept
{
    // A texel's cosine-weighted solid angle is its longitude extent times half the difference of sin^2 of its edges.
    const float32 upperSine = math::Sin(SUN_ROW * math::kPiF / SKY_HEIGHT);
    const float32 lowerSine = math::Sin((SUN_ROW + SUN_TEXELS) * math::kPiF / SKY_HEIGHT);
    const float32 sunWeight =
        0.5F * (lowerSine * lowerSine - upperSine * upperSine) * SUN_TEXELS * math::kTauF / SKY_WIDTH;
    const math::Vector3 meanSun = SUN_RADIANCE * (0.5F * (1 + SECOND_COLUMN_SCALE));
    return (SKY_RADIANCE * math::kPiF + (meanSun - SKY_RADIANCE) * sunWeight) * (RECEIVER_ALBEDO / math::kPiF);
}
void CheckRelative(math::Vector3 actual, math::Vector3 expected, float32 tolerance)
{
    CAPTURE(actual.X, actual.Y, actual.Z, expected.X, expected.Y, expected.Z);
    CHECK(math::Abs(actual.X / expected.X - 1) <= tolerance);
    CHECK(math::Abs(actual.Y / expected.Y - 1) <= tolerance);
    CHECK(math::Abs(actual.Z / expected.Z - 1) <= tolerance);
}
} // namespace

TEST_CASE("A separated environment sun keeps the radiance of an open-sky receiver in both reference path tracers",
          "[renderer][gpu][reference-compute][environment-sun]")
{
    rhi::Shutdown();
    struct ShutdownDevice final
    {
        ~ShutdownDevice()
        {
            rhi::Shutdown();
        }
    } shutdownDevice;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription deviceDescription;
    deviceDescription.Required.PortableRaster = true;
    deviceDescription.Required.Compute = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, deviceDescription, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:compute-storage] No native compute adapter for a reference capture");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);

    ludus::scene_import_tests::ScratchDirectory scratch;
    const std::string source(scratch.GetPath("scene.obj"));
    ludus::scene_import_tests::WriteFile(source, "v 0 0 0\nv 1 0 0\nv 0 0 -1\nf 1 2 3\n");
    ludus::scene_import_tests::WriteFile(scratch.GetPath("sky.pfm"), MakeSunnySky());
    resources::SceneDefinition original;
    resources::SceneDefinition separated;
    CookWorld(source, false, original);
    CookWorld(source, true, separated);
    REQUIRE(original.Lights.IsEmpty() == true);
    REQUIRE(separated.Lights.GetSize() == 1);
    WorldLighting originalLighting;
    WorldLighting separatedLighting;
    PrepareLighting(device, original, originalLighting);
    PrepareLighting(device, separated, separatedLighting);

    const math::Vector3 expected = ComputeExpectedRadiance();
    StaticArray<math::Vector3, 2> originalMeans;
    StaticArray<math::Vector3, 2> separatedMeans;
    constexpr StaticArray<rr::ReferenceTraversal, 2> TRAVERSALS{
        {rr::ReferenceTraversal::CpuOracle, rr::ReferenceTraversal::GpuCompute}};
    for (usize i = 0; i < TRAVERSALS.GetSize(); ++i)
    {
        CAPTURE(static_cast<uint32>(TRAVERSALS[i]));
        ReceiverCapture capture;
        const Status prepared = PrepareReceiver(device, TRAVERSALS[i], capture);
        if (prepared == Status::Unsupported)
        {
            SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
        }
        REQUIRE(prepared == Status::Ready);
        originalMeans[i] = CaptureMeanRadiance(capture, originalLighting, surface);
        separatedMeans[i] = CaptureMeanRadiance(capture, separatedLighting, surface);
        CheckRelative(originalMeans[i], expected, STATISTICAL_TOLERANCE);
        CheckRelative(separatedMeans[i], expected, STATISTICAL_TOLERANCE);
        CheckRelative(separatedMeans[i], originalMeans[i], STATISTICAL_TOLERANCE);
    }
    CheckRelative(originalMeans[1], originalMeans[0], PARITY_TOLERANCE);
    CheckRelative(separatedMeans[1], separatedMeans[0], PARITY_TOLERANCE);
}
