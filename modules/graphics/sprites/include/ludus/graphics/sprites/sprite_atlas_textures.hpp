#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/sprite_atlas/sprite_atlas.h>
#include <ludus/graphics/renderer/overlays.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/raster.h>

/// @file
/// GPU pages of one cooked sprite atlas (Ludus::GraphicsSprites).
namespace ludus::graphics::sprites
{
static_assert(content::sprite_format::MAX_PAGES <= renderer::OverlayList::MAX_PAGES,
              "a prepared overlay binds every page of an atlas");

/// Owns the sampled textures of one atlas. Single RHI owner thread, between frames; the device outlives this object
/// or Reset runs first. Prepared overlays keep their own views, so an atlas may be replaced while its frames retire.
class SpriteAtlasTextures final
{
public:
    /// Construct without GPU work.
    SpriteAtlasTextures() noexcept = default;
    /// Release the pages; accepted GPU work retires through the RHI.
    ~SpriteAtlasTextures();
    /// Pages have one owner.
    SpriteAtlasTextures(const SpriteAtlasTextures&) = delete;
    /// Pages have one owner.
    SpriteAtlasTextures& operator=(const SpriteAtlasTextures&) = delete;
    /// @brief Upload every page of a validated atlas.
    /// @param device Ready device.
    /// @param atlas Valid atlas; its texels are copied before return.
    /// @return Ready or Pending once this object owns the pages. A failure leaves it empty: InvalidState when it
    /// already owns pages, InvalidDescription for an invalid atlas, otherwise the RHI's status.
    [[nodiscard]] rhi::RasterStatus Initialize(rhi::DeviceHandle device,
                                               const content::sprite_atlas::SpriteAtlasView& atlas) noexcept;
    /// Poll the uploads. Ready once every page is sampleable; NotReady while empty.
    [[nodiscard]] rhi::RasterStatus GetStatus() const noexcept;
    /// Pages for OverlayRenderer::PreparePages in atlas order, valid until Reset or destruction; empty while empty.
    [[nodiscard]] foundation::BorrowedView<const renderer::OverlayPage> GetPages() const noexcept;
    /// Release the pages and return to the empty state.
    void Reset() noexcept;

private:
    rhi::DeviceHandle mDevice;
    foundation::StaticArray<renderer::OverlayPage, content::sprite_format::MAX_PAGES> mPages{};
    foundation::usize mPageCount = 0;
};
} // namespace ludus::graphics::sprites
