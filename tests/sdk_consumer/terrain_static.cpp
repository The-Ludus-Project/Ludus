// Installed-SDK T2 static terrain adapter (Ludus::GraphicsTerrain) on the portable raster profile: the cooked
// Lagazuoi crop against its per-pixel CPU ray-cast oracle, then the two-material palette ramp against its analytic
// oracle, through one renderer whose second revision replaces the first only once Poll publishes it. The scenes and
// oracles are the native GPU suite's (modules/graphics/terrain/tests/terrain_static_scenes.h). The browser runs one
// preparation stage per animation frame, as WebGPU and WebGL 2 finish object creation asynchronously; terrain-static-
// browser-test.mjs drives it on forced WebGPU, forced WebGL 2 and Auto without WebGPU.
// See docs/modules/graphics/terrain.md#browser-acceptance.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/terrain/terrain_stream.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/terrain/terrain_static_renderer.h>

#include "renderer_terrain_static.h"
#include "terrain_motion_precision.h"
#include "terrain_static_scenes.h"

#if defined(LUDUS_PLATFORM_WEB)
#    include <emscripten.h>
#    include <ludus/foundation/base/pointer.hpp>
#    include <ludus/platform/base/window.h>
#else
#    include "foliage_player.h"
#endif

namespace
{
constexpr ludus::foundation::logging::LogCategory LOG_TERRAIN_STATIC{"Terrain-Static-Fixture"};
using namespace ludus::foundation;
using namespace ludus::graphics::terrain;
using namespace ludus::graphics::terrain::testing;
namespace rhi = ludus::graphics::rhi;

constexpr usize BLEND_CASE = 1;
constexpr usize STITCH_CASE = 2;
constexpr usize MOTION_NEAR_CASE = 3;
constexpr usize MOTION_FAR_CASE = 4;
constexpr usize CASE_COUNT = MOTION_FAR_CASE + 1;
constexpr usize MAX_MATERIALS = LAGAZUOI_MATERIAL_COUNT;
constexpr uint32 SDK_MOTION_HALF_STEPS = 8;
constexpr int32 METRIC_MILLI_SCALE = 1000;

/// Preparation stages, one or more per frame.
enum class Stage : uint8
{
    BuildScene,
    CreateTextures,
    CreateViews,
    LoadRevision,
    Publish,
    Draw,
    Read,
};

/// Why the fixture stopped; reported to the page as data-failure.
enum class Failure : uint8
{
    None,
    Device,
    Scene,
    Texture,
    Renderer,
    Load,
    View,
    Poll,
    Frame,
    Record,
    Readback,
    Image,
    Foliage,
};

struct MaterialTexture final
{
    rhi::TextureHandle Texture;
    rhi::TextureViewHandle View;
};

rhi::DeviceHandle gDevice;
rhi::SurfaceHandle gSurface;
TerrainStaticRenderer gRenderer;
TerrainScene gScene;
usize gStitchFrame = 0;
TerrainCutReplay gReplay;
Array<uint8> gOrdinary;
Array<uint8> gClasses;
StaticArray<StaticArray<MaterialTexture, MAX_MATERIALS>, CASE_COUNT> gTextures{};
StaticArray<TerrainMaterialTexture, MAX_MATERIALS> gMaterials{};
usize gMaterialCount = 0;
rhi::TextureHandle gAttachment;
rhi::TextureHandle gMotionAttachment;
rhi::ReadbackTicket gReadback;
MotionTerrainFixture gMotionFixture;
usize gCase = 0;
namespace streaming = ludus::gameplay::terrain;
streaming::TerrainStream gNearStream;
streaming::TerrainStream gFarStream;
uint64 gPendingGeneration = 0;
uint64 gLoadStart = 0;

streaming::TerrainStream& GetMotionStream() noexcept
{
    return gCase == MOTION_NEAR_CASE ? gNearStream : gFarStream;
}

// The motion fixture contains two one-patch pages in palette order. Revisit the same cut on the return leg.
bool PrepareMotionPages(bool isCold) noexcept
{
    streaming::TerrainStream& stream = GetMotionStream();
    const ludus::content::terrain::TerrainCookedRevision& revision = gMotionFixture.Cooked.Revision;
    const StaticArray<usize, MOTION_PAGES_X> pages{0, 1};
    using Status = streaming::TerrainStreamStatus;
    gLoadStart = time::NowTicks();
    if ((isCold == true && stream.TryInitialize(pages.GetSize(), MOTION_PAGE_CELLS) != Status::Success) ||
        stream.TryBegin(revision.GetManifestBytes(), {pages, pages}, gPendingGeneration) != Status::Success)
    {
        return false;
    }
    streaming::TerrainPageRequest request;
    const BorrowedView<const uint8> pack = revision.GetPagePackBytes();
    while (stream.GetNext(request) == Status::Pending)
    {
        if (request.Offset > pack.GetSize() || request.Bytes > pack.GetSize() - request.Offset ||
            stream.TrySupply(request, {pack.GetDataOrNull() + request.Offset, request.Bytes}) != Status::Success)
        {
            return false;
        }
    }
    return stream.GetPreparedVisual().GetSize() == pages.GetSize() &&
           stream.GetTrace().Reads == (isCold == true ? pages.GetSize() : 0);
}

MotionMarkerMesh gMotionMarker;
Array<MotionCameraStep> gMotionSteps;
Array<MotionFrameMeasurement> gMotionMeasurements;
MotionPassSummary gMotionSummary{};
usize gMotionStepIndex = 0;
TerrainRenderAnchor gMotionAnchor{};
Stage gStage = Stage::BuildScene;
uint32 gPolls = 0;
bool isDone = false;
bool hasFailed = false;
TerrainRenderStatus gLastStatus = TerrainRenderStatus::Success;
SceneComparison gComparison{};

#if defined(LUDUS_PLATFORM_WEB)
ludus::foundation::core::UniquePtr<ludus::platform::Window> gWindow;
// Application conformance reporting, outside the engine API.
// clang-format off
EM_JS(int32, ReadSelection, (), { const b = new URL(location.href).searchParams.get('backend'); return b === 'webgpu' ? 1 : b === 'webgl2' ? 2 : 0; });
EM_JS(void, ReportCase, (int32 index, int32 compared, int32 terrain, int32 sky, int32 mismatches, int32 polls), {
    const n = document.getElementById('status');
    n.dataset['case' + index + 'Compared'] = compared; n.dataset['case' + index + 'Terrain'] = terrain;
    n.dataset['case' + index + 'Sky'] = sky; n.dataset['case' + index + 'Mismatches'] = mismatches;
    n.dataset['case' + index + 'Polls'] = polls;
});
EM_JS(void, ReportState, (int32 state, int32 stage, int32 caseIndex, int32 failure, int32 status, int32 backend), {
    const n = document.getElementById('status');
    n.dataset.state = state === 2 ? 'failed' : state === 1 ? 'passed' : 'running';
    n.dataset.stage = stage; n.dataset.case = caseIndex; n.dataset.failure = failure; n.dataset.status = status;
    n.dataset.backend = backend; n.textContent = n.dataset.state + ' stage=' + stage + ' case=' + caseIndex;
});
EM_JS(void, ReportMismatch, (int32 index, int32 x, int32 y, int32 red, int32 green, int32 blue), {
    const n = document.getElementById('status');
    n.dataset['mismatch' + index] = x + ',' + y + ':' + red + ',' + green + ',' + blue;
});
EM_JS(void, ReportMotion, (int32 caseIndex, int32 frames, int32 crossings, int32 held, int32 maxStepMilliPx, int32 maxContMilliPx, int32 gaps, int32 minRows), {
    const n = document.getElementById('status');
    const p = 'case' + caseIndex;
    n.dataset[p + 'Frames'] = frames; n.dataset[p + 'Crossings'] = crossings;
    n.dataset[p + 'Held'] = held; n.dataset[p + 'MaxStepMilliPx'] = maxStepMilliPx;
    n.dataset[p + 'MaxContMilliPx'] = maxContMilliPx; n.dataset[p + 'Gaps'] = gaps;
    n.dataset[p + 'MinRows'] = minRows;
});
// clang-format on
#else
int32 ReadSelection() noexcept
{
    return 0;
}
void ReportCase(int32, int32, int32, int32, int32, int32) noexcept {}
void ReportState(int32, int32, int32, int32, int32, int32) noexcept {}
void ReportMismatch(int32, int32, int32, int32, int32, int32) noexcept {}
void ReportMotion(int32, int32, int32, int32, int32, int32, int32, int32) noexcept {}
#endif

[[nodiscard]] int32 GetSelectedBackend() noexcept
{
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(gDevice, info) != rhi::DeviceStatus::Ready)
    {
        return -1;
    }
    return static_cast<int32>(info.Startup.SelectedBackend);
}

