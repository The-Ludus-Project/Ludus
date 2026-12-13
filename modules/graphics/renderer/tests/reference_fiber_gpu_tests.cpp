#include "../src/internal/reference_fiber.h"
#include "../src/internal/reference_strand_scene.h"
#include "reference_fiber_bundle_fixture.h"
#include "reference_fiber_parity.h"
#include "reference_fiber_parity_layout.h"
#include "reference_strand_intersection_fixture.h"
#include "reference_strand_parity.h"
#include "reference_strand_parity_layout.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace fiber = ludus::graphics::renderer::internal;
namespace bundle = ludus::graphics::renderer::fiber_bundle_fixture;

namespace
{
constexpr usize WORDS = usize{LUDUS_FIBER_PARITY_THREADS} * LUDUS_FIBER_PARITY_WORDS;
constexpr usize BYTES = WORDS * sizeof(math::Vector4);
constexpr time::Duration POLL_INTERVAL = time::Milliseconds(1);
constexpr float32 ABSOLUTE_OR_RELATIVE_TOLERANCE = 0.002F;
constexpr float32 FAR_GRAZING = 0.98480775F;
constexpr usize OPTICAL_PROFILES = 4;
constexpr usize ANGULAR_SCENARIOS = OPTICAL_PROFILES * 2;
constexpr usize ANGULAR_SEEDS = LUDUS_FIBER_PARITY_THREADS / ANGULAR_SCENARIOS;
constexpr float32 ANGULAR_OFFSET = 0.42F;
constexpr usize ANGULAR_ESTIMATOR_COUNT = 3;
constexpr StaticArray<usize, ANGULAR_ESTIMATOR_COUNT> ANGULAR_ESTIMATOR_WORDS{
    {LUDUS_FIBER_PARITY_FIBER_MEAN_WORD, LUDUS_FIBER_PARITY_LIGHT_MEAN_WORD, LUDUS_FIBER_PARITY_MIS_MEAN_WORD}};
constexpr float32 NARROW_VARIANCE = 0.002F;
constexpr float32 BROAD_VARIANCE = 0.2F;
constexpr float32 AZIMUTHAL_SCALE = 0.16F;
constexpr float32 CUTICLE_RADIANS = 0.035F;
constexpr float32 REFRACTIVE_INDEX = 1.55F;

using Records = StaticArray<math::Vector4, WORDS>;

[[nodiscard]] bool IsAccepted(rhi::RasterStatus status) noexcept
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}

template <typename Handle>
void WaitReady(rhi::DeviceHandle device, Handle handle)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    rhi::RasterStatus status = rhi::GetStatus(device, handle);
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(time::Now()) == false)
    {
        REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
        threading::SleepFor(POLL_INTERVAL);
        status = rhi::GetStatus(device, handle);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
}

[[nodiscard]] math::Vector4 MakeDirection(float32 sine, float32 phi) noexcept
{
    const float32 cosine = math::Sqrt((1 - sine) * (1 + sine));
    return {sine, cosine * math::Cos(phi), cosine * math::Sin(phi), 0};
}

void PrepareRecords(Records& outRecords) noexcept
{
    constexpr usize CASES_PER_PROFILE = LUDUS_FIBER_PARITY_THREADS / OPTICAL_PROFILES;
    for (usize i = 0; i < LUDUS_FIBER_PARITY_THREADS; ++i)
    {
        const usize offset = i * LUDUS_FIBER_PARITY_WORDS;
        const usize profile = i % OPTICAL_PROFILES;
        const usize profileCase = i / OPTICAL_PROFILES;
        const float32 bin = (static_cast<float32>(profileCase) + 0.5F) / CASES_PER_PROFILE;
        const float32 absorption = profile == 0 ? 0.0F : static_cast<float32>(profile);
        outRecords[offset + LUDUS_FIBER_PARITY_MATERIAL_WORD] = {absorption * 0.25F,
                                                                 absorption,
                                                                 absorption * 2,
                                                                 REFRACTIVE_INDEX};
        const float32 variance = profile % 2 == 0 ? NARROW_VARIANCE : BROAD_VARIANCE;
        outRecords[offset + LUDUS_FIBER_PARITY_OPTICS_WORD] = {variance, AZIMUTHAL_SCALE, CUTICLE_RADIANS, 2 * bin - 1};
        const float32 viewSine = profile < 2 ? 0.25F : FAR_GRAZING;
        outRecords[offset + LUDUS_FIBER_PARITY_VIEW_WORD] = MakeDirection(viewSine, bin * math::kTauF);
        outRecords[offset + LUDUS_FIBER_PARITY_LIGHT_WORD] = MakeDirection(2 * bin - 1, math::kTauF * (1 - bin));
        outRecords[offset + LUDUS_FIBER_PARITY_DRAWS_WORD] = {bin, 1 - bin, 0.5F * bin, bin};
        const float32 viewCosine = math::Sqrt((1 - viewSine) * (1 + viewSine));
        const float32 light = i % ANGULAR_SCENARIOS < OPTICAL_PROFILES ? 0.0F : 1.0F;
        outRecords[offset + LUDUS_FIBER_PARITY_ANGULAR_WORD] = {viewSine, viewCosine, ANGULAR_OFFSET, light};
    }
}

