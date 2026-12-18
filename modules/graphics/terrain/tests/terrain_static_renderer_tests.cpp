// T2 static adapter on a real device: the Lagazuoi crop drawn through the portable raster profile against a
// per-pixel CPU ray cast of the decoded pages, and a two-material palette blend against its analytic ramp. The
// scenes and oracles are shared with the installed-SDK browser consumer (terrain_static_scenes.h).

#include "renderer_terrain_static.h"
#include "terrain_motion_precision.h"
#include "terrain_static_scenes.h"
#include "terrain_test_fixtures.h"

#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/terrain/terrain_static_renderer.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
using namespace ludus::graphics::terrain;
using namespace ludus::graphics::terrain::testing;
namespace content_terrain = ludus::content::terrain;
namespace rhi = ludus::graphics::rhi;
namespace timing = ludus::foundation::time;

namespace
{
constexpr uint32 WIDTH = SCENE_WIDTH;
constexpr uint32 HEIGHT = SCENE_HEIGHT;
constexpr usize CHANNELS = SCENE_CHANNELS;
constexpr uint32 LAGAZUOI_PATCH_CELLS = 15;
constexpr usize LAGAZUOI_PATCHES = 16;
constexpr usize LAGAZUOI_PAGES = 4;

struct DeviceOwner final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    bool IsReady = false;

    DeviceOwner()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus status =
            rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, Device, Surface, &failure);
        if (status != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            return;
        }
        REQUIRE(status == rhi::DeviceStatus::Ready);
        IsReady = true;
    }
    ~DeviceOwner()
    {
        rhi::Shutdown();
    }
    DeviceOwner(const DeviceOwner&) = delete;
    DeviceOwner& operator=(const DeviceOwner&) = delete;
};

/// Skip with the ledger capability tag when the host exposes no adapter with the portable raster profile.
#define REQUIRE_PORTABLE_RASTER(owner)                                                                                 \
    do                                                                                                                 \
    {                                                                                                                  \
        if ((owner).IsReady == false)                                                                                  \
        {                                                                                                              \
            SKIP("[capability-unavailable:portable-raster] no adapter with the portable raster profile");              \
        }                                                                                                              \
    } while (false)

template <typename Handle>
void WaitReady(rhi::DeviceHandle device, Handle handle, rhi::RasterStatus status)
{
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(10)) == timing::TimeStatus::Ok);
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(timing::Now()) == false)
    {
        threading::YieldThread();
        status = rhi::GetStatus(device, handle);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
}

/// One solid-color 1x1 material texture; Repeat sampling of it returns the color at every coordinate.
struct SolidTexture final
{
    rhi::TextureHandle Texture;
    rhi::TextureViewHandle View;
};

SolidTexture CreateSolidTexture(rhi::DeviceHandle device, const StaticArray<uint8, CHANNELS>& color)
{
    SolidTexture solid;
    const rhi::RasterStatus status = rhi::CreateTexture(device,
                                                        {1, 1, rhi::RasterFormat::Rgba8Unorm},
                                                        {{color.GetData(), color.GetSize()}, CHANNELS},
                                                        solid.Texture);
    WaitReady(device, solid.Texture, status);
    REQUIRE(rhi::CreateTextureView(device, solid.Texture, solid.View) == rhi::RasterStatus::Ready);
    return solid;
}

void DestroySolidTexture(rhi::DeviceHandle device, SolidTexture& inoutSolid)
{
    REQUIRE(rhi::Destroy(device, inoutSolid.View) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, inoutSolid.Texture) == rhi::RasterStatus::Ready);
}

/// Releases the renderer before the device shuts down, also when an assertion ends the test early.
struct RendererOwner final
{
    rhi::DeviceHandle Device;
    TerrainStaticRenderer Renderer;

    explicit RendererOwner(rhi::DeviceHandle device) noexcept : Device(device) {}
    ~RendererOwner()
    {
        Renderer.Destroy(Device);
    }
};

