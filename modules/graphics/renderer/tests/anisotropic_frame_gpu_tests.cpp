// Tangent frames and highlight moments of anisotropic GGX on controlled surfaces (issue 3139), for the CPU oracle and
// the GPU reference path tracer. anisotropic_surface_oracle.h computes every expected frame, response and moment in
// binary64 without calling the renderer.
#include "anisotropic_frame_probe.h"
#include "anisotropic_surface_oracle.h"
#include "compute_buffer_probe.h"
#include "renderer_authored.h"
#include "renderer_authored_shadow.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_output.h"
#include "renderer_reference.h"
#include "renderer_reference_reduce.h"
#include "renderer_shadow.h"

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/base/types.h>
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

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdio>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace format = ludus::content::scene_format;
namespace oracle = ludus::renderer_tests;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;

constexpr usize REFERENCE_BUDGET_BYTES = usize{128} * 1024 * 1024;
constexpr uint32 CPU_TILE_PIXELS = 256;
/// The wide axis lies along the brush frame's tangent, as the glTF profile resolves it.
constexpr oracle::DistributionWidths BRUSH_WIDTHS{0.4, 0.15};
constexpr oracle::DistributionWidths EQUAL_WIDTHS{0.25, 0.25};
/// Every probe is viewed so that its mirror direction is +Z. One gradient set then resolves each lobe without
/// cancelling a large mean, and its first and second axes are world X and Y.
constexpr math::Vector3d MIRROR_WORLD{0, 0, 1};
constexpr math::Vector3d FIRST_AXIS_WORLD{1, 0, 0};
constexpr math::Vector3d SECOND_AXIS_WORLD{0, 1, 0};

/// One point of a controlled surface with its independently derived shading frame.
struct SurfaceProbe final
{
    math::Vector3d PositionWorld{};
    math::Vector3d GeometricNormalWorld{};
    oracle::BrushFrame Frame{};
    oracle::DistributionWidths Widths = BRUSH_WIDTHS;

    /// The view whose mirror direction about the shading normal is MIRROR_WORLD.
    [[nodiscard]] math::Vector3d GetViewWorld() const
    {
        return oracle::NormalizeAnisotropyProbe(Frame.NormalWorld * (2 * math::Dot(Frame.NormalWorld, MIRROR_WORLD)) -
                                                MIRROR_WORLD);
    }
};

/// A binary64 point of a texture chart or a flat patch.
struct PlanePoint final
{
    float64 X = 0;
    float64 Y = 0;
};

struct BrushMaterial final
{
    oracle::DistributionWidths Widths = BRUSH_WIDTHS;
    /// Counterclockwise from the authored tangent toward the signed bitangent.
    float64 RotationRadians = 0;
    bool HasNormalMap = false;
};

struct SurfaceMesh final
{
    Array<math::Vector3> PositionsWorld;
    Array<math::Vector3> NormalsWorld;
    Array<math::Vector4> TangentsWorld;
    Array<math::Vector2> Texcoords;
    Array<uint32> Indices;
    BrushMaterial Material;

    void AddVertex(math::Vector3d positionWorld, const oracle::BrushFrame& authored, math::Vector2 uv)
    {
        const float32 handedness =
            math::Dot(math::Cross(authored.NormalWorld, authored.TangentWorld), authored.BitangentWorld) < 0 ? -1.0F
                                                                                                             : 1.0F;
        const math::Vector3 tangentWorld = oracle::ConvertAnisotropyProbe(authored.TangentWorld);
        REQUIRE(PositionsWorld.TryAdd(oracle::ConvertAnisotropyProbe(positionWorld)) == true);
        REQUIRE(NormalsWorld.TryAdd(oracle::ConvertAnisotropyProbe(authored.NormalWorld)) == true);
        REQUIRE(TangentsWorld.TryAdd({tangentWorld.X, tangentWorld.Y, tangentWorld.Z, handedness}) == true);
        REQUIRE(Texcoords.TryAdd(uv) == true);
    }
    void AddTriangle(uint32 first, uint32 second, uint32 third)
    {
        REQUIRE(Indices.TryAdd(first) == true);
        REQUIRE(Indices.TryAdd(second) == true);
        REQUIRE(Indices.TryAdd(third) == true);
    }
};

struct ReferenceSession final
{
    renderer::Renderer Renderer;
    renderer::MaterialProgram Program;
    renderer::Snapshot Snapshot;
};

/// The CPU oracle and the GPU path tracer on one device, over one scene.
struct PairedSurfaces final
{
    PairedSurfaces()
    {
        rhi::Shutdown();
    }
    ~PairedSurfaces()
    {
        rhi::Shutdown();
    }
    PairedSurfaces(const PairedSurfaces&) = delete;
    PairedSurfaces& operator=(const PairedSurfaces&) = delete;

    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
};

template <typename Poll>
void RequireReady(Poll poll)
{
    REQUIRE(oracle::WaitForGpu(poll, Status::Pending) == Status::Ready);
}