void ExecuteReferenceFixture(const rhi::RasterShaderDescription& shader, Records& inoutRecords)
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
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:compute-storage] No compute-capable native adapter.");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::BufferHandle buffer;
    REQUIRE(IsAccepted(rhi::CreateBuffer(device,
                                         { .Role = rhi::BufferRole::Storage, .Size = BYTES },
                                         {reinterpret_cast<const uint8*>(inoutRecords.GetData()), BYTES},
                                         buffer)) == true);
    rhi::RasterShaderHandle shaderHandle;
    rhi::BindingLayoutHandle layout;
    REQUIRE(IsAccepted(rhi::CreateRasterShader(device, shader, shaderHandle)) == true);
    REQUIRE(IsAccepted(rhi::CreateBindingLayout(device, shader.Bindings, layout)) == true);
    WaitReady(device, buffer);
    WaitReady(device, shaderHandle);
    WaitReady(device, layout);
    const rhi::RasterBindingResource resource{ .Binding = 0, .Buffer = buffer, .Size = BYTES };
    rhi::BindingSetHandle set;
    rhi::ComputePipelineHandle pipeline;
    REQUIRE(IsAccepted(rhi::CreateBindingSet(device, layout, {&resource, 1}, set)) == true);
    REQUIRE(IsAccepted(rhi::CreateComputePipeline(device, { .Shader = shaderHandle, .Layout = layout }, pipeline)) ==
            true);
    WaitReady(device, set);
    WaitReady(device, pipeline);
    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
    rhi::GraphVersion original;
    rhi::GraphVersion output;
    REQUIRE(rhi::ImportGraphBuffer(device, graph, buffer, original) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::NextGraphVersion(device, graph, original, output) == rhi::RasterStatus::Ready);
    const rhi::GraphUse use{output, rhi::GraphAccessMode::StorageReadWrite, 0, BYTES, rhi::RasterVisibility::Compute};
    const rhi::ComputeDispatch dispatch
    {
        .Pipeline = pipeline,
        .Bindings = set,
        .Groups = {1, 1, 1},
    };
    rhi::GraphPassDescription pass;
    pass.Name = "reference fixture parity";
    pass.Uses = &use;
    pass.UseCount = 1;
    pass.SideEffect = true;
    pass.Dispatch = &dispatch;
    REQUIRE(rhi::AddGraphPass(device, graph, pass) == rhi::RasterStatus::Ready);
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(device, surface, {8, 8, 0, 0, 0, 1}) == rhi::DeviceStatus::Ready);
    rhi::SubmissionToken completion;
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    rhi::RasterStatus status = rhi::ExecuteOrderedGraph(device, surface, graph, completion);
    while (status == rhi::RasterStatus::NotReady && deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(POLL_INTERVAL);
        status = rhi::ExecuteOrderedGraph(device, surface, graph, completion);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    WaitReady(device, completion);
    rhi::ReadbackTicket readback;
    REQUIRE(IsAccepted(rhi::RequestBufferReadback(device, buffer, 0, BYTES, readback)) == true);
    WaitReady(device, readback);
    REQUIRE(rhi::CopyReadback(device, readback, reinterpret_cast<uint8*>(inoutRecords.GetData()), BYTES) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, readback) == rhi::RasterStatus::Ready);
}