void DestroyResources() noexcept
{
    gReplay.Destroy(gDevice);
    gRenderer.Destroy(gDevice);
    for (StaticArray<MaterialTexture, MAX_MATERIALS>& textures : gTextures)
    {
        for (MaterialTexture& texture : textures)
        {
            static_cast<void>(rhi::Destroy(gDevice, texture.View));
            static_cast<void>(rhi::Destroy(gDevice, texture.Texture));
        }
    }
    static_cast<void>(rhi::Destroy(gDevice, gAttachment));
    static_cast<void>(rhi::Destroy(gDevice, gMotionAttachment));
}

void Stop(Failure failure) noexcept
{
    hasFailed = failure != Failure::None;
    isDone = true;
    const int32 backend = GetSelectedBackend();
    LUDUS_LOG_INFO(LOG_TERRAIN_STATIC,
                   "Terrain static passed {}; stage {}; case {}; failure {}; status {}; backend {}; mismatches {}",
                   hasFailed == false,
                   static_cast<int32>(gStage),
                   gCase,
                   static_cast<int32>(failure),
                   static_cast<int32>(gLastStatus),
                   backend,
                   gComparison.Mismatches);
    ReportState(hasFailed == true ? 2 : 1,
                static_cast<int32>(gStage),
                static_cast<int32>(gCase),
                static_cast<int32>(failure),
                static_cast<int32>(gLastStatus),
                backend);
    DestroyResources();
    rhi::Shutdown();
    static_cast<void>(ludus::foundation::logging::LogSystem::Shutdown());
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_cancel_main_loop();
#endif
}