bool TryStartDevice(PairedSurfaces& inoutPair)
{
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    const rhi::DeviceStatus started = rhi::CreateDevice({},
                                                        {
                                                            .Width = oracle::HEADLESS_EXTENT_PIXELS,
                                                            .Height = oracle::HEADLESS_EXTENT_PIXELS,
                                                        },
                                                        description,
                                                        inoutPair.Device,
                                                        inoutPair.Surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        return false;
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    return true;
}

void PrepareSession(rhi::DeviceHandle device, renderer::ReferenceTraversal traversal, ReferenceSession& inoutSession)
{
    renderer::Renderer& target = inoutSession.Renderer;
    REQUIRE(target.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            Status::Ready);
    renderer::ReferenceRenderingOptions options;
    options.Traversal = traversal;
    options.CpuByteBudget = REFERENCE_BUDGET_BYTES;
    options.GpuByteBudget = REFERENCE_BUDGET_BYTES;
    options.TilePixels = CPU_TILE_PIXELS;
    REQUIRE((traversal == renderer::ReferenceTraversal::CpuOracle
                 ? target.EnableReferenceRendering({}, options)
                 : target.EnableReferenceRendering(shaders::renderer_reference::Compute(),
                                                   shaders::renderer_reference_reduce::Compute(),
                                                   options)) == Status::Ready);
    REQUIRE(target.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            Status::Ready);
    REQUIRE(target.InitializeLighting(shaders::renderer_output::Vertex(),
                                      shaders::renderer_output::Fragment(),
                                      shaders::renderer_shadow::Fragment()) == Status::Ready);
    REQUIRE(oracle::IsAccepted(target.PrewarmLitProgram(shaders::renderer_authored::Vertex(),
                                                        shaders::renderer_authored::Fragment(),
                                                        shaders::renderer_authored_shadow::Fragment(),
                                                        inoutSession.Program)) == true);
    RequireReady([&] { return target.GetStatus(inoutSession.Program); });
}

void BuildSnapshot(ReferenceSession& inoutSession, const Array<SurfaceMesh>& surfaces, rhi::TextureHandle normalMap)
{
    renderer::Renderer& target = inoutSession.Renderer;
    Array<renderer::SceneItem> items;
    REQUIRE(items.TryResize(surfaces.GetSize()) == true);
    for (usize index = 0; index < surfaces.GetSize(); ++index)
    {
        const SurfaceMesh& surface = surfaces[index];
        renderer::MeshDescription geometry;
        geometry.Positions = surface.PositionsWorld.GetData();
        geometry.VertexCount = surface.PositionsWorld.GetSize();
        geometry.Indices = surface.Indices.GetData();
        geometry.IndexCount = surface.Indices.GetSize();
        geometry.Normals = surface.NormalsWorld.GetData();
        geometry.Texcoords = surface.Texcoords.GetData();
        geometry.Tangents = {surface.TangentsWorld.GetData(), surface.TangentsWorld.GetSize()};
        renderer::Mesh mesh;
        REQUIRE(oracle::IsAccepted(target.CreateMesh(geometry, mesh)) == true);
        RequireReady([&] { return target.GetStatus(mesh); });

        renderer::LitMaterialDescription description;
        description.Surface.Tint = {1, 1, 1, 1};
        description.Metallic = 1;
        description.AreAuthoredInputsEnabled = true;
        description.Scattering.Model = format::MaterialModel::AnisotropicMetal;
        description.Scattering.AlphaU = static_cast<float32>(surface.Material.Widths.X);
        description.Scattering.AlphaV = static_cast<float32>(surface.Material.Widths.Y);
        description.Scattering.CoatingThickness = static_cast<float32>(surface.Material.RotationRadians / math::kTau);
        if (surface.Material.HasNormalMap == true)
        {
            description.SurfaceMap = normalMap;
            description.Surface.Sampler.Filter = rhi::RasterFilter::Linear;
            description.Surface.Sampler.U = rhi::RasterAddress::Clamp;
            description.Surface.Sampler.V = rhi::RasterAddress::Clamp;
        }
        renderer::MaterialVersion material;
        renderer::LightSelection selection;
        const Status created = target.CreateLitMaterial(inoutSession.Program, description, material, selection);
        CAPTURE(index, static_cast<uint32>(created));
        REQUIRE(oracle::IsAccepted(created) == true);
        RequireReady([&] { return target.GetStatus(material); });
        items[index].Geometry = mesh;
        items[index].Surface = material;
        items[index].SourceId = index + 1;
    }
    REQUIRE(target.CreateSnapshot(items.GetData(), items.GetSize(), inoutSession.Snapshot) == Status::Ready);
}

void CapturePixels(ReferenceSession& inoutSession,
                   const renderer::ReferenceCaptureDescription& description,
                   rhi::SurfaceHandle surface,
                   Array<renderer::ReferencePixel>& outPixels)
{
    renderer::Renderer& target = inoutSession.Renderer;
    renderer::ReferenceCapture capture;
    const Status begun = target.BeginReferenceCapture(inoutSession.Snapshot, description, capture);
    CAPTURE(static_cast<uint32>(begun));
    REQUIRE(oracle::IsAccepted(begun) == true);
    renderer::ReferenceCaptureInfo info;
    REQUIRE(target.GetReferenceCaptureInfo(capture, info) == Status::Ready);
    const bool shouldYield = info.Traversal != renderer::ReferenceTraversal::CpuOracle;
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    Status status = Status::Pending;
    while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        status = target.AdvanceReferenceCapture(capture, surface);
        if (shouldYield == true)
        {
            threading::SleepFor(time::Milliseconds(1));
        }
    }
    REQUIRE(target.GetReferenceCaptureInfo(capture, info) == Status::Ready);
    CAPTURE(info.Traversal, info.Failure, info.FailurePixel, info.CommittedSamples);
    REQUIRE(status == Status::Ready);
    CHECK(info.InvalidContributions == 0);
    REQUIRE(outPixels.TryResize(usize{description.Width} * description.Height) == true);
    REQUIRE(target.CopyReferencePixels(capture, outPixels.GetData(), outPixels.GetSize()) == Status::Ready);
    REQUIRE(target.Release(capture) == Status::Ready);
}

/// Aim every pixel of column `probe` at that probe along its view.
void AimProbeRays(const Array<SurfaceProbe>& probes, uint32 rowCount, Array<renderer::ReferenceProbeRay>& outRays)
{
    constexpr float64 SENSOR_DISTANCE_METERS = 0.5;
    REQUIRE(outRays.TryResize(probes.GetSize() * rowCount) == true);
    for (usize index = 0; index < outRays.GetSize(); ++index)
    {
        const SurfaceProbe& probe = probes[index % probes.GetSize()];
        const math::Vector3d viewWorld = probe.GetViewWorld();
        outRays[index] = {oracle::ConvertAnisotropyProbe(probe.PositionWorld + viewWorld * SENSOR_DISTANCE_METERS),
                          oracle::ConvertAnisotropyProbe(-viewWorld)};
    }
}

renderer::ReferenceCaptureDescription MakeProbeCapture(const Array<renderer::ReferenceProbeRay>& rays, usize probeCount)
{
    renderer::ReferenceCaptureDescription capture;
    capture.OrthographicCamera = true;
    capture.Width = static_cast<uint32>(probeCount);
    capture.Height = static_cast<uint32>(rays.GetSize() / probeCount);
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.ProbeRays = {rays.GetData(), rays.GetSize()};
    return capture;
}

/// Directional lights swept about the shared mirror direction, along, across and oblique to the brushes.
constexpr usize LIGHT_COUNT = 7;
constexpr StaticArray<math::Vector3d, LIGHT_COUNT> LIGHTS_WORLD{{
    {0, 0, 1},
    {0.25, 0, 1},
    {-0.3, 0.05, 1},
    {0.05, 0.25, 1},
    {0, -0.3, 1},
    {0.2, 0.2, 1},
    {-0.2, 0.25, 1},
}};
using LightResponses = StaticArray<float64, LIGHT_COUNT>;

/// The raw response f cos(theta) of each probe under one unit light, from one deterministic sample per pixel.
void CaptureLightSweep(ReferenceSession& inoutSession,
                       rhi::SurfaceHandle surface,
                       const Array<SurfaceProbe>& probes,
                       Array<LightResponses>& outResponses)
{
    Array<renderer::ReferenceProbeRay> rays;
    AimProbeRays(probes, 1, rays);
    renderer::ReferenceCaptureDescription capture = MakeProbeCapture(rays, probes.GetSize());
    capture.LightSampling = renderer::ReferenceLightSampling::SeparateDirectional;
    REQUIRE(outResponses.TryResize(probes.GetSize()) == true);
    for (usize lightIndex = 0; lightIndex < LIGHT_COUNT; ++lightIndex)
    {
        renderer::DirectLight light;
        light.SourceId = 1;
        light.Kind = renderer::LightKind::Directional;
        light.Direction = -oracle::ConvertAnisotropyProbe(oracle::NormalizeAnisotropyProbe(LIGHTS_WORLD[lightIndex]));
        light.Color = {1, 1, 1};
        light.Intensity = 1;
        capture.Lights = &light;
        capture.LightCount = 1;
        Array<renderer::ReferencePixel> pixels;
        CapturePixels(inoutSession, capture, surface, pixels);
        for (usize probe = 0; probe < probes.GetSize(); ++probe)
        {
            outResponses[probe][lightIndex] = static_cast<float64>(pixels[probe].Direct.X);
        }
    }
}

