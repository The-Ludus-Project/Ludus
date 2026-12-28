#include "internal/preview_sprites.h"

#include <ludus/foundation/base/core.h>

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "renderer_overlay.h"
#endif

namespace ludus::editor
{
namespace
{
namespace rhi = graphics::rhi;
namespace rr = graphics::renderer;
using namespace foundation;

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
[[nodiscard]] bool IsAccepted(rhi::RasterStatus status) noexcept
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}
#endif
} // namespace

rhi::RasterStatus PreviewSpriteLayer::Prepare(rhi::DeviceHandle device, const PreviewSprites& sprites) noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mSpritesOrNull == nullptr)
    {
        content::sprite_atlas::SpriteAtlasDiagnostic diagnostic;
        const BorrowedView<const uint8> bytes{reinterpret_cast<const uint8*>(sprites.Atlas.constData()),
                                              static_cast<usize>(sprites.Atlas.size())};
        if (content::sprite_atlas::ReadSpriteAtlas(bytes, mAtlas, diagnostic) !=
                content::sprite_atlas::SpriteAtlasStatus::Ok ||
            mInstances.TryResize(static_cast<usize>(sprites.Sprites.size())) == false)
        {
            return rhi::RasterStatus::InvalidDescription;
        }
        rhi::RasterStatus status = mList.Initialize();
        if (status != rhi::RasterStatus::Ready)
        {
            return status;
        }
        status =
            mRenderer.Initialize(device, shaders::renderer_overlay::Vertex(), shaders::renderer_overlay::Fragment());
        if (IsAccepted(status) == true)
        {
            status = mPages.Initialize(device, mAtlas);
        }
        if (IsAccepted(status) == false)
        {
            return status;
        }
        mSpritesOrNull = &sprites;
    }
    const rhi::RasterStatus status = mRenderer.Poll();
    return status == rhi::RasterStatus::Ready ? mPages.GetStatus() : status;
#else
    static_cast<void>(device);
    static_cast<void>(sprites);
    return rhi::RasterStatus::Unsupported;
#endif
}

rhi::RasterStatus PreviewSpriteLayer::UpdateView(rr::RasterViewport& inoutViewport,
                                                 rr::Snapshot snapshot,
                                                 const rr::ViewDescription& view,
                                                 uint32 width,
                                                 uint32 height,
                                                 rr::ViewReport& inoutReport) noexcept
{
    if (mSpritesOrNull == nullptr)
    {
        return rhi::RasterStatus::InvalidState;
    }
    usize count = 0;
    for (const graphics::sprites::WorldSprite& sprite : mSpritesOrNull->Sprites)
    {
        // A sprite the view cannot place is behind the eye; it has no pixels.
        if (graphics::sprites::TryPlaceSprite(view.WorldToClip,
                                              sprite,
                                              mAtlas.GetInfo().CellHeight,
                                              width,
                                              height,
                                              mInstances[count]) == true)
        {
            ++count;
        }
    }
    mList.Clear();
    graphics::sprites::SpriteReport report;
    content::sprite_atlas::SpriteAtlasDiagnostic diagnostic;
    rhi::RasterStatus status = graphics::sprites::AppendSprites(mList,
                                                                mAtlas,
                                                                {mInstances.GetData(), count},
                                                                { .Width = width, .Height = height },
                                                                report,
                                                                diagnostic);
    if (status != rhi::RasterStatus::Ready)
    {
        return status;
    }
    if (mList.VertexCount() == 0)
    {
        // Every sprite is outside the view; an empty list has no version to prepare.
        rr::PreparedOverlay none;
        return inoutViewport.UpdateWithOverlay(snapshot, view, nullptr, none, inoutReport);
    }
    rr::PreparedOverlay overlay;
    status = mRenderer.PreparePages(mList, mPages.GetPages(), overlay);
    if (status != rhi::RasterStatus::Ready && status != rhi::RasterStatus::Pending)
    {
        return status;
    }
    status = inoutViewport.UpdateWithOverlay(snapshot, view, &mRenderer, overlay, inoutReport);
    if (status != rhi::RasterStatus::Ready && status != rhi::RasterStatus::Pending)
    {
        static_cast<void>(mRenderer.Release(overlay));
    }
    return status;
}
} // namespace ludus::editor