[[nodiscard]] math::Vector3 ReadVector(math::Vector4 value) noexcept
{
    return {value.X, value.Y, value.Z};
}

struct AngularMeans final
{
    math::Vector3 Fiber;
    math::Vector3 Light;
    math::Vector3 Mis;
};

[[nodiscard]] float32 EvaluateAngularFixtureLight(float32 sine, bool isDome) noexcept
{
    return isDome == true || sine >= LUDUS_FIBER_PARITY_ELEVATION_SPLIT ? 1 : LUDUS_FIBER_PARITY_DARK_ELEVATION;
}

[[nodiscard]] AngularMeans IntegrateAngularFixture(const fiber::ReferenceFiberParameters& parameters,
                                                   float32 signedOffset,
                                                   math::Vector3 viewTangent,
                                                   usize seed,
                                                   bool isDome) noexcept
{
    constexpr math::RandomKey KEY{(uint64{LUDUS_FIBER_PARITY_KEY_HIGH} << 32) | LUDUS_FIBER_PARITY_KEY_LOW};
    constexpr float32 SOLID_ANGLE_PDF = 0.25F / math::kPiF;
    AngularMeans means;
    for (uint32 i = 0; i < LUDUS_FIBER_PARITY_ANGULAR_SAMPLES; ++i)
    {
        const math::Vector4 draws{math::SampleFloat01(KEY, {seed, i, 0}),
                                  math::SampleFloat01(KEY, {seed, i, 1}),
                                  math::SampleFloat01(KEY, {seed, i, 2}),
                                  math::SampleFloat01(KEY, {seed, i, 3})};
        const fiber::ReferenceFiberSample fiberSample =
            fiber::SampleReferenceFiber(parameters, signedOffset, viewTangent, draws);
        const math::Vector3 fiberValue =
            fiberSample.Weight * EvaluateAngularFixtureLight(fiberSample.DirectionTangent.X, isDome);
        means.Fiber = means.Fiber + fiberValue;
        const float32 sine = 2 * math::SampleFloat01(KEY, {seed, i, 4}) - 1;
        const float32 phi = math::kTauF * math::SampleFloat01(KEY, {seed, i, 5});
        const fiber::ReferenceFiberEvaluation lightSample =
            fiber::EvaluateReferenceFiber(parameters, signedOffset, viewTangent, ReadVector(MakeDirection(sine, phi)));
        const math::Vector3 lightValue = lightSample.Value * EvaluateAngularFixtureLight(sine, isDome);
        means.Light = means.Light + lightValue / SOLID_ANGLE_PDF;
        means.Mis = means.Mis + fiberValue * (fiberSample.Pdf / (fiberSample.Pdf + SOLID_ANGLE_PDF));
        means.Mis = means.Mis + lightValue / (lightSample.Pdf + SOLID_ANGLE_PDF);
    }
    return {means.Fiber / LUDUS_FIBER_PARITY_ANGULAR_SAMPLES,
            means.Light / LUDUS_FIBER_PARITY_ANGULAR_SAMPLES,
            means.Mis / LUDUS_FIBER_PARITY_ANGULAR_SAMPLES};
}

void CheckComponent(float32 actual, float32 expected)
{
    REQUIRE(math::IsFinite(actual) == true);
    CHECK(math::Abs(actual - expected) <= ABSOLUTE_OR_RELATIVE_TOLERANCE * math::Max(math::Abs(expected), 1.0F));
}

void CheckVector(math::Vector4 packed, math::Vector3 expected)
{
    CheckComponent(packed.X, expected.X);
    CheckComponent(packed.Y, expected.Y);
    CheckComponent(packed.Z, expected.Z);
}
[[nodiscard]] math::Vector3d ReadDoubleVector(math::Vector3 value) noexcept
{
    return {float64(value.X), float64(value.Y), float64(value.Z)};
}

