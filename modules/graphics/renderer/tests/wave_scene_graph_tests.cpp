#include "../src/internal/render_graph_ray_scene.h"
#include "../src/internal/scene_material_validation.h"
#include "../src/internal/spectral_sensor.h"
#include "dispersive_prism_fixture.h"
#include "fresnel_reference.h"
#include "material_program_fixtures.h"
#include "reference_path_replay.h"
#include "renderer_composite.h"
#include "wave_fresnel_reference.h"
#include <cstdio>
#include <cstdlib>
#include <ludus/content/content.h>
#include <ludus/content/scene_format/limits.h>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/runtime/resources/scene.h>

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace threading = ludus::foundation::threading;
using rhi::RasterStatus;
constexpr uint32 EXTENT = 4;
constexpr usize QUAD_VERTICES = 4;
constexpr usize QUAD_INDICES = 6;
constexpr usize TABLE_COUNT = 2;
constexpr usize CAMERA_COUNT = 1;
constexpr uint64 COLD_CAPTURE_TIMEOUT_NANOSECONDS =
    LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration COMPLETION_POLL_INTERVAL = time::Milliseconds(1);
struct Session final
{
    LUDUS_INLINE Session() noexcept
    {
        rhi::Shutdown();
    }
    LUDUS_INLINE ~Session() noexcept
    {
        rhi::Shutdown();
    }
};
/// Cooked wave template variant selected by each test.
enum class WaveConnection : uint8
{
    /// The shipped default: the angular-spectrum lattice.
    AngularSpectrum,
    /// The same template cooked with WT_OPTICAL_CONNECTION 1.
    UtdEdgeDiffraction,
    /// The same template cooked with WT_OPTICAL_CONNECTION 2.
    FraunhoferEdgeDiffraction,
    /// The same template cooked with WT_OPTICAL_CONNECTION 3.
    UtdMultipleEdgeDiffraction,
    /// The same template cooked with WT_OPTICAL_CONNECTION 3 and WT_BIDIRECTIONAL 1.
    BidirectionalUtdMultipleEdgeDiffraction,
    /// The shipped angular-spectrum lattice, cooked with WT_BIDIRECTIONAL 1.
    BidirectionalAngularSpectrum,
    /// The angular-spectrum lattice with scalar transport (WT_POLARIZATION 0) and camera subpaths.
    ScalarAngularSpectrum,
    /// The angular-spectrum lattice with scalar transport and WT_BIDIRECTIONAL 1.
    ScalarBidirectionalAngularSpectrum,
    /// The angular-spectrum lattice with scalar transport and WT_BIDIRECTIONAL 2 (light subpaths).
    LightSubpathsAngularSpectrum,
    /// The geometric RGB control of the Wave Tracing template.
    GeometricRgbComparison,
    /// The fixed-wavelength optical control of the Wave Tracing template.
    SingleWavelengthComparison,
    /// The same template cooked with WT_OPTICAL_CONNECTION 1 at a 1 mm optical wavelength.
    UtdSlit,
    /// UtdSlit with WT_WAVE_SAMPLING 1.
    UtdSlitWaveSampling,
    /// The shipped template with WT_LIGHT_POLARIZER 1 at 0 degrees and WT_CAMERA_POLARIZER 1 at 90 degrees.
    CrossedPolarizers,
    /// The same template cooked with WT_OPTICAL_CONNECTION 1 and WT_EDGE_BOUNDARY 1.
    UtdConducting,
    /// CrossedPolarizers with WT_PLATE 1: a 1 mm quartz plate with its optic axis at 45 degrees.
    BirefringentPlate,
    /// The shipped template with right-circular light polarizers and a right-circular camera analyzer (WT_*_POLARIZER
    /// 1, WT_*_POLARIZER_ELLIPTICITY_DEGREES 45).
    CircularPolarizers,
};
void LoadPackage(WaveConnection connection, renderer::RenderGraphPackage& outPackage)
{
    filesystem::Directory directory;
    const char* directoryPath = LUDUS_WAVE_SCENE_TEMPLATE_DIRECTORY;
    const char* packageName = "wave_scene_graph.lurgrt";
    if (connection == WaveConnection::UtdEdgeDiffraction)
    {
        directoryPath = LUDUS_WAVE_SCENE_UTD_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_utd_graph.lurgrt";
    }
    else if (connection == WaveConnection::FraunhoferEdgeDiffraction)
    {
        directoryPath = LUDUS_WAVE_SCENE_FRAUNHOFER_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_fraunhofer_graph.lurgrt";
    }
    else if (connection == WaveConnection::UtdMultipleEdgeDiffraction)
    {
        directoryPath = LUDUS_WAVE_SCENE_UTD_MULTIPLE_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_utd_multiple_graph.lurgrt";
    }
    else if (connection == WaveConnection::BidirectionalUtdMultipleEdgeDiffraction)
    {
        directoryPath = LUDUS_WAVE_SCENE_UTD_MULTIPLE_BIDIRECTIONAL_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_utd_multiple_bidirectional_graph.lurgrt";
    }
    else if (connection == WaveConnection::BidirectionalAngularSpectrum)
    {
        directoryPath = LUDUS_WAVE_SCENE_BIDIRECTIONAL_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_bidirectional_graph.lurgrt";
    }
    else if (connection == WaveConnection::ScalarAngularSpectrum)
    {
        directoryPath = LUDUS_WAVE_SCENE_SCALAR_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_scalar_graph.lurgrt";
    }
    else if (connection == WaveConnection::ScalarBidirectionalAngularSpectrum)
    {
        directoryPath = LUDUS_WAVE_SCENE_SCALAR_BIDIRECTIONAL_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_scalar_bidirectional_graph.lurgrt";
    }
    else if (connection == WaveConnection::LightSubpathsAngularSpectrum)
    {
        directoryPath = LUDUS_WAVE_SCENE_LIGHT_SUBPATHS_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_light_subpaths_graph.lurgrt";
    }
    else if (connection == WaveConnection::UtdSlit)
    {
        directoryPath = LUDUS_WAVE_SCENE_UTD_SLIT_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_utd_slit_graph.lurgrt";
    }
    else if (connection == WaveConnection::UtdSlitWaveSampling)
    {
        directoryPath = LUDUS_WAVE_SCENE_UTD_SLIT_WAVE_SAMPLING_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_utd_slit_wave_sampling_graph.lurgrt";
    }
    else if (connection == WaveConnection::CrossedPolarizers)
    {
        directoryPath = LUDUS_WAVE_SCENE_CROSSED_POLARIZERS_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_crossed_polarizers_graph.lurgrt";
    }
    else if (connection == WaveConnection::UtdConducting)
    {
        directoryPath = LUDUS_WAVE_SCENE_UTD_CONDUCTING_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_utd_conducting_graph.lurgrt";
    }
    else if (connection == WaveConnection::BirefringentPlate)
    {
        directoryPath = LUDUS_WAVE_SCENE_BIREFRINGENT_PLATE_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_birefringent_plate_graph.lurgrt";
    }
    else if (connection == WaveConnection::CircularPolarizers)
    {
        directoryPath = LUDUS_WAVE_SCENE_CIRCULAR_POLARIZERS_TEMPLATE_DIRECTORY;
        packageName = "wave_scene_circular_polarizers_graph.lurgrt";
    }
    else if (connection == WaveConnection::GeometricRgbComparison)
    {
        directoryPath = LUDUS_WAVE_SCENE_GEOMETRIC_RGB_DIRECTORY;
        packageName = "wave_scene_geometric_rgb.lurgrt";
    }
    else if (connection == WaveConnection::SingleWavelengthComparison)
    {
        directoryPath = LUDUS_WAVE_SCENE_SINGLE_WAVELENGTH_DIRECTORY;
        packageName = "wave_scene_single_wavelength.lurgrt";
    }
    REQUIRE(directory.Open(directoryPath).Succeeded() == true);
    filesystem::File file;
    REQUIRE(directory.OpenRead(packageName, file).Succeeded() == true);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    REQUIRE(file.ReadAt(0, MakeSpan(bytes)).BytesRead == bytes.GetSize());
    REQUIRE(outPackage.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
}
using ludus::content::scene_format::MaterialModel;
/// Passes after the primary pass: wave, geometric and aperture exports.
constexpr uint32 EXPORT_PASSES = 3;
/// The wave-optics export, which propagates a scalar field to its light sample.
constexpr uint32 WAVE_PASS = 1;
/// The geometric-optics export, which shadow-tests its light sample instead of propagating a wave field.
constexpr uint32 GEOMETRIC_PASS = 2;
#if defined(LUDUS_PLATFORM_MACOS)
// Stress the Metal compiler regression: each row is a workgroup, so a larger image exposes more SIMD groups.
constexpr uint32 REPEATED_CAPTURE_EXTENT = 64;
// With fast math, 16 pairs exposed the fault in each of 12 runs on an Apple M5, with at least 160 wrong pixels per run.
constexpr uint32 REPEATED_CAPTURE_ROUNDS = 16;
#else
// Repeat both exports once on the same portable fixture used by the wave transport checks.
constexpr uint32 REPEATED_CAPTURE_EXTENT = EXTENT;
constexpr uint32 REPEATED_CAPTURE_ROUNDS = 2;
#endif
/// Mean radiance of one exported pass's pixels.
using ExportedPixels = StaticArray<math::Vector3, usize{EXTENT} * EXTENT>;
/// One compute device with the decoded scene wave package; captures on it share the device's pipelines and memory.
struct WaveDevice final
{
    Session Owner;
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    renderer::RenderGraphPackage Package;
    renderer::RenderGraphPlan Plan;
    renderer::RenderGraphPrograms Programs;
};
/// Create the device and load the package, or skip the test without a compute adapter.
void CreateWaveDevice(WaveDevice& outDevice, WaveConnection connection = WaveConnection::AngularSpectrum)
{
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus created =
        rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, outDevice.Device, outDevice.Surface);
    if (created != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No compute adapter");
    }
    REQUIRE(created == rhi::DeviceStatus::Ready);
    LoadPackage(connection, outDevice.Package);
    outDevice.Plan = outDevice.Package.GetPlan();
    outDevice.Programs = outDevice.Package.GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                                       ludus::shaders::renderer_composite::Fragment());
    REQUIRE(renderer::RequiresHardwareRayTracing(outDevice.Plan) == false);
    const bool isComparison = connection == WaveConnection::GeometricRgbComparison ||
                              connection == WaveConnection::SingleWavelengthComparison;
    REQUIRE(outDevice.Plan.Passes.GetSize() == (isComparison == true ? 2 : EXPORT_PASSES + 1));
}
/// Capture one exported pass of a World and return each pixel's mean over `samples` samples per pixel.
void RunSceneWaveCapture(const WaveDevice& device,
                         BorrowedView<const renderer::RenderGraphMesh> meshes,
                         BorrowedView<const renderer::RenderGraphItem> items,
                         BorrowedView<const renderer::ViewDescription> cameras,
                         const renderer::SceneShaderInputs& inputs,
                         uint32 pass,
                         uint32 samples,
                         Array<math::Vector3>& outPixels,
                         uint32 width,
                         uint32 height,
                         renderer::RenderGraphRayFailures* outFailuresOrNull = nullptr)
{
    const renderer::RenderGraphPlan& plan = device.Plan;
    renderer::RenderGraphCapture capture;
    renderer::RenderGraphCaptureSettings settings;
    settings.Output = plan.Passes[pass].Color;
    settings.TargetSamples = samples;
    const RasterStatus started =
        capture.Start(device.Device, device.Surface, plan, device.Programs, width, height, settings);
    REQUIRE((started == RasterStatus::Ready || started == RasterStatus::Pending));
    const uint64 beginning = time::NowTicks();
    while (capture.GetPhase() == renderer::RenderGraphCapturePhase::Initializing &&
           time::NowTicks() - beginning < COLD_CAPTURE_TIMEOUT_NANOSECONDS)
    {
        capture.Service();
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
    }
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::AwaitingScene);
    const uint64 captureBeginning = time::NowTicks();
    const RasterStatus submitted = capture.SubmitScene(meshes, items, cameras, 1, &inputs);
    CAPTURE(submitted);
    REQUIRE((submitted == RasterStatus::Ready || submitted == RasterStatus::Pending));
    while (capture.GetPhase() != renderer::RenderGraphCapturePhase::Complete &&
           capture.GetPhase() != renderer::RenderGraphCapturePhase::Failed &&
           time::NowTicks() - captureBeginning < COLD_CAPTURE_TIMEOUT_NANOSECONDS)
    {
        capture.Service();
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
    }
    const uint64 elapsedNanoseconds = time::NowTicks() - captureBeginning;
    renderer::RenderGraphRayFailures failures;
    if (capture.GetProblem() == renderer::RenderGraphCaptureProblem::LatchedPixels)
    {
        RasterStatus polled = capture.PollRayFailures(pass, failures);
        while (polled == RasterStatus::Pending &&
               time::NowTicks() - captureBeginning < COLD_CAPTURE_TIMEOUT_NANOSECONDS)
        {
            capture.Service();
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
            polled = capture.PollRayFailures(pass, failures);
        }
    }
    INFO("latched pixels " << failures.TotalPixels << ", main reason " << failures.MainReason << ": "
                           << renderer::DescribeRenderGraphFailureReason(failures.MainReason));
    CAPTURE(pass,
            capture.GetPhase(),
            capture.GetStatus(),
            capture.GetProblem(),
            elapsedNanoseconds,
            COLD_CAPTURE_TIMEOUT_NANOSECONDS);
    if (outFailuresOrNull != nullptr && capture.GetPhase() == renderer::RenderGraphCapturePhase::Failed)
    {
        // A capture whose pixels latched failures ends Failed; the caller checks the reasons it latched.
        REQUIRE(capture.GetProblem() == renderer::RenderGraphCaptureProblem::LatchedPixels);
        *outFailuresOrNull = failures;
        return;
    }
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
    if (outFailuresOrNull != nullptr)
    {
        *outFailuresOrNull = failures;
    }
    const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
    REQUIRE(pixels.GetSize() == usize{width} * height);
    REQUIRE(outPixels.TryResize(pixels.GetSize()) == true);
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        outPixels[index] = pixels[index].Mean;
    }
}
/// Capture one exported pass of the receiver (and, for a nonzero screen, the screen) with one sample per pixel.
/// @param materialOrNull The receiver's material, or null for the neutral default.
/// Sum of a pixel's channels. The template renders spectrally: one sample at one wavelength can leave a channel dark
/// where the camera's sensor does not respond, but the sum is positive wherever light reaches the camera.
float32 SumChannels(math::Vector3 value) noexcept
{
    return value.X + value.Y + value.Z;
}
/// The light above the receiver: a point light, or a directional light shining down the axis from beyond the scene.
enum class WaveSceneLight : uint8
{
    Point,
    Directional,
};
/// A directional light's declared coherence width in metres (zero: none) and the samples per pixel that average its
/// ensemble.
struct PartialCoherenceCapture final
{
    float32 CoherenceWidthWorld = 0;
    uint32 Samples = 1;
};
void CaptureSceneWavePass(const WaveDevice& device,
                          uint32 screen,
                          const renderer::SceneShaderMaterial* materialOrNull,
                          uint32 pass,
                          Array<math::Vector3>& outPixels,
                          uint32 width = EXTENT,
                          uint32 height = EXTENT,
                          WaveSceneLight light = WaveSceneLight::Point,
                          const PartialCoherenceCapture& coherence = {},
                          const renderer::SceneShaderMaterial* screenMaterialOrNull = nullptr)
{
    const StaticArray<math::Vector3, QUAD_VERTICES> receiverWorld{{{-1, -1, 1}, {1, -1, 1}, {-1, 1, 1}, {1, 1, 1}}};
    const float32 screenRightWorld = screen == 1 ? 1.0F : 0.0F;
    const StaticArray<math::Vector3, QUAD_VERTICES> screenWorld{
        {{-1, -1, 2}, {screenRightWorld, -1, 2}, {-1, 1, 2}, {screenRightWorld, 1, 2}}};
    const StaticArray<uint32, QUAD_INDICES> indices{{0, 1, 2, 1, 3, 2}};
    StaticArray<renderer::RenderGraphMesh, TABLE_COUNT> meshes;
    meshes[0].Geometry = {receiverWorld.GetData(), receiverWorld.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[1].Geometry = {screenWorld.GetData(), screenWorld.GetSize(), indices.GetData(), indices.GetSize()};
    StaticArray<renderer::RenderGraphItem, TABLE_COUNT> items;
    items[0].SourceId = 1;
    items[1].SourceId = 2;
    items[1].MeshIndex = 1;
    items[0].Material.Color = {1, 1, 1, 1};
    items[1].Material.Color = {1, 1, 1, 1};
    StaticArray<renderer::ViewDescription, CAMERA_COUNT> cameras;
    cameras[0].OrthographicCamera = true;
    cameras[0].WorldToClip.Columns[0].X = 10000;
    cameras[0].WorldToClip.Columns[1].Y = 10000;
    // Keep the receiver at z = 1 inside the clip interval. A hit on the far plane can round past the ray limit.
    constexpr float32 NEAR_PLANE_Z_WORLD = 1.5F;
    constexpr float32 FAR_PLANE_Z_WORLD = 0.5F;
    constexpr float32 WORLD_TO_CLIP_DEPTH_SCALE = 1 / (FAR_PLANE_Z_WORLD - NEAR_PLANE_Z_WORLD);
    cameras[0].WorldToClip.Columns[2].Z = WORLD_TO_CLIP_DEPTH_SCALE;
    cameras[0].WorldToClip.Columns[3].Z = -NEAR_PLANE_Z_WORLD * WORLD_TO_CLIP_DEPTH_SCALE;
    renderer::DirectLight source;
    source.SourceId = 123;
    source.Kind = renderer::LightKind::Point;
    source.Position = {0, 0, 3};
    source.Range = 10;
    source.Intensity = 10;
    if (light == WaveSceneLight::Directional)
    {
        source.Kind = renderer::LightKind::Directional;
        source.Direction = {0, 0, -1};
        source.Intensity = 1;
        source.CoherenceWidthMeters = coherence.CoherenceWidthWorld;
    }
    renderer::SceneShaderInputs inputs;
    inputs.Lights = {&source, 1};
    const uint32 materialIndex = 0;
    const uint32 screenMaterialIndex = 1;
    StaticArray<renderer::SceneShaderMaterial, TABLE_COUNT> materials;
    if (materialOrNull != nullptr)
    {
        materials[0] = *materialOrNull;
        inputs.Materials = {materials.GetData(), 1};
        items[0].MaterialOverrides = {&materialIndex, 1};
    }
    if (screenMaterialOrNull != nullptr)
    {
        materials[1] = *screenMaterialOrNull;
        inputs.Materials = {materials.GetData(), TABLE_COUNT};
        items[1].MaterialOverrides = {&screenMaterialIndex, 1};
    }
    const usize itemCount = screen == 0 ? 1 : TABLE_COUNT;
    RunSceneWaveCapture(device,
                        {meshes.GetData(), itemCount},
                        {items.GetData(), itemCount},
                        {cameras.GetData(), CAMERA_COUNT},
                        inputs,
                        pass,
                        coherence.Samples,
                        outPixels,
                        width,
                        height);
}
/// Capture the scene wave graph once per exported pass with an optional receiver material.
/// @param materialOrNull The receiver's material, or null for the neutral default.
/// @param outGeometricOrNull When non-null, captures only GEOMETRIC_PASS and receives its pixel means.
void RunSceneWaveGraph(uint32 screen,
                       const renderer::SceneShaderMaterial* materialOrNull,
                       ExportedPixels* outGeometricOrNull = nullptr,
                       WaveConnection connection = WaveConnection::AngularSpectrum,
                       WaveSceneLight light = WaveSceneLight::Point)
{
    WaveDevice device;
    CreateWaveDevice(device, connection);
    // Primary pass index zero only writes shared hits. The following passes export wave, geometric and aperture.
    for (uint32 pass = 1; pass < device.Plan.Passes.GetSize(); ++pass)
    {
        if (outGeometricOrNull != nullptr && pass != GEOMETRIC_PASS)
        {
            continue;
        }
        Array<math::Vector3> pixels;
        CaptureSceneWavePass(device, screen, materialOrNull, pass, pixels, EXTENT, EXTENT, light);
        for (usize index = 0; index < pixels.GetSize(); ++index)
        {
            if (outGeometricOrNull != nullptr)
            {
                (*outGeometricOrNull)[index] = pixels[index];
            }
            const float32 value = SumChannels(pixels[index]);
            CAPTURE(pass, screen, index);
            REQUIRE(math::IsFinite(value) == true);
            if (screen == 1)
            {
                CHECK(value == 0);
            }
            else if (screen == 0 || pass != 2)
            {
                CHECK(value > 0);
            }
            else if (index % EXTENT < EXTENT / 2)
            {
                CHECK(value == 0);
            }
            else
            {
                CHECK(value > 0);
            }
        }
    }
}
void CheckSceneWaveGraph(uint32 screen, MaterialModel model = MaterialModel::MetallicRoughness)
{
    renderer::SceneShaderMaterial material;
    material.BaseColor = {0.8F, 0.7F, 0.6F};
    material.Scattering.Model = model;
    if (model == MaterialModel::Program)
    {
        material.Roughness = 0.35F;
        material.Metallic = 0.6F;
        material.Program = ludus::renderer_tests::MakeParityProgram();
    }
    else if (model == MaterialModel::ProjectBrdf)
    {
        material.Roughness = 0.35F;
        material.Scattering.Eta = {{0.25F, 0.5F, 0.25F}};
        material.Scattering.K = {{0, 4, 12}};
        material.Scattering.CoatingThickness = 0;
    }
    else
    {
        material.Metallic = 0.25F;
        material.Scattering.AlphaU = 0.2F;
        material.Scattering.AlphaV = material.Scattering.AlphaU;
        material.Scattering.K = {{3, 4, 5}};
    }
    RunSceneWaveGraph(screen, model == MaterialModel::MetallicRoughness ? nullptr : &material);
}
} // namespace