void CreateRenderer(rhi::DeviceHandle device, TerrainStaticRenderer& outRenderer)
{
    const TerrainStaticRendererDescription description
    {
        .VertexShader = ludus::shaders::renderer_terrain_static::Vertex(),
        .FragmentShader = ludus::shaders::renderer_terrain_static::Fragment(),
        .Target = rhi::RasterTarget::Rgba8Unorm,
        .DepthCompare = rhi::RasterDepthCompare::Greater,
    };
    REQUIRE(outRenderer.TryCreate(device, description) == TerrainRenderStatus::Success);
}

/// Draw the loaded revision into a cleared offscreen attachment and read it back top-row first.
Array<uint8>
RenderAndReadExtent(const DeviceOwner& owner, const TerrainStaticRenderer& renderer, uint32 width, uint32 height)
{
    const usize rowBytes = usize{width} * CHANNELS;
    const usize imageBytes = rowBytes * height;
    rhi::TextureHandle attachment;
    REQUIRE(rhi::CreateTexture(owner.Device, {width, height, rhi::RasterFormat::Rgba8Unorm, true}, {}, attachment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(owner.Device, owner.Surface, {width, height, 0, 0, 0, 1}) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(owner.Device, owner.Surface) == rhi::DeviceStatus::Ready);
    rhi::RasterPassDescription pass;
    pass.Color = attachment;
    pass.ColorLoad = rhi::RasterLoad::Clear;
    pass.ClearDepth = 0;
    REQUIRE(rhi::BeginRasterPass(owner.Device, pass) == rhi::RasterStatus::Ready);
    REQUIRE(renderer.Record(owner.Device) == TerrainRenderStatus::Success);
    REQUIRE(rhi::EndFrame(owner.Device) == rhi::DeviceStatus::Ready);

    rhi::ReadbackTicket readback;
    REQUIRE(rhi::RequestTextureReadback(owner.Device, attachment, {0, 0, 0, width, height}, rowBytes, readback) ==
            rhi::RasterStatus::Pending);
    WaitReady(owner.Device, readback, rhi::RasterStatus::Pending);
    Array<uint8> pixels;
    REQUIRE(pixels.TryResize(imageBytes, 0) == true);
    REQUIRE(rhi::CopyReadback(owner.Device, readback, pixels.GetData(), pixels.GetSize()) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(owner.Device, readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, attachment) == rhi::RasterStatus::Ready);
    return pixels;
}

Array<uint8> RenderAndRead(const DeviceOwner& owner, const TerrainStaticRenderer& renderer)
{
    return RenderAndReadExtent(owner, renderer, WIDTH, HEIGHT);
}

/// Poll until the renderer publishes its pending state; NotReady past the deadline fails.
void PollUntilReady(rhi::DeviceHandle device, TerrainStaticRenderer& inoutRenderer)
{
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(10)) == timing::TimeStatus::Ok);
    TerrainRenderStatus status = inoutRenderer.Poll(device);
    while (status == TerrainRenderStatus::NotReady && deadline.IsExpired(timing::Now()) == false)
    {
        threading::YieldThread();
        status = inoutRenderer.Poll(device);
    }
    REQUIRE(status == TerrainRenderStatus::Success);
}

/// One solid texture per scene color, with the scene's material IDs and repeat length.
template <usize Count>
void CreateMaterials(rhi::DeviceHandle device,
                     const StaticArray<SceneColor, Count>& colors,
                     const StaticArray<uint16, Count>& materialIds,
                     float32 repeatMetres,
                     StaticArray<SolidTexture, Count>& outTextures,
                     StaticArray<TerrainMaterialTexture, Count>& outMaterials)
{
    for (usize index = 0; index < Count; ++index)
    {
        outTextures[index] = CreateSolidTexture(device, colors[index]);
        outMaterials[index] =
        {
            .MaterialId = materialIds[index],
            .Albedo = outTextures[index].View,
            .RepeatMetres = repeatMetres,
        };
    }
}

void ReportMismatches(const SceneComparison& comparison)
{
    for (usize index = 0; index < comparison.Mismatches && index < SCENE_REPORTED_MISMATCHES; ++index)
    {
        const StaticArray<uint32, SCENE_MISMATCH_FIELDS>& entry = comparison.Reported[index];
        UNSCOPED_INFO("pixel " << entry[0] << "," << entry[1] << " got " << entry[2] << "," << entry[3] << ","
                               << entry[4]);
    }
}
} // namespace

