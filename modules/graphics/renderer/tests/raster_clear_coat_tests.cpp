#include "../src/internal/reference_dielectric.h"
#include "recipe_ab_timing.h"
#include "renderer_clustered_authored.h"
#include "renderer_clustered_authored_shadow.h"
#include "renderer_clustered_clear_coat_trial.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_output.h"
#include "renderer_shadow.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdlib>

namespace
{
using namespace ludus::foundation;
namespace format = ludus::content::scene_format;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;

constexpr math::Vector3 NORMAL_WORLD{0, 0, 1};
constexpr math::Vector3 WOOD{0.48F, 0.27F, 0.13F};
constexpr math::Vector3 WHITE{1, 1, 1};
constexpr uint32 PATCH_COUNT = 3;
constexpr uint32 PIXEL_BYTES = 4;
constexpr float32 UNORM_SCALE = 255;
constexpr float32 SUBSTRATE_ERROR_BUDGET = 0.15F;
constexpr float32 SUBSTRATE_ERROR_FLOOR = 0.015F;
constexpr float32 RECIPROCITY_TOLERANCE = 0.025F;
constexpr float32 TRIAL_ALPHA = 0.25F;

struct Coat final
{
    float32 Alpha = TRIAL_ALPHA;
    float32 Eta = 1.5F;
    float32 Thickness = 0.125F;
};

struct Probe final
{
    math::Vector3 ViewWorld = NORMAL_WORLD;
    math::Vector3 IncidentWorld = NORMAL_WORLD;
    bool HasEnvironment = false;
    float32 IncidentFlux = 1;
};

struct PatchRadiance final
{
    math::Vector3 Black;
    math::Vector3 Wood;
    math::Vector3 Bare;
};

format::MaterialScattering MakeScattering(Coat coat)
{
    format::MaterialScattering scattering;
    scattering.Model = format::MaterialModel::CoatedDiffuse;
    scattering.AlphaU = coat.Alpha;
    scattering.AlphaV = coat.Alpha;
    scattering.CoatingEta = coat.Eta;
    scattering.CoatingThickness = coat.Thickness;
    return scattering;
}

template <typename GetStatus>
void WaitUntilReady(const GetStatus& getStatus)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    Status status = getStatus();
    while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::YieldThread();
        status = getStatus();
    }
    REQUIRE(status == Status::Ready);
}

class RasterFixture final
{
public:
    RasterFixture(rhi::DeviceHandle device, rhi::SurfaceHandle surface, uint32 width, uint32 height)
        : mDevice(device), mSurface(surface), mWidth(width), mHeight(height)
    {
        REQUIRE(mRenderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
                Status::Ready);
        REQUIRE(mRenderer.InitializeViews(shaders::renderer_composite::Vertex(),
                                          shaders::renderer_composite::Fragment()) == Status::Ready);
        REQUIRE(mRenderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                             shaders::renderer_output::Fragment(),
                                             shaders::renderer_shadow::Fragment()) == Status::Ready);
        REQUIRE(rhi::CreateTexture(device, {width, height, rhi::RasterFormat::Rgba8Unorm, true}, {}, mTarget) ==
                Status::Ready);

