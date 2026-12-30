#include "renderer_composite.h"
#include "wave_camera_aperture_convolve.h"
#include "wave_camera_aperture_ensemble.h"
#include "wave_camera_aperture_psf.h"

#include <ludus/foundation/containers/array.hpp>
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

#include <cstdio>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace threading = ludus::foundation::threading;
using Status = rhi::RasterStatus;

constexpr int EXIT_SKIP = 77;
constexpr uint64 TIMEOUT_NS = uint64{120} * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Milliseconds(1);
constexpr float64 MAX_PARITY_ERROR = 1.0e-4;
constexpr float64 FOCAL_LENGTH_METRES = 0.05;
constexpr float64 GATE_EXTENT_METRES = 0.00012;

[[nodiscard]] renderer::CameraApertureSettings
MakeSettings(float64 fNumber, uint32 bladeCount, float64 rotationRadians) noexcept
{
    renderer::CameraApertureSettings settings;
    settings.Mode = renderer::CameraApertureMode::IntensityMean;
    settings.FocalLengthMetres = FOCAL_LENGTH_METRES;
    settings.ApertureDiameterMetres = FOCAL_LENGTH_METRES / fNumber;
    settings.GateWidthMetres = GATE_EXTENT_METRES;
    settings.GateHeightMetres = GATE_EXTENT_METRES;
    settings.BladeCount = bladeCount;
    settings.BladeRotationRadians = rotationRadians;
    settings.SensorWavelengthMetres = renderer::DEFAULT_CAMERA_APERTURE_WAVELENGTH_METRES;
    settings.SceneComparisonWavelengthMetres = 0.005;
    settings.PupilResolution = 48;
    settings.KernelRadiusPixels = 8;
    settings.PixelSubsamples = 1;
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

[[nodiscard]] bool
LoadPackage(const char* directoryPath, const char* packageName, renderer::RenderGraphPackage& outPackage)
{
    filesystem::Directory directory;
    if (directory.Open(directoryPath).Succeeded() == false)
    {
        return false;
    }
    filesystem::File file;
    if (directory.OpenRead(packageName, file).Succeeded() == false)
    {
        return false;
    }
    Array<uint8> bytes;
    if (bytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return false;
    }
    if (file.ReadAt(0, {bytes.GetData(), bytes.GetSize()}).BytesRead != bytes.GetSize())
    {
        return false;
    }
    return outPackage.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        std::fprintf(stderr, "Usage: %s <package-dir> <package-file>\n", argc > 0 ? argv[0] : "consumer");
        return 2;
    }
    rhi::Shutdown();
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    description.Required.PortableRaster = true;
    constexpr uint32 GRAPH_EXTENT = 16;
    const rhi::DeviceStatus created =
        rhi::CreateDevice({}, { .Width = GRAPH_EXTENT, .Height = GRAPH_EXTENT }, description, device, surface);
    if (created != rhi::DeviceStatus::Ready)
    {
        if (rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
        {
            std::printf("[capability-unavailable:compute-storage] No compute adapter available\n");
            return EXIT_SKIP;
        }
        std::fprintf(stderr, "CreateDevice failed\n");
        return 1;
    }

    renderer::RenderGraphPackage package;
    if (LoadPackage(argv[1], argv[2], package) == false)
    {
        std::fprintf(stderr, "Failed to load cooked wave_tracing runtime package\n");
        rhi::Shutdown();
        return 1;
    }

    const renderer::RenderGraphPlan plan = package.GetPlan();
    const renderer::RenderGraphPrograms programs = package.GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                                                       ludus::shaders::renderer_composite::Fragment());

    const StaticArray<math::Vector3, 4> quadWorld{{{-1, -1, 0}, {1, -1, 0}, {-1, 1, 0}, {1, 1, 0}}};
    const StaticArray<uint32, 6> indices{{0, 1, 2, 1, 3, 2}};
    StaticArray<renderer::RenderGraphMesh, 1> meshes;
    meshes[0].Geometry = {quadWorld.GetData(), quadWorld.GetSize(), indices.GetData(), indices.GetSize()};
    StaticArray<renderer::RenderGraphItem, 1> items;
    items[0].SourceId = 1;
    items[0].Material.Color = {1, 1, 1, 1};
    StaticArray<renderer::ViewDescription, 1> cameras;
    cameras[0].OrthographicCamera = true;
    cameras[0].WorldToClip.Columns[0].X = 1.0F;
    cameras[0].WorldToClip.Columns[1].Y = 1.0F;
    cameras[0].WorldToClip.Columns[2].Z = -0.5F;
    cameras[0].WorldToClip.Columns[3].Z = 1.0F;
    renderer::SceneShaderInputs inputs;

    renderer::RenderGraphCapture capture;
    renderer::RenderGraphCaptureSettings captureSettings;
    captureSettings.Output = plan.Passes[1].Color;
    captureSettings.TargetSamples = 1;
    Status status = capture.Start(device, surface, plan, programs, GRAPH_EXTENT, GRAPH_EXTENT, captureSettings);
    if (status != Status::Ready && status != Status::Pending)
    {
        std::fprintf(stderr, "RenderGraphCapture::Start failed\n");
        rhi::Shutdown();
        return 1;
    }
    const uint64 initStart = time::NowTicks();
    while (capture.GetPhase() == renderer::RenderGraphCapturePhase::Initializing &&
           time::NowTicks() - initStart < TIMEOUT_NS)
    {
        capture.Service();
        threading::SleepFor(POLL_INTERVAL);
    }
    if (capture.GetPhase() != renderer::RenderGraphCapturePhase::AwaitingScene)
    {
        std::fprintf(stderr, "RenderGraphCapture failed to initialize\n");
        rhi::Shutdown();
        return 1;
    }
    status = capture.SubmitScene({meshes.GetData(), 1}, {items.GetData(), 1}, {cameras.GetData(), 1}, 1, &inputs);
    if (status != Status::Ready && status != Status::Pending)
    {
        std::fprintf(stderr, "RenderGraphCapture::SubmitScene failed\n");
        rhi::Shutdown();
        return 1;
    }
    const uint64 runStart = time::NowTicks();
    while (capture.GetPhase() != renderer::RenderGraphCapturePhase::Complete &&
           capture.GetPhase() != renderer::RenderGraphCapturePhase::Failed && time::NowTicks() - runStart < TIMEOUT_NS)
    {
        capture.Service();
        threading::SleepFor(POLL_INTERVAL);
    }
    if (capture.GetPhase() != renderer::RenderGraphCapturePhase::Complete)
    {
        std::fprintf(stderr, "RenderGraphCapture did not complete\n");
        rhi::Shutdown();
        return 1;
    }

    const BorrowedView<const renderer::RenderGraphCapturePixel> raw = capture.GetPixels();
    Array<math::Vector3> graphLinear;
    if (graphLinear.TryResize(raw.GetSize()) == false)
    {
        rhi::Shutdown();
        return 1;
    }
    for (usize index = 0; index < raw.GetSize(); ++index)
    {
        graphLinear[index] = raw[index].Mean;
    }

    const renderer::CameraApertureShaders shaders
    {
        .Psf = ludus::shaders::wave_camera_aperture_psf::Compute(),
        .Convolve = ludus::shaders::wave_camera_aperture_convolve::Compute(),
        .Ensemble = ludus::shaders::wave_camera_aperture_ensemble::Compute(),
    };
    renderer::CameraApertureGpuSession session;
    renderer::CameraApertureValidation validation;

    // 1. Explicit bypass leaves cooked graph linear output unchanged.
    renderer::CameraApertureSettings bypass;
    if (session.Execute(device,
                        surface,
                        shaders,
                        bypass,
                        {graphLinear.GetData(), graphLinear.GetSize()},
                        GRAPH_EXTENT,
                        GRAPH_EXTENT,
                        validation) != Status::Ready ||
        ComputeMaxAbsError(session.GetOutput(), {graphLinear.GetData(), graphLinear.GetSize()}) != 0.0)
    {
        std::fprintf(stderr, "Bypass check failed\n");
        rhi::Shutdown();
        return 1;
    }

    // 2. Active circular and rotated-hexagonal GPU vs CPU parity checks at two extents.
    constexpr StaticArray<uint32, 2> EXTENTS{{32, 64}};
    for (const uint32 extent : EXTENTS)
    {
        Array<math::Vector3> bench;
        if (bench.TryResize(usize{extent} * extent, math::Vector3{0.0F, 0.0F, 0.0F}) == false)
        {
            rhi::Shutdown();
            return 1;
        }
        const usize center = usize{extent / 2} * extent + (extent / 2);
        bench[center - 2] = {4.0F, 2.0F, 1.0F};
        bench[center + 2] = {1.0F, 0.5F, 0.25F};

        constexpr StaticArray<uint32, 2> BLADES{{0, 6}};
        for (const uint32 blades : BLADES)
        {
            const float64 rotation = blades == 6 ? math::DegreesToRadians(30.0) : 0.0;
            const renderer::CameraApertureSettings settings = MakeSettings(16.0, blades, rotation);
            renderer::CameraAperturePsf cpuPsf;
            Array<math::Vector3> cpuOut;
            renderer::CameraApertureMetrics cpuMetrics;
            if (renderer::BuildCameraAperturePsf(settings, extent, extent, cpuPsf, validation) == false ||
                renderer::ConvolveCameraApertureLinear(cpuPsf,
                                                       {bench.GetData(), bench.GetSize()},
                                                       extent,
                                                       extent,
                                                       cpuOut,
                                                       cpuMetrics,
                                                       validation) == false)
            {
                std::fprintf(stderr, "CPU oracle failed: %s\n", validation.Message.GetData());
                rhi::Shutdown();
                return 1;
            }
            if (session.Execute(device,
                                surface,
                                shaders,
                                settings,
                                {bench.GetData(), bench.GetSize()},
                                extent,
                                extent,
                                validation) != Status::Ready)
            {
                std::fprintf(stderr, "GPU execute failed: %s\n", validation.Message.GetData());
                rhi::Shutdown();
                return 1;
            }
            const float64 maxErr = ComputeMaxAbsError(session.GetOutput(), {cpuOut.GetData(), cpuOut.GetSize()});
            if (session.DidResetHistoryOnLastExecute() == false || maxErr > MAX_PARITY_ERROR)
            {
                std::fprintf(stderr, "Parity or history-reset check failed (err=%.3e)\n", maxErr);
                rhi::Shutdown();
                return 1;
            }
            std::printf("SDK_CAMERA_APERTURE extent=%ux%u blades=%u rot_deg=%.1f pitch_um=%.4f max_err=%.3e "
                        "scratch=%llu output_id=0x%016llx\n",
                        extent,
                        extent,
                        blades,
                        math::RadiansToDegrees(rotation),
                        session.GetGeometry().PixelPitchXMetres * 1.0e6,
                        maxErr,
                        static_cast<unsigned long long>(session.GetMetrics().PeakScratchBytes),
                        static_cast<unsigned long long>(session.GetMetrics().OutputIdentity));
        }
    }

    // 3. Unsupported blade count keeps prior output intact.
    const uint64 retainedId = session.GetMetrics().OutputIdentity;
    Array<math::Vector3> dummy;
    if (dummy.TryResize(usize{64} * 64, math::Vector3{0.0F, 0.0F, 0.0F}) == false)
    {
        rhi::Shutdown();
        return 1;
    }
    renderer::CameraApertureSettings unsupported = MakeSettings(16.0, 5, 0.0);
    if (session.Execute(device,
                        surface,
                        shaders,
                        unsupported,
                        {dummy.GetData(), dummy.GetSize()},
                        64,
                        64,
                        validation) != Status::Unsupported ||
        validation.Problem != renderer::CameraApertureProblem::UnsupportedBladeCount ||
        session.GetMetrics().OutputIdentity != retainedId)
    {
        std::fprintf(stderr, "Unsupported retention check failed\n");
        rhi::Shutdown();
        return 1;
    }

    // 4. Verify single ToneMap pass afterwards succeeds cleanly.
    const math::Vector3 mapped = renderer::ApplyToneCurve(renderer::ToneCurve::Reinhard, session.GetOutput()[0]);
    if (math::IsFinite(mapped) == false)
    {
        std::fprintf(stderr, "ToneMap output not finite\n");
        rhi::Shutdown();
        return 1;
    }

    std::printf("SDK wave camera aperture passed true\n");
    rhi::Shutdown();
    return 0;
}
