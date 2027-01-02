#include "player_renderer.h"
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/renderer/world_feature.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>

#include "player_raster.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_overlay.h"
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

namespace ludus::first_person
{
using namespace foundation;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace graph = render_graph_packages::player_raster;
using Status = rhi::RasterStatus;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_PLAYER_RENDERER, "FirstPersonPlayerRenderer");

/// Poll a pending operation until it settles or the preparation timeout passes; returns the last status.
template <typename Poll>
Status AwaitStatus(Status status, const Poll& poll) noexcept
{
    constexpr uint64 PREPARE_TIMEOUT = 60 * time::NANOSECONDS_PER_SECOND;
    // On macOS yielding between Metal polls can cost a full scheduler quantum.
    // Request a short sleep on both the ordinary and instrumented player paths.
    constexpr time::Duration POLL_INTERVAL = time::Microseconds(250);
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < PREPARE_TIMEOUT)
    {
        threading::SleepFor(POLL_INTERVAL);
        status = poll();
    }
    return status;
}
template <typename Poll>
bool WaitReady(Status status, const Poll& poll) noexcept
{
    return AwaitStatus(status, poll) == Status::Ready;
}
} // namespace
bool PlayerRenderer::Open(rhi::DeviceHandle device) noexcept
{
    mDevice = device;
    return WaitReady(
               mCompositor.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()),
               [&] { return mCompositor.Poll(); }) == true &&
           WaitReady(mCompositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                                 shaders::renderer_composite::Fragment()),
                     [&] { return mCompositor.PollViews(); }) == true;
}

bool IsPlayerGraphInterface(const rr::RenderGraphPackage& package) noexcept
{
    const BorrowedView<const uint8> identity = package.GetInterfaceIdentity();
    if (package.IsLoaded() == false || identity.GetSize() != graph::INTERFACE_IDENTITY.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < identity.GetSize(); ++i)
    {
        if (identity[i] != graph::INTERFACE_IDENTITY[i])
        {
            return false;
        }
    }
    return true;
}

bool PlayerRenderer::UseCookedGraph(core::UniquePtr<rr::RenderGraphPackage> package) noexcept
{
    if (mWidth != 0 || package.Get() == nullptr || IsPlayerGraphInterface(*package) == false)
    {
        return false;
    }
    mCookedGraphOrNull = Move(package);
    return true;
}

bool PlayerRenderer::HasCookedGraph() const noexcept
{
    return mCookedGraphOrNull.Get() != nullptr;
}

bool PlayerRenderer::Resize(uint32 width, uint32 height) noexcept
{
    if (mWidth == 0)
    {
        const rr::RenderGraphPlan plan =
            mCookedGraphOrNull.Get() != nullptr ? mCookedGraphOrNull->GetPlan() : graph::MakePlan();
        const rr::RenderGraphPrograms programs =
            mCookedGraphOrNull.Get() != nullptr
                ? mCookedGraphOrNull->GetPrograms(shaders::renderer_composite::Vertex(),
                                                  shaders::renderer_composite::Fragment())
                : graph::MakePrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        const Status prepared = AwaitStatus(mGraph.Initialize(mDevice, plan, programs, nullptr, width, height),
                                            [&] { return mGraph.Poll(); });
        if (prepared != Status::Ready && mCookedGraphOrNull.Get() != nullptr)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER_RENDERER,
                            "{}",
                            prepared == Status::Unsupported
                                ? "This device cannot run the World's render graph. Preview the graph in the Editor, "
                                  "repair the pass that it reports, or bind another graph in World > Render Graphs."
                                : "The World's render graph did not become ready. Cook the bound graphs again, and "
                                  "close other GPU apps if it continues.");
        }
        if (prepared != Status::Ready)
        {
            return false;
        }
        // This player has no World Data producer. Its graph reads empty sets instead of failing the first frame.
        if (mGraph.BindEmptyExternalInputs() != Status::Ready)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER_RENDERER,
                            "The World's render graph could not bind its World Data inputs. Close other GPU apps and "
                            "open the World again.");
            return false;
        }
        if (mGraph.GetExternalInputCount() != 0)
        {
            LUDUS_LOG_WARN(LOG_PLAYER_RENDERER,
                           "The World's render graph reads World Data that this player does not publish, so it draws "
                           "with 0 active records.");
        }
        bool hasColorExport = false;
        // Present the first color export that follows the view size, else the first. A fixed export beside it holds
        // a result for a render script. render_graph_strip.presented_export keeps the same image when it cooks.
        for (usize i = 0; i < plan.Resources.GetSize(); ++i)
        {
            const content::render_graph_format::Resource& resource = plan.Resources[i];
            const bool isViewScaled = resource.ViewNumerator != 0;
            if (resource.IsExported == 0 || resource.Kind != content::render_graph_format::Aspect::Color ||
                (hasColorExport == true && isViewScaled == false))
            {
                continue;
            }
            mColorResource = static_cast<uint32>(i);
            mIsSrgbExport = resource.Encoding == content::render_graph_format::ColorEncoding::Rgba8Unorm;
            hasColorExport = true;
            if (isViewScaled == true)
            {
                break;
            }
        }
        if (hasColorExport == false)
        {
            return false;
        }
    }
    else
    {
        const Status resized = mGraph.Resize(width, height);
        if (resized != Status::Ready && resized != Status::Pending)
        {
            return false;
        }
    }
    mWidth = width;
    mHeight = height;
    mShouldPreparePresentation = true;
    return true;
}

