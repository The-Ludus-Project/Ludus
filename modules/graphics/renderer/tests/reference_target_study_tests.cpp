#include "reference_target_study.h"

#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace resources = ludus::resources;
namespace format = ludus::content::scene_format;
using Status = ludus::graphics::rhi::RasterStatus;

constexpr uint32 THREADS = 2;
constexpr uint32 SPHERE_STACKS = 12;
constexpr uint32 SPHERE_SLICES = 24;
constexpr uint32 DEEP_PATH = 64;
constexpr float32 GLASS_INDEX = 1.5F;
/// Below LUDUS_SMOOTH_INTERFACE_ALPHA, so RT1 refracts without microfacets.
constexpr float32 SMOOTH_GLASS_ALPHA = format::MIN_MATERIAL_ALPHA;
constexpr float32 ROUGH_GLASS_ALPHA = .3F;
constexpr float32 GLASS_RADIUS = 1;
constexpr float32 EMITTER_RADIUS = .25F;
constexpr math::Vector3 EMITTED_RADIANCE{4, 2, 1};
constexpr math::Vector3 RECEIVER_ALBEDO{.75F, .5F, .25F};

resources::SceneMaterial MakeMaterial(format::MaterialModel model, math::Vector3 reflectance)
{
    resources::SceneMaterial material;
    material.HasSourceMaterial = true;
    material.Reflectance = reflectance;
    material.Roughness = 1;
    material.Scattering.Model = model;
    return material;
}
resources::SceneMaterial MakeGlass(float32 alpha)
{
    resources::SceneMaterial material = MakeMaterial(format::MaterialModel::Dielectric, {1, 1, 1});
    for (float32& eta : material.Scattering.Eta)
    {
        eta = GLASS_INDEX;
    }
    for (float32& extinction : material.Scattering.K)
    {
        extinction = 0;
    }
    material.Scattering.AlphaU = material.Scattering.AlphaV = alpha;
    return material;
}
resources::SceneMaterial MakeEmitter()
{
    resources::SceneMaterial material = MakeMaterial(format::MaterialModel::Diffuse, {0, 0, 0});
    material.Emission = EMITTED_RADIANCE;
    material.IsEmissionTwoSided = false;
    return material;
}
void AddVertex(resources::SceneMesh& inoutMesh, math::Vector3 position, math::Vector3 normal)
{
    inoutMesh.Positions.Add(position);
    inoutMesh.Normals.Add(normal);
    inoutMesh.Texcoords.Add({0, 0});
}
/// A closed sphere with smooth normals; negative radii turn the winding and the normals inwards.
void AddSphere(resources::SceneDefinition& inoutScene, float32 signedRadius, uint32 material, math::Vector3 center)
{
    resources::SceneMesh mesh;
    const bool isInverted = signedRadius < 0;
    const float32 radius = math::Abs(signedRadius);
    for (uint32 stack = 0; stack <= SPHERE_STACKS; ++stack)
    {
        const float32 polar = math::kPiF * static_cast<float32>(stack) / static_cast<float32>(SPHERE_STACKS);
        for (uint32 slice = 0; slice <= SPHERE_SLICES; ++slice)
        {
            const float32 azimuth =
                math::kTauF * static_cast<float32>(slice % SPHERE_SLICES) / static_cast<float32>(SPHERE_SLICES);
            // Exact poles close the mesh.
            const float32 ring = stack == 0 || stack == SPHERE_STACKS ? 0 : math::Sin(polar);
            const math::Vector3 normal{ring * math::Cos(azimuth), math::Cos(polar), ring * math::Sin(azimuth)};
            AddVertex(mesh, center + normal * radius, isInverted == true ? -normal : normal);
        }
    }
    for (uint32 stack = 0; stack < SPHERE_STACKS; ++stack)
    {
        for (uint32 slice = 0; slice < SPHERE_SLICES; ++slice)
        {
            const uint32 first = stack * (SPHERE_SLICES + 1) + slice;
            const uint32 below = first + SPHERE_SLICES + 1;
            const uint32 outward[]{first, first + 1, below, first + 1, below + 1, below};
            for (usize corner = 0; corner < sizeof(outward) / sizeof(outward[0]); corner += 3)
            {
                mesh.Indices.Add(outward[corner]);
                mesh.Indices.Add(outward[corner + (isInverted == true ? 2 : 1)]);
                mesh.Indices.Add(outward[corner + (isInverted == true ? 1 : 2)]);
            }
        }
    }
    resources::SceneObject object;
    object.Mesh = static_cast<uint32>(inoutScene.Meshes.GetSize());
    object.Material = material;
    object.SourceId = inoutScene.Objects.GetSize() + 1;
    inoutScene.Meshes.Add(core::Move(mesh));
    inoutScene.Objects.Add(object);
}
/// A horizontal square centred on the Y axis, facing up or down.
void AddSquare(resources::SceneDefinition& inoutScene, float32 halfExtent, float32 height, bool isUp, uint32 material)
{
    resources::SceneMesh mesh;
    const math::Vector3 normal{0, isUp == true ? 1.0F : -1.0F, 0};
    AddVertex(mesh, {-halfExtent, height, -halfExtent}, normal);
    AddVertex(mesh, {-halfExtent, height, halfExtent}, normal);
    AddVertex(mesh, {halfExtent, height, halfExtent}, normal);
    AddVertex(mesh, {halfExtent, height, -halfExtent}, normal);
    const uint32 up[]{0, 1, 2, 0, 2, 3};
    const uint32 down[]{0, 2, 1, 0, 3, 2};
    for (const uint32 index : isUp == true ? up : down)
    {
        mesh.Indices.Add(index);
    }
    resources::SceneObject object;
    object.Mesh = static_cast<uint32>(inoutScene.Meshes.GetSize());
    object.Material = material;
    object.SourceId = inoutScene.Objects.GetSize() + 1;
    inoutScene.Meshes.Add(core::Move(mesh));
    inoutScene.Objects.Add(object);
}
void SetCamera(resources::SceneDefinition& inoutScene, math::Vector3 eye, math::Vector3 target)
{
    inoutScene.Eye = eye;
    inoutScene.Target = target;
    inoutScene.Up = {0, 1, 0};
    inoutScene.VerticalFov = .6F;
}
StudySettings MakeSettings(uint32 extent, uint32 depth)
{
    return
    {
        .Width = extent,
        .Height = extent,
        .MaxDepth = depth,
        .RouletteDepth = depth,
    };
}
StudyFlux MeasureFlux(const resources::SceneDefinition& source, const StudySettings& settings, uint64 particles)
{
    StudyScene scene;
    REQUIRE(scene.Build(source, settings) == Status::Ready);
    REQUIRE(scene.SetSeed(1) == Status::Ready);
    StudyBatchImage image;
    Array<StudyPixelStatistics> statistics;
    statistics.Resize(usize(settings.Width) * settings.Height);
    StudyFlux flux;
    REQUIRE(TraceLightBatch(scene, particles, THREADS, image, statistics.AsView(), flux) == true);
    return flux;
}
float64 SumLosses(const StudyFlux& flux)
{
    float64 sum = 0;
    for (const math::Vector3d& loss : flux.Losses)
    {
        sum += ComputeStudyLuminance(loss);
    }
    return sum;
}
float64 GetLoss(const StudyFlux& flux, StudyFluxLoss loss)
{
    return ComputeStudyLuminance(flux.Losses[static_cast<usize>(loss)]);
}
bool IsNear(float64 value, float64 expected, float64 relativeTolerance)
{
    return math::Abs(value - expected) <= math::Abs(expected) * relativeTolerance;
}