[[nodiscard]] math::Vector3d IntegrateFiberQuadrature(const fiber::ReferenceFiberParameters& parameters,
                                                      math::Vector4 angularFixture) noexcept
{
    constexpr usize ELEVATION_CELLS = 2048;
    constexpr usize AZIMUTH_CELLS = 128;
    constexpr float32 ELEVATION_STEP = 2.0F / ELEVATION_CELLS;
    constexpr float32 AZIMUTH_STEP = math::kTauF / AZIMUTH_CELLS;
    constexpr float64 SOLID_ANGLE = float64(ELEVATION_STEP) * float64(AZIMUTH_STEP);
    const math::Vector3 viewTangent{angularFixture.X, angularFixture.Y, 0};
    math::Vector3d integral;
    for (usize elevation = 0; elevation < ELEVATION_CELLS; ++elevation)
    {
        const float32 sine = -1 + (float32(elevation) + 0.5F) * ELEVATION_STEP;
        const float64 radiance = float64(EvaluateAngularFixtureLight(sine, angularFixture.W == 0));
        for (usize azimuth = 0; azimuth < AZIMUTH_CELLS; ++azimuth)
        {
            const float32 phi = (float32(azimuth) + 0.5F) * AZIMUTH_STEP;
            const fiber::ReferenceFiberEvaluation evaluation =
                fiber::EvaluateReferenceFiber(parameters,
                                              angularFixture.Z,
                                              viewTangent,
                                              ReadVector(MakeDirection(sine, phi)));
            integral = integral + ReadDoubleVector(evaluation.Value) * (SOLID_ANGLE * radiance);
        }
    }
    return integral;
}

void CheckAngularQuadrature(const Records& records)
{
    using Channel = float64 math::Vector3d::*;
    constexpr usize COLOR_CHANNEL_COUNT = 3;
    constexpr StaticArray<Channel, COLOR_CHANNEL_COUNT> CHANNELS{
        {&math::Vector3d::X, &math::Vector3d::Y, &math::Vector3d::Z}};
    constexpr float64 QUADRATURE_TOLERANCE = 0.003;
    constexpr float64 STATISTICAL_DEVIATIONS = 6;
    for (usize scenario = 0; scenario < ANGULAR_SCENARIOS; ++scenario)
    {
        const usize first = scenario * LUDUS_FIBER_PARITY_WORDS;
        const math::Vector4 material = records[first + LUDUS_FIBER_PARITY_MATERIAL_WORD];
        const math::Vector4 optics = records[first + LUDUS_FIBER_PARITY_OPTICS_WORD];
        const fiber::ReferenceFiberParameters parameters{ReadVector(material),
                                                         material.W,
                                                         optics.X,
                                                         optics.Y,
                                                         optics.Z};
        const math::Vector3d integral =
            IntegrateFiberQuadrature(parameters, records[first + LUDUS_FIBER_PARITY_ANGULAR_WORD]);
        for (const usize word : ANGULAR_ESTIMATOR_WORDS)
        {
            math::Vector3d sum;
            math::Vector3d squares;
            for (usize seed = 0; seed < ANGULAR_SEEDS; ++seed)
            {
                const usize offset = (scenario + seed * ANGULAR_SCENARIOS) * LUDUS_FIBER_PARITY_WORDS;
                const math::Vector3d value = ReadDoubleVector(ReadVector(records[offset + word]));
                sum = sum + value;
                squares = squares + math::Hadamard(value, value);
            }
            const math::Vector3d mean = sum * (1.0 / ANGULAR_SEEDS);
            for (usize channel = 0; channel < CHANNELS.GetSize(); ++channel)
            {
                const Channel component = CHANNELS[channel];
                const float64 average = mean.*component;
                const float64 expected = integral.*component;
                const float64 variance = math::Max(0.0, squares.*component - sum.*component * average);
                const float64 standardError = math::Sqrt(variance / (ANGULAR_SEEDS * (ANGULAR_SEEDS - 1)));
                CAPTURE(scenario, word, channel, average, expected, standardError);
                CHECK(math::Abs(average - expected) <= STATISTICAL_DEVIATIONS * standardError + QUADRATURE_TOLERANCE);
            }
        }
    }
}
[[nodiscard]] math::Vector4 ComputeAnalyticCylinderProbe(uint32 probe) noexcept
{
    const bundle::Ray ray = bundle::GetCylinderProbeRay(probe);
    constexpr float64 RADIUS = float64(LUDUS_FIBER_BUNDLE_RADIUS);
    constexpr float64 HALF_LENGTH = float64(LUDUS_FIBER_BUNDLE_HALF_LENGTH);
    const float64 y = float64(ray.OriginWorld.Y);
    if (math::Abs(y) > RADIUS)
    {
        return {};
    }
    if (ray.DirectionWorld.Z == 0)
    {
        const float64 capDistance = (-HALF_LENGTH - float64(ray.OriginWorld.X)) / float64(ray.DirectionWorld.X);
        return {-1, 0, 0, static_cast<float32>(capDistance)};
    }
    const float64 halfChord = math::Sqrt((RADIUS - y) * (RADIUS + y));
    for (const float64 sign : {-1.0, 1.0})
    {
        const float64 distance = (sign * halfChord - float64(ray.OriginWorld.Z)) / float64(ray.DirectionWorld.Z);
        const float64 x = float64(ray.OriginWorld.X) + float64(ray.DirectionWorld.X) * distance;
        if (distance >= float64(ray.NearWorld) && math::Abs(x) <= HALF_LENGTH)
        {
            return {0, float32(y / RADIUS), float32(sign * halfChord / RADIUS), float32(distance)};
        }
    }
    return {};
}