        constexpr usize VERTEX_COUNT = 4;
        constexpr usize INDEX_COUNT = 6;
        constexpr StaticArray<math::Vector3, VERTEX_COUNT> POSITIONS_WORLD{
            {{-1, -1, 0.5F}, {1, -1, 0.5F}, {1, 1, 0.5F}, {-1, 1, 0.5F}}};
        constexpr StaticArray<math::Vector3, VERTEX_COUNT> NORMALS_WORLD{
            {NORMAL_WORLD, NORMAL_WORLD, NORMAL_WORLD, NORMAL_WORLD}};
        constexpr StaticArray<uint32, INDEX_COUNT> INDICES{{0, 1, 2, 0, 2, 3}};
        rr::MeshDescription mesh{POSITIONS_WORLD.GetData(), VERTEX_COUNT, INDICES.GetData(), INDEX_COUNT};
        mesh.Normals = NORMALS_WORLD.GetData();
        REQUIRE(mRenderer.CreateMesh(mesh, mMesh) == Status::Ready);
        prepareProgram(shaders::renderer_clustered_authored::Vertex(),
                       shaders::renderer_clustered_authored::Fragment(),
                       mBaseline);
        prepareProgram(shaders::renderer_clustered_clear_coat_trial::Vertex(),
                       shaders::renderer_clustered_clear_coat_trial::Fragment(),
                       mTrial);
    }

    ~RasterFixture()
    {
        mRenderer.Reset();
        static_cast<void>(rhi::Destroy(mDevice, mTarget));
    }

    rr::PreparedView Prepare(Coat coat, Probe probe, bool shouldUseTrial)
    {
        rr::DirectLight light;
        light.SourceId = 1;
        light.Direction = probe.IncidentWorld * -1;
        light.Intensity = probe.IncidentFlux;
        const rr::LightClusterDescription clusters;

        StaticArray<rr::SceneItem, PATCH_COUNT> items{};
        for (uint32 patch = 0; patch < PATCH_COUNT; ++patch)
        {
            const math::Vector3 albedo = patch == 0 ? math::Vector3{} : WOOD;
            rr::LitMaterialDescription material;
            material.Surface.Tint = {albedo.X, albedo.Y, albedo.Z, 1};
            material.AreAuthoredInputsEnabled = true;
            material.Clusters = &clusters;
            if (probe.HasEnvironment == true)
            {
                material.EnvironmentIrradiance = WHITE * math::kPiF;
                material.EnvironmentRadiance = WHITE;
            }
            else
            {
                material.Lights = &light;
                material.LightCount = 1;
            }
            if (patch < PATCH_COUNT - 1)
            {
                material.Scattering = MakeScattering(coat);
                material.Roughness = math::Sqrt(coat.Alpha);
            }
            rr::SceneItem& item = items[patch];
            item.SourceId = patch + 1;
            item.Geometry = mMesh;
            constexpr float32 PATCH_SCALE = 1.0F / static_cast<float32>(PATCH_COUNT);
            item.Transform = math::ToAffine3(
            {
                .Translation = {(2 * static_cast<float32>(patch) + 1) * PATCH_SCALE - 1, 0, 0},
                .Scale = {PATCH_SCALE, 1, 1},
            });
            rr::LightSelection selected;
            const Status status = mRenderer.CreateLitMaterial(shouldUseTrial == true ? mTrial : mBaseline,
                                                              material,
                                                              item.Surface,
                                                              selected);
            REQUIRE((status == Status::Ready || status == Status::Pending));
            WaitUntilReady([&]() { return mRenderer.GetStatus(item.Surface); });
        }
        rr::Snapshot snapshot;
        REQUIRE(mRenderer.CreateSnapshot(items.GetData(), items.GetSize(), snapshot) == Status::Ready);
        rr::ViewDescription view;
        view.OrthographicCamera = true;
        view.CameraForward = probe.ViewWorld * -1;
        rr::ViewReport report;
        rr::PreparedView prepared;
        const Status status = mRenderer.PrepareView(snapshot, view, prepared, report);
        REQUIRE((status == Status::Ready || status == Status::Pending));
        WaitUntilReady([&]() { return mRenderer.GetStatus(prepared); });
        REQUIRE(mRenderer.Release(snapshot) == Status::Ready);
        for (rr::SceneItem& item : items)
        {
            REQUIRE(mRenderer.Release(item.Surface) == Status::Ready);
        }
        return prepared;
    }

    void Draw(rr::PreparedView view)
    {
        REQUIRE(rhi::BeginFrame(mDevice, mSurface) == rhi::DeviceStatus::Ready);
        REQUIRE(mRenderer.DrawView(view, { .Color = mTarget }) == Status::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(mDevice, completion) == Status::Ready);
        WaitUntilReady([&]() {
            REQUIRE(rhi::PollLifetime(mDevice) == Status::Ready);
            return rhi::GetStatus(mDevice, completion);
        });
    }

    PatchRadiance Measure(Coat coat, Probe probe, bool shouldUseTrial)
    {
        rr::PreparedView prepared = Prepare(coat, probe, shouldUseTrial);
        Draw(prepared);
        REQUIRE(mRenderer.Release(prepared) == Status::Ready);
        return {readPatch(0), readPatch(1), readPatch(PATCH_COUNT - 1)};
    }