TEST_CASE("Scene wave graph lights an unobstructed beam from the current World", "[renderer][gpu][wave-tracing][graph]")
{
    CheckSceneWaveGraph(0);
}

TEST_CASE("Scene wave graph renders a diffuse conductor Mix through the transport interface",
          "[renderer][gpu][wave-tracing][graph][mix]")
{
    CheckSceneWaveGraph(0, MaterialModel::DiffuseConductorMix);
}

TEST_CASE("Scene wave graph renders a project BRDF without a fixed-dimension declaration",
          "[renderer][gpu][wave-tracing][graph][project-brdf]")
{
    CheckSceneWaveGraph(0, MaterialModel::ProjectBrdf);
}

TEST_CASE("Scene wave graph renders a closure program through the transport interface",
          "[renderer][gpu][wave-tracing][graph][program]")
{
    CheckSceneWaveGraph(0, MaterialModel::Program);
}

TEST_CASE("Scene wave graph mixes two distinct lobes by a grain mask without a graph edit",
          "[renderer][gpu][wave-tracing][graph][program]")
{
    namespace fixtures = ludus::renderer_tests;
    // The lone receiver is lit by one point light and its continuations escape, so each geometric-optics pixel is the
    // BSDF at one pair of directions times fixed factors: here the gold's mirror peak, at normal incidence. The CPU
    // oracle and the CPU/GPU parity case cover off-specular directions. The wave export propagates a field instead,
    // so the exact comparison uses the geometric export.
    renderer::SceneShaderMaterial grain;
    grain.Scattering.Model = MaterialModel::Program;
    grain.Roughness = fixtures::GRAIN_MIX_ROUGHNESS;
    grain.Program = fixtures::MakeGrainMixProgram();
    renderer::SceneShaderMaterial diffuse;
    diffuse.BaseColor = {1, 1, 1};
    diffuse.Scattering.Model = MaterialModel::Diffuse;
    renderer::SceneShaderMaterial conductor;
    conductor.Scattering.Model = MaterialModel::Conductor;
    conductor.Scattering.AlphaU = fixtures::GRAIN_MIX_ROUGHNESS * fixtures::GRAIN_MIX_ROUGHNESS;
    conductor.Scattering.AlphaV = conductor.Scattering.AlphaU;
    conductor.Scattering.Eta = fixtures::GOLD_ETA;
    conductor.Scattering.K = fixtures::GOLD_K;
    ExportedPixels matte{};
    ExportedPixels gold{};
    RunSceneWaveGraph(0, &diffuse, &matte);
    RunSceneWaveGraph(0, &conductor, &gold);
    usize distinctCount = 0;
    for (usize index = 0; index < matte.GetSize(); ++index)
    {
        distinctCount += math::Distance(matte[index], gold[index]) > 0.1F * math::Length(matte[index]) ? 1 : 0;
    }
    CHECK(distinctCount > 0);
    // The program evaluates the same lobes through the interpreter; Metal's fast math bounds the difference.
    constexpr float32 RELATIVE_TOLERANCE = 1e-3F;
    constexpr float32 INTERIOR_MASK = 0.35F;
    for (const float32 mask : {0.0F, 1.0F, INTERIOR_MASK})
    {
        CAPTURE(mask);
        grain.BaseColor = {mask, mask, mask};
        ExportedPixels mixed{};
        RunSceneWaveGraph(0, &grain, &mixed);
        for (usize index = 0; index < mixed.GetSize(); ++index)
        {
            CAPTURE(index);
            const math::Vector3 expected = matte[index] * (1 - mask) + gold[index] * mask;
            CHECK(math::Distance(mixed[index], expected) <= RELATIVE_TOLERANCE * (1 + math::Length(expected)));
        }
    }
}

TEST_CASE("Scene wave graph renders a project Oren-Nayar lobe without a graph edit",
          "[renderer][gpu][wave-tracing][graph][program][oren-nayar]")
{
    namespace fixtures = ludus::renderer_tests;
    // The orthographic camera sees a patch a fraction of a millimetre wide about the receiver's normal, under a point
    // light on that normal. At normal incidence the qualitative model's retroreflection term vanishes, so each
    // geometric-optics pixel is A times the Lambertian control's: equal at zero roughness, darker when rough.
    renderer::SceneShaderMaterial diffuse;
    diffuse.BaseColor = {0.8F, 0.7F, 0.6F};
    diffuse.Scattering.Model = MaterialModel::Diffuse;
    renderer::SceneShaderMaterial rough;
    rough.BaseColor = diffuse.BaseColor;
    rough.Scattering.Model = MaterialModel::Program;
    ExportedPixels control{};
    RunSceneWaveGraph(0, &diffuse, &control);
    constexpr float32 RELATIVE_TOLERANCE = 1e-3F;
    for (const float32 sigma : {0.0F, fixtures::OREN_NAYAR_SIGMA_RADIANS})
    {
        CAPTURE(sigma);
        rough.Program = fixtures::MakeOrenNayarProgram(sigma);
        ExportedPixels pixels{};
        RunSceneWaveGraph(0, &rough, &pixels);
        const math::Vector3 normalWorld{0, 0, 1};
        const float32 a = static_cast<float32>(
            fixtures::EvaluatePublishedOrenNayar(static_cast<float64>(sigma), normalWorld, normalWorld) * math::kPi);
        for (usize index = 0; index < pixels.GetSize(); ++index)
        {
            CAPTURE(index, pixels[index].X, control[index].X);
            const math::Vector3 expected = control[index] * a;
            CHECK(math::Distance(pixels[index], expected) <= RELATIVE_TOLERANCE * (1 + math::Length(expected)));
        }
    }
}

TEST_CASE("Scene wave graph renders a coated conductor without a graph edit",
          "[renderer][gpu][wave-tracing][graph][coating][coated-conductor]")
{
    // The general transport graph reaches the layer through the scene interface's coating-aware BSDF calls. An
    // index-matched coat of zero thickness leaves the bare conductor, so each geometric-optics pixel equals the
    // conductor control's; a coat of index 1.5 renders finite, positive metallic paint.
    renderer::SceneShaderMaterial conductor;
    conductor.Scattering.Model = MaterialModel::Conductor;
    conductor.Scattering.Eta = {{0.143F, 0.374F, 1.442F}};
    conductor.Scattering.K = {{3.983F, 2.385F, 1.603F}};
    conductor.Scattering.AlphaU = 0.3F;
    conductor.Scattering.AlphaV = conductor.Scattering.AlphaU;
    renderer::SceneShaderMaterial coated = conductor;
    coated.Scattering.Model = MaterialModel::CoatedConductor;
    coated.Scattering.AlphaU = 0.2F; // The coat; AlphaV remains the conductor's.
    coated.Scattering.CoatingEta = 1;
    coated.Scattering.CoatingThickness = 0;
    ExportedPixels control{};
    RunSceneWaveGraph(0, &conductor, &control);
    ExportedPixels matched{};
    RunSceneWaveGraph(0, &coated, &matched);
    constexpr float32 RELATIVE_TOLERANCE = 1e-3F;
    for (usize index = 0; index < matched.GetSize(); ++index)
    {
        CAPTURE(index, matched[index].X, control[index].X);
        CHECK(math::Distance(matched[index], control[index]) <=
              RELATIVE_TOLERANCE * (1 + math::Length(control[index])));
    }
    coated.Scattering.CoatingEta = 1.5F;
    coated.Scattering.CoatingThickness = 0.01F;
    RunSceneWaveGraph(0, &coated);
}

/// Compare the polarized cook `connection` with the shipped unpolarized cook through a diffuse receiver, which
/// depolarizes so that its two polarizers keep a quarter of each pixel, and a polished conductor seen at normal
/// incidence, of which the analyzer keeps less than a tenth. Polarization draws no random numbers, so each pixel of the
/// polarized cook divides by the same pixel of the unpolarized one.
void CheckPolarizedReceivers(WaveConnection connection)
{
    constexpr float64 DIFFUSE_RATIO = 0.25;
    constexpr float64 RATIO_TOLERANCE = 1e-4;
    constexpr float64 MAXIMUM_POLISHED_RATIO = 0.1;
    renderer::SceneShaderMaterial diffuse;
    diffuse.BaseColor = {0.8F, 0.7F, 0.6F};
    diffuse.Scattering.Model = MaterialModel::Diffuse;
    renderer::SceneShaderMaterial polished;
    polished.BaseColor = {0.9F, 0.9F, 0.9F};
    polished.Metallic = 1;
    polished.Roughness = 0.2F;
    polished.Scattering.Model = MaterialModel::MetallicRoughness;
    Array<math::Vector3> unpolarizedDiffuse;
    Array<math::Vector3> unpolarizedPolished;
    {
        WaveDevice device;
        CreateWaveDevice(device);
        CaptureSceneWavePass(device, 0, &diffuse, WAVE_PASS, unpolarizedDiffuse);
        CaptureSceneWavePass(device, 0, &polished, WAVE_PASS, unpolarizedPolished);
    }
    Array<math::Vector3> polarizedDiffuse;
    Array<math::Vector3> polarizedPolished;
    {
        WaveDevice device;
        CreateWaveDevice(device, connection);
        CaptureSceneWavePass(device, 0, &diffuse, WAVE_PASS, polarizedDiffuse);
        CaptureSceneWavePass(device, 0, &polished, WAVE_PASS, polarizedPolished);
    }
    REQUIRE(polarizedDiffuse.GetSize() == unpolarizedDiffuse.GetSize());
    REQUIRE(polarizedPolished.GetSize() == unpolarizedPolished.GetSize());
    float64 polishedUnpolarizedSum = 0;
    float64 polishedPolarizedSum = 0;
    for (usize index = 0; index < unpolarizedDiffuse.GetSize(); ++index)
    {
        const float64 unpolarized = static_cast<float64>(SumChannels(unpolarizedDiffuse[index]));
        const float64 polarized = static_cast<float64>(SumChannels(polarizedDiffuse[index]));
        CAPTURE(index, unpolarized, polarized);
        REQUIRE(unpolarized > 0);
        CHECK(math::Abs(polarized - DIFFUSE_RATIO * unpolarized) <= RATIO_TOLERANCE * unpolarized);
        polishedUnpolarizedSum += static_cast<float64>(SumChannels(unpolarizedPolished[index]));
        polishedPolarizedSum += static_cast<float64>(SumChannels(polarizedPolished[index]));
    }
    CAPTURE(polishedUnpolarizedSum, polishedPolarizedSum);
    REQUIRE(polishedUnpolarizedSum > 0);
    CHECK(polishedPolarizedSum < MAXIMUM_POLISHED_RATIO * polishedUnpolarizedSum);
}

TEST_CASE("Scene wave graph measures crossed polarizers through diffuse and polished receivers",
          "[renderer][gpu][wave-tracing][graph][wave-polarization]")
{
    // polarimetric-wave-tracing.md, "Polarimetric wave tracing". The lamp above the receiver shines through a polarizer
    // along world x and the camera looks down through an analyzer at 90 degrees. Polarization draws no random numbers,
    // so each pixel of the crossed cook divides by the same pixel of the shipped unpolarized cook. A diffuse receiver
    // depolarizes: each polarizer halves the light, a quarter in all. A polished conductor seen at normal incidence
    // keeps the lamp's polarization, so the crossed analyzer extinguishes most of its reflection.
    CheckPolarizedReceivers(WaveConnection::CrossedPolarizers);
}

TEST_CASE("Scene wave graph flips circular handedness at a polished receiver",
          "[renderer][gpu][wave-tracing][graph][wave-polarization]")
{
    // polarimetric-wave-tracing.md, "Circular and elliptical polarization" (issue #2957). The lamp above the receiver
    // shines right-circular light and the camera looks down through a right-circular analyzer (a quarter-wave retarder
    // and a linear polarizer). A diffuse receiver depolarizes: each polarizer halves the light, a quarter in all. A
    // polished conductor seen at normal incidence reflects right-circular light as left-circular, which the
    // right-circular analyzer extinguishes.
    CheckPolarizedReceivers(WaveConnection::CircularPolarizers);
}

TEST_CASE("Scene wave graph turns polarized light through a birefringent plate between crossed polarizers",
          "[renderer][gpu][wave-tracing][graph][wave-polarization][birefringent-plate]")
{
    // polarimetric-wave-tracing.md, "Birefringent plate". The crossed-polarizer scene with a 1 mm quartz plate at 45
    // degrees in front of the analyzer. Light that a diffuse receiver depolarized stays unpolarized through the plate:
    // still a quarter of the shipped cook at every pixel. The polished conductor's reflection keeps the lamp's
    // polarization, which the plate retards by delta = 2 pi Gamma / lambda with Gamma about 9 um: the crossed analyzer
    // passes sin^2(delta / 2) of it, which averages to one half over the sampled wavelengths, so the plate lets
    // through several times what crossed polarizers alone keep.
    constexpr float64 DIFFUSE_RATIO = 0.25;
    constexpr float64 RATIO_TOLERANCE = 1e-4;
    constexpr float64 MINIMUM_POLISHED_GAIN = 2;
    renderer::SceneShaderMaterial diffuse;
    diffuse.BaseColor = {0.8F, 0.7F, 0.6F};
    diffuse.Scattering.Model = MaterialModel::Diffuse;
    renderer::SceneShaderMaterial polished;
    polished.BaseColor = {0.9F, 0.9F, 0.9F};
    polished.Metallic = 1;
    polished.Roughness = 0.2F;
    polished.Scattering.Model = MaterialModel::MetallicRoughness;
    Array<math::Vector3> unpolarizedDiffuse;
    {
        WaveDevice device;
        CreateWaveDevice(device);
        CaptureSceneWavePass(device, 0, &diffuse, WAVE_PASS, unpolarizedDiffuse);
    }
    Array<math::Vector3> crossedPolished;
    {
        WaveDevice device;
        CreateWaveDevice(device, WaveConnection::CrossedPolarizers);
        CaptureSceneWavePass(device, 0, &polished, WAVE_PASS, crossedPolished);
    }
    Array<math::Vector3> plateDiffuse;
    Array<math::Vector3> platePolished;
    {
        WaveDevice device;
        CreateWaveDevice(device, WaveConnection::BirefringentPlate);
        CaptureSceneWavePass(device, 0, &diffuse, WAVE_PASS, plateDiffuse);
        CaptureSceneWavePass(device, 0, &polished, WAVE_PASS, platePolished);
    }
    REQUIRE(plateDiffuse.GetSize() == unpolarizedDiffuse.GetSize());
    REQUIRE(platePolished.GetSize() == crossedPolished.GetSize());
    float64 crossedPolishedSum = 0;
    float64 platePolishedSum = 0;
    for (usize index = 0; index < unpolarizedDiffuse.GetSize(); ++index)
    {
        const float64 unpolarized = static_cast<float64>(SumChannels(unpolarizedDiffuse[index]));
        const float64 plate = static_cast<float64>(SumChannels(plateDiffuse[index]));
        CAPTURE(index, unpolarized, plate);
        REQUIRE(unpolarized > 0);
        CHECK(math::Abs(plate - DIFFUSE_RATIO * unpolarized) <= RATIO_TOLERANCE * unpolarized);
        crossedPolishedSum += static_cast<float64>(SumChannels(crossedPolished[index]));
        platePolishedSum += static_cast<float64>(SumChannels(platePolished[index]));
    }
    CAPTURE(crossedPolishedSum, platePolishedSum);
    REQUIRE(crossedPolishedSum > 0);
    CHECK(platePolishedSum > MINIMUM_POLISHED_GAIN * crossedPolishedSum);
}