struct RegionEstimate final
{
    float64 Mean = 0;
    float64 StandardError = 0;
};
/// Mean luminance of the pixels that see one object, and its standard error over independent batches.
template <typename TraceBatch>
RegionEstimate
EstimateRegion(StudyScene& inoutScene, const Array<uint32>& objects, uint32 object, uint64 firstSeed, TraceBatch trace)
{
    constexpr uint64 BATCHES = 12;
    float64 sum = 0;
    float64 squareSum = 0;
    for (uint64 batch = 0; batch < BATCHES; ++batch)
    {
        REQUIRE(inoutScene.SetSeed(firstSeed + batch) == Status::Ready);
        StudyBatchImage image;
        Array<StudyPixelStatistics> statistics;
        statistics.Resize(objects.GetSize());
        REQUIRE(trace(inoutScene, image, statistics.AsView()) == true);
        float64 regionSum = 0;
        usize pixels = 0;
        for (usize pixel = 0; pixel < objects.GetSize(); ++pixel)
        {
            if (objects[pixel] == object)
            {
                regionSum += ComputeStudyLuminance(image.Pixels[pixel]);
                ++pixels;
            }
        }
        REQUIRE(pixels > 0);
        const float64 mean = regionSum / static_cast<float64>(pixels);
        sum += mean;
        squareSum += mean * mean;
    }
    const float64 count = static_cast<float64>(BATCHES);
    const float64 mean = sum / count;
    const float64 variance = math::Max(0.0, squareSum / count - mean * mean) / (count - 1);
    return {mean, math::Sqrt(variance)};
}
} // namespace