private:
    void prepareProgram(const rhi::RasterShaderDescription& vertex,
                        const rhi::RasterShaderDescription& fragment,
                        rr::MaterialProgram& outProgram)
    {
        const Status status = mRenderer.PrewarmLitProgram(vertex,
                                                          fragment,
                                                          shaders::renderer_clustered_authored_shadow::Fragment(),
                                                          outProgram);
        REQUIRE((status == Status::Ready || status == Status::Pending));
        WaitUntilReady([&]() { return mRenderer.GetStatus(outProgram); });
    }

    math::Vector3 readPatch(uint32 index)
    {
        rhi::ReadbackTicket ticket;
        const uint32 x = ((index * 2 + 1) * mWidth) / (PATCH_COUNT * 2);
        REQUIRE(rhi::RequestTextureReadback(mDevice,
                                            mTarget,
                                            { .X = x, .Y = mHeight / 2, .Width = 1, .Height = 1 },
                                            PIXEL_BYTES,
                                            ticket) == Status::Pending);
        WaitUntilReady([&]() {
            REQUIRE(rhi::PollLifetime(mDevice) == Status::Ready);
            return rhi::GetStatus(mDevice, ticket);
        });
        StaticArray<uint8, PIXEL_BYTES> bytes{};
        REQUIRE(rhi::CopyReadback(mDevice, ticket, bytes.GetData(), bytes.GetSize()) == Status::Ready);
        REQUIRE(rhi::Release(mDevice, ticket) == Status::Ready);
        REQUIRE(bytes[3] == UNORM_SCALE);
        REQUIRE(bytes[0] < UNORM_SCALE);
        return {bytes[0] / UNORM_SCALE, bytes[1] / UNORM_SCALE, bytes[2] / UNORM_SCALE};
    }

    rhi::DeviceHandle mDevice;
    rhi::SurfaceHandle mSurface;
    uint32 mWidth;
    uint32 mHeight;
    rr::Renderer mRenderer;
    rhi::TextureHandle mTarget;
    rr::Mesh mMesh;
    rr::MaterialProgram mBaseline;
    rr::MaterialProgram mTrial;
};

float32 ComputeReferenceResponse(Coat coat, Probe probe, math::Vector3 albedo, uint32 sampleCount)
{
    rr::ReferenceBsdf material;
    material.BaseColor = albedo;
    material.Scattering = MakeScattering(coat);
    rr::ReferenceBsdfRandomContext random;
    float64 total = 0;
    for (uint32 sample = 0; sample < sampleCount; ++sample)
    {
        random.Address.Event = sample;
        rr::ReferenceBsdfEvaluation evaluation;
        REQUIRE(rr::EvaluateReferenceBsdf(material,
                                          NORMAL_WORLD,
                                          probe.ViewWorld,
                                          probe.IncidentWorld,
                                          evaluation,
                                          random) == Status::Ready);
        total += static_cast<float64>(evaluation.Value.X);
    }
    return static_cast<float32>(total / sampleCount);
}

// A unit-radiance white hemisphere integrates the same cosine-weighted response as directional-hemispherical
// reflectance by reciprocity. The paired transport's continuation weight accounts for proposal density and the
// projected solid angle.
float32 IntegrateReferenceResponse(Coat coat, math::Vector3 viewWorld, math::Vector3 albedo)
{
    constexpr uint32 SAMPLE_COUNT = 16384;
    constexpr math::RandomKey SAMPLER_KEY{0x1375};
    rr::ReferenceBsdf material;
    material.BaseColor = albedo;
    material.Scattering = MakeScattering(coat);
    rr::ReferenceBsdfRandomContext random;
    float64 reflected = 0;
    for (uint32 event = 0; event < SAMPLE_COUNT; ++event)
    {
        random.Address.Event = event;
        const math::Vector3 samples{math::SampleFloat01(SAMPLER_KEY, { .Event = event, .Dimension = 0 }),
                                    math::SampleFloat01(SAMPLER_KEY, { .Event = event, .Dimension = 1 }),
                                    math::SampleFloat01(SAMPLER_KEY, { .Event = event, .Dimension = 2 })};
        rr::ReferenceBsdfSample sample;
        REQUIRE(rr::SampleReferenceBsdf(material, NORMAL_WORLD, viewWorld, samples, sample, random) == Status::Ready);
        if (sample.Accepted == true)
        {
            reflected += static_cast<float64>(sample.Weight.X);
        }
    }
    return static_cast<float32>(reflected / SAMPLE_COUNT);
}

float32 GetScatteringResponse(math::Vector3 radiance, Probe probe)
{
    return radiance.X / probe.IncidentWorld.Z;
}