TEST_CASE("Scene wave graph blocks an opaque screen from the current World", "[renderer][gpu][wave-tracing][graph]")
{
    CheckSceneWaveGraph(1);
}

TEST_CASE("Scene wave graph diffracts beyond a half screen from the current World",
          "[renderer][gpu][wave-tracing][graph]")
{
    CheckSceneWaveGraph(2);
}

TEST_CASE("The two Wave Tracing viewport configurations render the same half-screen scene",
          "[renderer][gpu][wave-tracing][graph][wave-ray-tracing]")
{
    const WaveConnection connection =
        GENERATE(WaveConnection::GeometricRgbComparison, WaveConnection::SingleWavelengthComparison);
    WaveDevice device;
    CreateWaveDevice(device, connection);
    constexpr uint32 HALF_SCREEN = 2;
    constexpr uint32 COMPARISON_PASS = 1;
    Array<math::Vector3> pixels;
    CaptureSceneWavePass(device, HALF_SCREEN, nullptr, COMPARISON_PASS, pixels, EXTENT, EXTENT);
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        const math::Vector3 value = pixels[index];
        CAPTURE(connection, index, value.X, value.Y, value.Z);
        CHECK(math::IsFinite(value) == true);
        const bool isInGeometricShadow = index % EXTENT < EXTENT / 2;
        if (connection == WaveConnection::GeometricRgbComparison && isInGeometricShadow == true)
        {
            CHECK(SumChannels(value) == 0);
        }
        else
        {
            CHECK(SumChannels(value) > 0);
        }
    }
}

namespace
{
/// Run the open beam, the full screen and the half screen through a template cooked with an edge connection, then
/// check the half screen's shadow-boundary powers.
void CheckEdgeConnectionGraph(WaveConnection connection, WaveSceneLight light = WaveSceneLight::Point)
{
    for (uint32 screen = 0; screen <= 2; ++screen)
    {
        CAPTURE(screen);
        RunSceneWaveGraph(screen, nullptr, nullptr, connection, light);
    }
    // The half screen's straight edge at x = 0 lies midway between the light at z = 3 and the receiver at z = 1.
    // Every receiver pixel is within 0.14 Fresnel units of the shadow boundary, where Fresnel knife-edge diffraction
    // gives between 0.19 and 0.25 of the unobstructed power on the shadowed side and 0.25 to 0.32 on the lit side.
    // A directional light's plane wave sees the edge 1 m above the receiver: within 0.23 Fresnel units at 780 nm,
    // where the bounds below still hold.
    constexpr uint32 TRANSMISSION_PASS = 3;
    constexpr float32 BOUNDARY_POWER = 0.25F;
    constexpr float32 SHADOW_MINIMUM_POWER = 0.15F;
    constexpr float32 LIT_MAXIMUM_POWER = 0.4F;
    WaveDevice device;
    CreateWaveDevice(device, connection);
    Array<math::Vector3> pixels;
    CaptureSceneWavePass(device, 2, nullptr, TRANSMISSION_PASS, pixels, EXTENT, EXTENT, light);
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        CAPTURE(index, pixels[index].X);
        if (index % EXTENT < EXTENT / 2)
        {
            CHECK(pixels[index].X >= SHADOW_MINIMUM_POWER);
            CHECK(pixels[index].X <= BOUNDARY_POWER);
        }
        else
        {
            CHECK(pixels[index].X >= BOUNDARY_POWER);
            CHECK(pixels[index].X <= LIT_MAXIMUM_POWER);
        }
    }
}
} // namespace

TEST_CASE("Scene wave graph with UTD edge diffraction lights, blocks and diffracts from the current World",
          "[renderer][gpu][wave-tracing][wave-utd][graph]")
{
    CheckEdgeConnectionGraph(WaveConnection::UtdEdgeDiffraction);
}

TEST_CASE("Scene wave graph with conducting UTD edges keeps absorbing screens and adds reflection power at conductors",
          "[renderer][gpu][wave-tracing][wave-utd][wave-conducting][graph]")
{
    // polarimetric-wave-tracing.md, "Conducting edges". The half screen of CheckEdgeConnectionGraph, cooked with
    // WT_EDGE_BOUNDARY 1. A screen with the default material keeps the absorbing UTD cook's transmission bit for bit.
    // A conductor screen's edge adds its reflection terms: unpolarized light transmits |F|^2 + |R|^2, never less than
    // the absorbing |F|^2. Every receiver lies within 0.14 Fresnel units of the shadow boundary, where Kouyoumjian and
    // Pathak's soft and hard fields agree: |R| / |F| is of order sqrt(wavelength / distance), about 1e-3 here, so the
    // added power stays below RELATIVE_REFLECTION_POWER of the transmission.
    constexpr uint32 HALF_SCREEN = 2;
    constexpr uint32 TRANSMISSION_PASS = 3;
    constexpr float32 POWER_TOLERANCE = 1e-6F;
    constexpr float32 RELATIVE_REFLECTION_POWER = 1e-5F;
    renderer::SceneShaderMaterial conductor;
    conductor.BaseColor = {0.9F, 0.9F, 0.9F};
    conductor.Scattering.Model = MaterialModel::Conductor;
    Array<math::Vector3> absorbing;
    {
        WaveDevice device;
        CreateWaveDevice(device, WaveConnection::UtdEdgeDiffraction);
        CaptureSceneWavePass(device, HALF_SCREEN, nullptr, TRANSMISSION_PASS, absorbing);
    }
    Array<math::Vector3> neutral;
    Array<math::Vector3> conducting;
    {
        WaveDevice device;
        CreateWaveDevice(device, WaveConnection::UtdConducting);
        CaptureSceneWavePass(device, HALF_SCREEN, nullptr, TRANSMISSION_PASS, neutral);
        CaptureSceneWavePass(device,
                             HALF_SCREEN,
                             nullptr,
                             TRANSMISSION_PASS,
                             conducting,
                             EXTENT,
                             EXTENT,
                             WaveSceneLight::Point,
                             {},
                             &conductor);
    }
    REQUIRE(neutral.GetSize() == absorbing.GetSize());
    REQUIRE(conducting.GetSize() == absorbing.GetSize());
    for (usize index = 0; index < absorbing.GetSize(); ++index)
    {
        CAPTURE(index, absorbing[index].X, neutral[index].X, conducting[index].X);
        CHECK(neutral[index].X == absorbing[index].X);
        CHECK(math::IsFinite(conducting[index]) == true);
        CHECK(conducting[index].X >= absorbing[index].X - POWER_TOLERANCE);
        CHECK(conducting[index].X <= absorbing[index].X * (1 + RELATIVE_REFLECTION_POWER) + POWER_TOLERANCE);
    }
}

TEST_CASE("Scene wave graph with Fraunhofer edge diffraction lights, blocks and diffracts from the current World",
          "[renderer][gpu][wave-tracing][wave-fraunhofer][graph]")
{
    CheckEdgeConnectionGraph(WaveConnection::FraunhoferEdgeDiffraction);
}

TEST_CASE("Scene wave graph with multiple-edge UTD lights, blocks and diffracts from the current World",
          "[renderer][gpu][wave-tracing][wave-utd-multiple][graph]")
{
    // One screen holds one edge, so the chained operator meets the single-edge bounds.
    CheckEdgeConnectionGraph(WaveConnection::UtdMultipleEdgeDiffraction);
}

