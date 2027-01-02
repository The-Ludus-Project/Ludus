#include "../../../../examples/reference-scene/src/clear_glass_pane.h"
#include "render_graph_readback_fixture.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_output.h"
#include "renderer_reference.h"
#include "renderer_reference_reduce.h"
#include "renderer_shadow.h"

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/measurement.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
using ludus::examples::clear_glass::GLASS_INDEX;
using ludus::examples::clear_glass::MATERIAL_COUNT;
using ludus::examples::clear_glass::OBJECT_COUNT;
using ludus::examples::clear_glass::OBLIQUE_COSINE;
using ludus::examples::clear_glass::PaneScene;
using ludus::examples::clear_glass::PaneView;
using ludus::examples::clear_glass::THICK_SLAB_METRES;
using ludus::examples::clear_glass::THIN_SLAB_METRES;
using ludus::examples::clear_glass::VIEW_HALF_WIDTH_WORLD;
namespace shaders = ludus::shaders;

namespace
{
using Status = rhi::RasterStatus;
constexpr float32 FEATURE_THRESHOLD = 0.35F;
constexpr uint32 MID_ROW = HEIGHT / 2;
constexpr uint32 MID_COLUMN = WIDTH / 2;
constexpr float32 BYTE_MAXIMUM = 255;
constexpr usize WARM_FRAMES = 3;
constexpr usize TIMED_FRAMES = 7;

renderer::ViewDescription MakePaneCamera(PaneView view)
{
    renderer::ViewDescription camera;
    REQUIRE(ludus::examples::clear_glass::MakePaneCamera(view, camera) == true);
    return camera;
}

Status UpdatePane(GraphGpuFixture& inoutFixture,
                  const PaneScene& scene,
                  const renderer::ViewDescription& camera,
                  usize objectCount,
                  uint64 revision,
                  uint64 contentRevision)
{
    renderer::RenderGraphReport report;
    return PollAtmosphereGraph(inoutFixture,
                               inoutFixture.Graph.Update({scene.Meshes.GetData(), scene.Meshes.GetSize()},
                                                         {scene.Items.GetData(), objectCount},
                                                         {&camera, 1},
                                                         revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report,
                                                         &scene.Inputs,
                                                         contentRevision));
}

template <typename Poll>
void RequireReady(Status status, const Poll& poll)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
            time::TimeStatus::Ok);
    while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::YieldThread();
        status = poll();
    }
    REQUIRE(status == Status::Ready);
}

using ReferenceScanline = StaticArray<renderer::ReferencePixel, WIDTH>;
void PreparePaneReference(rhi::DeviceHandle device,
                          renderer::ReferenceTraversal traversal,
                          renderer::Renderer& inoutReference,
                          renderer::MaterialProgram& outProgram)
{
    REQUIRE(inoutReference.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            Status::Ready);
    RequireReady(
        inoutReference.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()),
        [&] { return inoutReference.PollViews(); });
    REQUIRE(inoutReference.InitializeLighting(shaders::renderer_output::Vertex(),
                                              shaders::renderer_output::Fragment(),
                                              shaders::renderer_shadow::Fragment()) == Status::Ready);
    constexpr usize REFERENCE_BYTES = usize{16} * 1024 * 1024;
    constexpr uint32 TILE_PIXELS = 256;
    renderer::ReferenceRenderingOptions options
    {
        .Traversal = traversal,
        .CpuByteBudget = REFERENCE_BYTES,
        .TilePixels = TILE_PIXELS,
        .GpuByteBudget = REFERENCE_BYTES,
    };
    const Status enabled = traversal == renderer::ReferenceTraversal::GpuCompute
                               ? inoutReference.EnableReferenceRendering(shaders::renderer_reference::Compute(),
                                                                         shaders::renderer_reference_reduce::Compute(),
                                                                         options)
                               : inoutReference.EnableReferenceRendering(rhi::ShaderDescription{}, options);
    REQUIRE(enabled == Status::Ready);
    RequireReady(inoutReference.PrewarmLitProgram(shaders::renderer_lit::Vertex(),
                                                  shaders::renderer_lit::Fragment(),
                                                  shaders::renderer_lit_shadow::Fragment(),
                                                  outProgram),
                 [&] { return inoutReference.GetStatus(outProgram); });
}