float32 ComputeSubstrateError(PatchRadiance patches, Probe probe, float32 reference)
{
    const float32 substrate = GetScatteringResponse(patches.Wood - patches.Black, probe);
    return math::Abs(substrate - reference) / math::Max(reference, SUBSTRATE_ERROR_FLOOR);
}
// Scan perpendicular to the view-normal plane about the mirror direction. Both sides give
// the same result for the isotropic coat, so double the interpolated half-maximum crossing.
void MeasureHighlightWidths(RasterFixture& inoutFixture, math::Vector3 viewWorld)
{
    constexpr float32 DEGREES_PER_HALF_TURN = 180;
    constexpr float32 ANGLE_STEP_DEGREES = 2;
    constexpr uint32 ANGLE_STEPS = 44;
    constexpr float32 NORMAL_INCIDENT_FLUX = 3;
    constexpr float32 GRAZING_INCIDENT_FLUX = 0.25F;
    constexpr math::Vector3 ACROSS_WORLD{0, 1, 0};
    const math::Vector3 mirrorWorld{-viewWorld.X, 0, viewWorld.Z};
    const float32 flux = viewWorld.Z == 1 ? NORMAL_INCIDENT_FLUX : GRAZING_INCIDENT_FLUX;
    const Coat coat;
    struct Crossing final
    {
        float32 Half = 0;
        float32 Previous = 0;
        float32 WidthDegrees = 0;
    };
    constexpr usize PROFILE_COUNT = 3;
    StaticArray<Crossing, PROFILE_COUNT> crossings{};
    for (uint32 step = 0; step <= ANGLE_STEPS; ++step)
    {
        const float32 degrees = static_cast<float32>(step) * ANGLE_STEP_DEGREES;
        const float32 radians = degrees * math::kPiF / DEGREES_PER_HALF_TURN;
        const math::Vector3 lightWorld = mirrorWorld * math::Cos(radians) + ACROSS_WORLD * math::Sin(radians);
        const Probe probe{ .ViewWorld = viewWorld, .IncidentWorld = lightWorld, .IncidentFlux = flux };
        const PatchRadiance baseline = inoutFixture.Measure(coat, probe, false);
        const PatchRadiance trial = inoutFixture.Measure(coat, probe, true);
        const float32 reference = ComputeReferenceResponse(coat, probe, {}, 1) * lightWorld.Z * flux;
        const StaticArray<float32, PROFILE_COUNT> responses{{baseline.Black.X, trial.Black.X, reference}};
        for (usize index = 0; index < responses.GetSize(); ++index)
        {
            Crossing& crossing = crossings[index];
            const float32 value = responses[index];
            if (step == 0)
            {
                REQUIRE(value > 0);
                crossing.Half = value * 0.5F;
            }
            else if (crossing.WidthDegrees == 0 && value < crossing.Half)
            {
                const float32 fraction = (crossing.Previous - crossing.Half) / (crossing.Previous - value);
                crossing.WidthDegrees = 2 * (degrees - (1 - fraction) * ANGLE_STEP_DEGREES);
            }
            crossing.Previous = value;
        }
        if (crossings[0].WidthDegrees > 0 && crossings[1].WidthDegrees > 0 && crossings[2].WidthDegrees > 0)
        {
            break;
        }
    }
    for (const Crossing& crossing : crossings)
    {
        REQUIRE(crossing.WidthDegrees > 0);
    }
    WARN("Black half-maximum width in degrees at view cosine "
         << viewWorld.Z << ": baseline/trial/reference " << crossings[0].WidthDegrees << " / "
         << crossings[1].WidthDegrees << " / " << crossings[2].WidthDegrees);
}
} // namespace

