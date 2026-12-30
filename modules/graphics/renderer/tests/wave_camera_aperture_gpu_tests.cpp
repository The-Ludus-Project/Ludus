#include "renderer_composite.h"
#include "wave_camera_aperture_convolve.h"
#include "wave_camera_aperture_ensemble.h"
#include "wave_camera_aperture_psf.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>
#include <ludus/graphics/renderer/wave_camera_aperture.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdio>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace threading = ludus::foundation::threading;
using Status = rhi::RasterStatus;

constexpr uint64 COLD_TIMEOUT_NS = uint64{LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS} * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Milliseconds(1);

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
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
};

[[nodiscard]] renderer::CameraApertureShaders GetShaders() noexcept
{
    return
    {
        .Psf = ludus::shaders::wave_camera_aperture_psf::Compute(),
        .Convolve = ludus::shaders::wave_camera_aperture_convolve::Compute(),
        .Ensemble = ludus::shaders::wave_camera_aperture_ensemble::Compute(),
    };
}

struct BenchParameters final
{
    float64 FNumber = 16.0;
    uint32 BladeCount = 0;
    float64 BladeRotationRadians = 0.0;
    uint32 PupilResolution = 48;
    uint32 KernelRadius = 8;
    uint32 PixelSubsamples = 1;
};

[[nodiscard]] renderer::CameraApertureSettings MakeBenchSettings(const BenchParameters& parameters) noexcept
{
    constexpr float64 FOCAL_LENGTH_METRES = 0.05;
    constexpr float64 GATE_EXTENT_METRES = 0.00012;
    renderer::CameraApertureSettings settings;
    settings.Mode = renderer::CameraApertureMode::IntensityMean;
    settings.FocalLengthMetres = FOCAL_LENGTH_METRES;
    settings.ApertureDiameterMetres = FOCAL_LENGTH_METRES / parameters.FNumber;
    settings.GateWidthMetres = GATE_EXTENT_METRES;
    settings.GateHeightMetres = GATE_EXTENT_METRES;
    settings.BladeCount = parameters.BladeCount;
    settings.BladeRotationRadians = parameters.BladeRotationRadians;
    settings.IsFocusedAtInfinity = true;
    settings.FocusDistanceMetres = 10.0;
    settings.SensorWavelengthMetres = renderer::DEFAULT_CAMERA_APERTURE_WAVELENGTH_METRES;
    settings.SceneComparisonWavelengthMetres = 0.005;
    settings.PupilResolution = parameters.PupilResolution;
    settings.KernelRadiusPixels = parameters.KernelRadius;
    settings.PixelSubsamples = parameters.PixelSubsamples;
    settings.RealizationCount = 256;
    settings.Seed = 3803ULL;
    return settings;
}

[[nodiscard]] float64 ComputeMaxAbsError(BorrowedView<const math::Vector3> first,
                                         BorrowedView<const math::Vector3> second) noexcept
{
    float64 maximum = 0.0;
    for (usize index = 0; index < first.GetSize(); ++index)
    {
        maximum =
            math::Max(maximum, math::Abs(static_cast<float64>(first[index].X) - static_cast<float64>(second[index].X)));
        maximum =
            math::Max(maximum, math::Abs(static_cast<float64>(first[index].Y) - static_cast<float64>(second[index].Y)));
        maximum =
            math::Max(maximum, math::Abs(static_cast<float64>(first[index].Z) - static_cast<float64>(second[index].Z)));
    }
    return maximum;
}

void StartComputeDevice(uint32 width, uint32 height, rhi::DeviceHandle& outDevice, rhi::SurfaceHandle& outSurface)
{
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus created =
        rhi::CreateDevice({}, { .Width = width, .Height = height }, description, outDevice, outSurface);
    if (created != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:compute-storage] No compute adapter available");
    }
    REQUIRE(created == rhi::DeviceStatus::Ready);
}

void LoadWaveScenePackage(renderer::RenderGraphPackage& outPackage)
{
    filesystem::Directory directory;
    REQUIRE(directory.Open(LUDUS_WAVE_SCENE_TEMPLATE_DIRECTORY).Succeeded() == true);
    filesystem::File file;
    REQUIRE(directory.OpenRead("wave_camera_aperture_scene.lurgrt", file).Succeeded() == true);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    REQUIRE(file.ReadAt(0, MakeSpan(bytes)).BytesRead == bytes.GetSize());
    REQUIRE(outPackage.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
}
} // namespace