TEST_CASE("Static terrain draws the cooked Lagazuoi crop like a CPU ray cast", "[terrain][t2][gpu]")
{
    DeviceOwner owner;
    REQUIRE_PORTABLE_RASTER(owner);
    TerrainScene scene;
    REQUIRE(TryBuildLagazuoiScene(scene) == true);
    TerrainPatchGrid grid;
    REQUIRE(TryGetTerrainPatchGrid(scene.Fixture.Manifest.GetLayout(), scene.Mesh, grid) ==
            TerrainRenderStatus::Success);

    StaticArray<SolidTexture, LAGAZUOI_MATERIAL_COUNT> textures{};
    StaticArray<TerrainMaterialTexture, LAGAZUOI_MATERIAL_COUNT> materials{};
    StaticArray<uint16, LAGAZUOI_MATERIAL_COUNT> materialIds{};
    for (usize index = 0; index < LAGAZUOI_MATERIAL_COUNT; ++index)
    {
        materialIds[index] = static_cast<uint16>(index + 1);
    }
    CreateMaterials(owner.Device, LAGAZUOI_MATERIAL_COLORS, materialIds, scene.RepeatMetres, textures, materials);

    RendererOwner rendererOwner(owner.Device);
    TerrainStaticRenderer& renderer = rendererOwner.Renderer;
    CreateRenderer(owner.Device, renderer);
    const TerrainRevisionInput input
    {
        .ManifestBytes = scene.Fixture.Revision.GetManifestBytes(),
        .PagePackBytes = scene.Fixture.Revision.GetPagePackBytes(),
        .Anchor = scene.Anchor,
        .Mesh = scene.Mesh,
        .Materials = {materials.GetData(), materials.GetSize()},
        .Palettes = scene.Palettes.AsView(),
        .SampleWeights = scene.Weights.AsView(),
    };
    REQUIRE(renderer.TryLoadRevision(owner.Device, input) == TerrainRenderStatus::Success);
    // The candidate is not drawable until Poll publishes it; without a view it publishes alone.
    CHECK(renderer.GetStatistics().Pages == 0);
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(10)) == timing::TimeStatus::Ok);
    while (renderer.GetStatistics().Pages == 0 && deadline.IsExpired(timing::Now()) == false)
    {
        REQUIRE(renderer.Poll(owner.Device) == TerrainRenderStatus::NotReady);
        threading::YieldThread();
    }
    const TerrainRenderStatistics statistics = renderer.GetStatistics();
    CHECK(statistics.Pages == LAGAZUOI_PAGES);
    CHECK(statistics.Patches == LAGAZUOI_PATCHES);
    CHECK(statistics.Palettes == LAGAZUOI_MATERIAL_COUNT);
    CHECK(statistics.Triangles == LAGAZUOI_PATCHES * LAGAZUOI_PATCH_CELLS * LAGAZUOI_PATCH_CELLS * 2);
    CHECK(statistics.IndexBytes == usize{grid.IndicesPerPatch} * sizeof(uint16));
    CHECK(statistics.VertexBytes == LAGAZUOI_PATCHES * usize{grid.VerticesPerPatch} * TERRAIN_VERTEX_STRIDE_BYTES);

    // Record without a view is not ready; a rejected revision keeps the published one.
    CHECK(renderer.Record(owner.Device) == TerrainRenderStatus::NotReady);
    TerrainRevisionInput broken = input;
    broken.SampleWeights = {scene.Weights.GetData(), scene.Weights.GetSize() - 1};
    CHECK(renderer.TryLoadRevision(owner.Device, broken) == TerrainRenderStatus::PaletteMismatch);
    CHECK(renderer.GetStatistics().Patches == statistics.Patches);
    // Runtime admission: a World budget one byte short of the candidate rejects it and keeps the published one.
    TerrainRevisionInput budgeted = input;
    budgeted.MaximumGpuBytes = statistics.VertexBytes + statistics.IndexBytes - 1;
    CHECK(renderer.TryLoadRevision(owner.Device, budgeted) == TerrainRenderStatus::CapacityExceeded);
    CHECK(renderer.GetStatistics().Patches == statistics.Patches);

    REQUIRE(renderer.TrySetView(owner.Device,
                                {
                                    .AnchorToClip = scene.AnchorToClip,
                                    .SunDirectionWorld = {0, 1, 0},
                                    .SunColor = {0, 0, 0},
                                    .AmbientColor = {1, 1, 1},
                                }) == TerrainRenderStatus::Success);
    PollUntilReady(owner.Device, renderer);

    // The last patch has one material. Keep the sum exact but give the white fallback a contribution.
    content_terrain::TerrainMaterialWeights& last = scene.Weights.GetLast();
    const content_terrain::TerrainMaterialWeights original = last;
    REQUIRE(scene.Palettes.GetLast().Count == 1);
    --last.Channels[0];
    last.Channels[1] = 1;
    CHECK(renderer.TryLoadRevision(owner.Device, input) == TerrainRenderStatus::PaletteMismatch);
    last = original;
    PollUntilReady(owner.Device, renderer);
    const Array<uint8> pixels = RenderAndRead(owner, renderer);
    Array<uint8> classes;
    REQUIRE(TryCastLagazuoiOracle(scene, classes) == true);
    const SceneComparison comparison = CompareLagazuoiImage(pixels.AsView(), classes.AsView());
    ReportMismatches(comparison);
    CAPTURE(comparison.Compared, comparison.Terrain, comparison.Sky);
    CHECK(comparison.Mismatches == 0);
    // The view must show most of the crop and some sky for the comparison to cover depth and silhouettes.
    CHECK(comparison.Terrain > usize{WIDTH} * HEIGHT / 3);
    CHECK(comparison.Sky > usize{WIDTH} * HEIGHT / 20);

    // A second load stays pending behind the published revision until Poll publishes it. A budget equal to the
    // candidate's bytes admits it.
    budgeted.MaximumGpuBytes = statistics.VertexBytes + statistics.IndexBytes;
    REQUIRE(renderer.TryLoadRevision(owner.Device, budgeted) == TerrainRenderStatus::Success);
    PollUntilReady(owner.Device, renderer);
    CHECK(renderer.GetStatistics().Patches == statistics.Patches);
    const Array<uint8> republished = RenderAndRead(owner, renderer);
    CHECK(CompareLagazuoiImage(republished.AsView(), classes.AsView()).Mismatches == 0);

    renderer.Destroy(owner.Device);
    for (SolidTexture& texture : textures)
    {
        DestroySolidTexture(owner.Device, texture);
    }
}