bool PlayerRenderer::preparePresentation() noexcept
{
    if (mHasPresentation == true && mCompositor.Release(mPresentation) != Status::Ready)
    {
        return false;
    }
    rr::ViewMapping mapping;
    rhi::TextureHandle output;
    rhi::TextureAspect aspect;
    // The default graph exports sRGB codes from its enabled PBR Neutral ToneMap node. A cooked graph that exports a
    // floating-point color presents display-linear values.
    if (rr::ResolveViewMapping({static_cast<float32>(mWidth), static_cast<float32>(mHeight), rr::ScreenFit::Stretch},
                               {0, 0, mWidth, mHeight},
                               mWidth,
                               mHeight,
                               mapping) != Status::Ready ||
        mGraph.GetExportAllocation(mColorResource, output, aspect) != Status::Ready ||
        WaitReady(mCompositor.PrepareSdrPresentation(output,
                                                     mapping,
                                                     mIsSrgbExport == true ? rr::PresentationTransfer::Srgb
                                                                           : rr::PresentationTransfer::Linear,
                                                     rhi::RasterTarget::Surface,
                                                     mPresentation),
                  [&] { return mCompositor.GetStatus(mPresentation); }) == false)
    {
        return false;
    }
    mHasPresentation = true;
    mShouldPreparePresentation = false;
    return true;
}