/// Fit the brush angle that the evaluated responses imply, by Gauss-Newton on relative residuals of the independent
/// lobe. Returns the angle from the analytic frame in degrees.
float64 RecoverEvaluatedAngleDegrees(const SurfaceProbe& probe, const LightResponses& measured)
{
    constexpr usize ITERATIONS = 8;
    constexpr float64 STEP_RADIANS = 1e-4;
    const math::Vector3d viewWorld = probe.GetViewWorld();
    const auto evaluate = [&](float64 angleRadians, usize light) {
        return oracle::EvaluateWhiteLobe(probe.Widths,
                                         oracle::RotateBrush(probe.Frame, angleRadians),
                                         viewWorld,
                                         oracle::NormalizeAnisotropyProbe(LIGHTS_WORLD[light]));
    };
    float64 angleRadians = 0;
    for (usize iteration = 0; iteration < ITERATIONS; ++iteration)
    {
        float64 projection = 0;
        float64 curvature = 0;
        for (usize light = 0; light < LIGHT_COUNT; ++light)
        {
            const float64 expected = evaluate(angleRadians, light);
            const float64 slope =
                (evaluate(angleRadians + STEP_RADIANS, light) - evaluate(angleRadians - STEP_RADIANS, light)) /
                (2 * STEP_RADIANS * expected);
            projection += slope * (measured[light] / expected - 1);
            curvature += slope * slope;
        }
        REQUIRE(curvature > 0);
        angleRadians += projection / curvature;
    }
    return angleRadians * oracle::DEGREES_PER_RADIAN;
}

const char* GetTraversalName(bool isGpu)
{
    return isGpu == true ? "GPU" : "CPU";
}

/// Compare every probe's evaluated responses and implied brush angle with the independent frame.
void CheckEvaluatedFrames(const char* name,
                          bool isGpu,
                          const Array<SurfaceProbe>& probes,
                          const Array<LightResponses>& measured)
{
    constexpr float64 RESPONSE_TOLERANCE = 0.002;
    constexpr float64 ANGLE_TOLERANCE_DEGREES = 0.05;
    float64 worstResponse = 0;
    float64 worstAngleDegrees = 0;
    for (usize index = 0; index < probes.GetSize(); ++index)
    {
        const SurfaceProbe& probe = probes[index];
        for (usize light = 0; light < LIGHT_COUNT; ++light)
        {
            const float64 expected = oracle::EvaluateWhiteLobe(probe.Widths,
                                                               probe.Frame,
                                                               probe.GetViewWorld(),
                                                               oracle::NormalizeAnisotropyProbe(LIGHTS_WORLD[light]));
            const float64 error = std::abs(measured[index][light] / expected - 1);
            CAPTURE(name, isGpu, index, light, expected, measured[index][light]);
            CHECK(error <= RESPONSE_TOLERANCE);
            worstResponse = math::Max(worstResponse, error);
        }
        if (probe.Widths.X != probe.Widths.Y)
        {
            const float64 angleDegrees = RecoverEvaluatedAngleDegrees(probe, measured[index]);
            CAPTURE(name, isGpu, index, angleDegrees);
            CHECK(std::abs(angleDegrees) <= ANGLE_TOLERANCE_DEGREES);
            worstAngleDegrees = math::Max(worstAngleDegrees, std::abs(angleDegrees));
        }
    }
    std::printf("[anisotropic-frame] %s %s evaluation: response %.2e, axis %.4f deg\n",
                name,
                GetTraversalName(isGpu),
                worstResponse,
                worstAngleDegrees);
}

/// Three linear gradients per environment map, one in each colour channel.
enum class GradientSet : uint8
{
    /// 1, (1 + x) / 2 and (1 + y) / 2.
    ConstantAndLinear,
    /// x^2, y^2 and (x + y)^2 / 2. A sum of squares stays nonnegative without a constant offset to subtract.
    SecondOrder,
};

math::Vector3d EvaluateGradients(GradientSet set, math::Vector3d directionWorld)
{
    const float64 first = math::Dot(directionWorld, FIRST_AXIS_WORLD);
    const float64 second = math::Dot(directionWorld, SECOND_AXIS_WORLD);
    if (set == GradientSet::ConstantAndLinear)
    {
        return {1, 0.5 * (1 + first), 0.5 * (1 + second)};
    }
    const float64 firstSquared = first * first;
    const float64 secondSquared = second * second;
    return {firstSquared, secondSquared, 0.5 * (firstSquared + secondSquared) + first * second};
}

void CreateGradientMap(rhi::DeviceHandle device, GradientSet set, renderer::EnvironmentMap& outEnvironment)
{
    constexpr uint32 WIDTH = 1024;
    constexpr uint32 HEIGHT = 512;
    constexpr uint32 PREFILTER_WIDTH = 16;
    constexpr uint32 PREFILTER_SAMPLES = 16;
    Array<math::Vector4> texels;
    REQUIRE(texels.TryResize(usize{WIDTH} * HEIGHT) == true);
    for (uint32 row = 0; row < HEIGHT; ++row)
    {
        const float64 polar = math::kPi * (row + 0.5) / HEIGHT;
        for (uint32 column = 0; column < WIDTH; ++column)
        {
            // Equirectangular rows run from +Y; longitude turns from +X toward +Z.
            const float64 longitude = math::kTau * (column + 0.5) / WIDTH;
            const math::Vector3 radiance = oracle::ConvertAnisotropyProbe(EvaluateGradients(
                set,
                {std::sin(polar) * std::cos(longitude), std::cos(polar), std::sin(polar) * std::sin(longitude)}));
            texels[usize{row} * WIDTH + column] = {radiance.X, radiance.Y, radiance.Z, 1};
        }
    }
    renderer::EnvironmentDescription description;
    description.PixelsOrNull = texels.GetData();
    description.Width = WIDTH;
    description.Height = HEIGHT;
    description.FilterWidth = PREFILTER_WIDTH;
    description.FilterSamples = PREFILTER_SAMPLES;
    description.CpuByteBudget = REFERENCE_BUDGET_BYTES;
    REQUIRE(oracle::IsAccepted(outEnvironment.Initialize(device, description)) == true);
    RequireReady([&] { return outEnvironment.GetStatus(); });
}

struct GradientMaps final
{
    renderer::EnvironmentMap ConstantAndLinear;
    renderer::EnvironmentMap SecondOrder;
};

/// Integrate each probe's sampled response to the gradients. A frame that sampling and evaluation did not share would
/// bias these estimates, because the sampled directions are weighted by the evaluated density.
void CaptureMoments(ReferenceSession& inoutSession,
                    rhi::SurfaceHandle surface,
                    const GradientMaps& maps,
                    const Array<SurfaceProbe>& probes,
                    uint32 samplesPerProbe,
                    Array<oracle::LobeMoments>& outMoments)
{
    // Many pixels and few samples per pixel keep the number of GPU submissions small.
    constexpr uint32 PIXELS_PER_PROBE = 1024;
    constexpr uint64 SEED = 3139;
    Array<renderer::ReferenceProbeRay> rays;
    AimProbeRays(probes, PIXELS_PER_PROBE, rays);
    renderer::ReferenceCaptureDescription capture = MakeProbeCapture(rays, probes.GetSize());
    capture.TargetSamples = samplesPerProbe / PIXELS_PER_PROBE;
    capture.Seed = SEED;
    const auto measure = [&](const renderer::EnvironmentMap& map, Array<math::Vector3d>& outMeans) {
        capture.EnvironmentTextureOrNull = &map;
        Array<renderer::ReferencePixel> pixels;
        CapturePixels(inoutSession, capture, surface, pixels);
        REQUIRE(outMeans.TryResize(probes.GetSize()) == true);
        for (math::Vector3d& mean : outMeans)
        {
            mean = {};
        }
        for (usize index = 0; index < pixels.GetSize(); ++index)
        {
            const math::Vector3 radiance = pixels[index].Radiance;
            math::Vector3d& mean = outMeans[index % probes.GetSize()];
            mean = mean + math::Vector3d{static_cast<float64>(radiance.X),
                                         static_cast<float64>(radiance.Y),
                                         static_cast<float64>(radiance.Z)} *
                              (1.0 / PIXELS_PER_PROBE);
        }
    };
    Array<math::Vector3d> low;
    Array<math::Vector3d> high;
    measure(maps.ConstantAndLinear, low);
    measure(maps.SecondOrder, high);
    REQUIRE(outMoments.TryResize(probes.GetSize()) == true);
    for (usize index = 0; index < probes.GetSize(); ++index)
    {
        const float64 energy = low[index].X;
        REQUIRE(energy > 0);
        outMoments[index] =
        {
            .Energy = energy,
            .MeanFirst = 2 * low[index].Y / energy - 1,
            .MeanSecond = 2 * low[index].Z / energy - 1,
            .FirstFirst = high[index].X / energy,
            .SecondSecond = high[index].Y / energy,
            .FirstSecond = (high[index].Z - 0.5 * (high[index].X + high[index].Y)) / energy,
        };
    }
}

