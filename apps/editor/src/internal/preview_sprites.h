#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>

#include <ludus/content/sprite_atlas/sprite_atlas.h>

#include <ludus/graphics/rhi/raster.h>

#include <ludus/graphics/renderer/overlays.hpp>
#include <ludus/graphics/renderer/viewport.hpp>
#include <ludus/graphics/sprites/sprite_atlas_textures.hpp>
#include <ludus/graphics/sprites/sprites.hpp>

#include "internal/render_scene.h"

namespace ludus::editor
{
/// Draws a scene's sprites over the raster viewport, as the scene's own game draws them.
///
/// Owner-thread part of one GPU generation. Declare it before the generation's viewport, which releases its overlay
/// version through this layer. See docs/architecture/renderer-systems.md#atlas-backed-sprites.
class PreviewSpriteLayer final
{
public:
    PreviewSpriteLayer() noexcept = default;
    PreviewSpriteLayer(const PreviewSpriteLayer&) = delete;
    PreviewSpriteLayer& operator=(const PreviewSpriteLayer&) = delete;

    /// Start or continue uploading the sprite program and atlas.
    /// @param device Device that outlives this layer.
    /// @param sprites Checked sprites with an atlas; borrowed, unchanged, for the life of this layer.
    /// @return Ready once UpdateView may run, Pending while uploading, or the failure.
    [[nodiscard]] graphics::rhi::RasterStatus Prepare(graphics::rhi::DeviceHandle device,
                                                      const PreviewSprites& sprites) noexcept;
    /// Replace the viewport's scene view together with its sprites, placed on whole pixels of the target.
    /// @param inoutViewport Viewport of the same device, with a linear RGBA8 scene target.
    /// @param snapshot Scene without the objects drawn as sprites.
    /// @param view Camera of the scene and sprites.
    /// @param width Viewport width in pixels.
    /// @param height Viewport height in pixels.
    /// @param inoutReport Replaced when the view is accepted.
    /// @return RasterViewport::UpdateWithOverlay's status. Failure keeps the last drawable view.
    /// @pre Prepare returned Ready.
    [[nodiscard]] graphics::rhi::RasterStatus UpdateView(graphics::renderer::RasterViewport& inoutViewport,
                                                         graphics::renderer::Snapshot snapshot,
                                                         const graphics::renderer::ViewDescription& view,
                                                         foundation::uint32 width,
                                                         foundation::uint32 height,
                                                         graphics::renderer::ViewReport& inoutReport) noexcept;

private:
    graphics::renderer::OverlayRenderer mRenderer;
    graphics::renderer::OverlayList mList;
    graphics::sprites::SpriteAtlasTextures mPages;
    content::sprite_atlas::SpriteAtlasView mAtlas;
    foundation::Array<graphics::sprites::SpriteInstance> mInstances;
    const PreviewSprites* mSpritesOrNull = nullptr;
};
} // namespace ludus::editor