namespace
{
/// Capture the transmission pass of the receiver behind two half screens, at z = 2.6 and z = 1.8 between the point
/// light at z = 3 and the receiver at z = 1, outside the capture camera's depth range of z 1 to 1.5. Both cover
/// x <= edgeWorld, so for receivers near x = 0 the straight ray and each single-diffraction path are blocked.
void CaptureDoubleScreenTransmission(const WaveDevice& device,
                                     float32 edgeWorld,
                                     Array<math::Vector3>& outPixels,
                                     renderer::RenderGraphRayFailures* outFailuresOrNull = nullptr)
{
    constexpr usize DOUBLE_SCREEN_TABLE_COUNT = 3;
    constexpr uint32 TRANSMISSION_PASS = 3;
    const StaticArray<math::Vector3, QUAD_VERTICES> receiverWorld{{{-1, -1, 1}, {1, -1, 1}, {-1, 1, 1}, {1, 1, 1}}};
    const StaticArray<math::Vector3, QUAD_VERTICES> nearScreenWorld{
        {{-1, -1, 2.6F}, {edgeWorld, -1, 2.6F}, {-1, 1, 2.6F}, {edgeWorld, 1, 2.6F}}};
    const StaticArray<math::Vector3, QUAD_VERTICES> farScreenWorld{
        {{-1, -1, 1.8F}, {edgeWorld, -1, 1.8F}, {-1, 1, 1.8F}, {edgeWorld, 1, 1.8F}}};
    const StaticArray<uint32, QUAD_INDICES> indices{{0, 1, 2, 1, 3, 2}};
    StaticArray<renderer::RenderGraphMesh, DOUBLE_SCREEN_TABLE_COUNT> meshes;
    meshes[0].Geometry = {receiverWorld.GetData(), receiverWorld.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[1].Geometry = {nearScreenWorld.GetData(), nearScreenWorld.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[2].Geometry = {farScreenWorld.GetData(), farScreenWorld.GetSize(), indices.GetData(), indices.GetSize()};
    StaticArray<renderer::RenderGraphItem, DOUBLE_SCREEN_TABLE_COUNT> items;
    for (uint32 index = 0; index < DOUBLE_SCREEN_TABLE_COUNT; ++index)
    {
        items[index].SourceId = index + 1;
        items[index].MeshIndex = index;
        items[index].Material.Color = {1, 1, 1, 1};
    }
    StaticArray<renderer::ViewDescription, CAMERA_COUNT> cameras;
    cameras[0].OrthographicCamera = true;
    cameras[0].WorldToClip.Columns[0].X = 10000;
    cameras[0].WorldToClip.Columns[1].Y = 10000;
    cameras[0].WorldToClip.Columns[2].Z = -2;
    cameras[0].WorldToClip.Columns[3].Z = 3;
    renderer::DirectLight source;
    source.SourceId = 123;
    source.Kind = renderer::LightKind::Point;
    source.Position = {0, 0, 3};
    source.Range = 10;
    source.Intensity = 10;
    renderer::SceneShaderInputs inputs;
    inputs.Lights = {&source, 1};
    RunSceneWaveCapture(device,
                        {meshes.GetData(), meshes.GetSize()},
                        {items.GetData(), items.GetSize()},
                        {cameras.GetData(), CAMERA_COUNT},
                        inputs,
                        TRANSMISSION_PASS,
                        1,
                        outPixels,
                        EXTENT,
                        EXTENT,
                        outFailuresOrNull);
}
} // namespace

TEST_CASE("Scene wave graph with multiple-edge UTD lights the double shadow behind two screens",
          "[renderer][gpu][wave-tracing][wave-utd-multiple][graph]")
{
    // The edges lie 0.5 mm past the axis, inside the connection's envelope (about 1.3 mm at the light). The single-edge
    // template leaves the receiver exactly dark; the chained one transmits the double-diffraction power. The paraxial
    // double Fresnel integral (wave_knife_edge_reference.h) gives 6.8e-4 to 3.6e-3 of the unobstructed power over the
    // receiver's 0.2 mm span and 380-780 nm; each pixel takes one wavelength. wave_multiple_diffraction_tests.cpp holds
    // the operator itself against that integral.
    constexpr float32 EDGE_WORLD = 0.0005F;
    constexpr float32 MINIMUM_POWER = 0.0005F;
    constexpr float32 MAXIMUM_POWER = 0.005F;
    WaveDevice single;
    CreateWaveDevice(single, WaveConnection::UtdEdgeDiffraction);
    Array<math::Vector3> dark;
    CaptureDoubleScreenTransmission(single, EDGE_WORLD, dark);
    WaveDevice multiple;
    CreateWaveDevice(multiple, WaveConnection::UtdMultipleEdgeDiffraction);
    Array<math::Vector3> lit;
    CaptureDoubleScreenTransmission(multiple, EDGE_WORLD, lit);
    float32 largest = 0;
    for (usize index = 0; index < lit.GetSize(); ++index)
    {
        CAPTURE(index, dark[index].X, lit[index].X);
        CHECK(dark[index].X == 0);
        CHECK(lit[index].X >= MINIMUM_POWER);
        CHECK(lit[index].X <= MAXIMUM_POWER);
        largest = math::Max(largest, lit[index].X);
    }
    UNSCOPED_INFO("largest double-shadow transmission " << largest);
}

TEST_CASE("Scene wave graph with bidirectional multiple-edge UTD lights the double shadow as the camera-subpath cook",
          "[renderer][gpu][wave-tracing][wave-utd-multiple][wave-bidirectional][graph]")
{
    // With one ray kernel per program (scene_interface.kernel_linking PerProgram) the combination fits the 2 MiB
    // package limit, so the template compiles the chained operator with WT_BIDIRECTIONAL 1. Its transmission export
    // traces no light vertices and matches the camera-subpath cook.
    constexpr float32 EDGE_WORLD = 0.0005F;
    constexpr float32 PARITY_TOLERANCE = 1e-6F;
    WaveDevice camera;
    CreateWaveDevice(camera, WaveConnection::UtdMultipleEdgeDiffraction);
    Array<math::Vector3> expected;
    CaptureDoubleScreenTransmission(camera, EDGE_WORLD, expected);
    WaveDevice bidirectional;
    CreateWaveDevice(bidirectional, WaveConnection::BidirectionalUtdMultipleEdgeDiffraction);
    Array<math::Vector3> actual;
    renderer::RenderGraphRayFailures failures;
    CaptureDoubleScreenTransmission(bidirectional, EDGE_WORLD, actual, &failures);
    CHECK(failures.TotalPixels == 0);
    REQUIRE(actual.GetSize() == expected.GetSize());
    for (usize index = 0; index < actual.GetSize(); ++index)
    {
        CAPTURE(index, expected[index].X, actual[index].X);
        CHECK(expected[index].X > 0);
        CHECK(math::Abs(actual[index].X - expected[index].X) <= PARITY_TOLERANCE);
    }
}

TEST_CASE("Scene wave graph lights, blocks and diffracts a directional light from the current World",
          "[renderer][gpu][wave-tracing][wave-distant][graph]")
{
    // Directional lights connect from their virtual source plane beyond the scene; the classical export still
    // shadow-tests them. The lattice's coverage samples quantize the edge to half a lattice cell, about 1e-4 m at
    // 550 nm, wider than this receiver's whole pixel span, so only the edge operators are held to knife-edge powers.
    for (uint32 screen = 0; screen <= 2; ++screen)
    {
        CAPTURE(screen);
        RunSceneWaveGraph(screen, nullptr, nullptr, WaveConnection::AngularSpectrum, WaveSceneLight::Directional);
    }
}

// Each operator prepares its own graph, so each is its own case with its own CTest deadline.
TEST_CASE("Scene wave graph with UTD edge diffraction diffracts a directional light's plane wave past a half screen",
          "[renderer][gpu][wave-tracing][wave-distant][graph]")
{
    CheckEdgeConnectionGraph(WaveConnection::UtdEdgeDiffraction, WaveSceneLight::Directional);
}

TEST_CASE("Scene wave graph with Fraunhofer edge diffraction diffracts a directional light's plane wave past a half "
          "screen",
          "[renderer][gpu][wave-tracing][wave-distant][graph]")
{
    CheckEdgeConnectionGraph(WaveConnection::FraunhoferEdgeDiffraction, WaveSceneLight::Directional);
}

namespace
{
/// Knife-edge power |F(v)|^2 (wave_fresnel_reference.h) tabulated over Fresnel numbers in [-KNIFE_TABLE_LIMIT,
/// KNIFE_TABLE_LIMIT]: one tail integral at the table's end, then composite Simpson steps towards smaller v. Beyond the
/// table the screen passes the whole power (v below) or none (v above).
struct KnifeEdgeTable final
{
    static constexpr float64 KNIFE_TABLE_LIMIT = 12;
    static constexpr usize KNIFE_TABLE_INTERVALS = 24000;
    Array<float64> Powers;
    KnifeEdgeTable()
    {
        REQUIRE(Powers.TryResize(KNIFE_TABLE_INTERVALS + 1) == true);
        const float64 step = 2 * KNIFE_TABLE_LIMIT / static_cast<float64>(KNIFE_TABLE_INTERVALS);
        renderer::WaveField field = wave_test::EvaluateFresnelEdge(KNIFE_TABLE_LIMIT);
        Powers[KNIFE_TABLE_INTERVALS] = field.Real * field.Real + field.Imaginary * field.Imaginary;
        // (1 + i)/2 times the integral of exp(-i pi t^2 / 2) over one step, by Simpson's rule on its midpoint.
        const auto integrand = [](float64 t) {
            const float64 phase = -math::kPi * t * t * 0.5;
            return renderer::WaveField{math::Cos(phase), math::Sin(phase)};
        };
        for (usize index = KNIFE_TABLE_INTERVALS; index > 0; --index)
        {
            const float64 high = -KNIFE_TABLE_LIMIT + static_cast<float64>(index) * step;
            const float64 low = high - step;
            const renderer::WaveField a = integrand(low);
            const renderer::WaveField b = integrand((low + high) * 0.5);
            const renderer::WaveField c = integrand(high);
            const float64 real = (a.Real + 4 * b.Real + c.Real) * step / 6;
            const float64 imaginary = (a.Imaginary + 4 * b.Imaginary + c.Imaginary) * step / 6;
            field.Real += 0.5 * (real - imaginary);
            field.Imaginary += 0.5 * (real + imaginary);
            Powers[index - 1] = field.Real * field.Real + field.Imaginary * field.Imaginary;
        }
    }
    [[nodiscard]] float64 Evaluate(float64 v) const
    {
        if (v <= -KNIFE_TABLE_LIMIT)
        {
            return 1;
        }
        if (v >= KNIFE_TABLE_LIMIT)
        {
            return 0;
        }
        const float64 position =
            (v + KNIFE_TABLE_LIMIT) / (2 * KNIFE_TABLE_LIMIT) * static_cast<float64>(KNIFE_TABLE_INTERVALS);
        const usize index = math::Min(static_cast<usize>(position), KNIFE_TABLE_INTERVALS - 1);
        const float64 fraction = position - static_cast<float64>(index);
        return Powers[index] * (1 - fraction) + Powers[index + 1] * fraction;
    }
};
} // namespace

TEST_CASE("Scene wave graph blurs a directional light's knife-edge fringes by its declared coherence width",
          "[renderer][gpu][wave-tracing][wave-distant][wave-utd][graph]")
{
    // A sun-like coherence width of 60 um (wave-optics-rendering.md, "Distant and environment emission"): the light's
    // plane waves spread by 550 nm / (2 pi * 60 um) = 1.46 mrad, so the knife-edge pattern 1 m below the half screen
    // is averaged over 1.46 mm, about 2.8 Fresnel units at 550 nm, and the shadow boundary's power rises from about a
    // quarter towards a half. The reference averages the Fresnel knife-edge power over the normal tilts (Simpson) and
    // over the template's wavelength distribution (midpoint draws through SampleWavelengthNanometers).
    constexpr float32 COHERENCE_WIDTH_WORLD = 0.00006F;
    constexpr float64 REFERENCE_WAVELENGTH_WORLD = 550e-9;
    constexpr float64 EDGE_TO_RECEIVER_WORLD = 1;
    constexpr uint32 SAMPLES = 256;
    constexpr uint32 TRANSMISSION_PASS = 3;
    constexpr usize SPECTRUM_DRAWS = 64;
    constexpr usize TILT_INTERVALS = 400;
    constexpr float64 TILT_DEVIATIONS = 6;
    constexpr float64 STANDARD_ERRORS = 4;
    // UTD against Fresnel-Kirchhoff on the knife edge (1.5% of the power) and binary32 GPU arithmetic.
    constexpr float64 OPERATOR_TOLERANCE = 0.01;
    // The coherent boundary transmits at most 0.32; the blurred one well above it.
    constexpr float64 MINIMUM_RISE = 0.08;
    const KnifeEdgeTable table;
    WaveDevice device;
    CreateWaveDevice(device, WaveConnection::UtdEdgeDiffraction);
    Array<math::Vector3> partial;
    CaptureSceneWavePass(device,
                         2,
                         nullptr,
                         TRANSMISSION_PASS,
                         partial,
                         EXTENT,
                         EXTENT,
                         WaveSceneLight::Directional,
                         {
                             .CoherenceWidthWorld = COHERENCE_WIDTH_WORLD,
                             .Samples = SAMPLES,
                         });
    Array<math::Vector3> coherent;
    CaptureSceneWavePass(device, 2, nullptr, TRANSMISSION_PASS, coherent, EXTENT, EXTENT, WaveSceneLight::Directional);
    const float64 deviation =
        REFERENCE_WAVELENGTH_WORLD / (2 * math::kPi * static_cast<float64>(COHERENCE_WIDTH_WORLD));
    const float64 tiltStep = 2 * TILT_DEVIATIONS / static_cast<float64>(TILT_INTERVALS);
    // Orthographic clip x spans +-1e-4 m of the receiver.
    constexpr float64 HALF_SPAN_WORLD = 0.0001;
    float64 expectedSum = 0;
    float64 actualSum = 0;
    float64 actualSquares = 0;
    float64 coherentSum = 0;
    for (usize index = 0; index < partial.GetSize(); ++index)
    {
        const usize column = index % EXTENT;
        const float64 receiverX =
            (2 * (static_cast<float64>(column) + 0.5) / static_cast<float64>(EXTENT) - 1) * HALF_SPAN_WORLD;
        float64 expected = 0;
        for (usize draw = 0; draw < SPECTRUM_DRAWS; ++draw)
        {
            const float64 nanometers = static_cast<float64>(renderer::internal::SampleWavelengthNanometers(
                static_cast<float32>((static_cast<float64>(draw) + 0.5) / static_cast<float64>(SPECTRUM_DRAWS))));
            const float64 scale = math::Sqrt(2 / (nanometers * 1e-9 * EDGE_TO_RECEIVER_WORLD));
            for (usize tilt = 0; tilt <= TILT_INTERVALS; ++tilt)
            {
                const float64 normal = -TILT_DEVIATIONS + static_cast<float64>(tilt) * tiltStep;
                const float64 weight = tilt == 0 || tilt == TILT_INTERVALS ? 1 : (tilt % 2 == 1 ? 4 : 2);
                const float64 shiftWorld = EDGE_TO_RECEIVER_WORLD * normal * deviation;
                expected += weight * math::Exp(-normal * normal * 0.5) / math::Sqrt(2 * math::kPi) * tiltStep / 3 *
                            table.Evaluate(-(receiverX + shiftWorld) * scale) / static_cast<float64>(SPECTRUM_DRAWS);
            }
        }
        const float64 actual = static_cast<float64>(partial[index].X);
        CAPTURE(index, receiverX, expected, actual, coherent[index].X);
        REQUIRE(math::IsFinite(actual) == true);
        expectedSum += expected;
        actualSum += actual;
        actualSquares += actual * actual;
        coherentSum += static_cast<float64>(coherent[index].X);
    }
    const float64 count = static_cast<float64>(partial.GetSize());
    const float64 expectedMean = expectedSum / count;
    const float64 actualMean = actualSum / count;
    // Each pixel mean holds SAMPLES independent draws; the pixels' spread about their mean bounds its error.
    const float64 standardError = math::Sqrt(math::Max(actualSquares / count - actualMean * actualMean, 0.0) / count);
    const float64 coherentMean = coherentSum / count;
    CAPTURE(expectedMean, actualMean, standardError, coherentMean);
    UNSCOPED_INFO("partially coherent knife edge: analytic " << expectedMean << " template " << actualMean << " +- "
                                                             << standardError << " coherent " << coherentMean);
    CHECK(math::Abs(actualMean - expectedMean) <= OPERATOR_TOLERANCE + STANDARD_ERRORS * standardError);
    CHECK(actualMean - coherentMean > MINIMUM_RISE);
}

namespace
{
/// Samples per pixel of the glass relay captures: each sample either passes the pane or reflects away from the lamp.
constexpr uint32 GLASS_RELAY_SAMPLES = 8;
/// Capture the optical and geometric exports of a lamp seen through a thin glass pane, optionally with a half screen
/// between the pane and the lamp, and return their pixel means.
void CaptureGlassRelay(WaveConnection connection,
                       bool hasScreen,
                       Array<math::Vector3>& outOptical,
                       Array<math::Vector3>& outGeometric)
{
    // The camera looks down from its near plane at z = 1.5 through a pane at z = 1.25 onto a lamp at z = 1. The half
    // screen at z = 1.1 covers x <= 0, so each lit pixel sees the lamp past its edge. The lamp and screen are black, so
    // nothing reaches the camera by scattering from them.
    constexpr usize GLASS_TABLE_COUNT = 3;
    constexpr float32 PANE_DEPTH_WORLD = 1.25F;
    constexpr float32 SCREEN_DEPTH_WORLD = 1.1F;
    constexpr float32 LAMP_DEPTH_WORLD = 1;
    constexpr float32 GLASS_ETA = 1.5F;
    constexpr float32 LAMP_RADIANCE = 4;
    const StaticArray<math::Vector3, QUAD_VERTICES> paneWorld{
        {{-1, -1, PANE_DEPTH_WORLD}, {1, -1, PANE_DEPTH_WORLD}, {-1, 1, PANE_DEPTH_WORLD}, {1, 1, PANE_DEPTH_WORLD}}};
    const StaticArray<math::Vector3, QUAD_VERTICES> screenWorld{{{-1, -1, SCREEN_DEPTH_WORLD},
                                                                 {0, -1, SCREEN_DEPTH_WORLD},
                                                                 {-1, 1, SCREEN_DEPTH_WORLD},
                                                                 {0, 1, SCREEN_DEPTH_WORLD}}};
    const StaticArray<math::Vector3, QUAD_VERTICES> lampWorld{
        {{-1, -1, LAMP_DEPTH_WORLD}, {1, -1, LAMP_DEPTH_WORLD}, {-1, 1, LAMP_DEPTH_WORLD}, {1, 1, LAMP_DEPTH_WORLD}}};
    const StaticArray<uint32, QUAD_INDICES> indices{{0, 1, 2, 1, 3, 2}};
    StaticArray<renderer::RenderGraphMesh, GLASS_TABLE_COUNT> meshes;
    meshes[0].Geometry = {paneWorld.GetData(), paneWorld.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[1].Geometry = {lampWorld.GetData(), lampWorld.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[2].Geometry = {screenWorld.GetData(), screenWorld.GetSize(), indices.GetData(), indices.GetSize()};
    StaticArray<renderer::SceneShaderMaterial, GLASS_TABLE_COUNT> materials;
    materials[0].Scattering.Model = MaterialModel::ThinDielectric;
    materials[0].Scattering.Eta = {{GLASS_ETA, GLASS_ETA, GLASS_ETA}};
    materials[0].Scattering.AlphaU = ludus::content::scene_format::MIN_MATERIAL_ALPHA;
    materials[0].Scattering.AlphaV = ludus::content::scene_format::MIN_MATERIAL_ALPHA;
    materials[1].BaseColor = {0, 0, 0};
    materials[1].Scattering.Model = MaterialModel::Diffuse;
    materials[1].Emission = {LAMP_RADIANCE, LAMP_RADIANCE, LAMP_RADIANCE};
    materials[2].BaseColor = {0, 0, 0};
    materials[2].Scattering.Model = MaterialModel::Diffuse;
    const StaticArray<uint32, GLASS_TABLE_COUNT> materialIndices{{0, 1, 2}};
    StaticArray<renderer::RenderGraphItem, GLASS_TABLE_COUNT> items;
    for (usize item = 0; item < GLASS_TABLE_COUNT; ++item)
    {
        items[item].SourceId = static_cast<uint32>(item + 1);
        items[item].MeshIndex = static_cast<uint32>(item);
        items[item].Material.Color = {1, 1, 1, 1};
        items[item].MaterialOverrides = {&materialIndices[item], 1};
    }
    StaticArray<renderer::ViewDescription, CAMERA_COUNT> cameras;
    cameras[0].OrthographicCamera = true;
    cameras[0].WorldToClip.Columns[0].X = 10000;
    cameras[0].WorldToClip.Columns[1].Y = 10000;
    cameras[0].WorldToClip.Columns[2].Z = -2;
    cameras[0].WorldToClip.Columns[3].Z = 3;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    WaveDevice device;
    CreateWaveDevice(device, connection);
    const usize itemCount = hasScreen == true ? GLASS_TABLE_COUNT : GLASS_TABLE_COUNT - 1;
    RunSceneWaveCapture(device,
                        {meshes.GetData(), itemCount},
                        {items.GetData(), itemCount},
                        {cameras.GetData(), CAMERA_COUNT},
                        inputs,
                        WAVE_PASS,
                        GLASS_RELAY_SAMPLES,
                        outOptical,
                        EXTENT,
                        EXTENT);
    RunSceneWaveCapture(device,
                        {meshes.GetData(), itemCount},
                        {items.GetData(), itemCount},
                        {cameras.GetData(), CAMERA_COUNT},
                        inputs,
                        GEOMETRIC_PASS,
                        GLASS_RELAY_SAMPLES,
                        outGeometric,
                        EXTENT,
                        EXTENT);
}
/// The lamp behind the pane, which the template omitted before glass relays, and its diffraction past a half screen.
void CheckGlassRelayGraph(WaveConnection connection)
{
    // The thin pane transmits 1 - 0.0769 of each sample at normal incidence (two interfaces of index 1.5 and their
    // internal reflections), so the geometric export's mean over all pixels' samples lies between 0.6 and 1 of the
    // lamp's white radiance in each channel. Each sample reads one wavelength, so single pixels are noisier than that.
    constexpr float32 LAMP_RADIANCE = 4;
    constexpr float32 MINIMUM_TRANSMITTED_FRACTION = 0.6F;
    // Unobstructed, the relayed field equals the free beam's at every wavelength, so the exports, which sample the
    // same wavelengths, agree to float32 rounding.
    constexpr float32 OPEN_RATIO_TOLERANCE = 0.01F;
    Array<math::Vector3> optical;
    Array<math::Vector3> geometric;
    CaptureGlassRelay(connection, false, optical, geometric);
    math::Vector3 geometricMean{};
    for (usize index = 0; index < optical.GetSize(); ++index)
    {
        CAPTURE(index, SumChannels(optical[index]), SumChannels(geometric[index]));
        REQUIRE(SumChannels(geometric[index]) > 0);
        CHECK(math::Abs(SumChannels(optical[index]) - SumChannels(geometric[index])) <=
              OPEN_RATIO_TOLERANCE * SumChannels(geometric[index]));
        geometricMean = geometricMean + geometric[index] / static_cast<float32>(geometric.GetSize());
    }
    CAPTURE(geometricMean.X, geometricMean.Y, geometricMean.Z);
    for (const float32 channel : {geometricMean.X, geometricMean.Y, geometricMean.Z})
    {
        CHECK(channel >= MINIMUM_TRANSMITTED_FRACTION * LAMP_RADIANCE);
        CHECK(channel <= LAMP_RADIANCE);
    }
    // Past the half screen, each lit pixel lies 0 to 0.7 Fresnel units from the edge's shadow boundary (the lamp is
    // 0.1 m below the screen and the camera 0.4 m above it). Fresnel knife-edge diffraction gives 0.25 to 0.65 of the
    // unobstructed power there; classical scattering at the pane would see the whole lamp.
    constexpr float32 BOUNDARY_POWER = 0.25F;
    constexpr float32 LIT_MAXIMUM_POWER = 0.75F;
    CaptureGlassRelay(connection, true, optical, geometric);
    for (usize index = 0; index < optical.GetSize(); ++index)
    {
        CAPTURE(index, SumChannels(optical[index]), SumChannels(geometric[index]));
        REQUIRE(math::IsFinite(SumChannels(optical[index])) == true);
        if (index % EXTENT < EXTENT / 2)
        {
            // The screen hides the lamp from these pixels' camera paths.
            CHECK(SumChannels(geometric[index]) == 0);
            CHECK(SumChannels(optical[index]) == 0);
            continue;
        }
        REQUIRE(SumChannels(geometric[index]) > 0);
        // Both exports sample the same wavelengths, so the ratio of their sums averages the relayed power over them.
        const float32 ratio = SumChannels(optical[index]) / SumChannels(geometric[index]);
        CHECK(ratio >= BOUNDARY_POWER * (1 - OPEN_RATIO_TOLERANCE));
        CHECK(ratio <= LIT_MAXIMUM_POWER);
    }
}
} // namespace

TEST_CASE("Scene wave graph relays a lamp through glass and diffracts it past a screen",
          "[renderer][gpu][wave-tracing][wave-relay][graph]")
{
    CheckGlassRelayGraph(WaveConnection::AngularSpectrum);
}

TEST_CASE("Scene wave graph with UTD edge diffraction relays a lamp through glass",
          "[renderer][gpu][wave-tracing][wave-utd][wave-relay][graph]")
{
    CheckGlassRelayGraph(WaveConnection::UtdEdgeDiffraction);
}

TEST_CASE("Scene wave graph with Fraunhofer edge diffraction relays a lamp through glass",
          "[renderer][gpu][wave-tracing][wave-fraunhofer][wave-relay][graph]")
{
    CheckGlassRelayGraph(WaveConnection::FraunhoferEdgeDiffraction);
}

namespace
{
/// Samples per pixel of the copper mirror captures; the mirror's one continuation always finds the lamp.
constexpr uint32 COPPER_MIRROR_SAMPLES = 8;
/// The copper mirror's lamp radiance in each channel.
constexpr float32 COPPER_MIRROR_LAMP_RADIANCE = 4;
/// Capture the optical and geometric exports of a lamp seen in a smooth copper mirror at 45 degrees, or of the same
/// lamp facing the camera in the mirror's place.
void CaptureCopperMirror(WaveConnection connection,
                         bool isMirrored,
                         Array<math::Vector3>& outOptical,
                         Array<math::Vector3>& outGeometric)
{
    // The camera looks down from its near plane at z = 1.5 onto a mirror through (0, 0, 1.25) whose normal
    // (h + z) / sqrt(2), with h = (x + y) / sqrt(2), reflects the camera's rays along h. A black lamp 0.1 m along h
    // faces the mirror, so the camera sees it only by reflection, at 45 degrees in the vertical plane through h.
    // Without the mirror, the lamp lies in its place and faces the camera.
    constexpr usize MIRROR_TABLE_COUNT = 2;
    constexpr float32 MIRROR_DEPTH_WORLD = 1.25F;
    constexpr float32 MIRROR_HALF_EXTENT_WORLD = 0.05F;
    constexpr float32 LAMP_DISTANCE_WORLD = 0.1F;
    constexpr float32 LAMP_HALF_EXTENT_WORLD = 0.05F;
    const float32 inverseRoot = 1 / math::Sqrt(2.0F);
    const math::Vector3 horizontalWorld{inverseRoot, inverseRoot, 0};
    const math::Vector3 sWorld{inverseRoot, -inverseRoot, 0};
    const math::Vector3 upWorld{0, 0, 1};
    const math::Vector3 normalWorld = (horizontalWorld + upWorld) * inverseRoot;
    const math::Vector3 mirrorCenterWorld{0, 0, MIRROR_DEPTH_WORLD};
    const math::Vector3 mirrorUpWorld = math::Cross(normalWorld, sWorld);
    const math::Vector3 lampCenterWorld = mirrorCenterWorld + horizontalWorld * LAMP_DISTANCE_WORLD;
    // Corners at (-u, -v), (u, -v), (-u, v), (u, v): indices 0, 1, 2 face along cross(u, v).
    const auto makeQuad = [](math::Vector3 centerWorld, math::Vector3 u, math::Vector3 v) {
        return StaticArray<math::Vector3, QUAD_VERTICES>{
            {centerWorld - u - v, centerWorld + u - v, centerWorld - u + v, centerWorld + u + v}};
    };
    // cross(s, n x s) = n faces the camera; cross(s, z) = -h faces the mirror.
    const StaticArray<math::Vector3, QUAD_VERTICES> mirrorWorld =
        makeQuad(mirrorCenterWorld, sWorld * MIRROR_HALF_EXTENT_WORLD, mirrorUpWorld * MIRROR_HALF_EXTENT_WORLD);
    const StaticArray<math::Vector3, QUAD_VERTICES> lampWorld =
        makeQuad(lampCenterWorld, sWorld * LAMP_HALF_EXTENT_WORLD, upWorld * LAMP_HALF_EXTENT_WORLD);
    const StaticArray<math::Vector3, QUAD_VERTICES> facingLampWorld =
        makeQuad(mirrorCenterWorld,
                 math::Vector3{LAMP_HALF_EXTENT_WORLD, 0, 0},
                 math::Vector3{0, LAMP_HALF_EXTENT_WORLD, 0});
    const StaticArray<uint32, QUAD_INDICES> indices{{0, 1, 2, 1, 3, 2}};
    StaticArray<renderer::RenderGraphMesh, MIRROR_TABLE_COUNT> meshes;
    meshes[0].Geometry = {mirrorWorld.GetData(), mirrorWorld.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[1].Geometry = {lampWorld.GetData(), lampWorld.GetSize(), indices.GetData(), indices.GetSize()};
    if (isMirrored == false)
    {
        meshes[1].Geometry = {facingLampWorld.GetData(),
                              facingLampWorld.GetSize(),
                              indices.GetData(),
                              indices.GetSize()};
    }
    StaticArray<renderer::SceneShaderMaterial, MIRROR_TABLE_COUNT> materials;
    materials[0].Scattering.Model = MaterialModel::Conductor;
    materials[0].Scattering.Eta = {{ludus::renderer_tests::COPPER_INDEX_REAL,
                                    ludus::renderer_tests::COPPER_INDEX_REAL,
                                    ludus::renderer_tests::COPPER_INDEX_REAL}};
    materials[0].Scattering.K = {{ludus::renderer_tests::COPPER_INDEX_IMAGINARY,
                                  ludus::renderer_tests::COPPER_INDEX_IMAGINARY,
                                  ludus::renderer_tests::COPPER_INDEX_IMAGINARY}};
    materials[0].Scattering.AlphaU = ludus::content::scene_format::MIN_MATERIAL_ALPHA;
    materials[0].Scattering.AlphaV = ludus::content::scene_format::MIN_MATERIAL_ALPHA;
    materials[1].BaseColor = {0, 0, 0};
    materials[1].Scattering.Model = MaterialModel::Diffuse;
    materials[1].Emission = {COPPER_MIRROR_LAMP_RADIANCE, COPPER_MIRROR_LAMP_RADIANCE, COPPER_MIRROR_LAMP_RADIANCE};
    const StaticArray<uint32, MIRROR_TABLE_COUNT> materialIndices{{0, 1}};
    // The facing lamp is the last table entry, alone.
    const usize firstItem = isMirrored == true ? 0 : MIRROR_TABLE_COUNT - 1;
    const usize itemCount = MIRROR_TABLE_COUNT - firstItem;
    StaticArray<renderer::RenderGraphItem, MIRROR_TABLE_COUNT> items;
    for (usize item = 0; item < MIRROR_TABLE_COUNT; ++item)
    {
        items[item].SourceId = static_cast<uint32>(item + 1);
        items[item].MeshIndex = static_cast<uint32>(item >= firstItem ? item - firstItem : item);
        items[item].Material.Color = {1, 1, 1, 1};
        items[item].MaterialOverrides = {&materialIndices[item], 1};
    }
    StaticArray<renderer::ViewDescription, CAMERA_COUNT> cameras;
    cameras[0].OrthographicCamera = true;
    cameras[0].WorldToClip.Columns[0].X = 10000;
    cameras[0].WorldToClip.Columns[1].Y = 10000;
    cameras[0].WorldToClip.Columns[2].Z = -2;
    cameras[0].WorldToClip.Columns[3].Z = 3;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    WaveDevice device;
    CreateWaveDevice(device, connection);
    for (const uint32 pass : {WAVE_PASS, GEOMETRIC_PASS})
    {
        RunSceneWaveCapture(device,
                            {meshes.GetData() + firstItem, itemCount},
                            {items.GetData() + firstItem, itemCount},
                            {cameras.GetData(), CAMERA_COUNT},
                            inputs,
                            pass,
                            COPPER_MIRROR_SAMPLES,
                            pass == WAVE_PASS ? outOptical : outGeometric,
                            EXTENT,
                            EXTENT);
    }
}
} // namespace

TEST_CASE("Scene wave graph relays a lamp by a smooth copper mirror with its Fresnel polarization",
          "[renderer][gpu][wave-tracing][wave-relay][wave-polarization][graph]")
{
    // Issue #2953 (polarimetric-wave-tracing.md, "Smooth conductors"). A Conductor below LUDUS_SMOOTH_INTERFACE_ALPHA
    // is a delta mirror, so the camera sees the lamp at its unpolarized Fresnel reflectance R = (|r_s|^2 + |r_p|^2) /
    // 2, which a rough lobe at alpha 1e-4 could not deliver: optical captures count no emission that a rough vertex's
    // continuation finds. With crossed polarizers, the lamp's polarizer along world x passes s-polarized light (the
    // plane of incidence is vertical), the mirror reflects |r_s|^2 of it and the analyzer along y passes half, so the
    // crossed cook measures |r_s|^2 / (4 R) of the unpolarized one in every pixel: 0.2574 at 45 degrees for copper,
    // where a depolarizing or polarization-blind mirror gives 1/4.
    constexpr float64 INCIDENT_RADIANS = math::kPi / 4;
    // The exports sample the same wavelengths and the relayed field of an unobstructed lamp is the free beam's.
    constexpr float64 OPEN_RATIO_TOLERANCE = 0.01;
    // Each pixel's ratio to the lamp seen directly: every sample reads the same wavelength in both captures, and
    // the grey reflectance applies to it unchanged.
    constexpr float64 REFLECTANCE_TOLERANCE = 1e-4;
    // Polarization draws no random numbers, so the crossed and unpolarized cooks follow the same paths.
    constexpr float64 POLARIZATION_RATIO_TOLERANCE = 1e-4;
    ludus::renderer_tests::Complex64 perpendicular;
    ludus::renderer_tests::Complex64 parallel;
    ludus::renderer_tests::ComputeReferenceFresnel(
        INCIDENT_RADIANS,
        {static_cast<float64>(ludus::renderer_tests::COPPER_INDEX_REAL),
         static_cast<float64>(ludus::renderer_tests::COPPER_INDEX_IMAGINARY)},
        perpendicular,
        parallel);
    const float64 perpendicularReflectance = ludus::renderer_tests::GetSquaredMagnitude(perpendicular);
    const float64 reflectance = (perpendicularReflectance + ludus::renderer_tests::GetSquaredMagnitude(parallel)) / 2;
    const float64 crossedRatio = perpendicularReflectance / (4 * reflectance);
    Array<math::Vector3> optical;
    Array<math::Vector3> geometric;
    CaptureCopperMirror(WaveConnection::AngularSpectrum, true, optical, geometric);
    Array<math::Vector3> directOptical;
    Array<math::Vector3> directGeometric;
    CaptureCopperMirror(WaveConnection::AngularSpectrum, false, directOptical, directGeometric);
    REQUIRE(directGeometric.GetSize() == geometric.GetSize());
    for (usize index = 0; index < optical.GetSize(); ++index)
    {
        const float64 opticalPower = static_cast<float64>(SumChannels(optical[index]));
        const float64 geometricPower = static_cast<float64>(SumChannels(geometric[index]));
        const float64 directPower = static_cast<float64>(SumChannels(directGeometric[index]));
        CAPTURE(index, opticalPower, geometricPower, directPower, reflectance);
        REQUIRE(geometricPower > 0);
        CHECK(math::Abs(opticalPower - geometricPower) <= OPEN_RATIO_TOLERANCE * geometricPower);
        CHECK(math::Abs(geometricPower - reflectance * directPower) <= REFLECTANCE_TOLERANCE * geometricPower);
    }

    Array<math::Vector3> crossed;
    Array<math::Vector3> crossedGeometric;
    CaptureCopperMirror(WaveConnection::CrossedPolarizers, true, crossed, crossedGeometric);
    REQUIRE(crossed.GetSize() == optical.GetSize());
    for (usize index = 0; index < optical.GetSize(); ++index)
    {
        const float64 unpolarized = static_cast<float64>(SumChannels(optical[index]));
        const float64 measured = static_cast<float64>(SumChannels(crossed[index]));
        CAPTURE(index, unpolarized, measured, crossedRatio);
        REQUIRE(unpolarized > 0);
        CHECK(math::Abs(measured - crossedRatio * unpolarized) <= POLARIZATION_RATIO_TOLERANCE * unpolarized);
    }
}

#if defined(LUDUS_PLATFORM_MACOS)
namespace
{
/// Capture the prism fixture (dispersive_prism_fixture.h) through one exported pass: parallel camera rays along +z
/// cross the glass and find the white strip, at `samples` jittered samples per pixel.
void CapturePrism(const WaveDevice& device,
                  const ludus::renderer_tests::PrismFixture& prism,
                  uint32 pass,
                  uint32 samples,
                  uint32 width,
                  uint32 height,
                  float32 halfWidthWorld,
                  float32 halfHeightWorld,
                  Array<math::Vector3>& outPixels)
{
    namespace fixtures = ludus::renderer_tests;
    constexpr usize PRISM_TABLE_COUNT = 3;
    constexpr float32 FACE_HALF_EXTENT_WORLD = 1;
    const auto exitDepth = [&](float32 xWorld) {
        return static_cast<float32>(fixtures::GetPrismExitDepthWorld(prism, static_cast<float64>(xWorld)));
    };
    const float32 stripLower = static_cast<float32>(prism.StripLowerWorld);
    const float32 stripUpper = static_cast<float32>(prism.StripUpperWorld);
    const float32 stripDepth = static_cast<float32>(prism.StripDepthWorld);
    // Each quad's corners are (x-, y-), (x+, y-), (x-, y+), (x+, y+). The exit face winds counterclockwise about its
    // outward normal (-sin(apex), 0, cos(apex)); the entry face and the strip wind the other way, facing the camera.
    const StaticArray<math::Vector3, QUAD_VERTICES> entryWorld{{{-FACE_HALF_EXTENT_WORLD, -FACE_HALF_EXTENT_WORLD, 0},
                                                                {FACE_HALF_EXTENT_WORLD, -FACE_HALF_EXTENT_WORLD, 0},
                                                                {-FACE_HALF_EXTENT_WORLD, FACE_HALF_EXTENT_WORLD, 0},
                                                                {FACE_HALF_EXTENT_WORLD, FACE_HALF_EXTENT_WORLD, 0}}};
    const StaticArray<math::Vector3, QUAD_VERTICES> exitWorld{
        {{-FACE_HALF_EXTENT_WORLD, -FACE_HALF_EXTENT_WORLD, exitDepth(-FACE_HALF_EXTENT_WORLD)},
         {FACE_HALF_EXTENT_WORLD, -FACE_HALF_EXTENT_WORLD, exitDepth(FACE_HALF_EXTENT_WORLD)},
         {-FACE_HALF_EXTENT_WORLD, FACE_HALF_EXTENT_WORLD, exitDepth(-FACE_HALF_EXTENT_WORLD)},
         {FACE_HALF_EXTENT_WORLD, FACE_HALF_EXTENT_WORLD, exitDepth(FACE_HALF_EXTENT_WORLD)}}};
    const StaticArray<math::Vector3, QUAD_VERTICES> stripWorld{{{stripLower, -FACE_HALF_EXTENT_WORLD, stripDepth},
                                                                {stripUpper, -FACE_HALF_EXTENT_WORLD, stripDepth},
                                                                {stripLower, FACE_HALF_EXTENT_WORLD, stripDepth},
                                                                {stripUpper, FACE_HALF_EXTENT_WORLD, stripDepth}}};
    const StaticArray<uint32, QUAD_INDICES> outwardIndices{{0, 1, 2, 1, 3, 2}};
    const StaticArray<uint32, QUAD_INDICES> facingIndices{{0, 2, 1, 1, 2, 3}};
    StaticArray<renderer::RenderGraphMesh, PRISM_TABLE_COUNT> meshes;
    meshes[0].Geometry = {entryWorld.GetData(), entryWorld.GetSize(), facingIndices.GetData(), facingIndices.GetSize()};
    meshes[1].Geometry = {exitWorld.GetData(), exitWorld.GetSize(), outwardIndices.GetData(), outwardIndices.GetSize()};
    meshes[2].Geometry = {stripWorld.GetData(), stripWorld.GetSize(), facingIndices.GetData(), facingIndices.GetSize()};
    StaticArray<renderer::SceneShaderMaterial, 2> materials;
    materials[0].Scattering =
        ludus::content::scene_format::MakeDielectricScattering(MaterialModel::Dielectric, prism.Glass);
    materials[1].BaseColor = {0, 0, 0};
    materials[1].Scattering.Model = MaterialModel::Diffuse;
    materials[1].Emission = {1, 1, 1};
    const StaticArray<uint32, PRISM_TABLE_COUNT> materialIndices{{0, 0, 1}};
    StaticArray<renderer::RenderGraphItem, PRISM_TABLE_COUNT> items;
    for (usize item = 0; item < PRISM_TABLE_COUNT; ++item)
    {
        items[item].SourceId = static_cast<uint32>(item + 1);
        items[item].MeshIndex = static_cast<uint32>(item);
        items[item].Material.Color = {1, 1, 1, 1};
        items[item].MaterialOverrides = {&materialIndices[item], 1};
    }
    // Orthographic rays along +z between the near plane z = -0.5 and the far plane z = 9.5.
    constexpr float32 DEPTH_SCALE = 0.1F;
    constexpr float32 DEPTH_OFFSET = 0.05F;
    StaticArray<renderer::ViewDescription, CAMERA_COUNT> cameras;
    cameras[0].OrthographicCamera = true;
    cameras[0].WorldToClip.Columns[0].X = 1 / halfWidthWorld;
    cameras[0].WorldToClip.Columns[1].Y = 1 / halfHeightWorld;
    cameras[0].WorldToClip.Columns[2].Z = DEPTH_SCALE;
    cameras[0].WorldToClip.Columns[3].Z = DEPTH_OFFSET;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    RunSceneWaveCapture(device,
                        {meshes.GetData(), PRISM_TABLE_COUNT},
                        {items.GetData(), PRISM_TABLE_COUNT},
                        {cameras.GetData(), CAMERA_COUNT},
                        inputs,
                        pass,
                        samples,
                        outPixels,
                        width,
                        height);
}
} // namespace

#endif

#if defined(LUDUS_PLATFORM_MACOS) || defined(LUDUS_PLATFORM_LINUX)
namespace
{
/// The light of CaptureLitCorner.
enum class CornerLight : uint8
{
    /// A small two-sided lamp above the floor.
    Lamp,
    /// A directional light shining down onto the floor and the wall; the lamp is dark.
    Directional,
    /// A constant environment; the lamp is dark.
    Environment,
    /// An environment map with one bright texel, which SampleLight importance-samples; the lamp is dark.
    EnvironmentMap,
    /// The lamp under a smooth copper ceiling, which relays it to the floor and the wall as a mirror.
    MirroredLamp,
};
/// A white wall lit by one light directly and through a white floor. Its descriptions borrow this object's arrays, so
/// it is neither copied nor moved.
struct LitCorner final
{
    // The camera looks down from its near plane at z = 1.5 onto the wall at z = 1.1, before its far plane at z = 1.
    // The floor at y = -0.3 rises from the wall to z = 2.1, and the small two-sided lamp hangs above it at y = 0.3,
    // outside the camera's view, so the wall receives the lamp directly and through the floor. The lamp is black, and
    // nothing else scatters. CornerLight::MirroredLamp adds a smooth copper ceiling at y = 0.6 above the lamp.
    static constexpr usize TABLE_COUNT = 4;
    static constexpr uint32 ENVIRONMENT_WIDTH = 16;
    static constexpr uint32 ENVIRONMENT_HEIGHT = 8;
    static constexpr float32 CEILING_HEIGHT_WORLD = 0.6F;
    static constexpr float32 WALL_DEPTH_WORLD = 1.1F;
    static constexpr float32 FLOOR_HEIGHT_WORLD = -0.3F;
    static constexpr float32 FLOOR_DEPTH_WORLD = 2.1F;
    static constexpr float32 LAMP_HEIGHT_WORLD = 0.3F;
    static constexpr float32 LAMP_DEPTH_WORLD = 1.6F;
    static constexpr float32 LAMP_HALF_EXTENT_WORLD = 0.05F;
    StaticArray<math::Vector3, QUAD_VERTICES> WallWorld{
        {{-1, -1, WALL_DEPTH_WORLD}, {1, -1, WALL_DEPTH_WORLD}, {-1, 1, WALL_DEPTH_WORLD}, {1, 1, WALL_DEPTH_WORLD}}};
    StaticArray<math::Vector3, QUAD_VERTICES> FloorWorld{{{-1, FLOOR_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                                                          {1, FLOOR_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                                                          {-1, FLOOR_HEIGHT_WORLD, FLOOR_DEPTH_WORLD},
                                                          {1, FLOOR_HEIGHT_WORLD, FLOOR_DEPTH_WORLD}}};
    StaticArray<math::Vector3, QUAD_VERTICES> LampWorld{
        {{-LAMP_HALF_EXTENT_WORLD, LAMP_HEIGHT_WORLD, LAMP_DEPTH_WORLD - LAMP_HALF_EXTENT_WORLD},
         {LAMP_HALF_EXTENT_WORLD, LAMP_HEIGHT_WORLD, LAMP_DEPTH_WORLD - LAMP_HALF_EXTENT_WORLD},
         {-LAMP_HALF_EXTENT_WORLD, LAMP_HEIGHT_WORLD, LAMP_DEPTH_WORLD + LAMP_HALF_EXTENT_WORLD},
         {LAMP_HALF_EXTENT_WORLD, LAMP_HEIGHT_WORLD, LAMP_DEPTH_WORLD + LAMP_HALF_EXTENT_WORLD}}};
    StaticArray<math::Vector3, QUAD_VERTICES> CeilingWorld{{{-1, CEILING_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                                                            {-1, CEILING_HEIGHT_WORLD, FLOOR_DEPTH_WORLD},
                                                            {1, CEILING_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                                                            {1, CEILING_HEIGHT_WORLD, FLOOR_DEPTH_WORLD}}};
    StaticArray<uint32, QUAD_INDICES> Indices{{0, 1, 2, 1, 3, 2}};
    StaticArray<uint32, TABLE_COUNT> MaterialIndices{{0, 1, 2, 3}};
    StaticArray<math::Vector3, usize{ENVIRONMENT_WIDTH} * ENVIRONMENT_HEIGHT> EnvironmentPixels{};
    StaticArray<renderer::RenderGraphMesh, TABLE_COUNT> Meshes;
    StaticArray<renderer::SceneShaderMaterial, TABLE_COUNT> Materials;
    StaticArray<renderer::RenderGraphItem, TABLE_COUNT> Items;
    StaticArray<renderer::ViewDescription, CAMERA_COUNT> Cameras;
    renderer::DirectLight Sun;
    renderer::SceneShaderInputs Inputs;
    usize ItemCount = 0; ///< Meshes, materials and items in use.

    explicit LitCorner(CornerLight light);
    LitCorner(const LitCorner&) = delete;
    LitCorner& operator=(const LitCorner&) = delete;
};
LitCorner::LitCorner(CornerLight light) : ItemCount(light == CornerLight::MirroredLamp ? TABLE_COUNT : TABLE_COUNT - 1)
{
    constexpr float32 LAMP_RADIANCE = 100;
    constexpr float32 WHITE_ALBEDO = 0.8F;
    const StaticArray<const StaticArray<math::Vector3, QUAD_VERTICES>*, TABLE_COUNT> positionsWorld{
        {&WallWorld, &FloorWorld, &LampWorld, &CeilingWorld}};
    for (usize item = 0; item < TABLE_COUNT; ++item)
    {
        Meshes[item].Geometry = {positionsWorld[item]->GetData(), QUAD_VERTICES, Indices.GetData(), Indices.GetSize()};
        Items[item].SourceId = static_cast<uint32>(item + 1);
        Items[item].MeshIndex = static_cast<uint32>(item);
        Items[item].Material.Color = {1, 1, 1, 1};
        Items[item].MaterialOverrides = {&MaterialIndices[item], 1};
    }
    for (usize index = 0; index < 2; ++index)
    {
        Materials[index].BaseColor = {WHITE_ALBEDO, WHITE_ALBEDO, WHITE_ALBEDO};
        Materials[index].Scattering.Model = MaterialModel::Diffuse;
    }
    Materials[2].BaseColor = {0, 0, 0};
    Materials[2].Scattering.Model = MaterialModel::Diffuse;
    const float32 lampRadiance = light == CornerLight::Lamp || light == CornerLight::MirroredLamp ? LAMP_RADIANCE : 0;
    Materials[2].Emission = {lampRadiance, lampRadiance, lampRadiance};
    Materials[2].IsEmissionTwoSided = true;
    // Below LUDUS_SMOOTH_INTERFACE_ALPHA, so the wave graph reflects the ceiling as a mirror.
    Materials[3].Scattering.Model = MaterialModel::Conductor;
    Materials[3].Scattering.Eta = {{ludus::renderer_tests::COPPER_INDEX_REAL,
                                    ludus::renderer_tests::COPPER_INDEX_REAL,
                                    ludus::renderer_tests::COPPER_INDEX_REAL}};
    Materials[3].Scattering.K = {{ludus::renderer_tests::COPPER_INDEX_IMAGINARY,
                                  ludus::renderer_tests::COPPER_INDEX_IMAGINARY,
                                  ludus::renderer_tests::COPPER_INDEX_IMAGINARY}};
    Materials[3].Scattering.AlphaU = ludus::content::scene_format::MIN_MATERIAL_ALPHA;
    Materials[3].Scattering.AlphaV = ludus::content::scene_format::MIN_MATERIAL_ALPHA;
    Cameras[0].OrthographicCamera = true;
    Cameras[0].WorldToClip.Columns[0].X = 10000;
    Cameras[0].WorldToClip.Columns[1].Y = 10000;
    Cameras[0].WorldToClip.Columns[2].Z = -2;
    Cameras[0].WorldToClip.Columns[3].Z = 3;
    Inputs.Materials = {Materials.GetData(), ItemCount};
    // Down and towards the wall, so the light reaches the floor and the wall's lit face.
    Sun.SourceId = uint64{TABLE_COUNT} + 1;
    Sun.Kind = renderer::LightKind::Directional;
    Sun.Direction = {0, -0.6F, -0.8F};
    Sun.Intensity = 1;
    if (light == CornerLight::Directional)
    {
        Inputs.Lights = {&Sun, 1};
    }
    constexpr float32 ENVIRONMENT_RADIANCE = 0.5F;
    if (light == CornerLight::Environment)
    {
        Inputs.Environment = {ENVIRONMENT_RADIANCE, ENVIRONMENT_RADIANCE, ENVIRONMENT_RADIANCE};
    }
    if (light == CornerLight::EnvironmentMap)
    {
        // The bright texel spans longitudes from 90 to 112.5 degrees and polar angles from 45 to 67.5 degrees: above
        // the floor and in front of the wall, which it lights directly.
        constexpr usize SUN_TEXEL = usize{2} * ENVIRONMENT_WIDTH + 4;
        constexpr float32 SUN_RADIANCE = 20;
        for (usize texel = 0; texel < EnvironmentPixels.GetSize(); ++texel)
        {
            const float32 radiance =
                texel == SUN_TEXEL ? SUN_RADIANCE : ENVIRONMENT_RADIANCE * (texel % 2 == 0 ? 1.F : 0.F);
            EnvironmentPixels[texel] = {radiance, radiance, radiance};
        }
        Inputs.Environment = {1, 1, 1};
        Inputs.EnvironmentWidth = ENVIRONMENT_WIDTH;
        Inputs.EnvironmentHeight = ENVIRONMENT_HEIGHT;
        Inputs.EnvironmentPixels = {EnvironmentPixels.GetData(), EnvironmentPixels.GetSize()};
    }
}
/// Capture one export of LitCorner: the optical one by default.
void CaptureLitCorner(WaveConnection connection,
                      uint32 extent,
                      uint32 samples,
                      Array<math::Vector3>& outPixels,
                      CornerLight light = CornerLight::Lamp)
{
    const LitCorner corner(light);
    WaveDevice device;
    CreateWaveDevice(device, connection);
    RunSceneWaveCapture(device,
                        {corner.Meshes.GetData(), corner.ItemCount},
                        {corner.Items.GetData(), corner.ItemCount},
                        {corner.Cameras.GetData(), CAMERA_COUNT},
                        corner.Inputs,
                        WAVE_PASS,
                        samples,
                        outPixels,
                        extent,
                        extent);
}
} // namespace

namespace
{
/// The shipped template and its WT_BIDIRECTIONAL 1 cook estimate one declared integral (wave-optics-rendering.md,
/// "Bidirectional optical connections"). Their camera subpaths share random dimensions, so each pixel's difference
/// carries only the light-vertex strategy and the next-event weights; over the image those differences have zero mean
/// within four standard errors. Every pixel sees the same wall point, so pixels are independent samples.
void CheckCornerAgreement(CornerLight light,
                          WaveConnection cameraConnection = WaveConnection::AngularSpectrum,
                          WaveConnection bidirectionalConnection = WaveConnection::BidirectionalAngularSpectrum)
{
    constexpr uint32 CORNER_EXTENT = 16;
    constexpr uint32 CORNER_SAMPLES = 64;
    constexpr float64 STANDARD_ERRORS = 4;
    Array<math::Vector3> camera;
    Array<math::Vector3> bidirectional;
    CaptureLitCorner(cameraConnection, CORNER_EXTENT, CORNER_SAMPLES, camera, light);
    CaptureLitCorner(bidirectionalConnection, CORNER_EXTENT, CORNER_SAMPLES, bidirectional, light);
    REQUIRE(camera.GetSize() == bidirectional.GetSize());
    float64 sum = 0;
    float64 squares = 0;
    float64 cameraSum = 0;
    usize differing = 0;
    for (usize index = 0; index < camera.GetSize(); ++index)
    {
        const float64 left = static_cast<float64>(SumChannels(camera[index]));
        const float64 right = static_cast<float64>(SumChannels(bidirectional[index]));
        REQUIRE(math::IsFinite(left) == true);
        REQUIRE(math::IsFinite(right) == true);
        const float64 difference = right - left;
        sum += difference;
        squares += difference * difference;
        cameraSum += left;
        differing += difference != 0 ? 1 : 0;
    }
    const float64 count = static_cast<float64>(camera.GetSize());
    const float64 mean = sum / count;
    const float64 standardError = math::Sqrt(math::Max(squares / count - mean * mean, 0.0) / (count - 1));
    CAPTURE(cameraSum / count, mean, standardError, differing);
    CHECK(cameraSum > 0);
    // The light vertices contributed: most pixels' estimates changed.
    CHECK(differing * 2 > camera.GetSize());
    CHECK(math::Abs(mean) <= STANDARD_ERRORS * standardError);
}
} // namespace

TEST_CASE("Scene wave graph's bidirectional light vertices estimate the camera-subpath integral",
          "[renderer][gpu][wave-tracing][wave-bidirectional][graph][reference-compute]")
{
    CheckCornerAgreement(CornerLight::Lamp);
}

namespace
{
/// WT_BIDIRECTIONAL 2 continues each light subpath past its first rough vertex (wave-optics-rendering.md, "Deeper
/// light subpaths"). It estimates scalar transport, so it is compared with the scalar camera-subpath and
/// WT_BIDIRECTIONAL 1 cooks. Each light makes four captures, so each is its own TEST_CASE with its own CTest deadline:
/// together they took 517.6 s of 600 s under ASan on lavapipe (run 51030883391).
void CheckLightSubpathAgreement(CornerLight light)
{
    CheckCornerAgreement(light, WaveConnection::ScalarAngularSpectrum, WaveConnection::LightSubpathsAngularSpectrum);
    CheckCornerAgreement(light,
                         WaveConnection::ScalarBidirectionalAngularSpectrum,
                         WaveConnection::LightSubpathsAngularSpectrum);
}
} // namespace

TEST_CASE("Scene wave graph's light subpaths estimate the camera-subpath integral: a lamp",
          "[renderer][gpu][wave-tracing][wave-bidirectional][wave-light-subpaths][graph][reference-compute]")
{
    CheckLightSubpathAgreement(CornerLight::Lamp);
}

TEST_CASE("Scene wave graph's light subpaths estimate the camera-subpath integral: a directional light",
          "[renderer][gpu][wave-tracing][wave-bidirectional][wave-light-subpaths][graph][reference-compute]")
{
    CheckLightSubpathAgreement(CornerLight::Directional);
}

// The mirrored lamp relays light subpaths through a smooth conductor.
TEST_CASE("Scene wave graph's light subpaths estimate the camera-subpath integral: a mirrored lamp",
          "[renderer][gpu][wave-tracing][wave-bidirectional][wave-light-subpaths][graph][reference-compute]")
{
    CheckLightSubpathAgreement(CornerLight::MirroredLamp);
}

// The chained operator's light segments under both strategies. Each light is its own process: the Metal compiler
// service failed all four attempts at the second light's pipelines, in two processes (batch 52673266554).
TEST_CASE("Scene wave graph's bidirectional multiple-edge UTD estimates the camera-subpath integral: a lamp",
          "[renderer][gpu][wave-tracing][wave-bidirectional][wave-utd-multiple][graph][reference-compute]")
{
    CheckCornerAgreement(CornerLight::Lamp,
                         WaveConnection::UtdMultipleEdgeDiffraction,
                         WaveConnection::BidirectionalUtdMultipleEdgeDiffraction);
}

TEST_CASE(
    "Scene wave graph's bidirectional multiple-edge UTD estimates the camera-subpath integral: a directional light",
    "[renderer][gpu][wave-tracing][wave-bidirectional][wave-utd-multiple][graph][reference-compute]")
{
    CheckCornerAgreement(CornerLight::Directional,
                         WaveConnection::UtdMultipleEdgeDiffraction,
                         WaveConnection::BidirectionalUtdMultipleEdgeDiffraction);
}

TEST_CASE("Scene wave graph's distant light subpaths estimate the camera-subpath integral",
          "[renderer][gpu][wave-tracing][wave-bidirectional][wave-distant][graph][reference-compute]")
{
    // Light subpaths of a directional light and of the environment start on the light disk across their sampled
    // direction (wave-optics-rendering.md, "Distant and environment emission").
    const CornerLight light = GENERATE(CornerLight::Directional, CornerLight::Environment, CornerLight::EnvironmentMap);
    CAPTURE(static_cast<uint32>(light));
    CheckCornerAgreement(light);
}

namespace
{
/// Mean over independent pixels, and its standard error.
struct PixelStatistics final
{
    float64 Mean = 0;
    float64 StandardError = 0;
};
PixelStatistics ComputePixelStatistics(const Array<math::Vector3>& pixels)
{
    float64 sum = 0;
    float64 squares = 0;
    for (const math::Vector3& pixel : pixels)
    {
        const float64 value = static_cast<float64>(SumChannels(pixel)) / 3;
        REQUIRE(math::IsFinite(value) == true);
        sum += value;
        squares += value * value;
    }
    const float64 count = static_cast<float64>(pixels.GetSize());
    const float64 mean = sum / count;
    return
    {
        .Mean = mean,
        .StandardError = math::Sqrt(math::Max(squares / count - mean * mean, 0.0) / (count - 1)),
    };
}
} // namespace

TEST_CASE("Scene wave graph matches the CPU oracle's raw radiance under an environment map",
          "[renderer][gpu][wave-tracing][environment-sampling][graph][reference-compute]")
{
    // The template's RGB transport against RT1 on the CPU, from one frozen scene. Both importance-sample the map for
    // next-event estimation at every rough vertex; RT1 also weights continuations that reach it. Every pixel sees one
    // wall point, so each image holds independent samples of one integral.
    namespace internal = renderer::internal;
    constexpr uint32 CORNER_EXTENT = 16;
    constexpr uint32 CORNER_SAMPLES = 64;
    constexpr uint32 PATH_VERTICES = 3; // The template's WT_PATH_VERTICES.
    constexpr float64 STANDARD_ERRORS = 4;
    constexpr float64 MAXIMUM_RELATIVE_ERROR = 0.02;
    constexpr usize SCENE_BYTES = usize{8} * 1024 * 1024;
    const LitCorner corner(CornerLight::EnvironmentMap);
    renderer::RenderGraphSceneDescription scene;
    scene.Meshes = {corner.Meshes.GetData(), corner.ItemCount};
    scene.Items = {corner.Items.GetData(), corner.ItemCount};
    scene.Inputs = corner.Inputs;
    scene.HasMaterialInterface = true;
    renderer::ReferenceCaptureDescription camera;
    camera.WorldToClip = corner.Cameras[0].WorldToClip;
    camera.OrthographicCamera = true;
    camera.Width = CORNER_EXTENT;
    camera.Height = CORNER_EXTENT;
    camera.TargetSamples = CORNER_SAMPLES;
    camera.MaxDepth = PATH_VERTICES;
    camera.RouletteDepth = PATH_VERTICES + 1;
    core::UniquePtr<internal::ReferenceJob> oracle;
    REQUIRE(internal::BuildMaterialGraphRayScene(scene, camera, SCENE_BYTES, oracle) == RasterStatus::Ready);
    Array<math::Vector3> reference;
    REQUIRE(reference.TryResize(usize{CORNER_EXTENT} * CORNER_EXTENT) == true);
    for (uint32 pixel = 0; pixel < reference.GetSize(); ++pixel)
    {
        math::Vector3 sum{};
        for (uint32 sample = 0; sample < CORNER_SAMPLES; ++sample)
        {
            sum = sum + renderer::testing::TraceReferenceRadiance(*oracle, pixel, sample);
        }
        reference[pixel] = sum / static_cast<float32>(CORNER_SAMPLES);
    }
    Array<math::Vector3> pixels;
    CaptureLitCorner(WaveConnection::GeometricRgbComparison,
                     CORNER_EXTENT,
                     CORNER_SAMPLES,
                     pixels,
                     CornerLight::EnvironmentMap);
    const PixelStatistics expected = ComputePixelStatistics(reference);
    const PixelStatistics actual = ComputePixelStatistics(pixels);
    const float64 standardError =
        math::Sqrt(expected.StandardError * expected.StandardError + actual.StandardError * actual.StandardError);
    CAPTURE(expected.Mean, expected.StandardError, actual.Mean, actual.StandardError);
    CHECK(expected.Mean > 0);
    // The comparison resolves two percent; the uniform proposal's noise did not.
    CHECK(standardError <= MAXIMUM_RELATIVE_ERROR * expected.Mean);
    CHECK(math::Abs(actual.Mean - expected.Mean) <= STANDARD_ERRORS * standardError);
}

namespace
{
/// Capture the optical export at `extent` x `extent` pixels of one point of a white wall that a small two-sided lamp
/// lights through a double slit in a black screen: the reference capture's double slit (reference_compute_tests.cpp,
/// "Wave-aware light sampling estimates the classical integral through a double slit") at a fifth of its size, for the
/// slit variants' 1 mm optical wavelength. Every pixel sees the wall at x = wallPointWorld, so pixels are independent
/// samples of one integral. The lamp is nearer the screen than the reference's, at its required clearance.
void CaptureDoubleSlit(const WaveDevice& device,
                       float32 wallPointWorld,
                       uint32 extent,
                       uint32 samples,
                       Array<math::Vector3>& outPixels)
{
    // The camera looks down from its near plane at z = 1.15 onto the wall at z = 1, between it and the screen at
    // z = 1.2; the lamp hangs behind the screen at z = 1.26, more than 32 of the longest path wavelength (1.42 mm at
    // 780 nm) from it, as optical connections require.
    constexpr usize SCREEN_QUADS = 3;
    constexpr usize SLIT_TABLE_COUNT = SCREEN_QUADS + 2;
    constexpr float32 HALF_EXTENT_WORLD = 0.4F;
    constexpr float32 WALL_DEPTH_WORLD = 1;
    constexpr float32 SCREEN_DEPTH_WORLD = 1.2F;
    constexpr float32 SLIT_CENTRE_WORLD = 0.02F;
    constexpr float32 SLIT_HALF_WIDTH_WORLD = 0.004F;
    constexpr float32 LAMP_DEPTH_WORLD = 1.26F;
    constexpr float32 LAMP_HALF_EXTENT_WORLD = 0.004F;
    constexpr float32 LAMP_RADIANCE = 2000;
    constexpr float32 WHITE_ALBEDO = 0.8F;
    constexpr float32 NEAR_PLANE_Z_WORLD = 1.15F;
    constexpr float32 FAR_PLANE_Z_WORLD = 0.95F;
    constexpr float32 WORLD_TO_CLIP_DEPTH_SCALE = 1 / (FAR_PLANE_Z_WORLD - NEAR_PLANE_Z_WORLD);
    constexpr float32 WORLD_TO_CLIP_SCALE = 10000;
    const StaticArray<math::Vector3, QUAD_VERTICES> wallWorld{
        {{-HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
         {HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
         {-HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
         {HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD}}};
    // The two outer parts of the screen and the bar between the slits at x = +-SLIT_CENTRE_WORLD.
    constexpr StaticArray<float32, SCREEN_QUADS> SCREEN_LEFT_WORLD{
        -HALF_EXTENT_WORLD,
        -SLIT_CENTRE_WORLD + SLIT_HALF_WIDTH_WORLD,
        SLIT_CENTRE_WORLD + SLIT_HALF_WIDTH_WORLD,
    };
    constexpr StaticArray<float32, SCREEN_QUADS> SCREEN_RIGHT_WORLD{
        -SLIT_CENTRE_WORLD - SLIT_HALF_WIDTH_WORLD,
        SLIT_CENTRE_WORLD - SLIT_HALF_WIDTH_WORLD,
        HALF_EXTENT_WORLD,
    };
    StaticArray<StaticArray<math::Vector3, QUAD_VERTICES>, SCREEN_QUADS> screenWorld;
    for (usize part = 0; part < SCREEN_QUADS; ++part)
    {
        screenWorld[part] = {{{SCREEN_LEFT_WORLD[part], -HALF_EXTENT_WORLD, SCREEN_DEPTH_WORLD},
                              {SCREEN_RIGHT_WORLD[part], -HALF_EXTENT_WORLD, SCREEN_DEPTH_WORLD},
                              {SCREEN_LEFT_WORLD[part], HALF_EXTENT_WORLD, SCREEN_DEPTH_WORLD},
                              {SCREEN_RIGHT_WORLD[part], HALF_EXTENT_WORLD, SCREEN_DEPTH_WORLD}}};
    }
    const StaticArray<math::Vector3, QUAD_VERTICES> lampWorld{
        {{-LAMP_HALF_EXTENT_WORLD, -LAMP_HALF_EXTENT_WORLD, LAMP_DEPTH_WORLD},
         {LAMP_HALF_EXTENT_WORLD, -LAMP_HALF_EXTENT_WORLD, LAMP_DEPTH_WORLD},
         {-LAMP_HALF_EXTENT_WORLD, LAMP_HALF_EXTENT_WORLD, LAMP_DEPTH_WORLD},
         {LAMP_HALF_EXTENT_WORLD, LAMP_HALF_EXTENT_WORLD, LAMP_DEPTH_WORLD}}};
    const StaticArray<uint32, QUAD_INDICES> indices{{0, 1, 2, 1, 3, 2}};
    StaticArray<renderer::RenderGraphMesh, SLIT_TABLE_COUNT> meshes;
    meshes[0].Geometry = {wallWorld.GetData(), wallWorld.GetSize(), indices.GetData(), indices.GetSize()};
    for (usize part = 0; part < SCREEN_QUADS; ++part)
    {
        meshes[1 + part].Geometry = {screenWorld[part].GetData(),
                                     screenWorld[part].GetSize(),
                                     indices.GetData(),
                                     indices.GetSize()};
    }
    meshes[SLIT_TABLE_COUNT - 1].Geometry = {lampWorld.GetData(),
                                             lampWorld.GetSize(),
                                             indices.GetData(),
                                             indices.GetSize()};
    // White wall, black screen, black two-sided lamp.
    constexpr usize SLIT_MATERIAL_COUNT = 3;
    StaticArray<renderer::SceneShaderMaterial, SLIT_MATERIAL_COUNT> materials;
    for (renderer::SceneShaderMaterial& material : materials)
    {
        material.Scattering.Model = MaterialModel::Diffuse;
        material.BaseColor = {0, 0, 0};
    }
    materials[0].BaseColor = {WHITE_ALBEDO, WHITE_ALBEDO, WHITE_ALBEDO};
    materials[2].Emission = {LAMP_RADIANCE, LAMP_RADIANCE, LAMP_RADIANCE};
    materials[2].IsEmissionTwoSided = true;
    const StaticArray<uint32, SLIT_TABLE_COUNT> materialIndices{{0, 1, 1, 1, 2}};
    StaticArray<renderer::RenderGraphItem, SLIT_TABLE_COUNT> items;
    for (usize item = 0; item < SLIT_TABLE_COUNT; ++item)
    {
        items[item].SourceId = static_cast<uint32>(item + 1);
        items[item].MeshIndex = static_cast<uint32>(item);
        items[item].Material.Color = {1, 1, 1, 1};
        items[item].MaterialOverrides = {&materialIndices[item], 1};
    }
    StaticArray<renderer::ViewDescription, CAMERA_COUNT> cameras;
    cameras[0].OrthographicCamera = true;
    cameras[0].WorldToClip.Columns[0].X = WORLD_TO_CLIP_SCALE;
    cameras[0].WorldToClip.Columns[1].Y = WORLD_TO_CLIP_SCALE;
    cameras[0].WorldToClip.Columns[2].Z = WORLD_TO_CLIP_DEPTH_SCALE;
    cameras[0].WorldToClip.Columns[3].X = -wallPointWorld * WORLD_TO_CLIP_SCALE;
    cameras[0].WorldToClip.Columns[3].Z = -NEAR_PLANE_Z_WORLD * WORLD_TO_CLIP_DEPTH_SCALE;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    RunSceneWaveCapture(device,
                        {meshes.GetData(), meshes.GetSize()},
                        {items.GetData(), items.GetSize()},
                        {cameras.GetData(), CAMERA_COUNT},
                        inputs,
                        WAVE_PASS,
                        samples,
                        outPixels,
                        extent,
                        extent);
}
} // namespace

TEST_CASE("Scene wave graph's wave-aware light points estimate the classical integral through a double slit",
          "[renderer][gpu][wave-tracing][wave-sampling][wave-utd][graph][reference-compute]")
{
    // wave-optics-rendering.md, "Wave-aware light sampling": WT_WAVE_SAMPLING 1 redraws next-event estimation's lamp
    // point by wave-aware rejection over the UTD terms through the slits, and divides by its density. Both cooks
    // share every other random dimension, so each pixel's difference carries only the redrawn point; over the
    // independent pixels those differences have zero mean within four standard errors. The wall points lie between
    // the slits' images, which only diffraction lights, and in one slit's image. Each estimator's pixel variance is
    // reported.
    constexpr uint32 SLIT_EXTENT = 32;
    constexpr uint32 SLIT_SAMPLES = 4;
    constexpr float64 STANDARD_ERRORS = 4;
    constexpr float32 SHADOW_POINT_WORLD = 0;
    // The middle of a slit's geometric image, which the lamp projects across 0.069-0.104 m.
    constexpr float32 IMAGE_POINT_WORLD = 0.087F;
    constexpr usize WALL_POINTS = 2;
    constexpr StaticArray<float32, WALL_POINTS> WALL_POINTS_WORLD{{SHADOW_POINT_WORLD, IMAGE_POINT_WORLD}};
    // One device at a time: each owns the RHI session.
    StaticArray<Array<math::Vector3>, WALL_POINTS> classicalPixels;
    StaticArray<Array<math::Vector3>, WALL_POINTS> wavePixels;
    for (const WaveConnection connection : {WaveConnection::UtdSlit, WaveConnection::UtdSlitWaveSampling})
    {
        WaveDevice device;
        CreateWaveDevice(device, connection);
        for (usize point = 0; point < WALL_POINTS; ++point)
        {
            CaptureDoubleSlit(device,
                              WALL_POINTS_WORLD[point],
                              SLIT_EXTENT,
                              SLIT_SAMPLES,
                              connection == WaveConnection::UtdSlit ? classicalPixels[point] : wavePixels[point]);
        }
    }
    float64 classicalVarianceSum = 0;
    float64 waveVarianceSum = 0;
    for (usize point = 0; point < WALL_POINTS; ++point)
    {
        const float32 wallPointWorld = WALL_POINTS_WORLD[point];
        CAPTURE(wallPointWorld);
        const Array<math::Vector3>& classical = classicalPixels[point];
        const Array<math::Vector3>& wave = wavePixels[point];
        REQUIRE(classical.GetSize() == wave.GetSize());
        float64 differenceSum = 0;
        float64 differenceSquares = 0;
        float64 classicalSum = 0;
        float64 classicalSquares = 0;
        float64 waveSum = 0;
        float64 waveSquares = 0;
        usize differing = 0;
        for (usize index = 0; index < classical.GetSize(); ++index)
        {
            const float64 left = static_cast<float64>(SumChannels(classical[index]));
            const float64 right = static_cast<float64>(SumChannels(wave[index]));
            REQUIRE(math::IsFinite(left) == true);
            REQUIRE(math::IsFinite(right) == true);
            differenceSum += right - left;
            differenceSquares += (right - left) * (right - left);
            classicalSum += left;
            classicalSquares += left * left;
            waveSum += right;
            waveSquares += right * right;
            differing += right != left ? 1 : 0;
        }
        const float64 count = static_cast<float64>(classical.GetSize());
        const float64 mean = differenceSum / count;
        const float64 standardError = math::Sqrt(math::Max(differenceSquares / count - mean * mean, 0.0) / (count - 1));
        const float64 classicalMean = classicalSum / count;
        const float64 waveMean = waveSum / count;
        const float64 classicalVariance =
            (classicalSquares / count - classicalMean * classicalMean) * count / (count - 1);
        const float64 waveVariance = (waveSquares / count - waveMean * waveMean) * count / (count - 1);
        classicalVarianceSum += classicalVariance;
        waveVarianceSum += waveVariance;
        UNSCOPED_INFO("template double slit at x = "
                      << wallPointWorld << " m, " << SLIT_SAMPLES << " samples per pixel: classical " << classicalMean
                      << " variance " << classicalVariance << ", wave-aware " << waveMean << " variance "
                      << waveVariance << "; difference " << mean << " +- " << standardError);
        CAPTURE(classicalMean, waveMean, mean, standardError, differing, classicalVariance, waveVariance);
        CHECK(classicalMean > 0);
        // The wave-aware proposal moved light points.
        CHECK(differing * 2 > classical.GetSize());
        CHECK(math::Abs(mean) <= STANDARD_ERRORS * standardError);
    }
    UNSCOPED_INFO("template double slit: variance ratio " << classicalVarianceSum / waveVarianceSum);
    CHECK(waveVarianceSum < classicalVarianceSum);
}

#endif

#if defined(LUDUS_PLATFORM_MACOS)
TEST_CASE("Scene wave graph disperses white light through a flint prism by each wavelength's index",
          "[renderer][gpu][wave-tracing][wave-spectral][dispersion][graph]")
{
    // The template's spectral paths refract at the index of their own wavelength (Steinberg and Pharr, "Wave
    // Tracing", CGF 45(2), e70322, 2026, Section 3), so the white strip behind the prism appears as a spectrum across
    // the columns. The nondispersive control at the same n_d shows each column white or dark.
    namespace fixtures = ludus::renderer_tests;
    const bool isDispersive = GENERATE(true, false);
    CAPTURE(isDispersive);
    fixtures::PrismFixture prism;
    if (isDispersive == false)
    {
        prism.Glass.AbbeNumber = 0;
    }
    constexpr uint32 COLUMNS = 16;
    constexpr uint32 ROWS = 4;
    constexpr uint32 SAMPLES = 1024;
    constexpr float32 HALF_WIDTH_WORLD = 0.25F;
    constexpr float32 HALF_HEIGHT_WORLD = 0.05F;
    WaveDevice device;
    CreateWaveDevice(device);
    Array<math::Vector3> geometric;
    Array<math::Vector3> optical;
    CapturePrism(device, prism, GEOMETRIC_PASS, SAMPLES, COLUMNS, ROWS, HALF_WIDTH_WORLD, HALF_HEIGHT_WORLD, geometric);
    CapturePrism(device, prism, WAVE_PASS, SAMPLES, COLUMNS, ROWS, HALF_WIDTH_WORLD, HALF_HEIGHT_WORLD, optical);
    // Analytic reference per column over its jittered footprint: the sensor-weighted spectral integral of the white
    // strip seen through both interfaces. The bound is four standard errors plus a tolerance for the wavelengths
    // whose landing points meet a strip edge.
    constexpr usize FOOTPRINT_POSITIONS = 32;
    constexpr usize SPECTRUM_STEPS = 1000;
    constexpr float64 STANDARD_ERRORS = 4;
    constexpr float64 EDGE_TOLERANCE = 0.02;
    constexpr float64 MINIMUM_TINT = 0.1;
    // Unobstructed, the relayed field equals the free beam at every wavelength, so the optical export, which samples
    // the same wavelengths and Fresnel choices, matches the geometric one to float32 rounding.
    constexpr float32 RELAY_TOLERANCE = 0.01F;
    const float64 pixelWidthWorld = 2 * static_cast<float64>(HALF_WIDTH_WORLD) / COLUMNS;
    float64 reddest = 0;
    float64 bluest = 0;
    float64 estimatedReddest = 0;
    float64 estimatedBluest = 0;
    for (uint32 column = 0; column < COLUMNS; ++column)
    {
        const float64 lowerWorld = -static_cast<float64>(HALF_WIDTH_WORLD) + pixelWidthWorld * column;
        const fixtures::PrismPixelMoments moments = fixtures::IntegratePrismPixel(prism,
                                                                                  lowerWorld,
                                                                                  lowerWorld + pixelWidthWorld,
                                                                                  FOOTPRINT_POSITIONS,
                                                                                  SPECTRUM_STEPS,
                                                                                  {1, 1, 1});
        math::Vector3d actual{};
        for (uint32 row = 0; row < ROWS; ++row)
        {
            const usize pixel = usize{row} * COLUMNS + column;
            CAPTURE(column, row, SumChannels(optical[pixel]), SumChannels(geometric[pixel]));
            REQUIRE(math::IsFinite(SumChannels(geometric[pixel])) == true);
            CHECK(math::Abs(SumChannels(optical[pixel]) - SumChannels(geometric[pixel])) <=
                  RELAY_TOLERANCE * math::Max(SumChannels(geometric[pixel]), 1.0F));
            actual = actual + math::Vector3d{static_cast<float64>(geometric[pixel].X),
                                             static_cast<float64>(geometric[pixel].Y),
                                             static_cast<float64>(geometric[pixel].Z)} *
                                  (1.0 / ROWS);
        }
        const math::Vector3d expected = moments.Mean;
        const float64 standardErrorScale = STANDARD_ERRORS / math::Sqrt(static_cast<float64>(SAMPLES) * ROWS);
        const math::Vector3d bound =
            math::Vector3d{math::Sqrt(math::Max(moments.MeanSquares.X - expected.X * expected.X, 0.0)),
                           math::Sqrt(math::Max(moments.MeanSquares.Y - expected.Y * expected.Y, 0.0)),
                           math::Sqrt(math::Max(moments.MeanSquares.Z - expected.Z * expected.Z, 0.0))} *
                standardErrorScale +
            math::Vector3d{EDGE_TOLERANCE, EDGE_TOLERANCE, EDGE_TOLERANCE};
        INFO("column " << column << " analytic " << expected.X << "," << expected.Y << "," << expected.Z
                       << " estimated " << actual.X << "," << actual.Y << "," << actual.Z << " bound " << bound.X << ","
                       << bound.Y << "," << bound.Z);
        CHECK(math::Abs(actual.X - expected.X) <= bound.X);
        CHECK(math::Abs(actual.Y - expected.Y) <= bound.Y);
        CHECK(math::Abs(actual.Z - expected.Z) <= bound.Z);
        if (expected.X - expected.Z > reddest)
        {
            reddest = expected.X - expected.Z;
            estimatedReddest = actual.X - actual.Z;
        }
        if (expected.Z - expected.X > bluest)
        {
            bluest = expected.Z - expected.X;
            estimatedBluest = actual.Z - actual.X;
        }
    }
    CAPTURE(reddest, bluest, estimatedReddest, estimatedBluest);
    if (isDispersive == true)
    {
        CHECK(reddest > MINIMUM_TINT);
        CHECK(bluest > MINIMUM_TINT);
        CHECK(estimatedReddest > MINIMUM_TINT / 2);
        CHECK(estimatedBluest > MINIMUM_TINT / 2);
    }
    else
    {
        CHECK(reddest < MINIMUM_TINT / 10);
        CHECK(bluest < MINIMUM_TINT / 10);
    }
}

TEST_CASE("Scene wave graph reaches an unobstructed receiver without Metal multiply-add contraction",
          "[renderer][gpu][wave-tracing][graph][reference-compute]")
{
    // Keep the production safe-math policy and vary contraction only for this capture's compute shader.
    String uncontractedSource;
    WaveDevice device;
    CreateWaveDevice(device);
    rhi::ShaderDescription& shader = device.Programs.RayCompute.Artifact;
    REQUIRE(shader.Msl.empty() == false);
    REQUIRE(uncontractedSource.TryAppend("#pragma METAL fp contract(off)\n") == StringStatus::Ok);
    REQUIRE(uncontractedSource.TryAppend(shader.Msl) == StringStatus::Ok);
    shader.Msl = uncontractedSource.GetView();

    Array<math::Vector3> pixels;
    CaptureSceneWavePass(device, 0, nullptr, WAVE_PASS, pixels, REPEATED_CAPTURE_EXTENT, REPEATED_CAPTURE_EXTENT);
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        CAPTURE(index);
        CHECK(math::IsFinite(SumChannels(pixels[index])) == true);
        CHECK(SumChannels(pixels[index]) > 0);
    }
}
#endif

#if defined(LUDUS_PLATFORM_LINUX)
TEST_CASE("Vulkan wave export lights every pixel of an unobstructed 64 x 64 receiver",
          "[renderer][gpu][wave-tracing][graph][reference-compute]")
{
    constexpr uint32 RECEIVER_EXTENT = 64;
    WaveDevice device;
    CreateWaveDevice(device);
    Array<math::Vector3> pixels;
    CaptureSceneWavePass(device, 0, nullptr, WAVE_PASS, pixels, RECEIVER_EXTENT, RECEIVER_EXTENT);
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        const usize x = index % RECEIVER_EXTENT;
        const usize y = index / RECEIVER_EXTENT;
        const math::Vector3& radiance = pixels[index];
        CAPTURE(x, y, radiance.X, radiance.Y, radiance.Z);
        const float32 totalRadiance = SumChannels(radiance);
        CHECK(math::IsFinite(totalRadiance) == true);
        CHECK(totalRadiance > 0);
    }
}
#endif

TEST_CASE("Scene wave graph repeats its wave and closure-program exports bit for bit",
          "[renderer][gpu][wave-tracing][graph][program]")
{
    // With Metal fast math, the merged ray kernel lost private values of whole SIMD groups at random: the wave
    // export returned exact zeros and the grain program read its zeroed roughness register, giving a mirror spike
    // about 2000 times too bright. Alternating the two exports on one device changes the kernel's code path between
    // dispatches, which exposed it within a few captures. ConfigureMetalComputeMath now compiles compute kernels with
    // safe math; see docs/architecture/renderer-systems.md#metal-compute-floating-point.
    namespace fixtures = ludus::renderer_tests;
    renderer::SceneShaderMaterial grain;
    grain.Scattering.Model = MaterialModel::Program;
    grain.Roughness = fixtures::GRAIN_MIX_ROUGHNESS;
    grain.Program = fixtures::MakeGrainMixProgram();
    grain.BaseColor = {1, 1, 1};
    WaveDevice device;
    CreateWaveDevice(device);
    Array<math::Vector3> firstWave;
    Array<math::Vector3> firstProgram;
    Array<math::Vector3> pixels;
    usize mismatchCount = 0;
    const auto compare = [&](const Array<math::Vector3>& first, uint32 round, uint32 pass) {
        for (usize index = 0; index < pixels.GetSize(); ++index)
        {
            const math::Vector3& value = pixels[index];
            const math::Vector3& expected = first[index];
            const bool isEqual = value.X == expected.X && value.Y == expected.Y && value.Z == expected.Z;
            if (isEqual == false && mismatchCount == 0)
            {
                // Report the first difference only; a fault usually changes every pixel of a workgroup.
                CAPTURE(round, pass, index, value.X, expected.X);
                CHECK(isEqual == true);
            }
            mismatchCount += isEqual == true ? 0 : 1;
        }
    };
    for (uint32 round = 0; round < REPEATED_CAPTURE_ROUNDS; ++round)
    {
        CaptureSceneWavePass(device, 0, nullptr, WAVE_PASS, pixels, REPEATED_CAPTURE_EXTENT, REPEATED_CAPTURE_EXTENT);
        if (round == 0)
        {
            for (usize index = 0; index < pixels.GetSize(); ++index)
            {
                CAPTURE(index, REPEATED_CAPTURE_EXTENT);
                const math::Vector3& value = pixels[index];
                REQUIRE(math::IsFinite(SumChannels(value)) == true);
                REQUIRE(SumChannels(value) > 0);
            }
            REQUIRE(firstWave.TryResize(pixels.GetSize()) == true);
            for (usize index = 0; index < pixels.GetSize(); ++index)
            {
                firstWave[index] = pixels[index];
            }
        }
        compare(firstWave, round, WAVE_PASS);
        CaptureSceneWavePass(device,
                             0,
                             &grain,
                             GEOMETRIC_PASS,
                             pixels,
                             REPEATED_CAPTURE_EXTENT,
                             REPEATED_CAPTURE_EXTENT);
        if (round == 0)
        {
            REQUIRE(firstProgram.TryResize(pixels.GetSize()) == true);
            for (usize index = 0; index < pixels.GetSize(); ++index)
            {
                REQUIRE(math::IsFinite(pixels[index].X) == true);
                firstProgram[index] = pixels[index];
            }
        }
        compare(firstProgram, round, GEOMETRIC_PASS);
    }
    CHECK(mismatchCount == 0);
}

TEST_CASE("The fixed-wavelength wave export repeats its multi-vertex transport",
          "[renderer][gpu][wave-tracing][graph][reference-compute][repeat]")
{
    // The complete camera path lost the Vulkan device on Intel UHD 620, while a one-vertex control succeeded.
    // Keep the authored multi-vertex configuration and recreate the capture for every repeat.
    constexpr uint32 HALF_SCREEN = 2;
    WaveDevice device;
    CreateWaveDevice(device, WaveConnection::SingleWavelengthComparison);
    Array<math::Vector3> expected;
    CaptureSceneWavePass(device, HALF_SCREEN, nullptr, WAVE_PASS, expected);
    for (const math::Vector3& value : expected)
    {
        REQUIRE(math::IsFinite(value) == true);
        REQUIRE(SumChannels(value) > 0);
    }
    Array<math::Vector3> pixels;
    for (uint32 round = 1; round < REPEATED_CAPTURE_ROUNDS; ++round)
    {
        CaptureSceneWavePass(device, HALF_SCREEN, nullptr, WAVE_PASS, pixels);
        REQUIRE(pixels.GetSize() == expected.GetSize());
        for (usize index = 0; index < pixels.GetSize(); ++index)
        {
            CAPTURE(round, index);
            CHECK(pixels[index].X == expected[index].X);
            CHECK(pixels[index].Y == expected[index].Y);
            CHECK(pixels[index].Z == expected[index].Z);
        }
    }
}

TEST_CASE("Scene optical template captures a supplied cooked test scene", "[.wave-supplied-scene]")
{
    const char* sceneDirectoryOrNull = std::getenv("LUDUS_WAVE_SCENE_DIRECTORY");
    if (sceneDirectoryOrNull == nullptr)
    {
        SKIP("Set LUDUS_WAVE_SCENE_DIRECTORY to an existing cooked scene directory.");
    }
    ludus::content::Bytes bytes;
    REQUIRE(ludus::content::ReadFile(sceneDirectoryOrNull,
                                     "scene.luscn",
                                     ludus::content::scene_format::IMPORT_LIMITS.BundleBytes,
                                     bytes) == ludus::content::Status::Ok);
    ludus::resources::SceneDefinition scene;
    REQUIRE(ludus::resources::SceneDefinition::Decode(bytes.Data().data(), bytes.Data().size(), scene) ==
            ludus::resources::Status::Ok);
    Session session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription deviceDescription;
    deviceDescription.Required.Compute = true;
    deviceDescription.Required.PortableRaster = true;
    constexpr usize HOST_BYTES = usize{4096} * 1024 * 1024;
    constexpr uint64 RESOURCE_BYTES = uint64{4096} * 1024 * 1024;
    constexpr uint32 RESOURCE_COUNT = 1536;
    constexpr uint32 DESCRIPTOR_COUNT = 8192;
    deviceDescription.Storage.HostBytes = HOST_BYTES;
    deviceDescription.Storage.ResourceBytes = RESOURCE_BYTES;
    deviceDescription.Storage.ResourcesPerKind = RESOURCE_COUNT;
    deviceDescription.Storage.BindingDescriptors = DESCRIPTOR_COUNT;
    REQUIRE(rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, deviceDescription, device, surface) ==
            rhi::DeviceStatus::Ready);
    renderer::RenderGraphPackage package;
    LoadPackage(WaveConnection::AngularSpectrum, package);
    const renderer::RenderGraphPlan plan = package.GetPlan();
    const renderer::RenderGraphPrograms programs = package.GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                                                       ludus::shaders::renderer_composite::Fragment());
    Array<renderer::RenderGraphMesh> meshes;
    Array<renderer::RenderGraphItem> items;
    Array<renderer::SceneShaderMaterial> materials;
    Array<renderer::DirectLight> lights;
    REQUIRE(meshes.TryResize(scene.Meshes.GetSize()) == true);
    REQUIRE(items.TryResize(scene.Objects.GetSize()) == true);
    REQUIRE(materials.TryResize(scene.Materials.GetSize()) == true);
    for (usize index = 0; index < meshes.GetSize(); ++index)
    {
        const ludus::resources::SceneMesh& source = scene.Meshes[index];
        renderer::MeshDescription& geometry = meshes[index].Geometry;
        geometry.Positions = source.Positions.GetData();
        geometry.VertexCount = source.Positions.GetSize();
        geometry.Indices = source.Indices.GetData();
        geometry.IndexCount = source.Indices.GetSize();
        geometry.Normals = source.Normals.GetData();
        geometry.Texcoords = source.Texcoords.GetData();
        geometry.Tangents = {source.Tangents.GetData(), source.Tangents.GetSize()};
    }
    const auto getTexture = [&](uint32 index) {
        rhi::TextureCpuContent result;
        if (index < scene.Textures.GetSize())
        {
            const ludus::resources::SceneTexture& source = scene.Textures[index];
            result.Bytes = source.Pixels.GetData();
            result.Size = source.Pixels.GetSize();
            result.RowPitch = usize(source.Width) * 4;
            result.Width = source.Width;
            result.Height = source.Height;
            result.Format = source.IsLinear == true ? rhi::RasterFormat::Rgba8Unorm : rhi::RasterFormat::Rgba8Srgb;
        }
        return result;
    };
    for (usize index = 0; index < materials.GetSize(); ++index)
    {
        const ludus::resources::SceneMaterial& source = scene.Materials[index];
        renderer::SceneShaderMaterial& material = materials[index];
        material.BaseColor =
            source.HasSourceMaterial == true || source.Texture != ~uint32{0} ? source.Reflectance : math::Vector3{};
        material.Metallic = source.Metallic;
        material.Roughness = source.Roughness;
        material.Scattering = source.Scattering;
        material.Emission = source.Emission;
        material.IsEmissionTwoSided = source.IsEmissionTwoSided;
        material.IsAlphaMasked = source.IsAlphaMasked;
        material.AlphaCutoff = source.AlphaCutoff;
        material.NormalScale = source.NormalScale;
        material.ColorTexture = getTexture(source.Texture);
        material.SurfaceTexture = getTexture(source.SurfaceTexture);
        material.EmissionTexture = getTexture(source.EmissionTexture);
        material.Sampler.U = source.Repeat == true ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
        material.Sampler.V = material.Sampler.U;
        INFO("material " << index << " roughness " << material.Roughness << " alpha " << material.Scattering.AlphaU
                         << "," << material.Scattering.AlphaV);
        REQUIRE(renderer::internal::IsSceneShaderMaterialValid(material) == true);
    }
    usize triangleCount = 0;
    for (usize index = 0; index < items.GetSize(); ++index)
    {
        const ludus::resources::SceneObject& source = scene.Objects[index];
        renderer::RenderGraphItem& item = items[index];
        item.SourceId = source.SourceId == 0 ? index + 1 : source.SourceId;
        item.MeshIndex = source.Mesh;
        item.MeshToWorld = source.Transform;
        item.MaterialOverrides = {&source.Material, 1};
        triangleCount += scene.Meshes[source.Mesh].Indices.GetSize() / 3;
    }
    for (const ludus::resources::SceneLight& source : scene.Lights)
    {
        if (source.IsEnabled == false)
        {
            continue;
        }
        renderer::DirectLight light;
        light.SourceId = source.SourceId;
        light.Kind = source.Kind == ludus::resources::SceneLightKind::Directional
                         ? renderer::LightKind::Directional
                         : (source.Kind == ludus::resources::SceneLightKind::Spot ? renderer::LightKind::Spot
                                                                                  : renderer::LightKind::Point);
        light.Color = source.IntensityRgb;
        light.Intensity = 1;
        light.Position = source.PositionWorld;
        light.Direction = source.DirectionWorld;
        light.Range = source.Range;
        light.InnerCos = source.InnerCos;
        light.OuterCos = source.OuterCos;
        REQUIRE(lights.TryAdd(light) == true);
    }
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    inputs.Lights = {lights.GetData(), lights.GetSize()};
    inputs.Environment = scene.Environment.Rgb;
    inputs.EnvironmentWidth = scene.Environment.Width;
    inputs.EnvironmentHeight = scene.Environment.Height;
    inputs.EnvironmentPixels = {scene.Environment.Pixels.GetData(), scene.Environment.Pixels.GetSize()};
    constexpr uint32 WIDTH = 64;
    constexpr uint32 HEIGHT = 32;
    constexpr uint32 SAMPLES = 8;
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    REQUIRE(math::TryLookAt(scene.Eye, scene.Target, scene.Up, worldToView) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(scene.VerticalFov,
                                         static_cast<float32>(WIDTH) / HEIGHT,
                                         0.01F,
                                         1000,
                                         viewToClip) == math::MathStatus::Success);
    // The graph camera contract uses conventional depth. Convert z to w-z without changing the authored view.
    for (math::Vector4& column : viewToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    renderer::ViewDescription view;
    view.CameraPosition = scene.Eye;
    view.WorldToClip = viewToClip * worldToView;
    view.Depth = renderer::DepthConvention::Conventional;
    renderer::RenderGraphCapture capture;
    renderer::RenderGraphCaptureSettings settings;
    settings.Output = plan.Passes[1].Color;
    settings.TargetSamples = SAMPLES;
    REQUIRE((capture.Start(device, surface, plan, programs, WIDTH, HEIGHT, settings) == RasterStatus::Ready ||
             capture.GetPhase() == renderer::RenderGraphCapturePhase::Initializing));
    const uint64 start = time::NowTicks();
    constexpr uint64 SCENE_TIMEOUT = 900 * time::NANOSECONDS_PER_SECOND;
    while (capture.GetPhase() == renderer::RenderGraphCapturePhase::Initializing &&
           time::NowTicks() - start < SCENE_TIMEOUT)
    {
        capture.Service();
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
    }
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::AwaitingScene);
    const RasterStatus submitted = capture.SubmitScene({meshes.GetData(), meshes.GetSize()},
                                                       {items.GetData(), items.GetSize()},
                                                       {&view, 1},
                                                       1,
                                                       &inputs);
    INFO("submission status " << static_cast<uint32>(submitted) << " problem "
                              << static_cast<uint32>(capture.GetProblem()));
    REQUIRE((submitted == RasterStatus::Ready || submitted == RasterStatus::Pending));
    while (capture.GetPhase() != renderer::RenderGraphCapturePhase::Complete &&
           capture.GetPhase() != renderer::RenderGraphCapturePhase::Failed && time::NowTicks() - start < SCENE_TIMEOUT)
    {
        capture.Service();
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
    }
    INFO("scene " << sceneDirectoryOrNull << " triangles " << triangleCount << " status "
                  << static_cast<uint32>(capture.GetStatus()) << " problem "
                  << static_cast<uint32>(capture.GetProblem()));
    if (capture.GetPhase() == renderer::RenderGraphCapturePhase::Failed)
    {
        for (uint32 pass = 0; pass < plan.Passes.GetSize(); ++pass)
        {
            renderer::RenderGraphRayFailures failures;
            RasterStatus status = capture.PollRayFailures(pass, failures);
            while (status == RasterStatus::Pending && time::NowTicks() - start < SCENE_TIMEOUT)
            {
                status = capture.PollRayFailures(pass, failures);
            }
            INFO("pass " << pass << " failures " << failures.TotalPixels << " reason " << failures.MainReason << ": "
                         << renderer::DescribeRenderGraphFailureReason(failures.MainReason));
            CHECK(failures.TotalPixels == 0);
        }
    }
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
    const renderer::RenderGraphCaptureInfo info = capture.GetInfo();
    CHECK(info.FailedPixels == 0);
    const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
    REQUIRE(pixels.GetSize() == usize{WIDTH} * HEIGHT);
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        const renderer::RenderGraphCapturePixel& pixel = pixels[index];
        CHECK(pixel.Samples == SAMPLES);
        CHECK(math::IsFinite(pixel.Mean) == true);
    }
    std::printf("wave graph: %zu triangles, %ux%u, %u spp, no failed pixels\n", triangleCount, WIDTH, HEIGHT, SAMPLES);
}

TEST_CASE("Runtime graph admission covers the shipped scene import profile", "[renderer][graph][limits]")
{
    namespace graph = ludus::content::render_graph_format;
    namespace scene = ludus::content::scene_format;
    CHECK(graph::MAX_MESHES >= scene::IMPORT_LIMITS.Meshes);
    CHECK(graph::MAX_ITEMS >= scene::IMPORT_LIMITS.Objects);
    CHECK(graph::MAX_ITEMS >= scene::IMPORT_LIMITS.Materials);
}
