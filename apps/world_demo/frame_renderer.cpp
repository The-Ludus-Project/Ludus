#include "internal/frame_renderer.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_output.h"
#include "renderer_overlay.h"
#include "renderer_shadow.h"
#if defined(LUDUS_WORLD_LIVE_GRAPH)
#    include <ludus/foundation/memory/allocation_domain.hpp>
#endif
namespace ludus::world_demo
{
namespace
{
namespace rhi = graphics::rhi;
namespace rr = graphics::renderer;
/// Manual exposure of the display transform, the same as the Editor's World viewport.
constexpr float32 DISPLAY_EXPOSURE = 1;
static_assert(MAX_FRAME_ITEMS <= rr::Limits{}.Objects);
bool IsAccepted(rhi::RasterStatus status) noexcept
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}
} // namespace

rhi::RasterStatus FrameRenderer::Prepare(rhi::DeviceHandle device) noexcept
{
    switch (mStage)
    {
        case FrameRendererStage::Idle: {
            const rhi::RasterStatus status =
                mRenderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment());
            if (IsAccepted(status) == false)
            {
                return status;
            }
            mDevice = device;
            mStage = FrameRendererStage::Flat;
            return rhi::RasterStatus::Pending;
        }
        case FrameRendererStage::Flat: {
            rhi::RasterStatus status = mRenderer.Poll();
            if (status != rhi::RasterStatus::Ready)
            {
                return status;
            }
            // Reverse-Z views need the L1 profile; Submit's conventional L0 path cannot draw them.
            status = mRenderer.InitializeViews(shaders::renderer_composite::Vertex(),
                                               shaders::renderer_composite::Fragment());
            if (IsAccepted(status) == false)
            {
                return status;
            }
            mStage = FrameRendererStage::Views;
            return rhi::RasterStatus::Pending;
        }
        case FrameRendererStage::Views: {
            rhi::RasterStatus status = mRenderer.PollViews();
            if (status != rhi::RasterStatus::Ready)
            {
                return status;
            }
            // RasterViewport tone-maps and encodes through the lighting output profile.
            status = mRenderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                                  shaders::renderer_output::Fragment(),
                                                  shaders::renderer_shadow::Fragment());
            if (IsAccepted(status) == false)
            {
                return status;
            }
            mStage = FrameRendererStage::Lighting;
            return rhi::RasterStatus::Pending;
        }
        case FrameRendererStage::Lighting: {
            rhi::RasterStatus status = mRenderer.PollLighting();
            if (status != rhi::RasterStatus::Ready)
            {
                return status;
            }
            mQuadUploadStart = foundation::time::Now();
            status = mRenderer.CreateMesh(GetUnitQuadMesh(), mQuad);
            if (IsAccepted(status) == false)
            {
                return status;
            }
            mStage = FrameRendererStage::Mesh;
            return rhi::RasterStatus::Pending;
        }
        case FrameRendererStage::Mesh: {
            const rhi::RasterStatus status = mRenderer.GetStatus(mQuad);
            if (status != rhi::RasterStatus::Ready)
            {
                return status;
            }
            (void)foundation::time::TryElapsed(mQuadUploadStart, foundation::time::Now(), mQuadReadyDuration);
            if (mSpriteAtlas.IsValid() == false)
            {
                mStage = FrameRendererStage::Ready;
                return status;
            }
            const rhi::RasterStatus sprites = startSprites();
            if (IsAccepted(sprites) == false)
            {
                return sprites;
            }
            mStage = FrameRendererStage::Sprites;
            return rhi::RasterStatus::Pending;
        }
        case FrameRendererStage::Sprites: {
            const rhi::RasterStatus status = pollSprites();
            if (status == rhi::RasterStatus::Ready)
            {
                mStage = FrameRendererStage::Ready;
            }
            return status;
        }
        case FrameRendererStage::Ready:
            return rhi::RasterStatus::Ready;
    }
    return rhi::RasterStatus::InvalidState;
}

bool FrameRenderer::SetSpriteAtlas(const content::sprite_atlas::SpriteAtlasView& atlas) noexcept
{
    if (mStage != FrameRendererStage::Idle || atlas.IsValid() == false)
    {
        return false;
    }
    mSpriteAtlas = atlas;
    return true;
}

rhi::RasterStatus FrameRenderer::startSprites() noexcept
{
    rhi::RasterStatus status = mSpriteList.Initialize();
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
    status = mOverlays.Initialize(mDevice, shaders::renderer_overlay::Vertex(), shaders::renderer_overlay::Fragment());
    return IsAccepted(status) == true ? mSpritePages.Initialize(mDevice, mSpriteAtlas) : status;
}