/// Ready: continue. Pending or NotReady: wait for the next frame. Anything else stops the fixture.
template <typename Handle>
[[nodiscard]] bool IsReady(Handle handle, Failure failure) noexcept
{
    const rhi::RasterStatus status = rhi::GetStatus(gDevice, handle);
    if (status == rhi::RasterStatus::Pending || status == rhi::RasterStatus::NotReady)
    {
        return false;
    }
    if (status != rhi::RasterStatus::Ready)
    {
        Stop(failure);
        return false;
    }
    return true;
}

[[nodiscard]] bool IsAccepted(rhi::RasterStatus status) noexcept
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}

[[nodiscard]] bool IsMotionCase() noexcept
{
    return gCase == MOTION_NEAR_CASE || gCase == MOTION_FAR_CASE;
}

[[nodiscard]] BorrowedView<const SceneColor> GetSceneColors() noexcept
{
    if (IsMotionCase() == true)
    {
        return {MOTION_TILE_COLORS.GetData(), MOTION_MATERIAL_COUNT};
    }
    return gCase == 0 || gCase == STITCH_CASE
               ? BorrowedView<const SceneColor>{LAGAZUOI_MATERIAL_COLORS.GetData(), LAGAZUOI_MATERIAL_COUNT}
               : BorrowedView<const SceneColor>{BLEND_MATERIAL_COLORS.GetData(), BLEND_MATERIAL_COUNT};
}

[[nodiscard]] uint16 GetMaterialId(usize index) noexcept
{
    if (IsMotionCase() == true)
    {
        return MOTION_TILE_MATERIAL_IDS[index];
    }
    return gCase == 0 || gCase == STITCH_CASE ? static_cast<uint16>(index + 1) : BLEND_MATERIAL_IDS[index];
}