Status PlayerRenderer::Update(const PlayerScene& scene,
                              const rr::ViewDescription& view,
                              uint64 geometryRevision,
                              bool hasChangedLights,
                              bool hasChangedInstances) noexcept
{
    if (hasChangedLights == true)
    {
        ++mLightRevision;
    }
    if (hasChangedInstances == true)
    {
        ++mInstanceRevision;
    }
    // Fluid surfaces change geometry. Sequences and pickups change instance transforms or exclusions.
    const rr::RenderGraphSceneRevisions revisions
    {
        .Geometry = geometryRevision,
        .Instances = mInstanceRevision,
        .Materials = 1,
        .Lights = mLightRevision,
        .Environment = 1,
    };
    rr::RenderGraphReport report;
    const Status updated = AwaitStatus(mGraph.Update(scene.Meshes.AsView(),
                                                     scene.Items.AsView(),
                                                     {&view, 1},
                                                     ++mViewRevision,
                                                     rr::RenderGraphCoveragePolicy::RejectIncomplete,
                                                     report,
                                                     &scene.Inputs,
                                                     0,
                                                     revisions),
                                       [&] { return mGraph.Poll(); });
    if (updated != Status::Ready)
    {
        if (scene.HasProceduralWater == true &&
            mGraph.GetLastRejection() == rr::RenderGraphSceneRejection::ClearGlassProfile)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER_RENDERER,
                            "Procedural Water requires Engine Raster on an HDR-capable Metal or Vulkan device. "
                            "To play without it, turn off Procedural Water on the Fluid Surface.");
        }
        if (mGraph.GetLastRejection() == rr::RenderGraphSceneRejection::TerrainLayers)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER_RENDERER,
                            "The World has layered terrain that the graph's shaders cannot draw. Rebuild the graph in "
                            "the Editor, or turn off Layered materials on the Terrain, then prepare Play again.");
        }
        if (mGraph.GetLastRejection() == rr::RenderGraphSceneRejection::Foliage)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER_RENDERER,
                            "The World has painted foliage that this graph cannot draw. Play with Engine Raster, or "
                            "remove the layers under Paint Foliage in the Editor, then prepare Play again.");
        }
        if (mGraph.GetLastRejection() == rr::RenderGraphSceneRejection::AnalyticSurfaceProvider)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER_RENDERER,
                            "The World has analytic spheres or planes that the graph's closest-hit and visibility "
                            "queries cannot intersect. Add \"Analytic\" to scene_interface.scene_query_providers in "
                            "its shader manifest and build the graph again, or disable those entities.");
        }
        if (mGraph.GetLastRejection() == rr::RenderGraphSceneRejection::FieldProvider)
        {
            LUDUS_LOG_ERROR(LOG_PLAYER_RENDERER,
                            "The World has distance fields that the graph's closest-hit and visibility queries cannot "
                            "march. Add \"Field\" to scene_interface.scene_query_providers in its shader manifest, or "
                            "disable those entities.");
        }
        return updated;
    }
    ++mUpdateCount;
    mUpdateCount += mUpdateCount == 0 ? 1U : 0U;
    // The graph publishes replacement attachments only with a drawable scene at the new size.
    return mShouldPreparePresentation == false || preparePresentation() == true ? Status::Ready : Status::Failed;
}
bool PlayerRenderer::PrepareResponseMarker(bool isLower) noexcept
{
    constexpr usize CORNERS = 4;
    constexpr uint32 LAST_CORNER = CORNERS - 1;
    constexpr usize TRIANGLE_INDICES = 6;
    constexpr StaticArray<math::Vector3, CORNERS> POSITIONS_CLIP{{{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}}};
    constexpr StaticArray<uint32, TRIANGLE_INDICES> INDICES{{0, 1, 2, 0, 2, LAST_CORNER}};
    rr::Mesh mesh;
    if (WaitReady(
            mCompositor.CreateMesh({POSITIONS_CLIP.GetData(), CORNERS, INDICES.GetData(), TRIANGLE_INDICES}, mesh),
            [&] { return mCompositor.GetStatus(mesh); }) == false)
    {
        return false;
    }
    const auto prepare = [&](float32 level, rr::PreparedView& outMarker) {
        const rr::SceneItem item
        {
            .Geometry = mesh,
            .Material = {{level, level, level, 1}},
            .SourceId = 1,
            .Pass = rr::Layer::Overlay,
        };
        rr::Snapshot snapshot;
        rr::ViewReport report;
        return mCompositor.CreateSnapshot(&item, 1, snapshot) == Status::Ready &&
               WaitReady(mCompositor.PrepareView(snapshot, {}, outMarker, report),
                         [&] { return mCompositor.GetStatus(outMarker); }) == true &&
               mCompositor.Release(snapshot) == Status::Ready;
    };
    mIsLower = isLower;
    mHasMarker = prepare(0, mDarkMarker) == true && prepare(1, mLightMarker) == true &&
                 mCompositor.Release(mesh) == Status::Ready;
    return mHasMarker;
}

void PlayerRenderer::LightResponseMarker() noexcept
{
    mIsLit = true;
}

bool PlayerRenderer::prepareFade(float32 opacity, rr::PreparedOverlay& outOverlay) noexcept
{
    if (mHasFade == false)
    {
        if (mFadeList.Initialize() != Status::Ready ||
            WaitReady(
                mFade.Initialize(mDevice, shaders::renderer_overlay::Vertex(), shaders::renderer_overlay::Fragment()),
                [&] { return mFade.Poll(); }) == false)
        {
            mFade.Reset();
            return false;
        }
        mHasFade = true;
    }

    mFadeList.Clear();
    if (mFadeList.Quad({0, 0, static_cast<float32>(mWidth), static_cast<float32>(mHeight)},
                       {},
                       {0, 0, 0, opacity},
                       mWidth,
                       mHeight) != Status::Ready)
    {
        return false;
    }
    const Status prepared = mFade.Prepare(mFadeList, {}, outOverlay);
    if (prepared != Status::Ready && prepared != Status::Pending)
    {
        return false;
    }
    if (WaitReady(prepared, [&] {
            static_cast<void>(rhi::PollLifetime(mDevice));
            return mFade.GetStatus(outOverlay);
        }) == false)
    {
        static_cast<void>(mFade.Release(outOverlay));
        return false;
    }
    return true;
}