void CheckCylinderProbes(const Records& records)
{
    constexpr float32 DISTANCE_TOLERANCE_WORLD = 0.000003F;
    constexpr float32 NORMAL_TOLERANCE = 0.00003F;
    for (uint32 probe = 0; probe < LUDUS_FIBER_BUNDLE_CYLINDER_PROBES; ++probe)
    {
        const math::Vector4 expected = ComputeAnalyticCylinderProbe(probe);
        const math::Vector4 cpu = bundle::ReadCylinderProbe(probe);
        const math::Vector4 gpu = records[probe * LUDUS_FIBER_PARITY_WORDS + LUDUS_FIBER_PARITY_CYLINDER_WORD];
        CAPTURE(probe);
        CHECK(math::Abs(cpu.W - expected.W) <= DISTANCE_TOLERANCE_WORLD);
        CHECK(math::Abs(gpu.W - expected.W) <= DISTANCE_TOLERANCE_WORLD);
        CHECK(math::Length(ReadVector(cpu) - ReadVector(expected)) <= NORMAL_TOLERANCE);
        CHECK(math::Length(ReadVector(gpu) - ReadVector(expected)) <= NORMAL_TOLERANCE);
    }
}

void CheckBundleRadiance(math::Vector3 actual, math::Vector3 expected, uint32 scenario)
{
    if (scenario != LUDUS_FIBER_BUNDLE_ABSORBING)
    {
        CheckVector({actual.X, actual.Y, actual.Z, 0}, expected);
        return;
    }
    constexpr float32 DIM_RELATIVE_TOLERANCE = 0.03F;
    constexpr float32 RADIANCE_FLOOR = 0.000005F;
    const auto checkDim = [](float32 measured, float32 reference) {
        REQUIRE(math::IsFinite(measured) == true);
        const float32 tolerance = DIM_RELATIVE_TOLERANCE * math::Max(math::Abs(reference), RADIANCE_FLOOR);
        CHECK(math::Abs(measured - reference) <= tolerance);
    };
    checkDim(actual.X, expected.X);
    checkDim(actual.Y, expected.Y);
    checkDim(actual.Z, expected.Z);
}