TEST_CASE("Resident terrain preserves a grazing stitched draw through a rejected budget", "[terrain][t3][gpu]")
{
    DeviceOwner owner;
    REQUIRE_PORTABLE_RASTER(owner);
    TerrainScene scene;
    REQUIRE(TryBuildStitchScene(4, scene) == true);
    StaticArray<SolidTexture, BLEND_MATERIAL_COUNT> textures{};
    StaticArray<TerrainMaterialTexture, BLEND_MATERIAL_COUNT> materials{};
    CreateMaterials(owner.Device, BLEND_MATERIAL_COLORS, BLEND_MATERIAL_IDS, scene.RepeatMetres, textures, materials);
    RendererOwner rendererOwner(owner.Device);
    TerrainStaticRenderer& renderer = rendererOwner.Renderer;
    CreateRenderer(owner.Device, renderer);
    REQUIRE(renderer.TryLoadRevision(owner.Device,
                                     {
                                         .ManifestBytes = scene.Fixture.Revision.GetManifestBytes(),
                                         .PagePackBytes = scene.Fixture.Revision.GetPagePackBytes(),
                                         .Mesh = scene.Mesh,
                                         .Materials = materials,
                                         .Palettes = {},
                                         .SampleWeights = {},
                                         .ShouldSelectDetail = true,
                                         .Holes = scene.Holes.AsView(),
                                     }) == TerrainRenderStatus::Success);
    constexpr usize CAMERA_COUNT = 3;
    constexpr StaticArray<float32, CAMERA_COUNT> HEIGHTS{4, 8, 16};
    for (const float32 height : HEIGHTS)
    {
        REQUIRE(TryBuildStitchScene(height, scene) == true);
        REQUIRE(renderer.TrySetView(owner.Device,
                                    { .AnchorToClip = scene.AnchorToClip, .Lod = { .HeightPixels = SCENE_HEIGHT } }) ==
                TerrainRenderStatus::Success);
        PollUntilReady(owner.Device, renderer);
        REQUIRE(renderer.GetStatistics().Triangles == STITCH_TRIANGLES);
        const Array<uint8> image = RenderAndRead(owner, renderer);
        CHECK(CompareStitchImage(image.AsView()).Mismatches == 0);
    }
    REQUIRE(renderer.TrySetView(owner.Device,
                                {
                                    .AnchorToClip = scene.AnchorToClip,
                                    .Lod =
                                    {
                                        .HeightPixels = SCENE_HEIGHT,
                                        .MaximumRefinements = 0,
                                    },
                                }) == TerrainRenderStatus::Success);
    TerrainRenderStatus status = TerrainRenderStatus::NotReady;
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(10)) == timing::TimeStatus::Ok);
    while (status == TerrainRenderStatus::NotReady && deadline.IsExpired(timing::Now()) == false)
    {
        status = renderer.Poll(owner.Device);
        threading::YieldThread();
    }
    CHECK(status == TerrainRenderStatus::CapacityExceeded);
    REQUIRE(renderer.GetStatistics().Triangles == STITCH_TRIANGLES);
    const Array<uint8> retained = RenderAndRead(owner, renderer);
    CHECK(CompareStitchImage(retained.AsView()).Mismatches == 0);
    renderer.Destroy(owner.Device);
    for (SolidTexture& texture : textures)
    {
        DestroySolidTexture(owner.Device, texture);
    }
}