TEST_CASE("A bare convex emitter escapes its analytic launch power", "[renderer][reference-target]")
{
    resources::SceneDefinition source;
    source.Materials.Add(MakeEmitter());
    AddSphere(source, EMITTER_RADIUS, 0, {});
    SetCamera(source, {0, 0, 5}, {});
    StudyScene scene;
    REQUIRE(scene.Build(source, MakeSettings(8, 4)) == Status::Ready);
    const math::Vector3d launchPower = scene.GetLaunchPower();
    constexpr uint64 PARTICLES = 40000;
    const StudyFlux flux = MeasureFlux(source, MakeSettings(8, 4), PARTICLES);
    // Every particle carries the same power up to the emitter table's integer quantization.
    CHECK(IsNear(ComputeStudyLuminance(flux.Launched), ComputeStudyLuminance(launchPower), 1e-4) == true);
    CHECK(IsNear(flux.Launched.X, 4 * flux.Launched.Z, 1e-6) == true);
    CHECK(flux.Escaped == flux.Launched);
    CHECK(SumLosses(flux) == 0);
    CHECK(flux.UnbalancedEscape == math::Vector3d{});
    // A sphere radiates equally into equal solid angles; six standard deviations of one bin's binomial share.
    const float64 share = 1 / static_cast<float64>(STUDY_ESCAPE_BINS);
    const float64 tolerance = 6 * math::Sqrt(share * (1 - share) / static_cast<float64>(PARTICLES));
    for (const float64 bin : flux.EscapeBins)
    {
        CHECK(math::Abs(bin / ComputeStudyLuminance(flux.Escaped) - share) < tolerance);
    }
}

TEST_CASE("Closed lossless glass returns all launched flux in importance mode", "[renderer][reference-target]")
{
    // The emitter touches no cavity: flux crosses one interface on its way out, so a missing or doubled
    // solid-angle factor cannot cancel between entry and exit.
    resources::SceneDefinition source;
    source.Materials.Add(MakeEmitter());
    source.Materials.Add(MakeGlass(SMOOTH_GLASS_ALPHA));
    AddSphere(source, EMITTER_RADIUS, 0, {});
    AddSphere(source, GLASS_RADIUS, 1, {});
    SetCamera(source, {0, 0, 5}, {});
    constexpr uint64 PARTICLES = 40000;
    StudySettings settings = MakeSettings(8, DEEP_PATH);
    const StudyFlux flux = MeasureFlux(source, settings, PARTICLES);
    const float64 launched = ComputeStudyLuminance(flux.Launched);
    CHECK(IsNear(ComputeStudyLuminance(flux.Escaped) + SumLosses(flux), launched, 1e-9) == true);
    CHECK(math::Abs(GetLoss(flux, StudyFluxLoss::Dielectric)) < 1e-6 * launched);
    CHECK(GetLoss(flux, StudyFluxLoss::Invalid) == 0);
    // Only the black emitter absorbs what the glass reflects back to it.
    CHECK(GetLoss(flux, StudyFluxLoss::Diffuse) > 0);
    CHECK(GetLoss(flux, StudyFluxLoss::Diffuse) < .1 * launched);

    // The rejected control: RT1's radiance weight creates flux at the exit.
    settings.IsImportanceTransport = false;
    const StudyFlux rejected = MeasureFlux(source, settings, PARTICLES);
    CHECK(ComputeStudyLuminance(rejected.Escaped) > 1.5 * launched);
}

TEST_CASE("Interface counts identify light that leaves through an open shell", "[renderer][reference-target]")
{
    resources::SceneDefinition closed;
    closed.Materials.Add(MakeEmitter());
    closed.Materials.Add(MakeGlass(SMOOTH_GLASS_ALPHA));
    AddSphere(closed, EMITTER_RADIUS, 0, {});
    AddSphere(closed, -.5F, 1, {});
    AddSphere(closed, GLASS_RADIUS, 1, {});
    SetCamera(closed, {0, 0, 5}, {});
    constexpr uint64 PARTICLES = 20000;
    const StudyFlux flux = MeasureFlux(closed, MakeSettings(8, DEEP_PATH), PARTICLES);
    CHECK(ComputeStudyLuminance(flux.UnbalancedEscape) < 1e-3 * ComputeStudyLuminance(flux.Escaped));

    resources::SceneDefinition open;
    REQUIRE(closed.TryCopyTo(open) == resources::Status::Ok);
    // Drop the outer shell's upper stacks.
    Array<uint32>& indices = open.Meshes[2].Indices;
    indices.RemoveRange(0, indices.GetSize() / 2);
    const StudyFlux leaked = MeasureFlux(open, MakeSettings(8, DEEP_PATH), PARTICLES);
    CHECK(ComputeStudyLuminance(leaked.UnbalancedEscape) > .1 * ComputeStudyLuminance(leaked.Escaped));
}