Status PlayerRenderer::Present(rhi::SurfaceHandle surface, float32 fadeOpacity) noexcept
{
    // A cooked graph can contain ray passes. Prepare their next dispatch before acquiring
    // the surface so NotReady can be retried without consuming a presentation.
    const Status prepared = mGraph.PrepareEncoding();
    if (prepared != Status::Ready)
    {
        return prepared;
    }
    rr::PreparedOverlay overlay;
    const bool shouldFade = fadeOpacity != 0;
    if (shouldFade == true && prepareFade(fadeOpacity, overlay) == false)
    {
        LUDUS_LOG_ERROR(LOG_PLAYER_RENDERER,
                        "Cannot prepare the screen fade. Check GPU memory or remove the doorway fade and relaunch.");
        return Status::Failed;
    }
    if (shouldFade == false && mHasFade == true)
    {
        mFade.Reset();
        mHasFade = false;
    }
    const rhi::DeviceStatus acquired = rhi::BeginFrame(mDevice, surface);
    if (acquired != rhi::DeviceStatus::Ready)
    {
        if (shouldFade == true)
        {
            static_cast<void>(mFade.Release(overlay));
        }
        return acquired == rhi::DeviceStatus::Skipped ? Status::NotReady : Status::Failed;
    }
    // OverlayRenderer loads read-only surface depth even for an Always command.
    // Keep the normal memoryless depth path for frames without an overlay.
    const rhi::RasterStore depthStore = shouldFade == true ? rhi::RasterStore::Store : rhi::RasterStore::Discard;
    const rhi::RasterPassDescription composite
    {
        .ColorLoad = rhi::RasterLoad::Load,
        .DepthStore = depthStore,
    };
    bool isDrawn = mGraph.Encode(surface) == Status::Ready;
    if (isDrawn == true)
    {
        constexpr char NAME[] = "Play composite";
        rhi::GpuScopeDescription description;
        static_cast<void>(rhi::MakeGpuScope(1, {NAME, sizeof(NAME) - 1}, description));
        const rhi::GpuScope scope(mDevice, description);
        isDrawn = mCompositor.DrawPresentation(mPresentation, composite) == Status::Ready;
    }
    if (isDrawn == true && mHasMarker == true)
    {
        const uint32 y = mIsLower == true ? mHeight - MARKER_INSET_PIXELS - MARKER_SIDE_PIXELS : MARKER_INSET_PIXELS;
        const rhi::RasterPassDescription pass
        {
            .ColorLoad = rhi::RasterLoad::Load,
            .DepthStore = depthStore,
            .Viewport = {MARKER_INSET_PIXELS, y, MARKER_SIDE_PIXELS, MARKER_SIDE_PIXELS},
            .UseViewport = true,
        };
        isDrawn = mCompositor.DrawView(mIsLit == true ? mLightMarker : mDarkMarker, pass) == Status::Ready;
    }
    if (isDrawn == true && shouldFade == true)
    {
        isDrawn = mFade.Draw(overlay, {}) == Status::Ready;
    }
    rhi::SubmissionToken completion;
    const Status ended = rhi::EndFrame(mDevice, completion);
    // EndFrame retains the submitted version until completion, even when graph confirmation fails.
    const bool isReleased = shouldFade == false || mFade.Release(overlay) == Status::Ready;
    const Status confirmed =
        mGraph.HasUnconfirmedEncoding() == true ? mGraph.ConfirmSubmission(completion) : Status::Failed;
    if (ended != Status::Ready || isReleased == false || isDrawn == false ||
        WaitReady(confirmed, [&] {
            static_cast<void>(rhi::PollLifetime(mDevice));
            return rhi::GetStatus(mDevice, completion);
        }) == false)
    {
        return Status::Failed;
    }
    // Only report a published fallback. A rejected replacement does not describe the displayed World.
    const bool isMissingCloud =
        (mGraph.GetReport().UnrenderedWorldFeatures & rr::GetWorldFeatureBit(rr::WorldFeature::CloudLayer)) != 0;
    if (isMissingCloud == true && mHasReportedMissingCloud == false)
    {
        LUDUS_LOG_WARN(LOG_PLAYER_RENDERER,
                       "This graph omits the World cloud layer and its shadows. The climate continues to run. "
                       "Choose Engine Raster and prepare Play again to draw the clouds.");
    }
    mHasReportedMissingCloud = isMissingCloud;
    const bool isMissingFog =
        (mGraph.GetReport().UnrenderedWorldFeatures & rr::GetWorldFeatureBit(rr::WorldFeature::Fog)) != 0;
    if (isMissingFog == true && mHasReportedMissingFog == false)
    {
        LUDUS_LOG_WARN(LOG_PLAYER_RENDERER,
                       "This view omits fog. Choose Engine Raster and a perspective camera "
                       "with a lit Atmosphere, then prepare Play again.");
    }
    mHasReportedMissingFog = isMissingFog;
    return Status::Ready;
}
bool PlayerRenderer::ReadFixturePixel(uint32 x, uint32 y, uint32& outRgb) noexcept
{
    rhi::TextureHandle output;
    rhi::TextureAspect aspect;
    if (mGraph.GetExport(mColorResource, output, aspect) != Status::Ready)
    {
        return false;
    }
    constexpr usize CHANNEL_COUNT = content::scene_format::TEXEL_BYTES;
    StaticArray<uint8, CHANNEL_COUNT> pixel;
    rhi::ReadbackTicket ticket;
    const Status requested = rhi::RequestTextureReadback(mDevice,
                                                         output,
                                                         {
                                                             .X = x,
                                                             .Y = y,
                                                             .Width = 1,
                                                             .Height = 1,
                                                         },
                                                         CHANNEL_COUNT,
                                                         ticket);
    if (requested != Status::Ready && requested != Status::Pending)
    {
        return false;
    }
    const bool isRead = WaitReady(requested,
                                  [&] {
                                      static_cast<void>(rhi::PollLifetime(mDevice));
                                      return rhi::GetStatus(mDevice, ticket);
                                  }) == true &&
                        rhi::CopyReadback(mDevice, ticket, pixel.GetData(), pixel.GetSize()) == Status::Ready;
    static_cast<void>(rhi::Release(mDevice, ticket));
    if (isRead == true)
    {
        constexpr uint32 CHANNEL_BITS = 8;
        outRgb = (static_cast<uint32>(pixel[0]) << (2 * CHANNEL_BITS)) |
                 (static_cast<uint32>(pixel[1]) << CHANNEL_BITS) | static_cast<uint32>(pixel[2]);
    }
    return isRead;
}