void Advance() noexcept
{
    if (gStage == Stage::BuildScene)
    {
        if (IsMotionCase() == true)
        {
            const bool isFar = gCase == MOTION_FAR_CASE;
            if (TryBuildMotionTerrainFixture(isFar, gMotionFixture) == false)
            {
                Stop(Failure::Scene);
                return;
            }
            BuildMotionMarkerMesh(gMotionFixture.EdgeXMetres, false, gMotionMarker, gMotionFixture.Cooking);
            if (TryBuildMotionCameraPass(gMotionFixture, gMotionMarker, SDK_MOTION_HALF_STEPS, gMotionSteps) == false ||
                gMotionMeasurements.TryResize(gMotionSteps.GetSize()) == false)
            {
                Stop(Failure::Scene);
                return;
            }
            if (isFar == true)
            {
                MotionInvariantReport invariants;
                if (TryVerifyMotionAnchorInvariants(gMotionFixture,
                                                    GetMotionBoundaryAnchor(true, false),
                                                    GetMotionBoundaryAnchor(true, true),
                                                    invariants) == false ||
                    invariants.AreAddressesFixed == false || invariants.IsMaterialPhaseFixed == false ||
                    invariants.AreNormalsFixed == false || invariants.IsSharedEdgeBitIdentical == false ||
                    invariants.AreCollisionSamplesFixed == false)
                {
                    Stop(Failure::Scene);
                    return;
                }
            }
            gMotionStepIndex = 0;
            gMotionAnchor = isFar == true ? TerrainRenderAnchor{ .Sample = {MOTION_LARGE_OFFSET_ANCHOR_SAMPLE_X, 0} }
                                          : TerrainRenderAnchor{ .Sample = {0, 0} };
            gStage = Stage::CreateTextures;
        }
        else
        {
            const bool isBuilt =
                gCase == STITCH_CASE ? TryBuildStitchScene(gStitchFrame, gScene)
                : gCase == 0 ? TryBuildLagazuoiScene(gScene) == true && TryCastLagazuoiOracle(gScene, gClasses) == true
                             : TryBuildBlendScene(gScene);
            if (isBuilt == false)
            {
                Stop(Failure::Scene);
                return;
            }
            gStage = Stage::CreateTextures;
        }
    }
    if (gStage == Stage::CreateTextures)
    {
        const BorrowedView<const SceneColor> colors = GetSceneColors();
        gMaterialCount = colors.GetSize();
        for (usize index = 0; index < gMaterialCount; ++index)
        {
            const rhi::RasterStatus status =
                rhi::CreateTexture(gDevice,
                                   {1, 1, rhi::RasterFormat::Rgba8Unorm},
                                   {{colors[index].GetData(), SCENE_CHANNELS}, SCENE_CHANNELS},
                                   gTextures[gCase][index].Texture);
            if (IsAccepted(status) == false)
            {
                Stop(Failure::Texture);
                return;
            }
        }
        if (gCase == 0)
        {
            const rhi::RasterStatus status =
                rhi::CreateTexture(gDevice,
                                   {SCENE_WIDTH, SCENE_HEIGHT, rhi::RasterFormat::Rgba8Unorm, true},
                                   {},
                                   gAttachment);
            const rhi::RasterStatus motionStatus =
                rhi::CreateTexture(gDevice,
                                   {MOTION_VIEW_WIDTH, MOTION_VIEW_HEIGHT, rhi::RasterFormat::Rgba8Unorm, true},
                                   {},
                                   gMotionAttachment);
            const TerrainStaticRendererDescription description
            {
                .VertexShader = ludus::shaders::renderer_terrain_static::Vertex(),
                .FragmentShader = ludus::shaders::renderer_terrain_static::Fragment(),
                .Target = rhi::RasterTarget::Rgba8Unorm,
                .DepthCompare = rhi::RasterDepthCompare::Greater,
            };
            gLastStatus = gRenderer.TryCreate(gDevice, description);
            if (IsAccepted(status) == false || IsAccepted(motionStatus) == false ||
                gLastStatus != TerrainRenderStatus::Success)
            {
                Stop(Failure::Renderer);
                return;
            }
        }
        gStage = Stage::CreateViews;
    }
    if (gStage == Stage::CreateViews)
    {
        for (usize index = 0; index < gMaterialCount; ++index)
        {
            if (IsReady(gTextures[gCase][index].Texture, Failure::Texture) == false)
            {
                return;
            }
        }
        for (usize index = 0; index < gMaterialCount; ++index)
        {
            MaterialTexture& texture = gTextures[gCase][index];
            if (IsAccepted(rhi::CreateTextureView(gDevice, texture.Texture, texture.View)) == false)
            {
                Stop(Failure::Texture);
                return;
            }
            gMaterials[index] =
            {
                .MaterialId = GetMaterialId(index),
                .Albedo = texture.View,
                .RepeatMetres = IsMotionCase() == true ? 1.0F : gScene.RepeatMetres,
            };
        }
        gStage = Stage::LoadRevision;
    }
    if (gStage == Stage::LoadRevision)
    {
        if (IsMotionCase() == true)
        {
            if (gMotionStepIndex == 0 || gMotionStepIndex == gMotionSteps.GetSize() / 2)
            {
                if (PrepareMotionPages(gMotionStepIndex == 0) == false)
                {
                    Stop(Failure::Load);
                    return;
                }
                const TerrainRevisionInput input
                {
                    .ManifestBytes = gMotionFixture.Cooked.Revision.GetManifestBytes(),
                    .PagePackBytes = {},
                    .Anchor = gMotionAnchor,
                    .Mesh = gMotionFixture.Mesh,
                    .Materials = {gMaterials.GetData(), gMaterialCount},
                    .Palettes = gMotionFixture.Palettes.AsView(),
                    .SampleWeights = gMotionFixture.Weights.AsView(),
                    .StreamedPages = GetMotionStream().GetPreparedVisual(),
                };
                gLastStatus = gRenderer.TryLoadRevision(gDevice, input);
                if (gLastStatus != TerrainRenderStatus::Success)
                {
                    Stop(Failure::Load);
                    return;
                }
            }
            const MotionTransformMode mode = gCase == MOTION_FAR_CASE ? MotionTransformMode::MeshGridAnchorFloat64
                                                                      : MotionTransformMode::OrdinaryFloat32;
            TerrainView view;
            gLastStatus = TryBuildMotionTerrainView(gMotionFixture,
                                                    gMotionAnchor,
                                                    mode,
                                                    MOTION_GRID_ANCHOR_SPACING_METRES,
                                                    gMotionSteps[gMotionStepIndex].Camera,
                                                    view);
            if (gLastStatus != TerrainRenderStatus::Success)
            {
                Stop(Failure::View);
                return;
            }
            gLastStatus = gRenderer.TrySetView(gDevice, view);
            if (gLastStatus != TerrainRenderStatus::Success)
            {
                Stop(Failure::View);
                return;
            }
            gPolls = 0;
            gStage = Stage::Publish;
        }
        else
        {
            // The material views may still be Pending: Poll waits for them before building binding sets.
            const TerrainRevisionInput input
            {
                .ManifestBytes = gScene.Fixture.Revision.GetManifestBytes(),
                .PagePackBytes = gScene.Fixture.Revision.GetPagePackBytes(),
                .Anchor = gScene.Anchor,
                .Mesh = gScene.Mesh,
                .Materials = {gMaterials.GetData(), gMaterialCount},
                .Palettes = gScene.Palettes.AsView(),
                .SampleWeights = gScene.Weights.AsView(),
                .ShouldSelectDetail = gCase == STITCH_CASE,
                .Holes = gScene.Holes.AsView(),
            };
            if (gCase == BLEND_CASE)
            {
                // Move a blue contribution to the unused last channel without changing the weight sum.
                ludus::content::terrain::TerrainMaterialWeights& last = gScene.Weights.GetLast();
                const ludus::content::terrain::TerrainMaterialWeights original = last;
                last.Channels.GetLast() = last.Channels[1];
                last.Channels[1] = 0;
                gLastStatus = gRenderer.TryLoadRevision(gDevice, input);
                last = original;
                if (gLastStatus != TerrainRenderStatus::PaletteMismatch)
                {
                    Stop(Failure::Load);
                    return;
                }
            }
            if (gCase != STITCH_CASE || (gStitchFrame < STITCH_FRAMES && gStitchFrame % STITCH_ANGLES == 0))
            {
                gLastStatus = gRenderer.TryLoadRevision(gDevice, input);
                if (gLastStatus != TerrainRenderStatus::Success)
                {
                    Stop(Failure::Load);
                    return;
                }
            }
            gLastStatus = gRenderer.TrySetView(gDevice,
                                               {
                                                   .AnchorToClip = gScene.AnchorToClip,
                                                   .SunDirectionWorld = {0, 1, 0},
                                                   .SunColor = {0, 0, 0},
                                                   .AmbientColor = {1, 1, 1},
                                                   .Lod = { .HeightPixels = SCENE_HEIGHT },
                                               });
            if (gLastStatus != TerrainRenderStatus::Success)
            {
                Stop(Failure::View);
                return;
            }
            gPolls = 0;
            gStage = Stage::Publish;
        }
    }
    if (gStage == Stage::Publish)
    {
        ++gPolls;
        gLastStatus = gRenderer.Poll(gDevice);
        if (gLastStatus == TerrainRenderStatus::NotReady)
        {
            return;
        }
        if (gLastStatus != TerrainRenderStatus::Success)
        {
            Stop(Failure::Poll);
            return;
        }
        if (gPendingGeneration != 0)
        {
            streaming::TerrainStream& stream = GetMotionStream();
            if (stream.TryCommit(gPendingGeneration) != streaming::TerrainStreamStatus::Success)
            {
                Stop(Failure::Poll);
                return;
            }
            gPendingGeneration = 0;
            const streaming::TerrainStreamTrace trace = stream.GetTrace();
            LUDUS_LOG_INFO(LOG_TERRAIN_STATIC,
                           "Stream case {} step {} ranges {} bytes {} hits {} decode ns {} collision ns {} ready ns {}",
                           gCase,
                           gMotionStepIndex,
                           trace.Reads,
                           trace.Bytes,
                           trace.Hits,
                           trace.DecodeNanoseconds,
                           trace.CollisionNanoseconds,
                           time::NowTicks() - gLoadStart);
        }
        if (gCase == STITCH_CASE &&
            ((gStitchFrame < STITCH_FRAMES && gRenderer.GetStatistics().Triangles != STITCH_TRIANGLES) ||
             (gStitchFrame == STITCH_FRAMES && gRenderer.GetStatistics().Patches != 2)))
        {
            Stop(Failure::Poll);
            return;
        }
        gStage = Stage::Draw;
    }
    if (gStage == Stage::Draw)
    {
        const bool isMotion = IsMotionCase();
        const rhi::TextureHandle attachment = isMotion == true ? gMotionAttachment : gAttachment;
        const uint32 width = isMotion == true ? MOTION_VIEW_WIDTH : SCENE_WIDTH;
        const uint32 height = isMotion == true ? MOTION_VIEW_HEIGHT : SCENE_HEIGHT;
        const usize rowBytes = isMotion == true ? MOTION_IMAGE_ROW_BYTES : SCENE_ROW_BYTES;
        if (gOrdinary.IsEmpty() == false &&
            (IsReady(gReplay.Vertices, Failure::Record) == false || IsReady(gReplay.Indices, Failure::Record) == false))
        {
            return;
        }
        if (IsReady(attachment, Failure::Frame) == false)
        {
            return;
        }
        if (rhi::SetFrameTarget(gDevice, gSurface, {width, height, 0, 0, 0, 1}) != rhi::DeviceStatus::Ready)
        {
            Stop(Failure::Frame);
            return;
        }
        const rhi::DeviceStatus begin = rhi::BeginFrame(gDevice, gSurface);
        if (begin == rhi::DeviceStatus::Skipped)
        {
            return;
        }
        rhi::RasterPassDescription pass;
        pass.Color = attachment;
        pass.ColorLoad = rhi::RasterLoad::Clear;
        pass.ClearDepth = 0;
        if (begin != rhi::DeviceStatus::Ready || rhi::BeginRasterPass(gDevice, pass) != rhi::RasterStatus::Ready)
        {
            Stop(Failure::Frame);
            return;
        }
        gLastStatus = gOrdinary.IsEmpty() == true ? gRenderer.Record(gDevice) : gReplay.Record(gDevice, gRenderer);
        if (rhi::EndFrame(gDevice) != rhi::DeviceStatus::Ready || gLastStatus != TerrainRenderStatus::Success)
        {
            Stop(Failure::Record);
            return;
        }
        if (rhi::RequestTextureReadback(gDevice, attachment, {0, 0, 0, width, height}, rowBytes, gReadback) !=
            rhi::RasterStatus::Pending)
        {
            Stop(Failure::Readback);
            return;
        }
        gStage = Stage::Read;
    }
    if (gStage == Stage::Read)
    {
        if (IsReady(gReadback, Failure::Readback) == false)
        {
            return;
        }
        const bool isMotion = IsMotionCase();
        const usize imageBytes = isMotion == true ? MOTION_IMAGE_BYTES : SCENE_IMAGE_BYTES;
        Array<uint8> pixels;
        if (pixels.TryResize(imageBytes, 0) == false ||
            rhi::CopyReadback(gDevice, gReadback, pixels.GetData(), pixels.GetSize()) != rhi::RasterStatus::Ready ||
            rhi::Release(gDevice, gReadback) != rhi::RasterStatus::Ready)
        {
            Stop(Failure::Readback);
            return;
        }
        if (isMotion == true)
        {
            gMotionMeasurements[gMotionStepIndex] = MeasureMotionFrame(pixels.AsView(), false);
            ++gMotionStepIndex;
            if (gMotionStepIndex < gMotionSteps.GetSize())
            {
                gStage = Stage::LoadRevision;
                return;
            }
            gMotionSummary = SummarizeMotionPass(gMotionSteps.AsView(), gMotionMeasurements.AsView(), false);
            const int32 maxStepMilli =
                static_cast<int32>(gMotionSummary.MaxStepErrorRasterPixels * METRIC_MILLI_SCALE + 0.5);
            const int32 maxContMilli =
                static_cast<int32>(gMotionSummary.MaxStepErrorContinuousPixels * METRIC_MILLI_SCALE + 0.5);
            ReportMotion(static_cast<int32>(gCase),
                         static_cast<int32>(gMotionSummary.Frames),
                         static_cast<int32>(gMotionSummary.BoundaryCrossings),
                         static_cast<int32>(gMotionSummary.HeldIntervals),
                         maxStepMilli,
                         maxContMilli,
                         static_cast<int32>(gMotionSummary.TotalSharedEdgeGapPixels),
                         static_cast<int32>(gMotionSummary.MinimumCheckedRows));
            LUDUS_LOG_INFO(LOG_TERRAIN_STATIC,
                           "Terrain motion case {}; frames {}; crossings {}; held {}; maxPosMilliPx {}; "
                           "maxStepMilliPx {}; maxContMilliPx {}; gaps {}; missing {}; minRows {}",
                           gCase,
                           gMotionSummary.Frames,
                           gMotionSummary.BoundaryCrossings,
                           gMotionSummary.HeldIntervals,
                           static_cast<int32>(gMotionSummary.MaxPositionErrorRasterPixels * METRIC_MILLI_SCALE + 0.5),
                           maxStepMilli,
                           maxContMilli,
                           gMotionSummary.TotalSharedEdgeGapPixels,
                           gMotionSummary.TotalInteriorMissingPixels,
                           gMotionSummary.MinimumCheckedRows);
            constexpr uint32 EXPECTED_ROWS = MOTION_EDGE_BAND_BOTTOM - MOTION_EDGE_BAND_TOP;
            if (gMotionSummary.BoundaryCrossings != 2 || gMotionSummary.HeldIntervals != 0 ||
                gMotionSummary.TotalSharedEdgeGapPixels != 0 || gMotionSummary.TotalInteriorMissingPixels != 0 ||
                gMotionSummary.MinimumCheckedRows != EXPECTED_ROWS ||
                gMotionSummary.MaxPositionErrorRasterPixels > MOTION_GPU_STEP_TOLERANCE_PIXELS ||
                gMotionSummary.MaxStepErrorRasterPixels > MOTION_GPU_STEP_TOLERANCE_PIXELS ||
                gMotionSummary.MaxStepErrorContinuousPixels > MOTION_GPU_CONTINUOUS_STEP_TOLERANCE_PIXELS)
            {
                Stop(Failure::Image);
                return;
            }
        }
        else
        {
            gComparison = gCase == STITCH_CASE ? CompareStitchImage(pixels.AsView(), gStitchFrame == STITCH_FRAMES)
                          : gCase == 0         ? CompareLagazuoiImage(pixels.AsView(), gClasses.AsView())
                                               : CompareBlendImage(pixels.AsView());
            ReportCase(static_cast<int32>(gCase),
                       static_cast<int32>(gComparison.Compared),
                       static_cast<int32>(gComparison.Terrain),
                       static_cast<int32>(gComparison.Sky),
                       static_cast<int32>(gComparison.Mismatches),
                       static_cast<int32>(gPolls));
            for (usize index = 0; index < gComparison.Mismatches && index < SCENE_REPORTED_MISMATCHES; ++index)
            {
                const StaticArray<uint32, SCENE_MISMATCH_FIELDS>& entry = gComparison.Reported[index];
                ReportMismatch(static_cast<int32>(index),
                               static_cast<int32>(entry[0]),
                               static_cast<int32>(entry[1]),
                               static_cast<int32>(entry[2]),
                               static_cast<int32>(entry[3]),
                               static_cast<int32>(entry[4]));
            }
            if (gComparison.Mismatches != 0)
            {
                Stop(Failure::Image);
                return;
            }
        }
        if (gCase == STITCH_CASE)
        {
            if (gOrdinary.IsEmpty() == true)
            {
                if (gReplay.TryPrepare(gDevice, gRenderer, gScene) == false)
                {
                    Stop(Failure::Record);
                    return;
                }
                gOrdinary = Move(pixels);
                gStage = Stage::Draw;
                return;
            }
            for (usize i = 0; i < pixels.GetSize(); ++i)
            {
                if (pixels[i] != gOrdinary[i])
                {
                    Stop(Failure::Image);
                    return;
                }
            }
            gReplay.Destroy(gDevice);
            gOrdinary.Clear();
            ++gStitchFrame;
            if (gStitchFrame < STITCH_VIEWS)
            {
                if (TryBuildStitchScene(gStitchFrame, gScene) == false)
                {
                    Stop(Failure::Scene);
                    return;
                }
                gStage = Stage::LoadRevision;
                return;
            }
        }
        ++gCase;
        if (gCase == CASE_COUNT)
        {
#if !defined(LUDUS_PLATFORM_WEB)
            if (ludus::gameplay::foliage::sample::TryPlayBorder(gDevice, gSurface) == false)
            {
                Stop(Failure::Foliage);
                return;
            }
#endif
            Stop(Failure::None);
            return;
        }
        gStage = Stage::BuildScene;
    }
}

