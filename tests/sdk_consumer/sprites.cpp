#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/matrix.hpp>

#include <ludus/content/sprite_atlas/sprite_atlas.h>
#include <ludus/content/sprite_atlas/sprite_atlas_writer.h>
#include <ludus/graphics/renderer/overlays.hpp>
#include <ludus/graphics/sprites/sprites.hpp>

// Cook a two-frame sheet with the installed writer, read it back, place a mirrored sprite of its last frame and
// check the draw. A slot past the last frame must leave the list unchanged.
bool ExerciseInstalledSprites() noexcept
{
    namespace atlas = ludus::content::sprite_atlas;
    namespace sprites = ludus::graphics::sprites;
    namespace renderer = ludus::graphics::renderer;
    using ludus::foundation::BorrowedView;
    using ludus::foundation::uint32;
    using ludus::foundation::uint8;
    using ludus::foundation::usize;

    constexpr uint32 CELL_TEXELS = 4;
    constexpr uint32 FRAME_COUNT = 2;
    constexpr uint32 TARGET_PIXELS = 64;
    constexpr uint8 OPAQUE = 255;
    // One opaque texel per frame, so each trimmed frame is one texel.
    uint8 sheet[CELL_TEXELS * FRAME_COUNT * CELL_TEXELS * 4]{};
    for (uint32 channel = 0; channel < 4; ++channel)
    {
        sheet[channel] = OPAQUE;
        sheet[CELL_TEXELS * 4 + channel] = OPAQUE;
    }
    const atlas::SpriteClip clips[]{
        { .Name = "blink", .FrameCount = FRAME_COUNT, .FrameNanoseconds = 1, .IsLooping = true },
    };
    ludus::foundation::Array<uint8> bytes;
    atlas::SpriteCookReport cook;
    atlas::SpriteAtlasDiagnostic diagnostic;
    if (atlas::CookSpriteAtlas(
            {
                .Width = CELL_TEXELS * FRAME_COUNT,
                .Height = CELL_TEXELS,
                .Texels = BorrowedView<const uint8>(sheet),
                .Columns = FRAME_COUNT,
                .Rows = 1,
                .FrameCount = FRAME_COUNT,
            },
            { .PivotX = CELL_TEXELS / 2, .PivotY = CELL_TEXELS / 2, .ShouldTrim = true, .Clips = clips },
            bytes,
            cook,
            diagnostic) != atlas::SpriteAtlasStatus::Ok)
    {
        return false;
    }
    atlas::SpriteAtlasView view;
    if (atlas::ReadSpriteAtlas({bytes.GetData(), bytes.GetSize()}, view, diagnostic) != atlas::SpriteAtlasStatus::Ok ||
        view.GetInfo().FrameCount != FRAME_COUNT)
    {
        return false;
    }
    renderer::OverlayList list;
    sprites::SpriteInstance instance;
    const sprites::WorldSprite sprite{ .HeightWorld = 1, .Frame = FRAME_COUNT - 1, .IsMirrored = true };
    if (list.Initialize() != ludus::graphics::rhi::RasterStatus::Ready ||
        sprites::TryPlaceSprite(ludus::foundation::math::Matrix4::Identity(),
                                sprite,
                                view.GetInfo().CellHeight,
                                TARGET_PIXELS,
                                TARGET_PIXELS,
                                instance) == false)
    {
        return false;
    }
    const sprites::SpriteTarget target{ .Width = TARGET_PIXELS, .Height = TARGET_PIXELS };
    sprites::SpriteReport report;
    if (sprites::AppendSprites(list, view, {&instance, 1}, target, report, diagnostic) !=
            ludus::graphics::rhi::RasterStatus::Ready ||
        report.Quads != 1 || report.Fragments != usize{instance.Scale} * instance.Scale)
    {
        return false;
    }
    instance.Frame = FRAME_COUNT;
    return sprites::AppendSprites(list, view, {&instance, 1}, target, report, diagnostic) ==
               ludus::graphics::rhi::RasterStatus::InvalidDescription &&
           list.VertexCount() == sprites::SPRITE_VERTEX_COUNT;
}