TEST_CASE("Light tracing and RT1 paths agree on receivers they both resolve", "[renderer][reference-target]")
{
    constexpr uint32 EXTENT = 12;
    constexpr uint32 DEPTH = 6;
    constexpr uint32 RECEIVER = 1;
    constexpr uint32 CLASSIFICATION_RAYS = 16;
    constexpr uint32 CAMERA_SAMPLES = 96;
    constexpr uint64 PARTICLES = 60000;
    constexpr float32 NO_GLASS = -1;
    for (const float32 alpha : {NO_GLASS, SMOOTH_GLASS_ALPHA, ROUGH_GLASS_ALPHA})
    {
        CAPTURE(alpha);
        resources::SceneDefinition source;
        source.Materials.Add(MakeEmitter());
        source.Materials.Add(MakeMaterial(format::MaterialModel::Diffuse, RECEIVER_ALBEDO));
        AddSquare(source, 1, 3, false, 0);
        AddSquare(source, 4, 0, true, 1);
        if (alpha != NO_GLASS)
        {
            source.Materials.Add(MakeGlass(alpha));
            AddSphere(source, .8F, 2, {0, 1.5F, 0});
        }
        SetCamera(source, {0, 2, 7}, {0, 0, 1});
        StudyScene scene;
        REQUIRE(scene.Build(source, MakeSettings(EXTENT, DEPTH)) == Status::Ready);
        Array<uint32> objects;
        REQUIRE(ClassifyPixels(scene, CLASSIFICATION_RAYS, objects) == true);

        const RegionEstimate camera =
            EstimateRegion(scene,
                           objects,
                           RECEIVER,
                           1,
                           [](const StudyScene& study,
                              StudyBatchImage& outImage,
                              BorrowedView<StudyPixelStatistics> statistics) -> bool {
                               StudyCameraCounts counts;
                               return TraceCameraBatch(study, CAMERA_SAMPLES, THREADS, outImage, statistics, counts);
                           });
        const RegionEstimate light =
            EstimateRegion(scene,
                           objects,
                           RECEIVER,
                           100,
                           [](const StudyScene& study,
                              StudyBatchImage& outImage,
                              BorrowedView<StudyPixelStatistics> statistics) -> bool {
                               StudyFlux flux;
                               return TraceLightBatch(study, PARTICLES, THREADS, outImage, statistics, flux);
                           });
        const float64 combined =
            math::Sqrt(camera.StandardError * camera.StandardError + light.StandardError * light.StandardError);
        CAPTURE(camera.Mean, camera.StandardError, light.Mean, light.StandardError);
        CHECK(camera.Mean > 0);
        CHECK(combined < .02 * camera.Mean);
        CHECK(math::Abs(camera.Mean - light.Mean) < 4 * combined);
    }
}

TEST_CASE("Pixel regions keep only pixels that one object fills", "[renderer][reference-target]")
{
    resources::SceneDefinition source;
    source.Materials.Add(MakeEmitter());
    AddSquare(source, 1, 0, true, 0);
    // The square covers the middle of the image and leaves its border empty.
    SetCamera(source, {0, 8, .01F}, {});
    StudyScene scene;
    constexpr uint32 EXTENT = 15;
    REQUIRE(scene.Build(source, MakeSettings(EXTENT, 1)) == Status::Ready);
    Array<uint32> objects;
    REQUIRE(ClassifyPixels(scene, 64, objects) == true);
    usize filled = 0;
    usize mixed = 0;
    for (const uint32 object : objects)
    {
        filled += object == 0 ? 1 : 0;
        mixed += object == STUDY_MIXED_PIXEL ? 1 : 0;
    }
    CHECK(objects[usize(EXTENT) * (EXTENT / 2) + EXTENT / 2] == 0);
    CHECK(objects[0] == STUDY_EMPTY_PIXEL);
    CHECK(filled > 0);
    CHECK(mixed > 0);
}

TEST_CASE("The target study rejects scenes outside its measured integral", "[renderer][reference-target]")
{
    resources::SceneDefinition source;
    source.Materials.Add(MakeEmitter());
    AddSphere(source, EMITTER_RADIUS, 0, {});
    SetCamera(source, {0, 0, 5}, {});
    {
        StudyScene scene;
        CHECK(scene.Build(source, {}) == Status::InvalidDescription);
    }
    source.Materials[0].IsAlphaMasked = true;
    {
        StudyScene scene;
        CHECK(scene.Build(source, MakeSettings(8, 4)) == Status::Unsupported);
    }
    source.Materials[0].IsAlphaMasked = false;
    source.Environment.Rgb = {1, 1, 1};
    {
        StudyScene scene;
        CHECK(scene.Build(source, MakeSettings(8, 4)) == Status::Unsupported);
    }
}