void CheckBundleContributions(const Records& records)
{
    StaticArray<math::Vector3, LUDUS_FIBER_BUNDLE_SCENARIOS> radiance;
    StaticArray<math::Vector3, LUDUS_FIBER_BUNDLE_SCENARIOS> crossStrand;
    for (usize i = 0; i < LUDUS_FIBER_PARITY_THREADS; ++i)
    {
        const usize offset = i * LUDUS_FIBER_PARITY_WORDS;
        const usize scenario = (i / LUDUS_FIBER_BUNDLE_PIXELS) % LUDUS_FIBER_BUNDLE_SCENARIOS;
        radiance[scenario] = radiance[scenario] + ReadVector(records[offset + LUDUS_FIBER_PARITY_BUNDLE_WORD]);
        crossStrand[scenario] =
            crossStrand[scenario] + ReadVector(records[offset + LUDUS_FIBER_PARITY_CROSS_STRAND_WORD]);
    }
    CHECK(crossStrand[0] == math::Vector3{});
    CHECK(crossStrand[LUDUS_FIBER_BUNDLE_SPARSE].X > 0);
    CHECK(crossStrand[LUDUS_FIBER_BUNDLE_DENSE].X > crossStrand[LUDUS_FIBER_BUNDLE_SPARSE].X);
    CHECK(radiance[LUDUS_FIBER_BUNDLE_DENSE].X > radiance[LUDUS_FIBER_BUNDLE_ABSORBING].X);
    CHECK(crossStrand[LUDUS_FIBER_BUNDLE_DENSE].X > crossStrand[LUDUS_FIBER_BUNDLE_ABSORBING].X);
}
} // namespace

TEST_CASE("Reference fiber evaluation and sampling agree on native compute",
          "[renderer][gpu][reference-compute][reference-fiber]")
{
    Records records;
    PrepareRecords(records);
    ExecuteReferenceFixture(ludus::shaders::reference_fiber_parity::Compute(), records);
    for (usize i = 0; i < LUDUS_FIBER_PARITY_THREADS; ++i)
    {
        CAPTURE(i);
        const usize offset = i * LUDUS_FIBER_PARITY_WORDS;
        const math::Vector4 material = records[offset + LUDUS_FIBER_PARITY_MATERIAL_WORD];
        const math::Vector4 optics = records[offset + LUDUS_FIBER_PARITY_OPTICS_WORD];
        const fiber::ReferenceFiberParameters parameters{ReadVector(material),
                                                         material.W,
                                                         optics.X,
                                                         optics.Y,
                                                         optics.Z};
        const math::Vector3 viewTangent = ReadVector(records[offset + LUDUS_FIBER_PARITY_VIEW_WORD]);
        const math::Vector3 lightTangent = ReadVector(records[offset + LUDUS_FIBER_PARITY_LIGHT_WORD]);
        const math::Vector4 draws = records[offset + LUDUS_FIBER_PARITY_DRAWS_WORD];
        const fiber::ReferenceFiberEvaluation evaluation =
            fiber::EvaluateReferenceFiber(parameters, optics.W, viewTangent, lightTangent);
        const fiber::ReferenceFiberSample sample =
            fiber::SampleReferenceFiber(parameters, optics.W, viewTangent, draws);
        const math::Vector4 evaluationWord = records[offset + LUDUS_FIBER_PARITY_EVALUATION_WORD];
        CheckVector(evaluationWord, evaluation.Value);
        CheckComponent(evaluationWord.W, evaluation.Pdf);
        for (usize order = 0; order < LUDUS_FIBER_LOBE_COUNT; ++order)
        {
            CheckVector(records[offset + LUDUS_FIBER_PARITY_LOBES_WORD + order], evaluation.Lobes[order]);
        }
        const math::Vector4 sampleWord = records[offset + LUDUS_FIBER_PARITY_SAMPLE_WORD];
        CheckVector(sampleWord, sample.DirectionTangent);
        CheckComponent(sampleWord.W, sample.Pdf);
        CheckVector(records[offset + LUDUS_FIBER_PARITY_WEIGHT_WORD], sample.Weight);
        const math::Vector4 angularFixture = records[offset + LUDUS_FIBER_PARITY_ANGULAR_WORD];
        const math::Vector3 angularViewTangent{angularFixture.X, angularFixture.Y, 0};
        const AngularMeans means =
            IntegrateAngularFixture(parameters, angularFixture.Z, angularViewTangent, i, angularFixture.W == 0);
        CheckVector(records[offset + LUDUS_FIBER_PARITY_FIBER_MEAN_WORD], means.Fiber);
        CheckVector(records[offset + LUDUS_FIBER_PARITY_LIGHT_MEAN_WORD], means.Light);
        CheckVector(records[offset + LUDUS_FIBER_PARITY_MIS_MEAN_WORD], means.Mis);
        const uint32 invocation = static_cast<uint32>(i);
        const uint32 scenario = (invocation / LUDUS_FIBER_BUNDLE_PIXELS) % LUDUS_FIBER_BUNDLE_SCENARIOS;
        const uint32 pixel = invocation % LUDUS_FIBER_BUNDLE_PIXELS;
        const bundle::LinearCapture capture = bundle::RenderCapture(invocation);
        CAPTURE(scenario, pixel);
        CheckBundleRadiance(ReadVector(records[offset + LUDUS_FIBER_PARITY_BUNDLE_WORD]), capture.Radiance, scenario);
        CheckBundleRadiance(ReadVector(records[offset + LUDUS_FIBER_PARITY_CROSS_STRAND_WORD]),
                            capture.CrossStrand,
                            scenario);
    }
    CheckAngularQuadrature(records);
    CheckCylinderProbes(records);
    CheckBundleContributions(records);
}