oracle::LobeMoments IntegrateProbe(const SurfaceProbe& probe)
{
    return oracle::IntegrateLobeMoments(probe.Widths,
                                        probe.Frame,
                                        probe.GeometricNormalWorld,
                                        probe.GetViewWorld(),
                                        FIRST_AXIS_WORLD,
                                        SECOND_AXIS_WORLD);
}

/// Largest differences from the independent quadrature, with width and axis kept apart.
struct MomentErrors final
{
    float64 Energy = 0;
    float64 Mean = 0;
    float64 Width = 0;
    float64 Ratio = 0;
    float64 AxisDegrees = 0;
};

void CheckMoments(const char* name,
                  bool isGpu,
                  const Array<oracle::LobeMoments>& expected,
                  const Array<oracle::LobeMoments>& measured,
                  const MomentErrors& tolerance)
{
    // An almost round lobe has no axis to compare.
    constexpr float64 MINIMUM_AXIS_RATIO = 1.5;
    MomentErrors worst;
    REQUIRE(expected.GetSize() == measured.GetSize());
    for (usize index = 0; index < expected.GetSize(); ++index)
    {
        const oracle::LobeMoments& reference = expected[index];
        const oracle::LobeMoments& actual = measured[index];
        const oracle::MomentEllipse referenceEllipse =
            oracle::DecomposeMoments(reference.FirstFirst, reference.SecondSecond, reference.FirstSecond);
        const oracle::MomentEllipse ellipse =
            oracle::DecomposeMoments(actual.FirstFirst, actual.SecondSecond, actual.FirstSecond);
        const float64 energy = std::abs(actual.Energy / reference.Energy - 1);
        const float64 mean =
            std::hypot(actual.MeanFirst - reference.MeanFirst, actual.MeanSecond - reference.MeanSecond);
        const float64 width = math::Max(std::abs(ellipse.MajorWidth / referenceEllipse.MajorWidth - 1),
                                        std::abs(ellipse.MinorWidth / referenceEllipse.MinorWidth - 1));
        const float64 ratio = std::abs(ellipse.Ratio / referenceEllipse.Ratio - 1);
        const float64 axisDegrees =
            referenceEllipse.Ratio < MINIMUM_AXIS_RATIO
                ? 0
                : std::abs(oracle::MeasureAxisDifferenceDegrees(ellipse.AxisRadians, referenceEllipse.AxisRadians));
        CAPTURE(name, isGpu, index, energy, mean, width, ratio, axisDegrees);
        CAPTURE(referenceEllipse.MajorWidth, referenceEllipse.MinorWidth, ellipse.MajorWidth, ellipse.MinorWidth);
        CHECK(energy <= tolerance.Energy);
        CHECK(mean <= tolerance.Mean);
        CHECK(width <= tolerance.Width);
        CHECK(ratio <= tolerance.Ratio);
        CHECK(axisDegrees <= tolerance.AxisDegrees);
        worst.Energy = math::Max(worst.Energy, energy);
        worst.Mean = math::Max(worst.Mean, mean);
        worst.Width = math::Max(worst.Width, width);
        worst.Ratio = math::Max(worst.Ratio, ratio);
        worst.AxisDegrees = math::Max(worst.AxisDegrees, axisDegrees);
    }
    std::printf("[anisotropic-frame] %s %s moments: energy %.2e, mean %.2e, width %.2e, ratio %.2e, axis %.3f deg\n",
                name,
                GetTraversalName(isGpu),
                worst.Energy,
                worst.Mean,
                worst.Width,
                worst.Ratio,
                worst.AxisDegrees);
}

/// Evaluate and sample every probe with both reference traversals.
void CheckControlledSurfaces(const char* name,
                             PairedSurfaces& inoutPair,
                             const Array<SurfaceMesh>& surfaces,
                             const Array<SurfaceProbe>& probes,
                             rhi::TextureHandle normalMap,
                             uint32 samplesPerProbe,
                             const MomentErrors& tolerance,
                             StaticArray<Array<oracle::LobeMoments>, 2>& outMoments)
{
    constexpr float64 PARITY_TOLERANCE = 0.0005;
    GradientMaps maps;
    CreateGradientMap(inoutPair.Device, GradientSet::ConstantAndLinear, maps.ConstantAndLinear);
    CreateGradientMap(inoutPair.Device, GradientSet::SecondOrder, maps.SecondOrder);
    Array<oracle::LobeMoments> expected;
    REQUIRE(expected.TryResize(probes.GetSize()) == true);
    for (usize index = 0; index < probes.GetSize(); ++index)
    {
        expected[index] = IntegrateProbe(probes[index]);
    }
    StaticArray<Array<LightResponses>, 2> responses;
    for (const bool isGpu : {false, true})
    {
        ReferenceSession session;
        PrepareSession(inoutPair.Device,
                       isGpu == true ? renderer::ReferenceTraversal::GpuCompute
                                     : renderer::ReferenceTraversal::CpuOracle,
                       session);
        BuildSnapshot(session, surfaces, normalMap);
        const usize slot = isGpu == true ? 1 : 0;
        CaptureLightSweep(session, inoutPair.Surface, probes, responses[slot]);
        CheckEvaluatedFrames(name, isGpu, probes, responses[slot]);
        CaptureMoments(session, inoutPair.Surface, maps, probes, samplesPerProbe, outMoments[slot]);
        CheckMoments(name, isGpu, expected, outMoments[slot], tolerance);
    }
    for (usize index = 0; index < probes.GetSize(); ++index)
    {
        for (usize light = 0; light < LIGHT_COUNT; ++light)
        {
            CAPTURE(index, light, responses[0][index][light], responses[1][index][light]);
            CHECK(std::abs(responses[1][index][light] / responses[0][index][light] - 1) <= PARITY_TOLERANCE);
        }
    }
}

constexpr float64 QUARTER_TURN_RADIANS = 0.5 * math::kPi;
constexpr const char* COMPUTE_UNAVAILABLE =
    "[capability-unavailable:compute-storage] No adapter with compute storage for the GPU reference";