TEST_CASE("Static terrain blends a two-material palette along its weight ramp", "[terrain][t2][gpu]")
{
    DeviceOwner owner;
    REQUIRE_PORTABLE_RASTER(owner);
    TerrainScene scene;
    REQUIRE(TryBuildBlendScene(scene) == true);
    StaticArray<SolidTexture, BLEND_MATERIAL_COUNT> textures{};
    StaticArray<TerrainMaterialTexture, BLEND_MATERIAL_COUNT> materials{};
    CreateMaterials(owner.Device, BLEND_MATERIAL_COLORS, BLEND_MATERIAL_IDS, scene.RepeatMetres, textures, materials);

    RendererOwner rendererOwner(owner.Device);
    TerrainStaticRenderer& renderer = rendererOwner.Renderer;
    CreateRenderer(owner.Device, renderer);
    REQUIRE(renderer.TryLoadRevision(owner.Device,
                                     {
                                         .ManifestBytes = scene.Fixture.Revision.GetManifestBytes(),
                                         .PagePackBytes = scene.Fixture.Revision.GetPagePackBytes(),
                                         .Mesh = scene.Mesh,
                                         .Materials = {materials.GetData(), materials.GetSize()},
                                         .Palettes = scene.Palettes.AsView(),
                                         .SampleWeights = scene.Weights.AsView(),
                                     }) == TerrainRenderStatus::Success);
    REQUIRE(renderer.TrySetView(owner.Device, { .AnchorToClip = scene.AnchorToClip }) == TerrainRenderStatus::Success);
    PollUntilReady(owner.Device, renderer);
    const Array<uint8> pixels = RenderAndRead(owner, renderer);
    const SceneComparison comparison = CompareBlendImage(pixels.AsView());
    ReportMismatches(comparison);
    CHECK(comparison.Mismatches == 0);
    renderer.Destroy(owner.Device);
    for (SolidTexture& texture : textures)
    {
        DestroySolidTexture(owner.Device, texture);
    }
}