TEST_CASE("GPU camera aperture matches CPU oracle for circular and rotated hexagon pupils at two resolutions",
          "[renderer][gpu][reference-compute][wave-tracing][camera-aperture]")
{
    // Pre-declared raw linear tolerances (float32 GPU vs float64 CPU oracle; no exposure fitting/denoising).
    constexpr float64 MAX_PSF_INTENSITY_ERROR = 1.0e-4;
    constexpr float64 MAX_CONVOLVE_ERROR = 1.0e-4;
    constexpr StaticArray<uint32, 2> EXTENTS{{32, 64}};

    Session session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    StartComputeDevice(64, 64, device, surface);
    const renderer::CameraApertureShaders shaders = GetShaders();
    renderer::CameraApertureGpuSession gpuSession;

    for (const uint32 extent : EXTENTS)
    {
        Array<math::Vector3> input;
        REQUIRE(input.TryResize(usize{extent} * extent, math::Vector3{0.0F, 0.0F, 0.0F}) == true);
        // Two unequal point sources centered in the sensor patch.
        const usize cy = extent / 2;
        const usize cx = extent / 2;
        input[cy * extent + (cx - 2)] = {4.0F, 2.0F, 1.0F};
        input[cy * extent + (cx + 2)] = {1.0F, 0.5F, 0.25F};

        constexpr StaticArray<uint32, 2> BLADE_COUNTS{{0, 6}};
        for (const uint32 blades : BLADE_COUNTS)
        {
            const float64 rotation = blades == 6 ? math::DegreesToRadians(30.0) : 0.0;
            const renderer::CameraApertureSettings settings = MakeBenchSettings(
            {
                .FNumber = 16.0,
                .BladeCount = blades,
                .BladeRotationRadians = rotation,
                .PupilResolution = 48,
                .KernelRadius = 8,
            });

            renderer::CameraAperturePsf cpuPsf;
            renderer::CameraApertureValidation validation;
            REQUIRE(renderer::BuildCameraAperturePsf(settings, extent, extent, cpuPsf, validation) == true);
            Array<math::Vector3> cpuOutput;
            renderer::CameraApertureMetrics cpuMetrics;
            REQUIRE(renderer::ConvolveCameraApertureLinear(cpuPsf,
                                                           {input.GetData(), input.GetSize()},
                                                           extent,
                                                           extent,
                                                           cpuOutput,
                                                           cpuMetrics,
                                                           validation) == true);

            REQUIRE(gpuSession.Execute(device,
                                       surface,
                                       shaders,
                                       settings,
                                       {input.GetData(), input.GetSize()},
                                       extent,
                                       extent,
                                       validation) == Status::Ready);
            REQUIRE(gpuSession.DidResetHistoryOnLastExecute() == true);

            const BorrowedView<const math::Vector4> gpuPsf = gpuSession.GetPsf();
            REQUIRE(gpuPsf.GetSize() == cpuPsf.Intensity.GetSize());
            float64 maxPsfError = 0.0;
            for (usize index = 0; index < gpuPsf.GetSize(); ++index)
            {
                maxPsfError =
                    math::Max(maxPsfError, math::Abs(static_cast<float64>(gpuPsf[index].Z) - cpuPsf.Intensity[index]));
            }
            const BorrowedView<const math::Vector3> gpuOutput = gpuSession.GetOutput();
            const float64 maxOutputError = ComputeMaxAbsError(gpuOutput, {cpuOutput.GetData(), cpuOutput.GetSize()});
            const renderer::CameraApertureMetrics& gpuMetrics = gpuSession.GetMetrics();
            const renderer::CameraApertureGeometry& gpuGeometry = gpuSession.GetGeometry();

            std::printf("CAMERA_APERTURE_EVIDENCE extent=%ux%u blades=%u rot_deg=%.1f pitch_um=%.4f "
                        "f_number=%.1f wavelength_nm=%.1f scene_wavelength_mm=%.2f pupil_res=%u kernel_r=%u "
                        "max_psf_err=%.3e max_rgb_err=%.3e retained=%.6f edge_loss=%.6f "
                        "psf_ms=%.3f exec_ms=%.3f read_ms=%.3f scratch_bytes=%llu output_id=0x%016llx\n",
                        extent,
                        extent,
                        blades,
                        math::RadiansToDegrees(rotation),
                        gpuGeometry.PixelPitchXMetres * 1.0e6,
                        gpuGeometry.FNumber,
                        settings.SensorWavelengthMetres * 1.0e9,
                        settings.SceneComparisonWavelengthMetres * 1.0e3,
                        settings.PupilResolution,
                        settings.KernelRadiusPixels,
                        maxPsfError,
                        maxOutputError,
                        gpuMetrics.KernelRetainedEnergy,
                        gpuMetrics.FrameEdgeLossFraction,
                        static_cast<float64>(gpuMetrics.PsfBuildNanoseconds) * 1.0e-6,
                        static_cast<float64>(gpuMetrics.ExecuteNanoseconds) * 1.0e-6,
                        static_cast<float64>(gpuMetrics.ReadbackNanoseconds) * 1.0e-6,
                        static_cast<unsigned long long>(gpuMetrics.PeakScratchBytes),
                        static_cast<unsigned long long>(gpuMetrics.OutputIdentity));

            CHECK(maxPsfError <= MAX_PSF_INTENSITY_ERROR);
            CHECK(maxOutputError <= MAX_CONVOLVE_ERROR);
            CHECK(gpuMetrics.OutputIdentity != 0);
            CHECK(gpuMetrics.PeakScratchBytes > 0);
        }
    }

    // Re-running identical settings and extent reuses the cached GPU PSF without resetting history.
    Array<math::Vector3> repeatInput;
    REQUIRE(repeatInput.TryResize(usize{64} * 64, math::Vector3{1.0F, 1.0F, 1.0F}) == true);
    const renderer::CameraApertureSettings repeatSettings = MakeBenchSettings(
    {
        .FNumber = 16.0,
        .BladeCount = 6,
        .BladeRotationRadians = math::DegreesToRadians(30.0),
        .PupilResolution = 48,
        .KernelRadius = 8,
    });
    renderer::CameraApertureValidation validation;
    REQUIRE(gpuSession.Execute(device,
                               surface,
                               shaders,
                               repeatSettings,
                               {repeatInput.GetData(), repeatInput.GetSize()},
                               64,
                               64,
                               validation) == Status::Ready);
    CHECK(gpuSession.DidResetHistoryOnLastExecute() == false);
    const uint64 acceptedIdentity = gpuSession.GetMetrics().OutputIdentity;

    // Unsupported blade count rejects with concrete repair message and retains prior accepted output!
    renderer::CameraApertureSettings unsupported = repeatSettings;
    unsupported.BladeCount = 5;
    CHECK(gpuSession.Execute(device,
                             surface,
                             shaders,
                             unsupported,
                             {repeatInput.GetData(), repeatInput.GetSize()},
                             64,
                             64,
                             validation) == Status::Unsupported);
    CHECK(validation.Problem == renderer::CameraApertureProblem::UnsupportedBladeCount);
    CHECK(validation.Message.IsEmpty() == false);
    CHECK(gpuSession.HasAcceptedOutput() == true);
    CHECK(gpuSession.GetMetrics().OutputIdentity == acceptedIdentity);
}