void CapturePaneReference(renderer::Renderer& inoutReference,
                          rhi::SurfaceHandle surface,
                          renderer::MaterialProgram program,
                          const PaneScene& scene,
                          const renderer::ViewDescription& camera,
                          usize objectCount,
                          ReferenceScanline& outScanline)
{
    StaticArray<renderer::Mesh, MATERIAL_COUNT> meshes;
    StaticArray<renderer::MaterialVersion, MATERIAL_COUNT> materials;
    for (usize index = 0; index < MATERIAL_COUNT; ++index)
    {
        RequireReady(inoutReference.CreateMesh(scene.Meshes[index].Geometry, meshes[index]),
                     [&] { return inoutReference.GetStatus(meshes[index]); });
        const renderer::SceneShaderMaterial& source = scene.Materials[index];
        renderer::LitMaterialDescription material;
        material.Surface.Tint = {source.BaseColor.X, source.BaseColor.Y, source.BaseColor.Z, 1};
        material.Emission = source.Emission;
        material.IsEmissionTwoSided = source.IsEmissionTwoSided;
        material.Scattering = source.Scattering;
        renderer::LightSelection selection;
        RequireReady(inoutReference.CreateLitMaterial(program, material, materials[index], selection),
                     [&] { return inoutReference.GetStatus(materials[index]); });
    }
    StaticArray<renderer::SceneItem, OBJECT_COUNT> items;
    for (usize index = 0; index < objectCount; ++index)
    {
        const renderer::RenderGraphItem& source = scene.Items[index];
        items[index].Geometry = meshes[source.MeshIndex];
        items[index].Surface = materials[source.MeshIndex];
        items[index].SourceId = source.SourceId;
        items[index].Transform = source.MeshToWorld;
    }
    renderer::Snapshot snapshot;
    REQUIRE(inoutReference.CreateSnapshot(items.GetData(), objectCount, snapshot) == Status::Ready);
    constexpr uint32 SAMPLE_COUNT = 128;
    constexpr uint32 MAXIMUM_DEPTH = 8;
    renderer::ReferenceCaptureDescription capture;
    capture.WorldToClip = camera.WorldToClip;
    // Keep the same centred rays as the raster's measured row, without tracing unused rows.
    constexpr float32 SCANLINE_SHIFT = static_cast<float32>(2 * MID_ROW + 1 - HEIGHT);
    for (math::Vector4& column : capture.WorldToClip.Columns)
    {
        column.Y = column.Y * static_cast<float32>(HEIGHT) + SCANLINE_SHIFT * column.W;
    }
    capture.CameraPosition = camera.CameraPosition;
    capture.OrthographicCamera = true;
    capture.ReverseZ = camera.Depth == renderer::DepthConvention::ReverseZ;
    capture.Width = WIDTH;
    capture.Height = 1;
    capture.TargetSamples = SAMPLE_COUNT;
    capture.MaxDepth = MAXIMUM_DEPTH;
    capture.RouletteDepth = MAXIMUM_DEPTH;
    capture.CenterRays = true;
    capture.Environment = scene.Inputs.Environment;
    renderer::ReferenceCapture job;
    const Status started = inoutReference.BeginReferenceCapture(snapshot, capture, job);
    REQUIRE((started == Status::Ready || started == Status::Pending));
    RequireReady(inoutReference.AdvanceReferenceCapture(job, surface),
                 [&] { return inoutReference.AdvanceReferenceCapture(job, surface); });
    REQUIRE(inoutReference.CopyReferencePixels(job, outScanline.GetData(), outScanline.GetSize()) == Status::Ready);
    REQUIRE(inoutReference.Release(job) == Status::Ready);
    REQUIRE(inoutReference.Release(snapshot) == Status::Ready);
    for (usize index = 0; index < MATERIAL_COUNT; ++index)
    {
        REQUIRE(inoutReference.Release(materials[index]) == Status::Ready);
        REQUIRE(inoutReference.Release(meshes[index]) == Status::Ready);
    }
}