TEST_CASE("Opaque clear-coat trial reads all three World coating values in linear raster",
          "[renderer][gpu][raster-clear-coat]")
{
    rhi::Shutdown();
    struct DeviceGuard final
    {
        ~DeviceGuard()
        {
            rhi::Shutdown();
        }
    } guard;
    namespace testing = ludus::graphics::renderer::testing;
    const bool isBenchmark = testing::IsRecipeBenchmark();
    constexpr uint32 TRIAL_WIDTH = 96;
    constexpr uint32 TRIAL_HEIGHT = 32;
    constexpr uint32 BENCHMARK_WIDTH = 1920;
    constexpr uint32 BENCHMARK_HEIGHT = 1080;
    const uint32 width = isBenchmark == true ? BENCHMARK_WIDTH : TRIAL_WIDTH;
    const uint32 height = isBenchmark == true ? BENCHMARK_HEIGHT : TRIAL_HEIGHT;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.RequiredProfile.Raster.MinBindings = 11;
    description.EnableGpuTiming = isBenchmark;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo startup;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = width, .Height = height }, description, device, surface, &startup);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && startup.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter on this host");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    RasterFixture fixture(device, surface, width, height);

    constexpr math::Vector3 GRAZING_WORLD{0.96F, 0, 0.28F};
    constexpr math::Vector3 OBLIQUE_WORLD{-0.8F, 0, 0.6F};
    const Probe forward{GRAZING_WORLD, OBLIQUE_WORLD};
    const Probe reverse{OBLIQUE_WORLD, GRAZING_WORLD};
    const Coat matched{ .Eta = 1, .Thickness = 0.25F };
    const PatchRadiance a = fixture.Measure(matched, forward, true);
    const PatchRadiance b = fixture.Measure(matched, reverse, true);
    CHECK(a.Black.X == 0);
    CHECK(b.Black.X == 0);
    const float64 opticalDepth = static_cast<float64>(matched.Thickness) * (1 / static_cast<float64>(GRAZING_WORLD.Z) +
                                                                            1 / static_cast<float64>(OBLIQUE_WORLD.Z));
    const float32 exact = WOOD.X * static_cast<float32>(math::Exp(-opticalDepth)) / math::kPiF;
    // Each measurement has at most half a UNORM quantum of error before removing the incident cosine.
    CHECK(GetScatteringResponse(a.Wood, forward) ==
          Catch::Approx(exact).margin(0.5F / (UNORM_SCALE * OBLIQUE_WORLD.Z)));
    CHECK(GetScatteringResponse(b.Wood, reverse) ==
          Catch::Approx(exact).margin(0.5F / (UNORM_SCALE * GRAZING_WORLD.Z)));
    CHECK(math::Abs(GetScatteringResponse(a.Wood, forward) - GetScatteringResponse(b.Wood, reverse)) <
          RECIPROCITY_TOLERANCE);
    const PatchRadiance legacy = fixture.Measure(matched, forward, false);
    const PatchRadiance legacyThick = fixture.Measure({ .Eta = 1.75F, .Thickness = 1 }, forward, false);
    CHECK(legacy.Wood.X == legacyThick.Wood.X);
    CHECK(legacy.Bare.X == a.Bare.X);
    CHECK(a.Wood.X < legacy.Wood.X);

    const PatchRadiance directional = fixture.Measure({}, forward, true);
    const PatchRadiance swapped = fixture.Measure({}, reverse, true);
    const float32 coatResidual =
        math::Abs(GetScatteringResponse(directional.Black, forward) - GetScatteringResponse(swapped.Black, reverse));
    const float32 substrateResidual = math::Abs(GetScatteringResponse(directional.Wood - directional.Black, forward) -
                                                GetScatteringResponse(swapped.Wood - swapped.Black, reverse));
    WARN("Raster direct reciprocity absolute residual, coat/substrate: " << coatResidual << " / " << substrateResidual);
    CHECK(coatResidual < RECIPROCITY_TOLERANCE);
    CHECK(substrateResidual < RECIPROCITY_TOLERANCE);

    const PatchRadiance centre = fixture.Measure({}, {}, true);
    const PatchRadiance rougher = fixture.Measure({ .Alpha = 0.5F }, {}, true);
    const PatchRadiance noContrast = fixture.Measure({ .Eta = 1 }, {}, true);
    const PatchRadiance thicker = fixture.Measure({ .Thickness = 0.5F }, {}, true);
    CHECK(rougher.Black.X < centre.Black.X);
    CHECK(noContrast.Black.X == 0);
    CHECK(thicker.Black.X == centre.Black.X);
    CHECK(thicker.Wood.X < centre.Wood.X);

    constexpr uint32 REFERENCE_SAMPLES = 4096;
    constexpr usize COAT_COUNT = 3;
    constexpr StaticArray<Coat, COAT_COUNT> COATS{
        {{ .Alpha = 0.18F, .Eta = 1.3F }, {}, { .Alpha = 0.6F, .Eta = 1.7F, .Thickness = 0.5F }}};
    float32 baselineWorst = 0;
    float32 trialWorst = 0;
    for (const Coat& coat : COATS)
    {
        for (const Probe probe : {Probe{}, forward})
        {
            CAPTURE(coat.Alpha, coat.Eta, coat.Thickness, probe.ViewWorld.Z);
            const PatchRadiance baseline = fixture.Measure(coat, probe, false);
            const PatchRadiance trial = fixture.Measure(coat, probe, true);
            CHECK(baseline.Bare.X == trial.Bare.X);
            const float32 black = ComputeReferenceResponse(coat, probe, {}, 1);
            const float32 wood = ComputeReferenceResponse(coat, probe, WOOD, REFERENCE_SAMPLES);
            CHECK(trial.Black.X == Catch::Approx(black * probe.IncidentWorld.Z).margin(1 / UNORM_SCALE));
            baselineWorst = math::Max(baselineWorst, ComputeSubstrateError(baseline, probe, wood - black));
            trialWorst = math::Max(trialWorst, ComputeSubstrateError(trial, probe, wood - black));
        }
    }
    WARN("Max direct substrate error (baseline / trial / budget): " << baselineWorst << " / " << trialWorst << " / "
                                                                    << SUBSTRATE_ERROR_BUDGET);

    const PatchRadiance environment = fixture.Measure(matched, { .HasEnvironment = true }, true);
    const PatchRadiance environmentClear = fixture.Measure(
        {
            .Eta = 1,
            .Thickness = 0,
        },
        {
            .HasEnvironment = true,
        },
        true);
    const PatchRadiance environmentReflecting = fixture.Measure({}, { .HasEnvironment = true }, true);
    CHECK(environment.Black.X == 0);
    CHECK(environmentClear.Wood.X == Catch::Approx(WOOD.X).margin(1 / UNORM_SCALE));
    CHECK(environment.Wood.X < environmentClear.Wood.X);
    CHECK(environmentReflecting.Black.X > 0);
    CHECK(environmentReflecting.Wood.X > environmentReflecting.Black.X);

    for (const math::Vector3 viewWorld : {NORMAL_WORLD, GRAZING_WORLD})
    {
        const Coat coat;
        const Probe furnace{ .ViewWorld = viewWorld, .HasEnvironment = true };
        const PatchRadiance baseline = fixture.Measure(coat, furnace, false);
        const PatchRadiance trial = fixture.Measure(coat, furnace, true);
        const float32 referenceCoat = IntegrateReferenceResponse(coat, viewWorld, {});
        const float32 referenceWood = IntegrateReferenceResponse(coat, viewWorld, WOOD);
        WARN("Unit furnace, view cosine " << viewWorld.Z << ": black baseline/trial/reference " << baseline.Black.X
                                          << " / " << trial.Black.X << " / " << referenceCoat << "; wood-minus-black "
                                          << baseline.Wood.X - baseline.Black.X << " / " << trial.Wood.X - trial.Black.X
                                          << " / " << referenceWood - referenceCoat);
    }

    if (std::getenv("LUDUS_CLEAR_COAT_ANGULAR_SWEEP") != nullptr)
    {
        MeasureHighlightWidths(fixture, NORMAL_WORLD);
        MeasureHighlightWidths(fixture, GRAZING_WORLD);
    }

    if (isBenchmark == true)
    {
        constexpr usize VARIANT_COUNT = 2;
        const StaticArray<rr::PreparedView, VARIANT_COUNT> views{
            {fixture.Prepare({}, {}, false), fixture.Prepare({}, {}, testing::IsRecipeAbControl() == false)}};
        testing::RunRecipeAbTiming(device, "opaque-clear-coat", width, height, [&](usize variant) {
            fixture.Draw(views[variant]);
        });
    }
}