TEST_CASE("GPU randomized-phase ensemble and equal-phase negative control match CPU oracle",
          "[renderer][gpu][reference-compute][wave-tracing][camera-aperture][ensemble]")
{
    constexpr uint32 EXTENT = 32;
    constexpr usize POINT_A = usize{16} * EXTENT + 14;
    constexpr usize POINT_B = usize{16} * EXTENT + 18;
    constexpr float64 MAX_CPU_GPU_PARITY_ERROR = 1.0e-4;
    constexpr float64 MIN_COHERENT_VIOLATION = 0.01;

    Array<math::Vector3> input;
    REQUIRE(input.TryResize(usize{EXTENT} * EXTENT, math::Vector3{0.0F, 0.0F, 0.0F}) == true);
    input[POINT_A] = {4.0F, 2.0F, 1.0F};
    input[POINT_B] = {1.0F, 0.5F, 0.25F};

    Session session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    StartComputeDevice(EXTENT, EXTENT, device, surface);
    const renderer::CameraApertureShaders shaders = GetShaders();
    renderer::CameraApertureGpuSession gpuSession;
    renderer::CameraApertureValidation validation;

    renderer::CameraApertureSettings baseSettings = MakeBenchSettings(
    {
        .FNumber = 16.0,
        .BladeCount = 6,
        .PupilResolution = 48,
        .KernelRadius = 8,
    });
    renderer::CameraAperturePsf cpuPsf;
    REQUIRE(renderer::BuildCameraAperturePsf(baseSettings, EXTENT, EXTENT, cpuPsf, validation) == true);
    Array<math::Vector3> deterministicCpu;
    renderer::CameraApertureMetrics detMetrics;
    REQUIRE(renderer::ConvolveCameraApertureLinear(cpuPsf,
                                                   {input.GetData(), input.GetSize()},
                                                   EXTENT,
                                                   EXTENT,
                                                   deterministicCpu,
                                                   detMetrics,
                                                   validation) == true);

    // Equal-phase negative control on GPU matches CPU and violates deterministic incoherent sum.
    renderer::CameraApertureSettings equalSettings = baseSettings;
    equalSettings.Mode = renderer::CameraApertureMode::EqualPhaseControl;
    Array<math::Vector3> equalCpuMean;
    Array<math::Vector3> equalCpuVar;
    renderer::CameraApertureMetrics equalCpuMetrics;
    REQUIRE(renderer::EvaluateCameraApertureEnsembleCpu(equalSettings,
                                                        cpuPsf,
                                                        {input.GetData(), input.GetSize()},
                                                        EXTENT,
                                                        EXTENT,
                                                        equalCpuMean,
                                                        equalCpuVar,
                                                        equalCpuMetrics,
                                                        validation) == true);
    REQUIRE(gpuSession.Execute(device,
                               surface,
                               shaders,
                               equalSettings,
                               {input.GetData(), input.GetSize()},
                               EXTENT,
                               EXTENT,
                               validation) == Status::Ready);
    CHECK(ComputeMaxAbsError(gpuSession.GetOutput(), {equalCpuMean.GetData(), equalCpuMean.GetSize()}) <=
          MAX_CPU_GPU_PARITY_ERROR);
    CHECK(ComputeMaxAbsError(gpuSession.GetOutput(), {deterministicCpu.GetData(), deterministicCpu.GetSize()}) >
          MIN_COHERENT_VIOLATION);

    // Seeded randomized-phase ensemble on GPU matches CPU Philox4x32-10 oracle closely.
    renderer::CameraApertureSettings ensembleSettings = baseSettings;
    ensembleSettings.Mode = renderer::CameraApertureMode::RandomizedPhaseEnsemble;
    ensembleSettings.RealizationCount = 256;
    ensembleSettings.Seed = 3803ULL;
    Array<math::Vector3> ensembleCpuMean;
    Array<math::Vector3> ensembleCpuVar;
    renderer::CameraApertureMetrics ensembleCpuMetrics;
    REQUIRE(renderer::EvaluateCameraApertureEnsembleCpu(ensembleSettings,
                                                        cpuPsf,
                                                        {input.GetData(), input.GetSize()},
                                                        EXTENT,
                                                        EXTENT,
                                                        ensembleCpuMean,
                                                        ensembleCpuVar,
                                                        ensembleCpuMetrics,
                                                        validation) == true);
    REQUIRE(gpuSession.Execute(device,
                               surface,
                               shaders,
                               ensembleSettings,
                               {input.GetData(), input.GetSize()},
                               EXTENT,
                               EXTENT,
                               validation) == Status::Ready);
    const float64 parityError =
        ComputeMaxAbsError(gpuSession.GetOutput(), {ensembleCpuMean.GetData(), ensembleCpuMean.GetSize()});
    CAPTURE(parityError);
    CHECK(parityError <= MAX_CPU_GPU_PARITY_ERROR);
    std::printf("CAMERA_APERTURE_ENSEMBLE seed=%llu realizations=%u gpu_cpu_max_err=%.3e output_id=0x%016llx\n",
                static_cast<unsigned long long>(ensembleSettings.Seed),
                ensembleSettings.RealizationCount,
                parityError,
                static_cast<unsigned long long>(gpuSession.GetMetrics().OutputIdentity));
}