float32 GetRasterChannel(const GraphGpuFixture& fixture, uint32 column, usize channel)
{
    return static_cast<float32>(fixture.Pixels[(MID_ROW * WIDTH + column) * TEXEL_BYTES + channel]) / BYTE_MAXIMUM;
}

template <typename ReadGreen>
uint32 FindFeatureColumn(const ReadGreen& readGreen)
{
    constexpr uint32 SEARCH_RADIUS_PIXELS = WIDTH / 8;
    for (uint32 column = MID_COLUMN - SEARCH_RADIUS_PIXELS; column < MID_COLUMN + SEARCH_RADIUS_PIXELS; ++column)
    {
        if (readGreen(column) > FEATURE_THRESHOLD)
        {
            return column;
        }
    }
    return WIDTH;
}

// Independent scalar Snell construction at the two interfaces, in the pane's xz plane. The direct
// ray first crosses the exit face, then intersects the parallel backplate. Return the camera-plane
// shift of its feature in pixels, not the ray's world-space shift on the backplate.
float32 ComputeExpectedFeaturePixel(PaneView view)
{
    const float32 incidentCosine = view.IncidentCosine;
    const float32 incidentSine = math::Sqrt(1 - incidentCosine * incidentCosine);
    const float32 insideSine = incidentSine / GLASS_INDEX;
    const float32 insideCosine = math::Sqrt(1 - insideSine * insideSine);
    const float32 exitSine = insideSine * GLASS_INDEX;
    const float32 exitCosine = math::Sqrt(1 - exitSine * exitSine);
    const float32 shiftWorld = view.ThicknessMetres * (exitSine / exitCosine - insideSine / insideCosine);
    return static_cast<float32>(MID_COLUMN) -
           shiftWorld * incidentCosine * static_cast<float32>(WIDTH) / (2 * VIEW_HALF_WIDTH_WORLD);
}

void MeasurePaneFrameTime(GraphGpuFixture& inoutFixture, float64& outMedianNanoseconds)
{
    StaticArray<float64, TIMED_FRAMES> durations{};
    for (usize frame = 0; frame < WARM_FRAMES + TIMED_FRAMES; ++frame)
    {
        if (frame >= WARM_FRAMES && rhi::ArmGpuTiming(inoutFixture.Device) == Status::Unsupported)
        {
            return;
        }
        rhi::SubmissionToken submission;
        REQUIRE(inoutFixture.Graph.Render(inoutFixture.Surface, WIDTH, HEIGHT, submission) == Status::Ready);
        RequireReady(rhi::GetStatus(inoutFixture.Device, submission),
                     [&] { return rhi::GetStatus(inoutFixture.Device, submission); });
        if (frame < WARM_FRAMES)
        {
            continue;
        }
        rhi::GpuTiming duration;
        time::Deadline deadline;
        REQUIRE(deadline.Arm(time::Now(), time::Seconds(2)) == time::TimeStatus::Ok);
        do
        {
            REQUIRE(rhi::GetGpuTiming(inoutFixture.Device, duration) == Status::Ready);
            threading::YieldThread();
        } while (duration.State == rhi::GpuTimingState::Pending && deadline.IsExpired(time::Now()) == false);
        if (duration.State != rhi::GpuTimingState::Available)
        {
            return;
        }
        usize position = frame - WARM_FRAMES;
        while (position > 0 && durations[position - 1] > duration.DurationNanoseconds)
        {
            durations[position] = durations[position - 1];
            --position;
        }
        durations[position] = duration.DurationNanoseconds;
    }
    outMedianNanoseconds = durations[TIMED_FRAMES / 2];
}
} // namespace