/// Texture charts of one cylinder. The brush is authored as mesh tangents, so neither chart may reach the response.
enum class TextureChart : uint8
{
    /// U follows the azimuth and V the axis.
    Aligned,
    /// The aligned chart turned by 37 degrees, stretched unequally and mirrored.
    TurnedAndStretched,
};

math::Vector2 MapChart(TextureChart chart, float64 azimuthTurns, float64 height)
{
    if (chart == TextureChart::Aligned)
    {
        return {static_cast<float32>(azimuthTurns), static_cast<float32>(height)};
    }
    constexpr float64 TURN_RADIANS = 37 / oracle::DEGREES_PER_RADIAN;
    constexpr float64 STRETCH_U = 3;
    constexpr float64 STRETCH_V = -0.4;
    return {
        static_cast<float32>(STRETCH_U * (azimuthTurns * std::cos(TURN_RADIANS) - height * std::sin(TURN_RADIANS))),
        static_cast<float32>(STRETCH_V * (azimuthTurns * std::sin(TURN_RADIANS) + height * std::cos(TURN_RADIANS)))};
}

/// A smooth open cylinder about +Y, whose authored tangent is the axis or, for a turned brush, the circumference.
void AddCylinder(math::Vector3d centerWorld,
                 float64 brushRadians,
                 TextureChart chart,
                 Array<SurfaceMesh>& inoutSurfaces,
                 Array<SurfaceProbe>& inoutProbes)
{
    constexpr uint32 SEGMENTS = 64;
    constexpr float64 RADIUS_METERS = 0.05;
    constexpr float64 HALF_HEIGHT_METERS = 0.1;
    constexpr usize AZIMUTH_COUNT = 5;
    constexpr StaticArray<float64, AZIMUTH_COUNT> PROBE_AZIMUTH_DEGREES{{-50, -21, 4, 27, 52}};
    SurfaceMesh mesh;
    const auto makeFrame = [brushRadians](float64 azimuthRadians) {
        return oracle::RotateBrush(oracle::MakeAxialCylinderFrame(azimuthRadians), brushRadians);
    };
    for (uint32 column = 0; column <= SEGMENTS; ++column)
    {
        const float64 azimuthTurns = static_cast<float64>(column) / SEGMENTS;
        const oracle::BrushFrame frame = makeFrame(azimuthTurns * math::kTau);
        for (const float64 height : {-HALF_HEIGHT_METERS, HALF_HEIGHT_METERS})
        {
            mesh.AddVertex(centerWorld + frame.NormalWorld * RADIUS_METERS + math::Vector3d{0, height, 0},
                           frame,
                           MapChart(chart, azimuthTurns, height));
        }
    }
    for (uint32 column = 0; column < SEGMENTS; ++column)
    {
        const uint32 lower = column * 2;
        mesh.AddTriangle(lower, lower + 2, lower + 3);
        mesh.AddTriangle(lower, lower + 3, lower + 1);
    }
    REQUIRE(inoutSurfaces.TryAdd(static_cast<SurfaceMesh&&>(mesh)) == true);
    constexpr float64 SEGMENT_RADIANS = math::kTau / SEGMENTS;
    for (const float64 azimuthDegrees : PROBE_AZIMUTH_DEGREES)
    {
        const float64 azimuthRadians = azimuthDegrees / oracle::DEGREES_PER_RADIAN;
        const float64 facetRadians = (std::floor(azimuthRadians / SEGMENT_RADIANS) + 0.5) * SEGMENT_RADIANS;
        const math::Vector3d facetNormalWorld{std::sin(facetRadians), 0, std::cos(facetRadians)};
        SurfaceProbe probe;
        probe.Frame = makeFrame(azimuthRadians);
        probe.GeometricNormalWorld = facetNormalWorld;
        // The radial line through the probe meets the flat facet inside the circle, where the interpolated normal is
        // still exactly radial.
        const float64 facetDistance = RADIUS_METERS * std::cos(0.5 * SEGMENT_RADIANS);
        probe.PositionWorld =
            centerWorld +
            probe.Frame.NormalWorld * (facetDistance / math::Dot(probe.Frame.NormalWorld, facetNormalWorld)) +
            math::Vector3d{0, 0.37 * HALF_HEIGHT_METERS, 0};
        REQUIRE(inoutProbes.TryAdd(probe) == true);
    }
}

/// Recover the undirected brush axis and width ratio from a ring of values around the normal.
struct RecoveredFrame final
{
    math::Vector3d WideAxisWorld{};
    float64 WidthRatio = 0;
};

constexpr usize RING_COUNT = 16;
constexpr float64 RING_DISK_RADIUS = 0.6;
constexpr float64 RING_HALF_ANGLE_RADIANS = 20 / oracle::DEGREES_PER_RADIAN;

/// Any orthonormal pair about the normal, unrelated to the brush.
oracle::BrushFrame MakeRingFrame(math::Vector3d normalWorld)
{
    const math::Vector3d firstWorld =
        oracle::NormalizeAnisotropyProbe(math::Cross(math::Vector3d{0.3, 0.2, 0.9}, normalWorld));
    return {firstWorld, math::Cross(normalWorld, firstWorld), normalWorld};
}

math::Vector3d MakeRingLight(const oracle::BrushFrame& ring, usize index)
{
    const float64 angle = math::kTau * static_cast<float64>(index) / RING_COUNT;
    const math::Vector3d halfWorld = (ring.TangentWorld * std::cos(angle) + ring.BitangentWorld * std::sin(angle)) *
                                         std::sin(RING_HALF_ANGLE_RADIANS) +
                                     ring.NormalWorld * std::cos(RING_HALF_ANGLE_RADIANS);
    return halfWorld * (2 * math::Dot(halfWorld, ring.NormalWorld)) - ring.NormalWorld;
}

/// At normal incidence a ring of equal-radius disk samples maps to an ellipse of half-vector slopes, whose second
/// moment has the sampling frame's axes and the ratio of its squared widths.
RecoveredFrame RecoverSampledFrame(const oracle::BrushFrame& ring,
                                   const StaticArray<math::Vector3d, RING_COUNT>& sampled)
{
    float64 firstFirst = 0;
    float64 secondSecond = 0;
    float64 firstSecond = 0;
    for (const math::Vector3d& directionWorld : sampled)
    {
        const math::Vector3d halfRing =
            oracle::ProjectToFrame(ring, oracle::NormalizeAnisotropyProbe(directionWorld + ring.NormalWorld));
        const float64 first = halfRing.X / halfRing.Z;
        const float64 second = halfRing.Y / halfRing.Z;
        firstFirst += first * first;
        secondSecond += second * second;
        firstSecond += first * second;
    }
    const oracle::MomentEllipse ellipse = oracle::DecomposeMoments(firstFirst, secondSecond, firstSecond);
    return {oracle::RotateBrush(ring, ellipse.AxisRadians).TangentWorld, std::sqrt(ellipse.Ratio)};
}

/// At normal incidence pdf^(-1/2) is proportional to |half / widths|^2, whose second azimuthal harmonic is smallest
/// along the evaluation frame's wide axis.
math::Vector3d RecoverEvaluatedAxis(const oracle::BrushFrame& ring, const StaticArray<float64, RING_COUNT>& densities)
{
    float64 cosineHarmonic = 0;
    float64 sineHarmonic = 0;
    for (usize index = 0; index < RING_COUNT; ++index)
    {
        const float64 angle = 2 * math::kTau * static_cast<float64>(index) / RING_COUNT;
        const float64 value = 1 / std::sqrt(densities[index]);
        cosineHarmonic += value * std::cos(angle);
        sineHarmonic += value * std::sin(angle);
    }
    return oracle::RotateBrush(ring, 0.5 * std::atan2(-sineHarmonic, -cosineHarmonic)).TangentWorld;
}