rhi::RasterStatus FrameRenderer::pollSprites() noexcept
{
    const rhi::RasterStatus status = mOverlays.Poll();
    return status == rhi::RasterStatus::Ready ? mSpritePages.GetStatus() : status;
}

rhi::RasterStatus FrameRenderer::prepareSprites(const rr::ViewDescription& view,
                                                foundation::BorrowedView<const graphics::sprites::WorldSprite> sprites,
                                                uint32 width,
                                                uint32 height,
                                                graphics::sprites::SpriteReport& outReport,
                                                rr::PreparedOverlay& outOverlay) noexcept
{
    if (sprites.IsValid() == false || sprites.GetSize() > MAX_WORLD_ENTITIES)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    usize count = 0;
    for (const graphics::sprites::WorldSprite& sprite : sprites)
    {
        // A sprite the view cannot place is behind the eye; it has no pixels.
        if (graphics::sprites::TryPlaceSprite(view.WorldToClip,
                                              sprite,
                                              mSpriteAtlas.GetInfo().CellHeight,
                                              width,
                                              height,
                                              mSpriteInstances[count]) == true)
        {
            ++count;
        }
    }
    mSpriteList.Clear();
    content::sprite_atlas::SpriteAtlasDiagnostic diagnostic;
    const rhi::RasterStatus status = graphics::sprites::AppendSprites(mSpriteList,
                                                                      mSpriteAtlas,
                                                                      {mSpriteInstances.GetData(), count},
                                                                      { .Width = width, .Height = height },
                                                                      outReport,
                                                                      diagnostic);
    return status == rhi::RasterStatus::Ready ? mOverlays.PreparePages(mSpriteList, mSpritePages.GetPages(), outOverlay)
                                              : status;
}

#if defined(LUDUS_WORLD_LIVE_GRAPH)
bool FrameRenderer::EnableLiveGraph(foundation::BorrowedView<const char> directory) noexcept
{
    if (mStage != FrameRendererStage::Ready ||
        foundation::TryCreateOwned(foundation::GetSystemAllocationDomain(), mLiveGraph) !=
            foundation::OwnershipStatus::Ok)
    {
        return false;
    }
    if (mLiveGraph->Initialize(mDevice, directory) != rhi::RasterStatus::Ready)
    {
        mLiveGraph.Reset();
        return false;
    }
    return true;
}
#endif

rhi::RasterStatus FrameRenderer::prepareViewport(uint32 width, uint32 height) noexcept
{
    if (mViewportWidth == width && mViewportHeight == height)
    {
        return rhi::RasterStatus::Ready;
    }
    // Accepted GPU work retires through the RHI; the old targets cannot match the new surface.
    mViewport.Reset();
    mViewportWidth = 0;
    mViewportHeight = 0;
    // Flat colours need no HDR target, and Linear8 is what the Editor uses for unlit scenes.
    const rhi::RasterStatus status =
        mViewport.Initialize(mRenderer, mDevice, width, height, DISPLAY_EXPOSURE, rr::ViewportColorMode::Linear8, true);
    if (IsAccepted(status) == false)
    {
        return status;
    }
    mViewportWidth = width;
    mViewportHeight = height;
    return rhi::RasterStatus::Ready;
}