TEST_CASE("clear glass raster moves a backplate feature through a closed pane",
          "[renderer][gpu][reference-compute][clear-glass]")
{
    GraphGpuFixture fixture({}, { .Width = WIDTH, .Height = HEIGHT }, true, true);
    rhi::DeviceInfo device;
    REQUIRE(rhi::GetDeviceInfo(fixture.Device, device) == rhi::DeviceStatus::Ready);
    if (device.Startup.SelectedBackend != rhi::Backend::Vulkan && device.Startup.SelectedBackend != rhi::Backend::Metal)
    {
        SKIP("Clear glass trial requires Metal or Vulkan");
    }
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPlan original = package->GetPlan();
    REQUIRE(original.Passes.GetSize() == 1);
    format::Pass pass = original.Passes[0];
    pass.ToneMappingExposure = 0;
    renderer::RenderGraphPlan plan = original;
    plan.Passes = {&pass, 1};
    REQUIRE(PollAtmosphereGraph(fixture,
                                fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT)) ==
            Status::Ready);

    constexpr float32 GRAZING_COSINE = 0.25F;
    constexpr float32 PIXEL_TOLERANCE = 1.5F;
    constexpr float32 RADIANCE_TOLERANCE = 0.045F;
    constexpr usize RED = 0;
    constexpr usize GREEN = 1;
    constexpr uint32 PLATEAU_DISTANCE_PIXELS = WIDTH / 6;
    constexpr uint32 PLATEAU_COLUMN = MID_COLUMN + PLATEAU_DISTANCE_PIXELS;
    constexpr uint32 RGBA16_AND_DEPTH_BYTES_PER_PIXEL = 4 * sizeof(uint16) + sizeof(float32);
    uint64 revision = 0;

    const PaneScene timingScene(THICK_SLAB_METRES);
    renderer::ViewDescription timingCamera = MakePaneCamera({ .IncidentCosine = OBLIQUE_COSINE });
    ++revision;
    REQUIRE(UpdatePane(fixture, timingScene, timingCamera, OBJECT_COUNT, revision, 1) == Status::Ready);
    ReadAtmosphereFrame(fixture);
    CHECK(fixture.Graph.GetAllocationReport().ClearGlassAttachmentBytes == 0);
    float64 baselineNanoseconds = 0;
    MeasurePaneFrameTime(fixture, baselineNanoseconds);

    timingCamera.RasterClearGlassThicknessMetres = THICK_SLAB_METRES;
    ++revision;
    REQUIRE(UpdatePane(fixture, timingScene, timingCamera, OBJECT_COUNT, revision, 1) == Status::Ready);
    ReadAtmosphereFrame(fixture);
    CHECK(fixture.Graph.GetAllocationReport().ClearGlassAttachmentBytes ==
          uint64{WIDTH} * HEIGHT * RGBA16_AND_DEPTH_BYTES_PER_PIXEL);
    float64 trialNanoseconds = 0;
    MeasurePaneFrameTime(fixture, trialNanoseconds);
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(fixture.Device, adapter) == Status::Ready);
    WARN("Clear glass on " << adapter.Name << " at " << WIDTH << "x" << HEIGHT << ", GPU nanoseconds baseline "
                           << baselineNanoseconds << ", trial " << trialNanoseconds << ", logical transient bytes "
                           << fixture.Graph.GetAllocationReport().ClearGlassAttachmentBytes);

    constexpr usize REFERENCE_COUNT = 2;
    StaticArray<renderer::Renderer, REFERENCE_COUNT> references;
    StaticArray<renderer::MaterialProgram, REFERENCE_COUNT> referencePrograms;
    PreparePaneReference(fixture.Device, renderer::ReferenceTraversal::CpuOracle, references[0], referencePrograms[0]);
    PreparePaneReference(fixture.Device, renderer::ReferenceTraversal::GpuCompute, references[1], referencePrograms[1]);

    float32 maxRasterFeatureErrorPixels = 0;
    float32 maxReferenceFeatureErrorPixels = 0;
    float32 maxReflectionError = 0;
    float32 maxTransmissionError = 0;

    for (float32 thickness : {THIN_SLAB_METRES, THICK_SLAB_METRES})
    {
        const PaneScene scene(thickness);
        const uint64 contentRevision = revision + 1;
        for (float32 cosine : {1.0F, OBLIQUE_COSINE, GRAZING_COSINE})
        {
            const PaneView view{ .IncidentCosine = cosine, .ThicknessMetres = thickness };
            const renderer::ViewDescription camera = MakePaneCamera(view);
            INFO("Thickness metres " << thickness << ", incidence cosine " << cosine);
            ++revision;
            REQUIRE(UpdatePane(fixture, scene, camera, MATERIAL_COUNT, revision, contentRevision) == Status::Ready);
            ReadAtmosphereFrame(fixture);
            const uint32 rasterFeature =
                FindFeatureColumn([&](uint32 column) { return GetRasterChannel(fixture, column, GREEN); });
            const float32 expectedPixel = ComputeExpectedFeaturePixel(view);
            const float32 rasterFeatureErrorPixels =
                math::Abs(static_cast<float32>(rasterFeature) + 0.5F - expectedPixel);
            maxRasterFeatureErrorPixels = math::Max(maxRasterFeatureErrorPixels, rasterFeatureErrorPixels);
            CHECK(rasterFeatureErrorPixels <= PIXEL_TOLERANCE);
            for (usize index = 0; index < REFERENCE_COUNT; ++index)
            {
                ReferenceScanline reference{};
                CapturePaneReference(references[index],
                                     fixture.Surface,
                                     referencePrograms[index],
                                     scene,
                                     camera,
                                     MATERIAL_COUNT,
                                     reference);
                const uint32 referenceFeature =
                    FindFeatureColumn([&](uint32 column) { return reference[column].Radiance.Y; });
                const float32 referenceFeatureErrorPixels =
                    math::Abs(static_cast<float32>(referenceFeature) + 0.5F - expectedPixel);
                maxReferenceFeatureErrorPixels = math::Max(maxReferenceFeatureErrorPixels, referenceFeatureErrorPixels);
                CHECK(referenceFeatureErrorPixels <= PIXEL_TOLERANCE);
                CHECK(math::Abs(static_cast<float32>(referenceFeature) - static_cast<float32>(rasterFeature)) <=
                      PIXEL_TOLERANCE);
                math::Vector3 mean{};
                constexpr uint32 SAMPLE_COLUMNS = 8;
                for (uint32 column = PLATEAU_COLUMN; column < PLATEAU_COLUMN + SAMPLE_COLUMNS; ++column)
                {
                    mean = mean + reference[column].Radiance;
                }
                mean = mean / static_cast<float32>(SAMPLE_COLUMNS);
                const float32 reflectionError = math::Abs(GetRasterChannel(fixture, PLATEAU_COLUMN, RED) - mean.X);
                const float32 transmissionError = math::Abs(GetRasterChannel(fixture, PLATEAU_COLUMN, GREEN) - mean.Y);
                maxReflectionError = math::Max(maxReflectionError, reflectionError);
                maxTransmissionError = math::Max(maxTransmissionError, transmissionError);
                CHECK(reflectionError < RADIANCE_TOLERANCE);
                CHECK(transmissionError < RADIANCE_TOLERANCE);
            }
        }
    }

    WARN("Maximum feature error against Snell in pixels, raster "
         << maxRasterFeatureErrorPixels << ", paired reference " << maxReferenceFeatureErrorPixels
         << "; maximum linear radiance error, reflection " << maxReflectionError << ", transmission "
         << maxTransmissionError);

    // The shared input is immutable: another pane behind the first cannot add a second displacement or Fresnel split.
    const renderer::ViewDescription normal = MakePaneCamera({ .ThicknessMetres = THICK_SLAB_METRES });
    ++revision;
    REQUIRE(UpdatePane(fixture, timingScene, normal, MATERIAL_COUNT, revision, revision) == Status::Ready);
    ReadAtmosphereFrame(fixture);
    const float32 singleTransmission = GetRasterChannel(fixture, PLATEAU_COLUMN, GREEN);
    ++revision;
    REQUIRE(UpdatePane(fixture, timingScene, normal, OBJECT_COUNT, revision, revision) == Status::Ready);
    ReadAtmosphereFrame(fixture);
    CHECK(GetRasterChannel(fixture, PLATEAU_COLUMN, GREEN) == singleTransmission);
    for (usize index = 0; index < REFERENCE_COUNT; ++index)
    {
        ReferenceScanline reference{};
        CapturePaneReference(references[index],
                             fixture.Surface,
                             referencePrograms[index],
                             timingScene,
                             normal,
                             OBJECT_COUNT,
                             reference);
        float32 mean = 0;
        constexpr uint32 SAMPLE_COLUMNS = 8;
        for (uint32 column = PLATEAU_COLUMN; column < PLATEAU_COLUMN + SAMPLE_COLUMNS; ++column)
        {
            mean += reference[column].Radiance.Y;
        }
        mean /= static_cast<float32>(SAMPLE_COLUMNS);
        CHECK(mean < singleTransmission);
    }

    // The analytic offset at this angle moves the final column beyond the viewport. The unshifted
    // bright plateau remains visible rather than wrapping to the dark part of the backplate.
    const renderer::ViewDescription oblique =
        MakePaneCamera({ .IncidentCosine = OBLIQUE_COSINE, .ThicknessMetres = THICK_SLAB_METRES });
    ++revision;
    REQUIRE(UpdatePane(fixture, timingScene, oblique, MATERIAL_COUNT, revision, revision) == Status::Ready);
    ReadAtmosphereFrame(fixture);
    CHECK(GetRasterChannel(fixture, WIDTH - 1, GREEN) == GetRasterChannel(fixture, PLATEAU_COLUMN, GREEN));

    const uint32 singleFeature =
        FindFeatureColumn([&](uint32 column) { return GetRasterChannel(fixture, column, GREEN); });
    constexpr uint32 SINGLE_PANE_COLUMN = WIDTH / 8;
    const float32 singleRegionTransmission = GetRasterChannel(fixture, SINGLE_PANE_COLUMN, GREEN);
    ++revision;
    REQUIRE(UpdatePane(fixture, timingScene, oblique, OBJECT_COUNT, revision, revision) == Status::Ready);
    ReadAtmosphereFrame(fixture);
    const uint32 overlapFeature =
        FindFeatureColumn([&](uint32 column) { return GetRasterChannel(fixture, column, GREEN); });
    CHECK(overlapFeature == singleFeature);
    CHECK(GetRasterChannel(fixture, SINGLE_PANE_COLUMN, GREEN) == singleRegionTransmission);
    for (usize index = 0; index < REFERENCE_COUNT; ++index)
    {
        ReferenceScanline reference{};
        CapturePaneReference(references[index],
                             fixture.Surface,
                             referencePrograms[index],
                             timingScene,
                             oblique,
                             OBJECT_COUNT,
                             reference);
        const uint32 referenceFeature = FindFeatureColumn([&](uint32 column) { return reference[column].Radiance.Y; });
        CHECK(referenceFeature < overlapFeature);
        CHECK(math::Abs(reference[SINGLE_PANE_COLUMN].Radiance.Y - singleRegionTransmission) < RADIANCE_TOLERANCE);
    }

    // Move the bright half of the backplate in front of the glass to check opaque depth on both conventions.
    PaneScene occluded(THICK_SLAB_METRES);
    occluded.Items[MATERIAL_COUNT - 1].MeshToWorld.Translation.Z = 2;
    renderer::ViewDescription depthCamera = normal;
    const uint64 occludedContentRevision = revision + 1;
    for (renderer::DepthConvention depth :
         {renderer::DepthConvention::ReverseZ, renderer::DepthConvention::Conventional})
    {
        depthCamera.Depth = depth;
        if (depth == renderer::DepthConvention::Conventional)
        {
            for (math::Vector4& column : depthCamera.WorldToClip.Columns)
            {
                column.Z = column.W - column.Z;
            }
        }
        ++revision;
        REQUIRE(UpdatePane(fixture, occluded, depthCamera, MATERIAL_COUNT, revision, occludedContentRevision) ==
                Status::Ready);
        ReadAtmosphereFrame(fixture);
        CHECK(math::Abs(GetRasterChannel(fixture, PLATEAU_COLUMN, GREEN) -
                        ludus::examples::clear_glass::BRIGHT_TRANSMISSION_RADIANCE) <= 1 / BYTE_MAXIMUM);
    }

    // With no opaque background at the same pixel, no refraction lookup is made. The clear color is retained.
    ++revision;
    REQUIRE(UpdatePane(fixture, timingScene, normal, 1, revision, revision) == Status::Ready);
    ReadAtmosphereFrame(fixture);
    CHECK(GetRasterChannel(fixture, MID_COLUMN, GREEN) == 0);
    const float32 missingBackgroundReflection = GetRasterChannel(fixture, MID_COLUMN, RED);
    CHECK(missingBackgroundReflection > 0);

    // An unsupported camera profile must preserve the completed drawable output and name the repair.
    renderer::ViewDescription unsupported = normal;
    unsupported.Atmosphere.IsEnabled = true;
    ++revision;
    CHECK(UpdatePane(fixture, timingScene, unsupported, 1, revision, revision) == Status::Unsupported);
    CHECK(fixture.Graph.GetLastRejection() == renderer::RenderGraphSceneRejection::ClearGlassProfile);
    ReadAtmosphereFrame(fixture);
    CHECK(GetRasterChannel(fixture, MID_COLUMN, RED) == missingBackgroundReflection);
}