struct FrameCase final
{
    /// The frame that both the sampled and evaluated lobes must have.
    oracle::BrushFrame Expected{};
    math::Vector4 AuthoredTangentWorld{};
    float64 RotationRadians = 0;
};

/// Word layout of anisotropic_frame_probe.lusl.
struct FrameProbeRecord final
{
    math::Vector4 NormalAndTurns;
    math::Vector4 TangentWorld;
    math::Vector4 WidthsRotationRadius;
    math::Vector4 LightAndPdf;
    math::Vector4 Sampled;
};
constexpr usize FRAME_PROBE_WORDS = 5;
static_assert(sizeof(FrameProbeRecord) == sizeof(math::Vector4) * FRAME_PROBE_WORDS);

void CheckRecoveredFrame(const FrameCase& test,
                         const StaticArray<math::Vector3d, RING_COUNT>& sampled,
                         const StaticArray<float64, RING_COUNT>& densities)
{
    constexpr float64 AXIS_TOLERANCE_DEGREES = 0.01;
    constexpr float64 RELATIVE_TOLERANCE = 1e-4;
    const oracle::BrushFrame ring = MakeRingFrame(test.Expected.NormalWorld);
    const RecoveredFrame samples = RecoverSampledFrame(ring, sampled);
    const math::Vector3d evaluatedWorld = RecoverEvaluatedAxis(ring, densities);
    CHECK(oracle::MeasureAxisAngleDegrees(samples.WideAxisWorld, test.Expected.TangentWorld) <= AXIS_TOLERANCE_DEGREES);
    CHECK(oracle::MeasureAxisAngleDegrees(evaluatedWorld, test.Expected.TangentWorld) <= AXIS_TOLERANCE_DEGREES);
    CHECK(samples.WidthRatio == Catch::Approx(BRUSH_WIDTHS.X / BRUSH_WIDTHS.Y).epsilon(RELATIVE_TOLERANCE));
    const math::Vector3d viewTangent{0, 0, 1};
    for (usize index = 0; index < RING_COUNT; ++index)
    {
        const math::Vector3d lightWorld = MakeRingLight(ring, index);
        const math::Vector3d halfTangent =
            oracle::ProjectToFrame(test.Expected,
                                   oracle::NormalizeAnisotropyProbe(lightWorld + test.Expected.NormalWorld));
        const float64 expected = oracle::EvaluateVisibleNormalDensity(BRUSH_WIDTHS, viewTangent, halfTangent) /
                                 (4 * math::Dot(viewTangent, halfTangent));
        CAPTURE(index, expected);
        CHECK(densities[index] == Catch::Approx(expected).epsilon(RELATIVE_TOLERANCE));
    }
}
} // namespace

TEST_CASE("Anisotropic frame sampling and evaluation recover the analytic cylinder frame",
          "[renderer][gpu][reference-compute][materials][anisotropy]")
{
    constexpr float64 OBLIQUE_BRUSH_RADIANS = 0.5;
    Array<FrameCase> cases;
    for (const float64 azimuthDegrees : {-170.0, -88.0, -31.0, 0.0, 12.0, 64.0, 90.0, 141.0})
    {
        const oracle::BrushFrame axial = oracle::MakeAxialCylinderFrame(azimuthDegrees / oracle::DEGREES_PER_RADIAN);
        for (const float64 handedness : {1.0, -1.0})
        {
            // Mirroring reverses the bitangent, so an authored rotation turns the other way in world space.
            const oracle::BrushFrame authored{axial.TangentWorld, axial.BitangentWorld * handedness, axial.NormalWorld};
            const math::Vector3 tangentWorld = oracle::ConvertAnisotropyProbe(authored.TangentWorld);
            for (const float64 rotationRadians : {0.0, QUARTER_TURN_RADIANS, OBLIQUE_BRUSH_RADIANS})
            {
                REQUIRE(
                    cases.TryAdd({oracle::RotateBrush(authored, rotationRadians),
                                  {tangentWorld.X, tangentWorld.Y, tangentWorld.Z, static_cast<float32>(handedness)},
                                  rotationRadians}) == true);
            }
        }
    }
    Array<FrameProbeRecord> records;
    REQUIRE(records.TryResize(cases.GetSize() * RING_COUNT) == true);
    for (usize index = 0; index < cases.GetSize(); ++index)
    {
        const FrameCase& test = cases[index];
        CAPTURE(index);
        renderer::ReferenceBsdf metal;
        metal.BaseColor = {1, 1, 1};
        metal.Metallic = 1;
        metal.Scattering.Model = format::MaterialModel::AnisotropicMetal;
        metal.Scattering.AlphaU = static_cast<float32>(BRUSH_WIDTHS.X);
        metal.Scattering.AlphaV = static_cast<float32>(BRUSH_WIDTHS.Y);
        metal.Scattering.CoatingThickness = static_cast<float32>(test.RotationRadians / math::kTau);
        metal.TangentWorld = test.AuthoredTangentWorld;
        const math::Vector3 normalWorld = oracle::ConvertAnisotropyProbe(test.Expected.NormalWorld);
        const oracle::BrushFrame ring = MakeRingFrame(test.Expected.NormalWorld);
        StaticArray<math::Vector3d, RING_COUNT> sampled;
        StaticArray<float64, RING_COUNT> densities;
        for (usize step = 0; step < RING_COUNT; ++step)
        {
            const float32 turns = static_cast<float32>(step) / RING_COUNT;
            const math::Vector3 lightWorld = oracle::ConvertAnisotropyProbe(MakeRingLight(ring, step));
            renderer::ReferenceBsdfSample sample;
            REQUIRE(renderer::SampleReferenceBsdf(metal,
                                                  normalWorld,
                                                  normalWorld,
                                                  {0, static_cast<float32>(RING_DISK_RADIUS * RING_DISK_RADIUS), turns},
                                                  sample) == Status::Ready);
            REQUIRE(sample.Accepted == true);
            sampled[step] = {static_cast<float64>(sample.Direction.X),
                             static_cast<float64>(sample.Direction.Y),
                             static_cast<float64>(sample.Direction.Z)};
            renderer::ReferenceBsdfEvaluation evaluation;
            REQUIRE(renderer::EvaluateReferenceBsdf(metal, normalWorld, normalWorld, lightWorld, evaluation) ==
                    Status::Ready);
            densities[step] = static_cast<float64>(evaluation.Pdf);
            records[index * RING_COUNT + step] =
            {
                .NormalAndTurns = {normalWorld.X, normalWorld.Y, normalWorld.Z, turns},
                .TangentWorld = test.AuthoredTangentWorld,
                .WidthsRotationRadius = {static_cast<float32>(BRUSH_WIDTHS.X),
                                         static_cast<float32>(BRUSH_WIDTHS.Y),
                                         static_cast<float32>(test.RotationRadians),
                                         static_cast<float32>(RING_DISK_RADIUS)},
                .LightAndPdf = {lightWorld.X, lightWorld.Y, lightWorld.Z, 0},
                .Sampled = {},
            };
        }
        CheckRecoveredFrame(test, sampled, densities);
    }
    oracle::RunComputeBufferProbe(
        shaders::anisotropic_frame_probe::Compute(),
        static_cast<uint32>(records.GetSize()),
        {reinterpret_cast<uint8*>(records.GetData()), records.GetSize() * sizeof(FrameProbeRecord)});
    for (usize index = 0; index < cases.GetSize(); ++index)
    {
        CAPTURE(index);
        StaticArray<math::Vector3d, RING_COUNT> sampled;
        StaticArray<float64, RING_COUNT> densities;
        for (usize step = 0; step < RING_COUNT; ++step)
        {
            const FrameProbeRecord& record = records[index * RING_COUNT + step];
            sampled[step] = {static_cast<float64>(record.Sampled.X),
                             static_cast<float64>(record.Sampled.Y),
                             static_cast<float64>(record.Sampled.Z)};
            densities[step] = static_cast<float64>(record.LightAndPdf.W);
        }
        CheckRecoveredFrame(cases[index], sampled, densities);
    }
}