Status PlayerRenderer::SetPassInputs(uint32 pass, const rr::RenderGraphPassInputs& inputs) noexcept
{
    return mGraph.SetPassInputs(pass, inputs);
}

uint32 PlayerRenderer::GetUpdateCount() const noexcept
{
    return mUpdateCount;
}

const rr::RenderGraph& PlayerRenderer::GetGraph() const noexcept
{
    return mGraph;
}

rhi::DeviceHandle PlayerRenderer::GetDevice() const noexcept
{
    return mDevice;
}

rr::RenderGraphReport PlayerRenderer::GetReport() const noexcept
{
    return mGraph.GetReport();
}

rr::SkyVisibilityReport PlayerRenderer::GetSkyVisibility() const noexcept
{
    return mGraph.GetSkyVisibilityReport();
}

bool PlayerRenderer::ReadTrialFrame(Array<uint8>& outPixels) noexcept
{
    constexpr uint64 TIMEOUT = 5 * time::NANOSECONDS_PER_SECOND;
    rhi::TextureHandle output;
    rhi::TextureAspect aspect;
    const usize rowBytes = static_cast<usize>(mWidth) * content::scene_format::TEXEL_BYTES;
    if (outPixels.TryResize(rowBytes * mHeight) == false ||
        mGraph.GetExport(mColorResource, output, aspect) != Status::Ready)
    {
        return false;
    }
    rhi::LifetimeCapabilities capabilities;
    constexpr usize STAGING_ROW_ALIGNMENT = 256;
    const usize pitch = (rowBytes + STAGING_ROW_ALIGNMENT - 1) / STAGING_ROW_ALIGNMENT * STAGING_ROW_ALIGNMENT;
    if (rhi::GetLifetimeCapabilities(mDevice, capabilities) != Status::Ready || capabilities.TransferBytes < pitch)
    {
        return false;
    }
    const usize rowsPerSlice = capabilities.TransferBytes / pitch;
    for (usize y = 0; y < mHeight; y += rowsPerSlice)
    {
        const usize rows = mHeight - y < rowsPerSlice ? mHeight - y : rowsPerSlice;
        rhi::ReadbackTicket ticket;
        const rhi::TextureRegion region
        {
            .Y = static_cast<uint32>(y),
            .Width = mWidth,
            .Height = static_cast<uint32>(rows),
        };
        Status status = rhi::RequestTextureReadback(mDevice, output, region, rowBytes, ticket);
        if (status != Status::Ready && status != Status::Pending)
        {
            return false;
        }
        const uint64 start = time::NowTicks();
        while (status == Status::Pending && time::NowTicks() - start < TIMEOUT)
        {
            static_cast<void>(rhi::PollLifetime(mDevice));
            status = rhi::GetStatus(mDevice, ticket);
            threading::YieldThread();
        }
        const bool isRead =
            status == Status::Ready &&
            rhi::CopyReadback(mDevice, ticket, outPixels.GetData() + y * rowBytes, rows * rowBytes) == Status::Ready;
        if (rhi::Release(mDevice, ticket) != Status::Ready || isRead == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace ludus::first_person