TEST_CASE("Project lighting edits tint the background that clear glass transmits",
          "[renderer][gpu][clear-glass][project-lighting]")
{
    // Issue 4766: the project's LightingMain lights the opaque background, and the glass pass then transmits that
    // image and adds its own reflection. An edit must therefore show through the pane, and only through it.
    constexpr usize CHANNELS = 3;
    using Color = StaticArray<float32, CHANNELS>;
    constexpr uint32 PLATE_DISTANCE_PIXELS = WIDTH / 6;
    constexpr uint32 DARK_COLUMN = MID_COLUMN - PLATE_DISTANCE_PIXELS;
    constexpr uint32 BRIGHT_COLUMN = MID_COLUMN + PLATE_DISTANCE_PIXELS;
    struct Plates final
    {
        Color Dark{};
        Color Bright{};
    };
    const auto draw = [](const PackageLocation& location) {
        GraphGpuFixture fixture;
        rhi::DeviceInfo device;
        REQUIRE(rhi::GetDeviceInfo(fixture.Device, device) == rhi::DeviceStatus::Ready);
        if (device.Startup.SelectedBackend != rhi::Backend::Vulkan &&
            device.Startup.SelectedBackend != rhi::Backend::Metal)
        {
            SKIP("Clear glass trial requires Metal or Vulkan");
        }
        const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
        const uint32 color = FindColorResource(*package);
        REQUIRE(color != format::ABSENT);
        // These packages are staged with tone mapping off, so the readback is linear.
        const renderer::RenderGraphPrograms programs =
            package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        REQUIRE(PollAtmosphereGraph(
                    fixture,
                    fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
                Status::Ready);
        const PaneScene scene(THICK_SLAB_METRES);
        const renderer::ViewDescription camera = MakePaneCamera({ .ThicknessMetres = THICK_SLAB_METRES });
        REQUIRE(UpdatePane(fixture, scene, camera, MATERIAL_COUNT, 1, 1) == Status::Ready);
        CHECK(fixture.Graph.GetDrawableLightingSource(color) == renderer::DeferredLightingSource::Package);
        ReadGraphColorFrame(fixture, color);
        CHECK(fixture.Graph.GetAllocationReport().ClearGlassAttachmentBytes > 0);
        Plates plates;
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            plates.Dark[channel] = GetRasterChannel(fixture, DARK_COLUMN, channel);
            plates.Bright[channel] = GetRasterChannel(fixture, BRIGHT_COLUMN, channel);
        }
        return plates;
    };
    const Plates original = draw({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const Plates edited = draw({LUDUS_RG3_EDITED_LIGHTING_DIRECTORY, "rg2_edited_lighting.lurgrt"});

    // The plates emit only green, and the pane reflects only the red environment at normal incidence.
    constexpr usize RED = 0;
    constexpr usize GREEN = 1;
    const float32 transmittance = original.Bright[GREEN] / ludus::examples::clear_glass::BRIGHT_TRANSMISSION_RADIANCE;
    CHECK(transmittance > FEATURE_THRESHOLD);
    CHECK(transmittance < 1);
    CHECK(original.Bright[RED] > 0);
    // fixtures/edited_lighting.lusl: saturate(colour) * EDIT_SCALE + EDIT_TINT.
    constexpr float32 EDIT_SCALE = 0.125F;
    constexpr Color EDIT_TINT{{0.125F, 0.5F, 0.75F}};
    // Two RGBA8 codes for each readback the comparison combines.
    constexpr float32 TOLERANCE = 4 / BYTE_MAXIMUM;
    const auto checkEdit = [&](const Color& before, const Color& after, float32 emittedGreen) {
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            const float32 background = channel == GREEN ? emittedGreen : 0;
            const float32 reflection = before[channel] - background * transmittance;
            const float32 expected = (background * EDIT_SCALE + EDIT_TINT[channel]) * transmittance + reflection;
            CAPTURE(channel, before[channel], after[channel], expected);
            CHECK(math::Abs(after[channel] - expected) <= TOLERANCE);
        }
    };
    checkEdit(original.Dark, edited.Dark, ludus::examples::clear_glass::DARK_TRANSMISSION_RADIANCE);
    checkEdit(original.Bright, edited.Bright, ludus::examples::clear_glass::BRIGHT_TRANSMISSION_RADIANCE);
}

TEST_CASE("procedural water transmits opaque detail with depth tint", "[renderer][gpu][clear-glass][procedural-water]")
{
    GraphGpuFixture fixture({}, { .Width = WIDTH, .Height = HEIGHT }, true, true);
    rhi::DeviceInfo device;
    REQUIRE(rhi::GetDeviceInfo(fixture.Device, device) == rhi::DeviceStatus::Ready);
    rhi::RasterCapabilities capabilities;
    REQUIRE(rhi::GetRasterCapabilities(fixture.Device, capabilities) == Status::Ready);
    if ((device.Startup.SelectedBackend != rhi::Backend::Vulkan &&
         device.Startup.SelectedBackend != rhi::Backend::Metal) ||
        capabilities.HdrColor == false)
    {
        SKIP("[capability-unavailable:portable-raster] Water transmission requires Metal or Vulkan with HDR color");
    }
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_CLUSTERED_DEFAULT_DIRECTORY, "rg2_clustered_Default.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(PollAtmosphereGraph(fixture,
                                fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT)) ==
            Status::Ready);

    PaneScene pool(THICK_SLAB_METRES);
    pool.Materials[0] = {};
    pool.Materials[0].BaseColor = {};
    pool.Materials[0].IsRasterWater = true;
    renderer::ViewDescription camera = MakePaneCamera({ .IncidentCosine = 1 });
    REQUIRE(UpdatePane(fixture, pool, camera, MATERIAL_COUNT, 1, 1) == Status::Ready);
    ReadAtmosphereFrame(fixture);
    constexpr usize GREEN = 1;
    const uint32 brightColumn = MID_COLUMN + WIDTH / 6;
    const uint32 darkColumn = MID_COLUMN - WIDTH / 6;
    const float32 opaque = GetRasterChannel(fixture, brightColumn, GREEN);
    CHECK(fixture.Graph.GetAllocationReport().ClearGlassAttachmentBytes == 0);

    camera.ShouldRenderRasterWater = true;
    REQUIRE(UpdatePane(fixture, pool, camera, MATERIAL_COUNT, 2, 1) == Status::Ready);
    ReadAtmosphereFrame(fixture);
    const float32 bright = GetRasterChannel(fixture, brightColumn, GREEN);
    const float32 dark = GetRasterChannel(fixture, darkColumn, GREEN);
    CHECK(fixture.Graph.GetAllocationReport().ClearGlassAttachmentBytes > 0);
    CHECK(bright > opaque + 0.05F);
    CHECK(bright > dark + 0.05F);
    CHECK(bright < 0.75F);

    camera.LightingView = renderer::DeferredLightingView::DirectLights;
    camera.ShouldAllowOpaqueWaterFallback = true;
    REQUIRE(UpdatePane(fixture, pool, camera, MATERIAL_COUNT, 3, 1) == Status::Ready);
    CHECK(fixture.Graph.GetReport().HasUnrenderedRasterWater == true);
    ReadAtmosphereFrame(fixture);

    camera.LightingView = renderer::DeferredLightingView::Final;
    REQUIRE(UpdatePane(fixture, pool, camera, MATERIAL_COUNT, 4, 1) == Status::Ready);
    CHECK(fixture.Graph.GetReport().HasUnrenderedRasterWater == false);
    ReadAtmosphereFrame(fixture);
    CHECK(GetRasterChannel(fixture, brightColumn, GREEN) == bright);
}
