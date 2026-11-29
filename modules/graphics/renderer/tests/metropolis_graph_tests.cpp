#include "material_program_fixtures.h"
#include "renderer_composite.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/scalar.hpp>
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
using RasterStatus = rhi::RasterStatus;
constexpr uint32 EXTENT = 4;
constexpr usize CAMERA_COUNT = 1;
constexpr uint32 ITERATIONS = 64;
constexpr uint64 TIMEOUT = 60 * time::NANOSECONDS_PER_SECOND;
constexpr math::Vector3 ENVIRONMENT{0.25F, 0.5F, 1};
/// A grain mask strictly between its two lobes.
constexpr float32 INTERIOR_GRAIN_MASK = 0.35F;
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

void LoadPackage(bool isJumpRestoreOnly, renderer::RenderGraphPackage& outPackage)
{
    filesystem::Directory directory;
    REQUIRE(directory.Open(isJumpRestoreOnly == true ? LUDUS_JR_TEMPLATE_DIRECTORY : LUDUS_MH_TEMPLATE_DIRECTORY)
                .Succeeded() == true);
    filesystem::File file;
    REQUIRE(directory.OpenRead(isJumpRestoreOnly == true ? "jump_restore_graph.lurgrt" : "mh_graph.lurgrt", file)
                .Succeeded() == true);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
    REQUIRE(read.Outcome.Succeeded() == true);
    REQUIRE(read.BytesRead == bytes.GetSize());
    REQUIRE(outPackage.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
}
} // namespace

