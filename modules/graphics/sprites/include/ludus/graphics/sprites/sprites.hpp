#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/sprite_atlas/sprite_atlas.h>
#include <ludus/graphics/renderer/overlays.hpp>
#include <ludus/graphics/rhi/raster.h>

/// @file
/// Atlas-backed sprites as painter-ordered overlay quads (Ludus::GraphicsSprites).
///
/// Sprites reuse the renderer's OverlayList: one bounded vertex arena, one upload and one run per compatible state.
/// This adapter owns pixel snapping, mirroring, trimmed offsets and the layer sort; the overlay renderer owns the GPU
/// work. See docs/architecture/renderer-systems.md, "Atlas-backed sprites".
namespace ludus::graphics::sprites
{
/// Vertices of one sprite: two independent triangles.
inline constexpr foundation::usize SPRITE_VERTEX_COUNT = 6;
/// Most sprites one OverlayList holds.
inline constexpr foundation::usize MAX_SPRITES = renderer::OverlayList::MAX_VERTICES / SPRITE_VERTEX_COUNT;
/// Largest integer magnification of a source texel.
inline constexpr foundation::uint32 MAX_SPRITE_SCALE = 64;

/// A physical pixel corner of the target, from its top-left corner; it may lie outside the target.
struct PixelPoint final
{
    /// Pixel columns to the right.
    foundation::int32 X = 0;
    /// Pixel rows down.
    foundation::int32 Y = 0;
};

/// One sprite to draw. Presentation state only: simulation code never reads it.
struct SpriteInstance final
{
    /// Zero-based atlas slot.
    foundation::uint32 Frame = 0;
    /// Pixel the source cell's pivot lands on, usually from TrySnapToPixel.
    PixelPoint Anchor{};
    /// Physical pixels per source texel, 1..MAX_SPRITE_SCALE. Only whole scales keep texels equal in size.
    foundation::uint32 Scale = 1;
    /// Mirror columns about the pivot; rows and the atlas slot stay the same.
    bool IsMirrored = false;
    /// How the sprite combines with the target.
    renderer::OverlayBlend Blend = renderer::OverlayBlend::Alpha;
    /// Straight linear RGBA tint in [0,1].
    foundation::math::Vector4 Tint{1, 1, 1, 1};
    /// Painter layer; higher layers cover lower ones.
    foundation::int32 Layer = 0;
    /// Painter order within the layer; higher values cover lower ones and equal values keep their input order.
    foundation::int32 Order = 0;
};

/// One sprite placed in the World, before the view that draws it is known.
struct WorldSprite final
{
    /// World position the source cell's pivot is placed at.
    foundation::math::Vector3 PositionWorld;
    /// Height of the source cell in world units along +Y; its projected length selects the integer scale.
    foundation::float32 HeightWorld = 1;
    /// Zero-based atlas slot.
    foundation::uint32 Frame = 0;
    /// Mirror columns about the pivot.
    bool IsMirrored = false;
    /// How the sprite combines with the target.
    renderer::OverlayBlend Blend = renderer::OverlayBlend::Alpha;
    /// Straight linear RGBA tint in [0,1].
    foundation::math::Vector4 Tint{1, 1, 1, 1};
    /// Painter layer; higher layers cover lower ones.
    foundation::int32 Layer = 0;
    /// Painter order within the layer.
    foundation::int32 Order = 0;
};

/// Physical target that sprites are placed in.
struct SpriteTarget final
{
    /// Target width in pixels; nonzero.
    foundation::uint32 Width = 0;
    /// Target height in pixels; nonzero.
    foundation::uint32 Height = 0;
    /// Half-open pixel scissor, used only when HasScissor is true.
    rhi::RasterRectangle Scissor{};
    /// Whether every sprite of the call is clipped to Scissor.
    bool HasScissor = false;
};

/// Counters of one AppendSprites call.
struct SpriteReport final
{
    /// Instances read.
    foundation::usize Sprites = 0;
    /// Quads appended.
    foundation::usize Quads = 0;
    /// Instances without a pixel inside the target and scissor, and empty frames.
    foundation::usize Culled = 0;
    /// Draws opened in the list.
    foundation::usize Runs = 0;
    /// Changes of layer, blend mode or atlas page between consecutive quads of this call.
    foundation::usize BatchBreaks = 0;
    /// Pixels covered by the appended quads inside the target and scissor; overlaps count again.
    foundation::uint64 Fragments = 0;
};

/// @brief Map a World position to the pixel corner a sprite anchors at.
///
/// This is the renderer's final mapping: it rounds the projected position to the nearest pixel corner, so a camera
/// or an actor may keep fractional positions. Halves round towards the right and bottom.
/// @param worldToClip View transform of the frame the sprite is drawn over; +Y is up in clip space.
/// @param positionWorld World position of the sprite's pivot.
/// @param width Target width in physical pixels.
/// @param height Target height in physical pixels.
/// @param outPixel Written only on success.
/// @return false for a zero extent, a position at or behind the eye, or a result outside the 32-bit range.
[[nodiscard]] bool TrySnapToPixel(const foundation::math::Matrix4& worldToClip,
                                  foundation::math::Vector3 positionWorld,
                                  foundation::uint32 width,
                                  foundation::uint32 height,
                                  PixelPoint& outPixel) noexcept;

/// @brief Largest whole scale at which a number of source texels fits a length in pixels, at least one.
/// @param lengthPixels Finite length available to the texels.
/// @param texels Nonzero source texels.
[[nodiscard]] foundation::uint32 ComputeIntegerScale(foundation::float32 lengthPixels,
                                                     foundation::uint32 texels) noexcept;

/// @brief Place a World sprite on whole pixels at the largest whole scale that fits its projected height.
///
/// Every presenter of one World calls this with its own view and extent, so two views with the same transform and
/// extent produce the same pixels.
/// @param worldToClip View transform of the frame the sprite is drawn over.
/// @param sprite Finite position and positive finite HeightWorld; the other members are copied.
/// @param cellHeight Nonzero height of the atlas's source cells in texels.
/// @param width Target width in physical pixels.
/// @param height Target height in physical pixels.
/// @param outInstance Written only on success.
/// @return false when TrySnapToPixel rejects the position or the height is not positive and finite; skip the sprite.
[[nodiscard]] bool TryPlaceSprite(const foundation::math::Matrix4& worldToClip,
                                  const WorldSprite& sprite,
                                  foundation::uint32 cellHeight,
                                  foundation::uint32 width,
                                  foundation::uint32 height,
                                  SpriteInstance& outInstance) noexcept;

/// @brief Append sprites to an overlay list in layer, then order, then input order.
///
/// Each quad covers exactly its frame's rectangle, offset inside the source cell by whole texels, so a trimmed and an
/// untrimmed cook of one sheet cover the same pixels. Adjacent quads share a draw only while layer, blend mode, atlas
/// page and scissor agree. The call validates everything before it appends, so a failure leaves the list unchanged.
/// @param inoutList Initialized overlay list; existing geometry is kept and stays underneath.
/// @param atlas Valid atlas whose pages will be passed to OverlayRenderer::PreparePages in page order.
/// @param instances At most MAX_SPRITES sprites; copied during the call.
/// @param target Target extent and optional scissor.
/// @param outReport Replaced on Ready.
/// @param outDiagnostic Names a slot outside the atlas when that is why the call failed; otherwise unchanged.
/// @return Ready; NotReady for an uninitialized list; InvalidDescription for an invalid atlas, target, scale, tint or
/// slot; CapacityExceeded when the quads do not fit the list.
[[nodiscard]] rhi::RasterStatus AppendSprites(renderer::OverlayList& inoutList,
                                              const content::sprite_atlas::SpriteAtlasView& atlas,
                                              foundation::BorrowedView<const SpriteInstance> instances,
                                              const SpriteTarget& target,
                                              SpriteReport& outReport,
                                              content::sprite_atlas::SpriteAtlasDiagnostic& outDiagnostic) noexcept;
} // namespace ludus::graphics::sprites