TEST_CASE("RT1 anisotropic cylinder follows the authored brush and ignores its texture chart",
          "[renderer][gpu][reference-compute][materials][anisotropy]")
{
    PairedSurfaces pair;
    if (TryStartDevice(pair) == false)
    {
        SKIP(COMPUTE_UNAVAILABLE);
    }
    // Far enough apart that a neighbour covers under 1e-4 steradians of any probe's hemisphere.
    constexpr float64 SPACING_METERS = 5;
    Array<SurfaceMesh> surfaces;
    Array<SurfaceProbe> probes;
    for (const TextureChart chart : {TextureChart::Aligned, TextureChart::TurnedAndStretched})
    {
        const float64 height = chart == TextureChart::Aligned ? -SPACING_METERS : SPACING_METERS;
        AddCylinder({-SPACING_METERS, height, 0}, 0, chart, surfaces, probes);
        AddCylinder({SPACING_METERS, height, 0}, QUARTER_TURN_RADIANS, chart, surfaces, probes);
    }
    constexpr uint32 SAMPLES_PER_PROBE = 32768;
    constexpr MomentErrors TOLERANCE
    {
        .Energy = 0.01,
        .Mean = 0.01,
        .Width = 0.04,
        .Ratio = 0.08,
        .AxisDegrees = 1.5,
    };
    StaticArray<Array<oracle::LobeMoments>, 2> moments;
    CheckControlledSurfaces("cylinder", pair, surfaces, probes, {}, SAMPLES_PER_PROBE, TOLERANCE, moments);
}

TEST_CASE("RT1 anisotropic patch shares one normal-mapped frame between evaluation and sampling",
          "[renderer][gpu][reference-compute][materials][anisotropy]")
{
    PairedSurfaces pair;
    if (TryStartDevice(pair) == false)
    {
        SKIP(COMPUTE_UNAVAILABLE);
    }
    constexpr uint32 MAP_EXTENT = 8;
    constexpr uint32 MAP_CHANNELS = 4;
    constexpr uint8 CHANNEL_MAXIMUM = 255;
    // The tilt grows smoothly from 9 to 27 degrees across both regions.
    StaticArray<uint8, usize{MAP_EXTENT} * MAP_EXTENT * MAP_CHANNELS> texels{};
    const auto encode = [](float64 component) {
        return static_cast<uint8>(std::lround(0.5 * (component + 1) * CHANNEL_MAXIMUM));
    };
    for (uint32 row = 0; row < MAP_EXTENT; ++row)
    {
        for (uint32 column = 0; column < MAP_EXTENT; ++column)
        {
            constexpr float64 BASE_TILT_X = 0.12;
            constexpr float64 BASE_TILT_Y = -0.1;
            constexpr float64 TILT_STEP_X = 0.04;
            constexpr float64 TILT_STEP_Y = 0.03;
            uint8* const texel = &texels[(usize{row} * MAP_EXTENT + column) * MAP_CHANNELS];
            texel[0] = encode(BASE_TILT_X + TILT_STEP_X * column);
            texel[1] = encode(BASE_TILT_Y + TILT_STEP_Y * row);
            texel[2] = CHANNEL_MAXIMUM;
            texel[MAP_CHANNELS - 1] = CHANNEL_MAXIMUM;
        }
    }
    rhi::TextureDescription description{MAP_EXTENT, MAP_EXTENT, rhi::RasterFormat::Rgba8Unorm};
    description.RetainCpuContent = true;
    rhi::TextureHandle normalMap;
    REQUIRE(rhi::CreateTexture(pair.Device,
                               description,
                               {{texels.GetData(), texels.GetSize()}, usize{MAP_EXTENT} * MAP_CHANNELS},
                               normalMap) == Status::Ready);
    struct Region final
    {
        BrushMaterial Material;
        float64 Handedness = 1;
    };
    constexpr float64 MIRRORED_BRUSH_RADIANS = 0.5;
    constexpr usize REGION_COUNT = 6;
    // Each left and right pair is one patch: half of the map each, one authored tangent and orthogonal brushes.
    constexpr StaticArray<Region, REGION_COUNT> REGIONS{{
        {{BRUSH_WIDTHS, 0, true}},
        {{BRUSH_WIDTHS, QUARTER_TURN_RADIANS, true}},
        {{BRUSH_WIDTHS, 0, false}},
        {{BRUSH_WIDTHS, QUARTER_TURN_RADIANS, false}},
        {{EQUAL_WIDTHS, 0, true}},
        {{BRUSH_WIDTHS, MIRRORED_BRUSH_RADIANS, true}, -1},
    }};
    Array<SurfaceMesh> surfaces;
    Array<SurfaceProbe> probes;
    for (usize index = 0; index < REGION_COUNT; ++index)
    {
        const Region& region = REGIONS[index];
        const uint32 side = index % 2;
        const math::Vector3d originWorld{static_cast<float64>(side), 1.5 * static_cast<float64>(index / 2), 0};
        const oracle::BrushFrame authored{{1, 0, 0}, {0, region.Handedness, 0}, {0, 0, 1}};
        const auto mapPosition = [originWorld, side](PlanePoint uv) {
            // Texture rows run down from the top edge.
            return originWorld + math::Vector3d{2 * uv.X - side, 1 - uv.Y, 0};
        };
        SurfaceMesh mesh;
        mesh.Material = region.Material;
        for (const PlanePoint corner : {PlanePoint{0, 1}, PlanePoint{0.5, 1}, PlanePoint{0.5, 0}, PlanePoint{0, 0}})
        {
            const PlanePoint uv{corner.X + 0.5 * side, corner.Y};
            mesh.AddVertex(mapPosition(uv), authored, {static_cast<float32>(uv.X), static_cast<float32>(uv.Y)});
        }
        mesh.AddTriangle(0, 1, 2);
        mesh.AddTriangle(0, 2, 3);
        REQUIRE(surfaces.TryAdd(static_cast<SurfaceMesh&&>(mesh)) == true);
        struct TexelProbe final
        {
            uint32 Column;
            uint32 Row;
        };
        // Texel centres, where bilinear filtering returns the authored value.
        for (const TexelProbe texel : {TexelProbe{0, 6}, TexelProbe{1, 1}, TexelProbe{3, 4}})
        {
            const uint32 column = texel.Column + side * MAP_EXTENT / 2;
            math::Vector3d normalTangent{0, 0, 1};
            if (region.Material.HasNormalMap == true)
            {
                const uint8* const channels = &texels[(usize{texel.Row} * MAP_EXTENT + column) * MAP_CHANNELS];
                normalTangent.X = 2.0 * channels[0] / CHANNEL_MAXIMUM - 1;
                normalTangent.Y = 2.0 * channels[1] / CHANNEL_MAXIMUM - 1;
                normalTangent.Z = std::sqrt(1 - normalTangent.X * normalTangent.X - normalTangent.Y * normalTangent.Y);
            }
            SurfaceProbe probe;
            probe.PositionWorld = mapPosition({(column + 0.5) / MAP_EXTENT, (texel.Row + 0.5) / MAP_EXTENT});
            probe.GeometricNormalWorld = authored.NormalWorld;
            probe.Frame =
                oracle::RotateBrush(oracle::PerturbFrame(authored, normalTangent), region.Material.RotationRadians);
            probe.Widths = region.Material.Widths;
            REQUIRE(probes.TryAdd(probe) == true);
        }
    }
    constexpr uint32 SAMPLES_PER_PROBE = 32768;
    constexpr MomentErrors TOLERANCE
    {
        .Energy = 0.01,
        .Mean = 0.01,
        .Width = 0.04,
        .Ratio = 0.08,
        .AxisDegrees = 1.5,
    };
    StaticArray<Array<oracle::LobeMoments>, 2> moments;
    CheckControlledSurfaces("patch", pair, surfaces, probes, normalMap, SAMPLES_PER_PROBE, TOLERANCE, moments);
    REQUIRE(rhi::Destroy(pair.Device, normalMap) == Status::Ready);
}