TEST_CASE("Compact curved strand intersection agrees on native compute",
          "[renderer][gpu][reference-compute][strand-intersection]")
{
    namespace strand = ludus::graphics::renderer::strand_intersection_fixture;
    Records records;
    records[LUDUS_STRAND_PARITY_COUNT_WORD].X = float32(strand::PROBE_COUNT);
    for (usize i = 0; i < strand::PROBE_COUNT; ++i)
    {
        const usize index = i * LUDUS_FIBER_PARITY_WORDS;
        const strand::StrandProbe& probe = strand::PROBES[i];
        const math::CubicBezier3& curve = probe.Span.CurveWorld;
        constexpr usize CUBIC_DEGREE = 3;
        const math::Vector3 firstWorld = curve.Control[0];
        const math::Vector3 secondWorld = curve.Control[1];
        const math::Vector3 thirdWorld = curve.Control[2];
        const math::Vector3 lastWorld = curve.Control[CUBIC_DEGREE];
        records[index] = {firstWorld.X, firstWorld.Y, firstWorld.Z, probe.Span.StartRadiusWorld};
        records[index + 1] = {secondWorld.X, secondWorld.Y, secondWorld.Z, probe.Span.EndRadiusWorld};
        records[index + 2] = {thirdWorld.X, thirdWorld.Y, thirdWorld.Z, float32(probe.Span.Strand)};
        records[index + CUBIC_DEGREE] = {lastWorld.X, lastWorld.Y, lastWorld.Z, float32(probe.Span.Caps)};
        const math::Vector3 originWorld = probe.Ray.RayWorld.Origin;
        const math::Vector3 directionWorld = probe.Ray.RayWorld.Direction;
        records[index + LUDUS_STRAND_PARITY_IN_ORIGIN_WORD] = {originWorld.X,
                                                               originWorld.Y,
                                                               originWorld.Z,
                                                               probe.Ray.MinimumDistanceWorld};
        records[index + LUDUS_STRAND_PARITY_IN_DIRECTION_WORD] = {directionWorld.X,
                                                                  directionWorld.Y,
                                                                  directionWorld.Z,
                                                                  probe.Ray.MaximumDistanceWorld};
    }
    ExecuteReferenceFixture(ludus::shaders::reference_strand_parity::Compute(), records);
    for (usize i = 0; i < strand::PROBE_COUNT; ++i)
    {
        const usize index = i * LUDUS_FIBER_PARITY_WORDS;
        const math::Vector4 normal = records[index + LUDUS_STRAND_PARITY_OUT_NORMAL_WORD];
        const math::Vector4 tangent = records[index + LUDUS_STRAND_PARITY_OUT_TANGENT_WORD];
        const math::Vector4 attributes = records[index + LUDUS_STRAND_PARITY_OUT_ATTRIBUTE_WORD];
        const fiber::ReferenceStrandHit hit
        {
            .TangentWorld = ReadVector(tangent),
            .NormalWorld = ReadVector(normal),
            .DistanceWorld = normal.W,
            .Parameter = attributes.X,
            .SignedOffset = attributes.Y,
            .Strand = static_cast<uint32>(attributes.Z),
            .IsCap = attributes.W == 1,
        };
        strand::CheckStrandProbe(strand::PROBES[i],
                                 hit,
                                 static_cast<fiber::ReferenceStrandIntersection>(uint32(tangent.W)));
    }
}