void Tick() noexcept
{
    if (isDone == true)
    {
        return;
    }
    rhi::DeviceInfo info;
    const rhi::DeviceStatus device = rhi::GetDeviceInfo(gDevice, info);
    if (device == rhi::DeviceStatus::Pending)
    {
        return;
    }
    if (device != rhi::DeviceStatus::Ready)
    {
        Stop(Failure::Device);
        return;
    }
    Advance();
    if (isDone == false)
    {
        ReportState(0,
                    static_cast<int32>(gStage),
                    static_cast<int32>(gCase),
                    0,
                    static_cast<int32>(gLastStatus),
                    static_cast<int32>(info.Startup.SelectedBackend));
    }
}
} // namespace

int main()
{
    static_cast<void>(ludus::foundation::logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    rhi::WindowInfo window;
    window.Width = SCENE_WIDTH;
    window.Height = SCENE_HEIGHT;
#if defined(LUDUS_PLATFORM_WEB)
    ludus::platform::WindowManager manager;
    ludus::platform::WindowBase::CreateInfo settings;
    settings.Width = SCENE_WIDTH;
    settings.Height = SCENE_HEIGHT;
    settings.CanvasSelector = "#canvas";
    settings.CaptureBrowserInput = false;
    if (manager.Initialize({}) == false || manager.CreateWindow(settings, gWindow) == false)
    {
        return 1;
    }
    window = gWindow->GetNativeWindowInfo();
#endif
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const int32 selection = ReadSelection();
    description.Selection = selection == 1   ? rhi::BackendSelection::WebGPU
                            : selection == 2 ? rhi::BackendSelection::WebGL2
                                             : rhi::BackendSelection::Auto;
    const rhi::DeviceStatus created = rhi::CreateDevice({}, window, description, gDevice, gSurface);
    if (created != rhi::DeviceStatus::Ready && created != rhi::DeviceStatus::Pending)
    {
        Stop(Failure::Device);
        return 1;
    }
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_set_main_loop(Tick, 0, 1);
#else
    // A stall deadline: it rearms whenever a stage or case advances, so a slow CPU oracle tick cannot trip it.
    constexpr uint64 NATIVE_STALL_SECONDS = 60;
    uint64 progressed = time::NowTicks();
    Stage stage = gStage;
    usize caseIndex = gCase;
    while (isDone == false && time::NowTicks() - progressed < NATIVE_STALL_SECONDS * time::NANOSECONDS_PER_SECOND)
    {
        Tick();
        if (gStage != stage || gCase != caseIndex)
        {
            stage = gStage;
            caseIndex = gCase;
            progressed = time::NowTicks();
        }
    }
    if (isDone == false)
    {
        Stop(Failure::Poll);
    }
#endif
    return hasFailed == true ? 1 : 0;
}