TEST_CASE("RT1 anisotropic highlight moments under spherical gradients match directional quadrature",
          "[renderer][gpu][reference-compute][materials][anisotropy]")
{
    PairedSurfaces pair;
    if (TryStartDevice(pair) == false)
    {
        SKIP(COMPUTE_UNAVAILABLE);
    }
    constexpr float64 NEAR_NORMAL_DEGREES = 4;
    constexpr float64 OBLIQUE_DEGREES = 55;
    constexpr float64 TURNED_BRUSH_DEGREES = 30;
    constexpr usize MATERIAL_COUNT = 4;
    constexpr usize AXIAL = 0;
    constexpr usize CROSSED = 1;
    constexpr usize TURNED = 2;
    constexpr usize EQUAL = 3;
    constexpr StaticArray<BrushMaterial, MATERIAL_COUNT> MATERIALS{{
        {BRUSH_WIDTHS, 0, false},
        {BRUSH_WIDTHS, QUARTER_TURN_RADIANS, false},
        {BRUSH_WIDTHS, TURNED_BRUSH_DEGREES / oracle::DEGREES_PER_RADIAN, false},
        {EQUAL_WIDTHS, 0, false},
    }};
    constexpr usize VIEW_COUNT = 2;
    Array<SurfaceMesh> surfaces;
    Array<SurfaceProbe> probes;
    for (const BrushMaterial& material : MATERIALS)
    {
        // One mesh per material holds a patch for each view.
        SurfaceMesh mesh;
        mesh.Material = material;
        for (const float64 viewDegrees : {NEAR_NORMAL_DEGREES, OBLIQUE_DEGREES})
        {
            // Tilt the patch about X, so that the view and mirror directions lie in the YZ plane.
            const float64 tiltRadians = viewDegrees / oracle::DEGREES_PER_RADIAN;
            const oracle::BrushFrame authored{{1, 0, 0},
                                              {0, std::cos(tiltRadians), -std::sin(tiltRadians)},
                                              {0, std::sin(tiltRadians), std::cos(tiltRadians)}};
            constexpr float64 HALF_EXTENT_METERS = 0.05;
            constexpr float64 SPACING_METERS = 5;
            const math::Vector3d centerWorld{SPACING_METERS * static_cast<float64>(probes.GetSize()), 0, 0};
            const uint32 firstVertex = static_cast<uint32>(mesh.PositionsWorld.GetSize());
            for (const PlanePoint corner : {PlanePoint{-1, -1}, PlanePoint{1, -1}, PlanePoint{1, 1}, PlanePoint{-1, 1}})
            {
                mesh.AddVertex(centerWorld + (authored.TangentWorld * corner.X + authored.BitangentWorld * corner.Y) *
                                                 HALF_EXTENT_METERS,
                               authored,
                               {static_cast<float32>(corner.X), static_cast<float32>(corner.Y)});
            }
            mesh.AddTriangle(firstVertex, firstVertex + 1, firstVertex + 2);
            mesh.AddTriangle(firstVertex, firstVertex + 2, firstVertex + 3);
            SurfaceProbe probe;
            probe.PositionWorld = centerWorld;
            probe.GeometricNormalWorld = authored.NormalWorld;
            probe.Frame = oracle::RotateBrush(authored, material.RotationRadians);
            probe.Widths = material.Widths;
            REQUIRE(probes.TryAdd(probe) == true);
        }
        REQUIRE(surfaces.TryAdd(static_cast<SurfaceMesh&&>(mesh)) == true);
    }
    constexpr uint32 SAMPLES_PER_PROBE = 131072;
    constexpr MomentErrors TOLERANCE
    {
        .Energy = 0.005,
        .Mean = 0.005,
        .Width = 0.02,
        .Ratio = 0.04,
        .AxisDegrees = 1,
    };
    StaticArray<Array<oracle::LobeMoments>, 2> moments;
    CheckControlledSurfaces("gradient", pair, surfaces, probes, {}, SAMPLES_PER_PROBE, TOLERANCE, moments);
    for (const Array<oracle::LobeMoments>& measured : moments)
    {
        const auto decompose = [&measured](usize index) {
            return oracle::DecomposeMoments(measured[index].FirstFirst,
                                            measured[index].SecondSecond,
                                            measured[index].FirstSecond);
        };
        // Near the normal the recovered axis turns with the brush, modulo 180 degrees, and equal widths give a round
        // lobe. The wide GGX axis is the wide moment axis there; its width is not the authored alpha.
        const float64 axisRadians = decompose(AXIAL * VIEW_COUNT).AxisRadians;
        CHECK(std::abs(oracle::MeasureAxisDifferenceDegrees(axisRadians, 0)) <= TOLERANCE.AxisDegrees);
        CHECK(std::abs(oracle::MeasureAxisDifferenceDegrees(decompose(CROSSED * VIEW_COUNT).AxisRadians,
                                                            axisRadians + QUARTER_TURN_RADIANS)) <=
              2 * TOLERANCE.AxisDegrees);
        CHECK(std::abs(oracle::MeasureAxisDifferenceDegrees(
                  decompose(TURNED * VIEW_COUNT).AxisRadians,
                  axisRadians + TURNED_BRUSH_DEGREES / oracle::DEGREES_PER_RADIAN)) <= 2 * TOLERANCE.AxisDegrees);
        CHECK(decompose(EQUAL * VIEW_COUNT).Ratio <= 1 + TOLERANCE.Ratio);
        for (usize index = 0; index < measured.GetSize(); ++index)
        {
            const oracle::MomentEllipse ellipse = decompose(index);
            std::printf("[anisotropic-frame] gradient %s probe %zu: widths %.4f %.4f, ratio %.3f, axis %.2f deg\n",
                        GetTraversalName(&measured == &moments[1]),
                        index,
                        ellipse.MajorWidth,
                        ellipse.MinorWidth,
                        ellipse.Ratio,
                        ellipse.AxisRadians * oracle::DEGREES_PER_RADIAN);
        }
    }
}