TEST_CASE("Packed compact strand BVH preserves nearest primitive identity on native compute",
          "[renderer][gpu][reference-compute][strand-bvh]")
{
    namespace strand = ludus::graphics::renderer::strand_intersection_fixture;
    constexpr usize STRAIGHT_PROBE = 1;
    constexpr usize SPAN_COUNT = 8;
    constexpr usize RAY_COUNT = 2;
    constexpr float32 TRANSLATION_WORLD = 0.25F;
    constexpr usize BUDGET = usize{1} << 20;
    const strand::StrandProbe& probe = strand::PROBES[STRAIGHT_PROBE];
    StaticArray<fiber::ReferenceStrandSpan, SPAN_COUNT> spans;
    for (usize i = 0; i < spans.GetSize(); ++i)
    {
        spans[i] = probe.Span;
        spans[i].Strand += static_cast<uint32>(i);
        for (math::Vector3& controlWorld : spans[i].CurveWorld.Control)
        {
            controlWorld.Z += TRANSLATION_WORLD * static_cast<float32>(i);
        }
    }
    fiber::ReferenceStrandScene scene;
    REQUIRE(fiber::BuildReferenceStrandScene({spans.GetData(), spans.GetSize()}, BUDGET, scene) ==
            rhi::RasterStatus::Ready);
    Records records;
    records[LUDUS_STRAND_PARITY_COUNT_WORD] = {float32(RAY_COUNT), 0, 0, 1};
    const usize packedWords = fiber::GetReferenceStrandSceneWordCount(scene);
    REQUIRE(packedWords <= WORDS - LUDUS_STRAND_PARITY_TREE_BASE_WORD);
    REQUIRE(
        fiber::PackReferenceStrandScene(scene, {records.GetData() + LUDUS_STRAND_PARITY_TREE_BASE_WORD, packedWords}) ==
        true);
    const float32 clippedNear = probe.Expected.DistanceWorld + TRANSLATION_WORLD * 0.75F;
    for (usize i = 0; i < RAY_COUNT; ++i)
    {
        const usize offset = i * LUDUS_FIBER_PARITY_WORDS;
        records[offset + LUDUS_STRAND_PARITY_IN_ORIGIN_WORD] = {0, 0, 0, i == 0 ? 0.0F : clippedNear};
        records[offset + LUDUS_STRAND_PARITY_IN_DIRECTION_WORD] = {0, 0, 1, probe.Ray.MaximumDistanceWorld};
    }
    ExecuteReferenceFixture(ludus::shaders::reference_strand_parity::Compute(), records);
    for (usize i = 0; i < RAY_COUNT; ++i)
    {
        const usize offset = i * LUDUS_FIBER_PARITY_WORDS;
        strand::StrandProbe expected = probe;
        expected.Expected.DistanceWorld += TRANSLATION_WORLD * static_cast<float32>(i);
        expected.Expected.Strand += static_cast<uint32>(i);
        const math::Vector4 normal = records[offset + LUDUS_STRAND_PARITY_OUT_NORMAL_WORD];
        const math::Vector4 tangent = records[offset + LUDUS_STRAND_PARITY_OUT_TANGENT_WORD];
        const math::Vector4 attributes = records[offset + LUDUS_STRAND_PARITY_OUT_ATTRIBUTE_WORD];
        const fiber::ReferenceStrandHit hit
        {
            .TangentWorld = ReadVector(tangent),
            .NormalWorld = ReadVector(normal),
            .DistanceWorld = normal.W,
            .Parameter = attributes.X,
            .SignedOffset = attributes.Y,
            .Strand = static_cast<uint32>(attributes.Z),
            .Primitive = static_cast<uint32>(records[offset + LUDUS_STRAND_PARITY_OUT_PRIMITIVE_WORD].X),
            .IsCap = attributes.W == 1,
        };
        strand::CheckStrandProbe(expected, hit, static_cast<fiber::ReferenceStrandIntersection>(uint32(tangent.W)));
        CHECK(hit.Primitive == i);
    }
}