TEST_CASE("T2 GPU motion precision compares tile-local, binary64-view and mesh-space grid anchor across 50 km",
          "[terrain][t2][motion][gpu]")
{
    DeviceOwner owner;
    REQUIRE_PORTABLE_RASTER(owner);

    MotionTerrainFixture nearFixture;
    MotionTerrainFixture farFixture;
    REQUIRE(TryBuildMotionTerrainFixture(false, nearFixture) == true);
    REQUIRE(TryBuildMotionTerrainFixture(true, farFixture) == true);
    MotionMarkerMesh nearMarker;
    MotionMarkerMesh farMarker;
    BuildMotionMarkerMesh(nearFixture.EdgeXMetres, false, nearMarker, nearFixture.Cooking);
    BuildMotionMarkerMesh(farFixture.EdgeXMetres, false, farMarker, farFixture.Cooking);

    constexpr uint32 HALF_STEPS = 32;
    Array<MotionCameraStep> nearSteps;
    Array<MotionCameraStep> farSteps;
    REQUIRE(TryBuildMotionCameraPass(nearFixture, nearMarker, HALF_STEPS, nearSteps) == true);
    REQUIRE(TryBuildMotionCameraPass(farFixture, farMarker, HALF_STEPS, farSteps) == true);

    StaticArray<SolidTexture, MOTION_MATERIAL_COUNT> textures{};
    StaticArray<TerrainMaterialTexture, MOTION_MATERIAL_COUNT> materials{};
    CreateMaterials(owner.Device, MOTION_TILE_COLORS, MOTION_TILE_MATERIAL_IDS, 1.0F, textures, materials);

    RendererOwner rendererOwner(owner.Device);
    TerrainStaticRenderer& renderer = rendererOwner.Renderer;
    CreateRenderer(owner.Device, renderer);

    rhi::TextureHandle attachment;
    REQUIRE(rhi::CreateTexture(owner.Device,
                               {MOTION_VIEW_WIDTH, MOTION_VIEW_HEIGHT, rhi::RasterFormat::Rgba8Unorm, true},
                               {},
                               attachment) == rhi::RasterStatus::Ready);

    const auto runPass = [&](const char* label,
                             const MotionTerrainFixture& fixture,
                             bool isFarOrigin,
                             bool shouldRebaseAnchorOnBoundary,
                             const TerrainRenderAnchor& fixedAnchor,
                             MotionTransformMode mode,
                             BorrowedView<const MotionCameraStep> steps) -> MotionPassSummary {
        Array<MotionFrameMeasurement> frames;
        REQUIRE(frames.TryResize(steps.GetSize()) == true);
        TerrainRenderAnchor activeAnchor = fixedAnchor;
        bool hasLoaded = false;
        const auto loadWithAnchor = [&](const TerrainRenderAnchor& anchor) {
            REQUIRE(renderer.TryLoadRevision(owner.Device,
                                             {
                                                 .ManifestBytes = fixture.Cooked.Revision.GetManifestBytes(),
                                                 .PagePackBytes = fixture.Cooked.Revision.GetPagePackBytes(),
                                                 .Anchor = anchor,
                                                 .Mesh = fixture.Mesh,
                                                 .Materials = {materials.GetData(), materials.GetSize()},
                                                 .Palettes = fixture.Palettes.AsView(),
                                                 .SampleWeights = fixture.Weights.AsView(),
                                             }) == TerrainRenderStatus::Success);
            activeAnchor = anchor;
            hasLoaded = true;
        };

        Array<uint8> pixels;
        REQUIRE(pixels.TryResize(MOTION_IMAGE_BYTES, 0) == true);
        for (usize i = 0; i < steps.GetSize(); ++i)
        {
            const MotionCameraStep& step = steps[i];
            const TerrainRenderAnchor desiredAnchor = shouldRebaseAnchorOnBoundary == true
                                                          ? GetMotionBoundaryAnchor(isFarOrigin, step.IsEastOfBoundary)
                                                          : fixedAnchor;
            if (hasLoaded == false || desiredAnchor.Sample.X != activeAnchor.Sample.X ||
                desiredAnchor.Sample.Z != activeAnchor.Sample.Z)
            {
                loadWithAnchor(desiredAnchor);
            }
            TerrainView view;
            REQUIRE(TryBuildMotionTerrainView(fixture,
                                              activeAnchor,
                                              mode,
                                              MOTION_GRID_ANCHOR_SPACING_METRES,
                                              step.Camera,
                                              view) == TerrainRenderStatus::Success);
            REQUIRE(renderer.TrySetView(owner.Device, view) == TerrainRenderStatus::Success);
            PollUntilReady(owner.Device, renderer);

            REQUIRE(
                rhi::SetFrameTarget(owner.Device, owner.Surface, {MOTION_VIEW_WIDTH, MOTION_VIEW_HEIGHT, 0, 0, 0, 1}) ==
                rhi::DeviceStatus::Ready);
            REQUIRE(rhi::BeginFrame(owner.Device, owner.Surface) == rhi::DeviceStatus::Ready);
            rhi::RasterPassDescription pass;
            pass.Color = attachment;
            pass.ColorLoad = rhi::RasterLoad::Clear;
            pass.ClearDepth = 0;
            REQUIRE(rhi::BeginRasterPass(owner.Device, pass) == rhi::RasterStatus::Ready);
            REQUIRE(renderer.Record(owner.Device) == TerrainRenderStatus::Success);
            REQUIRE(rhi::EndFrame(owner.Device) == rhi::DeviceStatus::Ready);

            rhi::ReadbackTicket readback;
            REQUIRE(rhi::RequestTextureReadback(owner.Device,
                                                attachment,
                                                {0, 0, 0, MOTION_VIEW_WIDTH, MOTION_VIEW_HEIGHT},
                                                MOTION_IMAGE_ROW_BYTES,
                                                readback) == rhi::RasterStatus::Pending);
            WaitReady(owner.Device, readback, rhi::RasterStatus::Pending);
            REQUIRE(rhi::CopyReadback(owner.Device, readback, pixels.GetData(), pixels.GetSize()) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rhi::Release(owner.Device, readback) == rhi::RasterStatus::Ready);
            frames[i] = MeasureMotionFrame(pixels.AsView(), false);
        }
        const MotionPassSummary summary = SummarizeMotionPass(steps, frames.AsView(), false);
        UNSCOPED_INFO("[T2-Motion-GPU] " << label << " frames=" << summary.Frames
                                         << " crossings=" << summary.BoundaryCrossings
                                         << " held=" << summary.HeldIntervals << " first=" << summary.FirstX
                                         << " peak=" << summary.PeakX << " last=" << summary.LastX
                                         << " maxPosRaster=" << summary.MaxPositionErrorRasterPixels
                                         << " maxStepRaster=" << summary.MaxStepErrorRasterPixels
                                         << " maxStepCont=" << summary.MaxStepErrorContinuousPixels
                                         << " gaps=" << summary.TotalSharedEdgeGapPixels
                                         << " missing=" << summary.TotalInteriorMissingPixels
                                         << " minRows=" << summary.MinimumCheckedRows);
        return summary;
    };

    constexpr uint32 EXPECTED_BAND_ROWS = MOTION_EDGE_BAND_BOTTOM - MOTION_EDGE_BAND_TOP;
    const TerrainRenderAnchor largeOffsetAnchor{ .Sample = {MOTION_LARGE_OFFSET_ANCHOR_SAMPLE_X, 0} };

    // 1. Near-zero control crossing anchor boundary X = 0 in both directions.
    const MotionPassSummary nearGpu = runPass("near-zero-tile-local-ord-f32",
                                              nearFixture,
                                              false,
                                              true,
                                              {},
                                              MotionTransformMode::OrdinaryFloat32,
                                              nearSteps.AsView());
    CHECK(nearGpu.BoundaryCrossings == 2);
    CHECK(nearGpu.TotalSharedEdgeGapPixels == 0);
    CHECK(nearGpu.TotalInteriorMissingPixels == 0);
    CHECK(nearGpu.MinimumCheckedRows == EXPECTED_BAND_ROWS);
    CHECK(nearGpu.MaxPositionErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(nearGpu.MaxStepErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(nearGpu.MaxStepErrorContinuousPixels <= MOTION_GPU_CONTINUOUS_STEP_TOLERANCE_PIXELS);

    // 2. X = 50 km, tile-local anchor crossing boundary X = 50,000 in both directions (ordinary float32).
    const MotionPassSummary farTileLocalOrd = runPass("50km-tile-local-ord-f32",
                                                      farFixture,
                                                      true,
                                                      true,
                                                      {},
                                                      MotionTransformMode::OrdinaryFloat32,
                                                      farSteps.AsView());
    CHECK(farTileLocalOrd.BoundaryCrossings == 2);
    CHECK(farTileLocalOrd.TotalSharedEdgeGapPixels == 0);
    CHECK(farTileLocalOrd.TotalInteriorMissingPixels == 0);
    CHECK(farTileLocalOrd.MinimumCheckedRows == EXPECTED_BAND_ROWS);
    CHECK(farTileLocalOrd.MaxPositionErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(farTileLocalOrd.MaxStepErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(farTileLocalOrd.MaxStepErrorContinuousPixels <= MOTION_GPU_CONTINUOUS_STEP_TOLERANCE_PIXELS);

    // 3. X = 50 km, tile-local anchor crossing boundary in both directions (checked float64 view).
    const MotionPassSummary farTileLocalF64 = runPass("50km-tile-local-f64-view",
                                                      farFixture,
                                                      true,
                                                      true,
                                                      {},
                                                      MotionTransformMode::CheckedFloat64View,
                                                      farSteps.AsView());
    CHECK(farTileLocalF64.BoundaryCrossings == 2);
    CHECK(farTileLocalF64.TotalSharedEdgeGapPixels == 0);
    CHECK(farTileLocalF64.TotalInteriorMissingPixels == 0);
    CHECK(farTileLocalF64.MinimumCheckedRows == EXPECTED_BAND_ROWS);
    CHECK(farTileLocalF64.MaxPositionErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(farTileLocalF64.MaxStepErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(farTileLocalF64.MaxStepErrorContinuousPixels <= MOTION_GPU_CONTINUOUS_STEP_TOLERANCE_PIXELS);

    // 4. X = 50 km, 848 m offset (anchor 49,152 m, matching the #1199 comment's 4096 m grid): ordinary float32.
    constexpr int64 COMMENT_ANCHOR_SAMPLE_X = 49152;
    const TerrainRenderAnchor commentAnchor{ .Sample = {COMMENT_ANCHOR_SAMPLE_X, 0} };
    const MotionPassSummary farCommentOrd = runPass("50km-848m-offset-ord-f32",
                                                    farFixture,
                                                    true,
                                                    false,
                                                    commentAnchor,
                                                    MotionTransformMode::OrdinaryFloat32,
                                                    farSteps.AsView());
    CHECK(farCommentOrd.TotalSharedEdgeGapPixels == 0);
    CHECK(farCommentOrd.MinimumCheckedRows == EXPECTED_BAND_ROWS);

    // 5. X = 50 km, 30 km offset still admitted by MAX_TERRAIN_ANCHOR_OFFSET_METRES: ordinary float32 jitters on GPU.
    const MotionPassSummary farLargeOrd = runPass("50km-30km-offset-ord-f32",
                                                  farFixture,
                                                  true,
                                                  false,
                                                  largeOffsetAnchor,
                                                  MotionTransformMode::OrdinaryFloat32,
                                                  farSteps.AsView());
    CHECK(farLargeOrd.TotalSharedEdgeGapPixels == 0);
    CHECK(farLargeOrd.MaxStepErrorRasterPixels > 0.5);

    // 6. Same 30 km admitted anchor offset, with mesh-space grid anchor subtracted before GPU rotation + CPU float64:
    // zero reloads across the boundary crossing and subpixel precision matching near zero.
    const MotionPassSummary farLargeGrid = runPass("50km-30km-offset-grid-anchor-f64",
                                                   farFixture,
                                                   true,
                                                   false,
                                                   largeOffsetAnchor,
                                                   MotionTransformMode::MeshGridAnchorFloat64,
                                                   farSteps.AsView());
    CHECK(farLargeGrid.BoundaryCrossings == 2);
    CHECK(farLargeGrid.TotalSharedEdgeGapPixels == 0);
    CHECK(farLargeGrid.TotalInteriorMissingPixels == 0);
    CHECK(farLargeGrid.MinimumCheckedRows == EXPECTED_BAND_ROWS);
    CHECK(farLargeGrid.MaxPositionErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(farLargeGrid.MaxStepErrorRasterPixels <= MOTION_GPU_STEP_TOLERANCE_PIXELS);
    CHECK(farLargeGrid.MaxStepErrorContinuousPixels <= MOTION_GPU_CONTINUOUS_STEP_TOLERANCE_PIXELS);

    REQUIRE(rhi::Destroy(owner.Device, attachment) == rhi::RasterStatus::Ready);
    renderer.Destroy(owner.Device);
    for (SolidTexture& texture : textures)
    {
        DestroySolidTexture(owner.Device, texture);
    }
}