namespace
{
float32 ComputeTransmittedLeg(Coat coat, float32 cosine)
{
    const float32 cosineCoat = coat.Eta == 1 ? cosine : math::Sqrt(1 - (1 - cosine * cosine) / (coat.Eta * coat.Eta));
    const float32 reflectance = coat.Eta == 1 ? 0 : rr::internal::ComputeDielectricFresnel(cosine, coat.Eta);
    return (1 - reflectance) *
           static_cast<float32>(math::Exp(-static_cast<float64>(coat.Thickness) / static_cast<float64>(cosineCoat)));
}

float32 ComputeTrialSubstrate(Coat coat, Probe probe, float32 albedo)
{
    return albedo * ComputeTransmittedLeg(coat, probe.ViewWorld.Z) *
           ComputeTransmittedLeg(coat, probe.IncidentWorld.Z) / (math::kPiF * coat.Eta * coat.Eta);
}

struct SubstrateFit final
{
    float32 Factor = 1;
    float32 Exponent = 0;
};

constexpr uint32 FIT_REFERENCE_SAMPLES = 16384;
constexpr float32 MINIMUM_FIT_COSINE = 0.2F;
constexpr float32 MODERATE_ALBEDO = 0.48F;
constexpr float32 BRIGHT_ALBEDO = 0.85F;
constexpr math::Vector3 OBLIQUE_WORLD{-0.8F, 0, 0.6F};
constexpr math::Vector3 GRAZING_WORLD{0.96F, 0, 0.28F};
constexpr math::Vector3 GRAZING_SIDE_WORLD{0, 0.96F, 0.28F};

float32 ComputeReferenceSubstrate(Coat coat, Probe probe, float32 albedo)
{
    return ComputeReferenceResponse(coat, probe, WHITE * albedo, FIT_REFERENCE_SAMPLES) -
           ComputeReferenceResponse(coat, probe, {}, 1);
}

// Thanks to Héloïse de Dinechin and Laurent Belcour, Rendering Layered Materials with Diffuse Interfaces,
// I3D 2022, sections 3–4, https://arxiv.org/abs/2203.11835. Hold direct interface reflection fixed and
// fit the substrate interaction alone. This two-coefficient trial tests a reciprocal power correction
// to the transmitted Lambertian lobe, with no tables or extrapolation below the measured cosine range.
SubstrateFit FitIndirectLobe(Coat coat)
{
    const Probe normal;
    const Probe oblique{OBLIQUE_WORLD, OBLIQUE_WORLD};
    const float32 normalCorrection =
        ComputeReferenceSubstrate(coat, normal, MODERATE_ALBEDO) / ComputeTrialSubstrate(coat, normal, MODERATE_ALBEDO);
    const float32 obliqueCorrection = ComputeReferenceSubstrate(coat, oblique, MODERATE_ALBEDO) /
                                      ComputeTrialSubstrate(coat, oblique, MODERATE_ALBEDO);
    REQUIRE(normalCorrection > 0);
    REQUIRE(obliqueCorrection > 0);
    const float64 logCosines = math::Log(static_cast<float64>(OBLIQUE_WORLD.Z) * static_cast<float64>(OBLIQUE_WORLD.Z));
    return {normalCorrection,
            static_cast<float32>(math::Log(static_cast<float64>(obliqueCorrection / normalCorrection)) / logCosines)};
}

float32 EvaluateFittedSubstrate(Coat coat, Probe probe, float32 albedo, SubstrateFit fit)
{
    const float32 cosineView = probe.ViewWorld.Z;
    const float32 cosineLight = probe.IncidentWorld.Z;
    const float32 substrate = ComputeTrialSubstrate(coat, probe, albedo);
    if (cosineView < MINIMUM_FIT_COSINE || cosineLight < MINIMUM_FIT_COSINE)
    {
        return substrate;
    }
    const float64 cosineProduct = static_cast<float64>(cosineView) * static_cast<float64>(cosineLight);
    return substrate * fit.Factor * static_cast<float32>(math::Pow(cosineProduct, static_cast<float64>(fit.Exponent)));
}

math::Vector3 MakeHemisphereDirectionWorld(float32 cosine, float32 azimuth)
{
    const float32 sine = math::Sqrt(1 - cosine * cosine);
    return {sine * math::Cos(azimuth), sine * math::Sin(azimuth), cosine};
}

struct ReflectanceIntegral final
{
    float64 Coat = 0;
    float64 Substrate = 0;
    float64 FittedSubstrate = 0;
};

ReflectanceIntegral IntegrateTrialReflectance(Coat coat, math::Vector3 incidentWorld, SubstrateFit fit)
{
    constexpr uint32 COSINE_SQUARED_STEPS = 96;
    constexpr uint32 AZIMUTH_STEPS = 96;
    ReflectanceIntegral sum;
    for (uint32 row = 0; row < COSINE_SQUARED_STEPS; ++row)
    {
        const float32 cosineView = math::Sqrt((static_cast<float32>(row) + 0.5F) / COSINE_SQUARED_STEPS);
        for (uint32 column = 0; column < AZIMUTH_STEPS; ++column)
        {
            const float32 azimuth = 2 * math::kPiF * (static_cast<float32>(column) + 0.5F) / AZIMUTH_STEPS;
            const Probe probe{MakeHemisphereDirectionWorld(cosineView, azimuth), incidentWorld};
            sum.Coat += static_cast<float64>(ComputeReferenceResponse(coat, probe, {}, 1));
            sum.Substrate += static_cast<float64>(ComputeTrialSubstrate(coat, probe, 1));
            sum.FittedSubstrate += static_cast<float64>(EvaluateFittedSubstrate(coat, probe, 1, fit));
        }
    }
    const float64 solidAngle = math::kPi / (COSINE_SQUARED_STEPS * AZIMUTH_STEPS);
    return {sum.Coat * solidAngle, sum.Substrate * solidAngle, sum.FittedSubstrate * solidAngle};
}
} // namespace