rhi::RasterStatus FrameRenderer::Update(const RenderFrame& frame,
                                        uint32 width,
                                        uint32 height,
                                        rr::ViewReport* outReportOrNull,
                                        foundation::BorrowedView<const Draw> overlays,
                                        foundation::BorrowedView<const graphics::sprites::WorldSprite> sprites) noexcept
{
    if (mStage != FrameRendererStage::Ready || width == 0 || height == 0)
    {
        return rhi::RasterStatus::NotReady;
    }
    rr::ViewDescription view;
    rhi::RasterStatus status = TryBuildFrameView(frame, width, height, view);
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
    view.OverlayToClip = view.WorldToClip;
    bool hasSprites = mSpriteAtlas.IsValid() == true && sprites.IsEmpty() == false;
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    // The graph draws the flat scene, so actors stay in it.
    hasSprites = hasSprites == true && mLiveGraph.Get() == nullptr;
#endif
    usize count = 0;
    status = TryBuildFrameItems(frame,
                                mQuad,
                                mItems,
                                count,
                                overlays,
                                hasSprites == true ? ActorItems::Omitted : ActorItems::Quads);
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    // The development template covers opaque draws. Keep the ordinary viewport for straight-alpha overlays.
    mShouldPresentGraph = mLiveGraph.Get() != nullptr && overlays.IsEmpty() == true &&
                          mLiveGraph->Update(view, {mItems.GetData(), count}) == true;
    if (mShouldPresentGraph == true)
    {
        return rhi::RasterStatus::Ready;
    }
#endif
    status = prepareViewport(width, height);
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
    if (hasSprites == true && mViewport.HasPendingView() == true)
    {
        // Each view with sprites uploads its own quads. Superseding one before it is Ready could starve every view.
        return rhi::RasterStatus::NotReady;
    }
    status = mHasSnapshot == true ? mRenderer.ReplaceSnapshot(mItems.GetData(), count, mSnapshot)
                                  : mRenderer.CreateSnapshot(mItems.GetData(), count, mSnapshot);
    if (status == rhi::RasterStatus::CapacityExceeded)
    {
        // Retained views still hold every snapshot slot; the next frame retries.
        return rhi::RasterStatus::NotReady;
    }
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
    mHasSnapshot = true;
    rr::ViewReport report;
    graphics::sprites::SpriteReport spriteReport;
    if (hasSprites == true)
    {
        rr::PreparedOverlay overlay;
        status = prepareSprites(view, sprites, width, height, spriteReport, overlay);
        if (IsAccepted(status) == true)
        {
            status = mViewport.UpdateWithOverlay(mSnapshot, view, &mOverlays, overlay, report);
            if (IsAccepted(status) == false)
            {
                (void)mOverlays.Release(overlay);
            }
        }
    }
    else
    {
        rr::PreparedOverlay none;
        status = mViewport.UpdateWithOverlay(mSnapshot, view, nullptr, none, report);
    }
    if (IsAccepted(status) == true)
    {
        mSpriteReport = spriteReport;
    }
    if (outReportOrNull != nullptr && IsAccepted(status) == true)
    {
        *outReportOrNull = report;
    }
    if (status == rhi::RasterStatus::CapacityExceeded)
    {
        return rhi::RasterStatus::NotReady;
    }
    return IsAccepted(status) == true ? rhi::RasterStatus::Ready : status;
}

rhi::RasterStatus FrameRenderer::Present(rhi::SurfaceHandle surface, rhi::SubmissionToken& outCompletion) noexcept
{
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    if (mShouldPresentGraph == true)
    {
        return mLiveGraph->Present(surface, outCompletion);
    }
#endif
    if (mStage != FrameRendererStage::Ready || mViewportWidth == 0)
    {
        return rhi::RasterStatus::NotReady;
    }
    rhi::SubmissionToken completion;
    const rhi::RasterStatus status = mViewport.Render(surface, completion);
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    if (status == rhi::RasterStatus::Ready && mLiveGraph.Get() != nullptr)
    {
        mLiveGraph->RecordViewportPresentation();
    }
#endif
    if (completion.IsNull() == false)
    {
        outCompletion = completion;
    }
    // A viewport without a drawable view yet reports the pending setup as InvalidHandle.
    return status == rhi::RasterStatus::Pending || status == rhi::RasterStatus::InvalidHandle
               ? rhi::RasterStatus::NotReady
               : status;
}

rhi::RasterStatus FrameRenderer::Acquire(rr::ViewportFrame& outFrame, rr::ViewportImage& outImage) noexcept
{
    return mViewport.Acquire(outFrame, outImage);
}

rhi::RasterStatus FrameRenderer::Release(rr::ViewportFrame& inoutFrame) noexcept
{
    return mViewport.Release(inoutFrame);
}

void FrameRenderer::Reset() noexcept
{
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    mLiveGraph.Reset();
    mShouldPresentGraph = false;
#endif
    // RasterViewport::Reset must precede Renderer::Reset, which releases every renderer handle.
    mViewport.Reset();
    mOverlays.Reset();
    mSpritePages.Reset();
    mSpriteList.Clear();
    mSpriteAtlas = {};
    mSpriteReport = {};
    mRenderer.Reset();
    mQuad = {};
    mSnapshot = {};
    mDevice = {};
    mQuadUploadStart = {};
    mQuadReadyDuration = {};
    mStage = FrameRendererStage::Idle;
    mViewportWidth = 0;
    mViewportHeight = 0;
    mHasSnapshot = false;
}
} // namespace ludus::world_demo