TEST_CASE("Cooked Wave Tracing graph feeds raw linear capture into camera aperture diffraction and bypass",
          "[renderer][gpu][reference-compute][wave-tracing][camera-aperture][graph]")
{
    constexpr uint32 EXTENT = 16;
    constexpr usize QUAD_VERTICES = 4;
    constexpr usize QUAD_INDICES = 6;
    constexpr usize ITEM_COUNT = 1;
    constexpr usize CAMERA_COUNT = 1;

    Session session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    StartComputeDevice(EXTENT, EXTENT, device, surface);

    renderer::RenderGraphPackage package;
    LoadWaveScenePackage(package);
    const renderer::RenderGraphPlan plan = package.GetPlan();
    const renderer::RenderGraphPrograms programs = package.GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                                                       ludus::shaders::renderer_composite::Fragment());
    REQUIRE(plan.Passes.GetSize() >= 2);

    // Simple emissive patch seen directly by the Wave Tracing graph (unfiltered scene linear output).
    const StaticArray<math::Vector3, QUAD_VERTICES> quadWorld{{{-1, -1, 0}, {1, -1, 0}, {-1, 1, 0}, {1, 1, 0}}};
    const StaticArray<uint32, QUAD_INDICES> indices{{0, 1, 2, 1, 3, 2}};
    StaticArray<renderer::RenderGraphMesh, ITEM_COUNT> meshes;
    meshes[0].Geometry = {quadWorld.GetData(), quadWorld.GetSize(), indices.GetData(), indices.GetSize()};
    StaticArray<renderer::RenderGraphItem, ITEM_COUNT> items;
    items[0].SourceId = 1;
    items[0].Material.Color = {1, 1, 1, 1};
    StaticArray<renderer::ViewDescription, CAMERA_COUNT> cameras;
    cameras[0].OrthographicCamera = true;
    cameras[0].WorldToClip.Columns[0].X = 1.0F;
    cameras[0].WorldToClip.Columns[1].Y = 1.0F;
    cameras[0].WorldToClip.Columns[2].Z = -0.5F;
    cameras[0].WorldToClip.Columns[3].Z = 1.0F;
    renderer::SceneShaderInputs inputs;

    renderer::RenderGraphCapture capture;
    renderer::RenderGraphCaptureSettings captureSettings;
    captureSettings.Output = plan.Passes[1].Color; // Optical wave output (pre-ToneMap linear accumulation).
    captureSettings.TargetSamples = 1;
    const Status started = capture.Start(device, surface, plan, programs, EXTENT, EXTENT, captureSettings);
    REQUIRE((started == Status::Ready || started == Status::Pending));
    const uint64 initStart = time::NowTicks();
    while (capture.GetPhase() == renderer::RenderGraphCapturePhase::Initializing &&
           time::NowTicks() - initStart < COLD_TIMEOUT_NS)
    {
        capture.Service();
        threading::SleepFor(POLL_INTERVAL);
    }
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::AwaitingScene);
    const Status submitted = capture.SubmitScene({meshes.GetData(), ITEM_COUNT},
                                                 {items.GetData(), ITEM_COUNT},
                                                 {cameras.GetData(), CAMERA_COUNT},
                                                 1,
                                                 &inputs);
    REQUIRE((submitted == Status::Ready || submitted == Status::Pending));
    const uint64 runStart = time::NowTicks();
    while (capture.GetPhase() != renderer::RenderGraphCapturePhase::Complete &&
           capture.GetPhase() != renderer::RenderGraphCapturePhase::Failed &&
           time::NowTicks() - runStart < COLD_TIMEOUT_NS)
    {
        capture.Service();
        threading::SleepFor(POLL_INTERVAL);
    }
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
    const BorrowedView<const renderer::RenderGraphCapturePixel> rawPixels = capture.GetPixels();
    REQUIRE(rawPixels.GetSize() == usize{EXTENT} * EXTENT);

    Array<math::Vector3> linearInput;
    REQUIRE(linearInput.TryResize(rawPixels.GetSize()) == true);
    for (usize index = 0; index < rawPixels.GetSize(); ++index)
    {
        linearInput[index] = rawPixels[index].Mean;
    }

    const renderer::CameraApertureShaders shaders = GetShaders();
    renderer::CameraApertureGpuSession gpuSession;
    renderer::CameraApertureValidation validation;

    // 1. Explicit bypass leaves raw linear output bit-identical.
    renderer::CameraApertureSettings bypass;
    REQUIRE(gpuSession.Execute(device,
                               surface,
                               shaders,
                               bypass,
                               {linearInput.GetData(), linearInput.GetSize()},
                               EXTENT,
                               EXTENT,
                               validation) == Status::Ready);
    CHECK(ComputeMaxAbsError(gpuSession.GetOutput(), {linearInput.GetData(), linearInput.GetSize()}) == 0.0);

    // 2. Active circular diffraction filters raw linear pixels before exposure/ToneMap.
    const renderer::CameraApertureSettings active = MakeBenchSettings(
    {
        .FNumber = 16.0,
        .PupilResolution = 32,
        .KernelRadius = 4,
        .PixelSubsamples = 2,
    });
    REQUIRE(gpuSession.Execute(device,
                               surface,
                               shaders,
                               active,
                               {linearInput.GetData(), linearInput.GetSize()},
                               EXTENT,
                               EXTENT,
                               validation) == Status::Ready);
    REQUIRE(gpuSession.DidResetHistoryOnLastExecute() == true);
    CHECK(gpuSession.GetMetrics().KernelRetainedEnergy > 0.0);
    // Apply ToneMap once afterwards using the renderer's canonical tone-mapping helper.
    for (usize index = 0; index < gpuSession.GetOutput().GetSize(); ++index)
    {
        const math::Vector3 displayRgb =
            renderer::ApplyToneCurve(renderer::ToneCurve::Reinhard, gpuSession.GetOutput()[index]);
        CHECK(math::IsFinite(displayRgb) == true);
    }
}