TEST_CASE("Measure a fitted substrate lobe and directional clear-coat reflectance", "[.clear-coat-fit]")
{
    constexpr Coat ROUGH_COAT{ .Alpha = 0.6F };
    constexpr Coat MATCHED_COAT{ .Alpha = 0.6F, .Eta = 1 };
    constexpr float64 ENERGY_TOLERANCE = 0.02;
    const Probe asymmetric{GRAZING_WORLD, OBLIQUE_WORLD};
    const Probe reversed{OBLIQUE_WORLD, GRAZING_WORLD};
    for (const Coat coat : {ROUGH_COAT, MATCHED_COAT})
    {
        const SubstrateFit fit = FitIndirectLobe(coat);
        float32 maximumTrialError = 0;
        float32 maximumFitError = 0;
        for (const Probe probe : {asymmetric, reversed, Probe{GRAZING_WORLD, GRAZING_SIDE_WORLD}})
        {
            for (const float32 albedo : {0.0F, MODERATE_ALBEDO, BRIGHT_ALBEDO})
            {
                const float32 reference = ComputeReferenceSubstrate(coat, probe, albedo);
                const float32 trial = ComputeTrialSubstrate(coat, probe, albedo);
                const float32 fitted = EvaluateFittedSubstrate(coat, probe, albedo, fit);
                const float32 normalizer = math::Max(reference, SUBSTRATE_ERROR_FLOOR);
                maximumTrialError = math::Max(maximumTrialError, math::Abs(trial - reference) / normalizer);
                maximumFitError = math::Max(maximumFitError, math::Abs(fitted - reference) / normalizer);
                if (albedo == 0)
                {
                    CHECK(reference == 0);
                    CHECK(trial == 0);
                    CHECK(fitted == 0);
                }
            }
        }
        WARN("Coat IOR " << coat.Eta << ": held-out worst substrate error, attenuation/fit " << maximumTrialError
                         << " / " << maximumFitError << "; fitted factor/exponent " << fit.Factor << " / "
                         << fit.Exponent << "; " << sizeof(fit) << " coefficient bytes, 0 table bytes");
        CHECK(ComputeTrialSubstrate(coat, asymmetric, MODERATE_ALBEDO) ==
              Catch::Approx(ComputeTrialSubstrate(coat, reversed, MODERATE_ALBEDO)).margin(1e-6));
        CHECK(EvaluateFittedSubstrate(coat, asymmetric, MODERATE_ALBEDO, fit) ==
              Catch::Approx(EvaluateFittedSubstrate(coat, reversed, MODERATE_ALBEDO, fit)).margin(1e-6));
        const float32 referenceForward = ComputeReferenceSubstrate(coat, asymmetric, MODERATE_ALBEDO);
        const float32 referenceReverse = ComputeReferenceSubstrate(coat, reversed, MODERATE_ALBEDO);
        const float32 referenceResidual = math::Abs(referenceForward - referenceReverse);
        WARN("Reference substrate reciprocity residual " << referenceResidual);
        CHECK(referenceResidual < RECIPROCITY_TOLERANCE);
        for (const math::Vector3 incidentWorld : {NORMAL_WORLD, GRAZING_WORLD})
        {
            const ReflectanceIntegral integral = IntegrateTrialReflectance(coat, incidentWorld, fit);
            const float32 referenceCoat = IntegrateReferenceResponse(coat, incidentWorld, {});
            const float32 referenceTotal = IntegrateReferenceResponse(coat, incidentWorld, WHITE);
            WARN("Incident cosine " << incidentWorld.Z << ": integrated coat trial/reference " << integral.Coat << " / "
                                    << referenceCoat << "; substrate attenuation/fit/reference " << integral.Substrate
                                    << " / " << integral.FittedSubstrate << " / " << referenceTotal - referenceCoat);
            CHECK(integral.Coat + integral.Substrate <= 1 + ENERGY_TOLERANCE);
            CHECK(static_cast<float64>(referenceTotal) <= 1 + ENERGY_TOLERANCE);
        }
    }
}