TEST_CASE("MH graph captures resolve the latest weighted estimate after burn-in", "[renderer][gpu][metropolis-graph]")
{
    namespace format = ludus::content::scene_format;
    bool isJumpRestoreOnly = false;
    bool hasSurface = false;
    bool hasIncompatibleSampler = false;
    format::MaterialModel model = format::MaterialModel::DiffuseConductorMix;
    SECTION("MH and Jump Restore RB alongside") {}
    SECTION("Jump Restore estimator comparison")
    {
        isJumpRestoreOnly = true;
    }
    SECTION("Fixed-dimension reflection accepts a Mix")
    {
        hasSurface = true;
    }
    SECTION("An internal walk fails the material requirement")
    {
        hasSurface = true;
        hasIncompatibleSampler = true;
        model = format::MaterialModel::CoatedDiffuse;
    }
    SECTION("A coated conductor's internal walk fails the material requirement")
    {
        hasSurface = true;
        hasIncompatibleSampler = true;
        model = format::MaterialModel::CoatedConductor;
    }
    SECTION("A project BRDF declares fixed-dimension reflection")
    {
        hasSurface = true;
        model = format::MaterialModel::ProjectBrdf;
    }
    SECTION("A closure program of continuous lobes offers fixed-dimension reflection")
    {
        hasSurface = true;
        model = format::MaterialModel::Program;
    }
    bool isGrainMix = false;
    float32 grainMask = 0;
    SECTION("A grain-masked closure program of distinct lobes offers fixed-dimension reflection")
    {
        hasSurface = true;
        model = format::MaterialModel::Program;
        isGrainMix = true;
        grainMask = GENERATE(0.0F, 1.0F, INTERIOR_GRAIN_MASK);
    }
    bool isOrenNayar = false;
    SECTION("A project Oren-Nayar lobe declares fixed-dimension reflection")
    {
        hasSurface = true;
        model = format::MaterialModel::Program;
        isOrenNayar = true;
    }
    SECTION("A project BRDF without the guarantee fails the material requirement")
    {
        hasSurface = true;
        hasIncompatibleSampler = true;
        model = format::MaterialModel::ProjectBrdf;
    }
    Session session;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus created =
        rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, device, surface);
    if (created != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
        SKIP("No compute adapter");
    REQUIRE(created == rhi::DeviceStatus::Ready);
    renderer::RenderGraphPackage package;
    LoadPackage(isJumpRestoreOnly, package);
    const renderer::RenderGraphPlan plan = package.GetPlan();
    const renderer::RenderGraphPrograms programs = package.GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                                                       ludus::shaders::renderer_composite::Fragment());
    REQUIRE(renderer::RequiresHardwareRayTracing(plan) == false);
    REQUIRE(plan.Passes.GetSize() == (isJumpRestoreOnly == true ? 3 : 4));
    renderer::SceneShaderInputs inputs;
    inputs.Environment = ENVIRONMENT;
    StaticArray<renderer::ViewDescription, CAMERA_COUNT> cameras;
    cameras[0].OrthographicCamera = true;
    constexpr usize VERTEX_COUNT = 4;
    constexpr usize INDEX_COUNT = 6;
    const StaticArray<math::Vector3, VERTEX_COUNT> positionsWorld{
        {{-2, -2, 0.5F}, {2, -2, 0.5F}, {-2, 2, 0.5F}, {2, 2, 0.5F}}};
    const StaticArray<uint32, INDEX_COUNT> indices{{0, 2, 1, 1, 2, 3}};
    const uint32 materialIndex = 0;
    renderer::SceneShaderMaterial material;
    material.BaseColor = {0.5F, 0.5F, 0.5F};
    material.Metallic = 0.25F;
    material.Scattering.Model = model;
    if (model == format::MaterialModel::Program)
    {
        material.Roughness = 0.35F;
        material.Program = ludus::renderer_tests::MakeParityProgram();
    }
    if (isGrainMix == true)
    {
        // The mask arrives through the base colour input; the same record loads unchanged in the general graph.
        CAPTURE(grainMask);
        material.BaseColor = {grainMask, grainMask, grainMask};
        material.Roughness = ludus::renderer_tests::GRAIN_MIX_ROUGHNESS;
        material.Program = ludus::renderer_tests::MakeGrainMixProgram();
        REQUIRE(format::SupportsFixedDimensionReflection(material.Scattering, material.Program) == true);
    }
    if (isOrenNayar == true)
    {
        // The same cooked program the reference parity case renders; the restricted estimator checks its guarantee.
        material.Program = ludus::renderer_tests::MakeOrenNayarProgram(ludus::renderer_tests::OREN_NAYAR_SIGMA_RADIANS);
        REQUIRE(format::SupportsFixedDimensionReflection(material.Scattering, material.Program) == true);
    }
    if (model == format::MaterialModel::CoatedConductor)
    {
        // Metallic paint: the restricted estimator names the missing guarantee before it traces.
        material.Scattering.AlphaU = 0.1F;
        material.Scattering.AlphaV = 0.3F;
        material.Scattering.Eta = {{0.143F, 0.374F, 1.442F}};
        material.Scattering.K = {{3.983F, 2.385F, 1.603F}};
        REQUIRE(format::SupportsFixedDimensionReflection(material.Scattering) == false);
    }
    if (model == format::MaterialModel::ProjectBrdf)
    {
        material.Roughness = 0.35F;
        material.Metallic = 0;
        material.Scattering.Eta = {{0.25F, 0.5F, 0.25F}};
        material.Scattering.K = {{0, 4, 12}};
        material.Scattering.CoatingThickness = hasIncompatibleSampler == true ? 0 : 1;
    }
    renderer::RenderGraphMesh mesh;
    mesh.Geometry = {positionsWorld.GetData(), positionsWorld.GetSize(), indices.GetData(), indices.GetSize()};
    renderer::RenderGraphItem item;
    item.SourceId = 1;
    item.Material.Color = {1, 1, 1, 1};
    item.MaterialOverrides = {&materialIndex, 1};
    if (hasSurface == true)
        inputs.Materials = {&material, 1};
    for (uint32 pass = 0; pass < plan.Passes.GetSize(); ++pass)
    {
        const uint32 warmup = programs.CaptureWarmupSamples[plan.Passes[pass].RayProgram];
        REQUIRE(warmup > ITERATIONS);
        renderer::RenderGraphCapture capture;
        renderer::RenderGraphCaptureSettings settings;
        settings.Output = plan.Passes[pass].Color;
        settings.TargetSamples = ITERATIONS;
        const RasterStatus started = capture.Start(device, surface, plan, programs, EXTENT, EXTENT, settings);
        REQUIRE((started == RasterStatus::Ready || started == RasterStatus::Pending));
        const uint64 beginning = time::NowTicks();
        while (capture.GetPhase() == renderer::RenderGraphCapturePhase::Initializing &&
               time::NowTicks() - beginning < TIMEOUT)
            capture.Service();
        REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::AwaitingScene);
        const usize surfaceCount = hasSurface == true ? 1 : 0;
        const RasterStatus submitted = capture.SubmitScene({&mesh, surfaceCount},
                                                           {&item, surfaceCount},
                                                           {cameras.GetData(), cameras.GetSize()},
                                                           1,
                                                           &inputs);
        CAPTURE(submitted, capture.GetProblem());
        REQUIRE((submitted == RasterStatus::Ready || submitted == RasterStatus::Pending));
        while (capture.GetPhase() != renderer::RenderGraphCapturePhase::Complete &&
               capture.GetPhase() != renderer::RenderGraphCapturePhase::Failed &&
               time::NowTicks() - beginning < TIMEOUT)
            capture.Service();
        CAPTURE(pass, capture.GetStatus(), capture.GetProblem());
        if (hasIncompatibleSampler == true)
        {
            REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Failed);
            renderer::RenderGraphRayFailures failures;
            RasterStatus status = capture.PollRayFailures(pass, failures);
            while (status == RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
            {
                status = capture.PollRayFailures(pass, failures);
            }
            REQUIRE(status == RasterStatus::Ready);
            CHECK(failures.MainReason ==
                  static_cast<uint32>(renderer::RenderGraphFailureReason::FixedDimensionMaterial));
            return;
        }
        REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
        REQUIRE(capture.GetPixels().GetSize() == (EXTENT / 2) * (EXTENT / 2));
        const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
        for (usize index = 0; index < pixels.GetSize(); ++index)
        {
            const renderer::RenderGraphCapturePixel& pixel = pixels[index];
            CHECK(pixel.Samples == ITERATIONS + warmup);
            // A short requested capture must run past the declared warm-up. Its
            // latest ratio must not average black warm-up outputs into the environment.
            if (isGrainMix == true)
            {
                // A white Lambertian under the uniform sky is a furnace that returns the sky's radiance, and the
                // gold reflects less; the admitted estimator stays finite and inside that bound.
                constexpr float32 FURNACE_TOLERANCE = 0.05F;
                CAPTURE(pixel.Mean.X, pixel.Mean.Y, pixel.Mean.Z);
                CHECK(math::IsFinite(pixel.Mean.X) == true);
                CHECK(pixel.Mean.X > 0);
                CHECK(pixel.Mean.X <= ENVIRONMENT.X * (1 + FURNACE_TOLERANCE));
                continue;
            }
            if (hasSurface == true)
            {
                CHECK(pixel.Mean.X > 0);
                CHECK(pixel.Mean.X < ENVIRONMENT.X);
                continue;
            }
            CHECK(math::Abs(pixel.Mean.X - ENVIRONMENT.X) < 0.0001F);
            CHECK(math::Abs(pixel.Mean.Y - ENVIRONMENT.Y) < 0.0001F);
            CHECK(math::Abs(pixel.Mean.Z - ENVIRONMENT.Z) < 0.0001F);
        }
    }
}
