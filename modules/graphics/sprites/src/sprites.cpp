#include <ludus/graphics/sprites/sprites.hpp>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/stable_sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::sprites
{
namespace
{
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::int64;
using foundation::StaticArray;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
namespace math = foundation::math;
namespace atlas_content = content::sprite_atlas;
using Status = rhi::RasterStatus;

constexpr float64 INT32_LIMIT = 2147483647.0;
constexpr usize QUAD_CORNER_COUNT = 4;
/// Corners of the two triangles over top-left, top-right, bottom-right and bottom-left.
constexpr usize QUAD_CORNERS[SPRITE_VERTEX_COUNT]{0, 1, 2, 0, 2, 3}; // ludus-style: magic-number corner index
constexpr float32 SPRITE_DEPTH = 0;

/// Half-open pixel rectangle; 64-bit so an anchor far outside the target cannot overflow.
struct PixelRectangle final
{
    int64 Left = 0;
    int64 Top = 0;
    int64 Right = 0;
    int64 Bottom = 0;

    [[nodiscard]] bool IsEmpty() const noexcept
    {
        return Right <= Left || Bottom <= Top;
    }
};

[[nodiscard]] PixelRectangle Intersect(const PixelRectangle& first, const PixelRectangle& second) noexcept
{
    return
    {
        .Left = math::Max(first.Left, second.Left),
        .Top = math::Max(first.Top, second.Top),
        .Right = math::Min(first.Right, second.Right),
        .Bottom = math::Min(first.Bottom, second.Bottom),
    };
}

[[nodiscard]] PixelRectangle GetVisibleRectangle(const SpriteTarget& target) noexcept
{
    const PixelRectangle whole{ .Right = target.Width, .Bottom = target.Height };
    if (target.HasScissor == false)
    {
        return whole;
    }
    return Intersect(whole,
                     {
                         .Left = target.Scissor.X,
                         .Top = target.Scissor.Y,
                         .Right = int64{target.Scissor.X} + target.Scissor.Width,
                         .Bottom = int64{target.Scissor.Y} + target.Scissor.Height,
                     });
}

[[nodiscard]] bool IsUnitColor(math::Vector4 color) noexcept
{
    return math::IsFinite(color) == true && color.X >= 0 && color.X <= 1 && color.Y >= 0 && color.Y <= 1 &&
           color.Z >= 0 && color.Z <= 1 && color.W >= 0 && color.W <= 1;
}

/// Pixels of a frame's rectangle. Its offset is mirrored with the cell, so both facings keep the pivot in place.
[[nodiscard]] PixelRectangle PlaceFrame(const SpriteInstance& sprite,
                                        const atlas_content::SpriteFrame& frame,
                                        const atlas_content::SpriteAtlasInfo& info) noexcept
{
    const int64 pivotX = sprite.IsMirrored == true ? int64{info.CellWidth} - info.PivotX : int64{info.PivotX};
    const int64 offsetX =
        sprite.IsMirrored == true ? int64{info.CellWidth} - frame.OffsetX - frame.Width : int64{frame.OffsetX};
    const int64 scale = sprite.Scale;
    const int64 left = sprite.Anchor.X + (offsetX - pivotX) * scale;
    const int64 top = sprite.Anchor.Y + (int64{frame.OffsetY} - info.PivotY) * scale;
    return
    {
        .Left = left,
        .Top = top,
        .Right = left + int64{frame.Width} * scale,
        .Bottom = top + int64{frame.Height} * scale,
    };
}

[[nodiscard]] renderer::OverlayStyle
MakeStyle(const SpriteInstance& sprite, uint32 page, const SpriteTarget& target) noexcept
{
    return
    {
        .Scissor = target.HasScissor == true ? target.Scissor : rhi::RasterRectangle{},
        .Clip = target.HasScissor,
        .Blend = sprite.Blend,
        .Page = static_cast<uint8>(page),
        .Layer = sprite.Layer,
    };
}

[[nodiscard]] Status AppendQuad(renderer::OverlayList& inoutList,
                                const SpriteInstance& sprite,
                                const atlas_content::SpriteFrame& frame,
                                const atlas_content::SpritePage& page,
                                const PixelRectangle& pixels,
                                const SpriteTarget& target) noexcept
{
    const float32 left = static_cast<float32>(2.0 * static_cast<float64>(pixels.Left) / target.Width - 1.0);
    const float32 right = static_cast<float32>(2.0 * static_cast<float64>(pixels.Right) / target.Width - 1.0);
    const float32 top = static_cast<float32>(1.0 - 2.0 * static_cast<float64>(pixels.Top) / target.Height);
    const float32 bottom = static_cast<float32>(1.0 - 2.0 * static_cast<float64>(pixels.Bottom) / target.Height);
    const float32 pageWidth = static_cast<float32>(page.Width);
    const float32 pageHeight = static_cast<float32>(page.Height);
    float32 leftU = static_cast<float32>(frame.X) / pageWidth;
    float32 rightU = static_cast<float32>(frame.X + frame.Width) / pageWidth;
    if (sprite.IsMirrored == true)
    {
        const float32 swapped = leftU;
        leftU = rightU;
        rightU = swapped;
    }
    const float32 topV = static_cast<float32>(frame.Y) / pageHeight;
    const float32 bottomV = static_cast<float32>(frame.Y + frame.Height) / pageHeight;
    const float32 blendTag =
        sprite.Blend == renderer::OverlayBlend::Additive ? renderer::OVERLAY_ADDITIVE_TAG : float32{0};
    const StaticArray<renderer::OverlayVertex, QUAD_CORNER_COUNT> corners{{
        {{left, top, SPRITE_DEPTH, 1}, {leftU, topV, renderer::OVERLAY_COLOR_ATLAS_TAG, blendTag}, sprite.Tint},
        {{right, top, SPRITE_DEPTH, 1}, {rightU, topV, renderer::OVERLAY_COLOR_ATLAS_TAG, blendTag}, sprite.Tint},
        {{right, bottom, SPRITE_DEPTH, 1}, {rightU, bottomV, renderer::OVERLAY_COLOR_ATLAS_TAG, blendTag}, sprite.Tint},
        {{left, bottom, SPRITE_DEPTH, 1}, {leftU, bottomV, renderer::OVERLAY_COLOR_ATLAS_TAG, blendTag}, sprite.Tint},
    }};
    StaticArray<renderer::OverlayVertex, SPRITE_VERTEX_COUNT> vertices;
    for (usize i = 0; i < SPRITE_VERTEX_COUNT; ++i)
    {
        vertices[i] = corners[QUAD_CORNERS[i]];
    }
    return inoutList.Append(vertices.GetData(), SPRITE_VERTEX_COUNT, MakeStyle(sprite, frame.Page, target));
}
} // namespace

bool TrySnapToPixel(const math::Matrix4& worldToClip,
                    math::Vector3 positionWorld,
                    uint32 width,
                    uint32 height,
                    PixelPoint& outPixel) noexcept
{
    const math::Vector4 clip = worldToClip * math::Vector4{positionWorld.X, positionWorld.Y, positionWorld.Z, 1};
    if (width == 0 || height == 0 || math::IsFinite(clip) == false || clip.W <= 0)
    {
        return false;
    }
    const float64 x = (static_cast<float64>(clip.X) / static_cast<float64>(clip.W) * 0.5 + 0.5) * width;
    const float64 y = (0.5 - static_cast<float64>(clip.Y) / static_cast<float64>(clip.W) * 0.5) * height;
    const float64 column = math::Floor(x + 0.5);
    const float64 row = math::Floor(y + 0.5);
    if (math::Abs(column) > INT32_LIMIT || math::Abs(row) > INT32_LIMIT)
    {
        return false;
    }
    outPixel = { .X = static_cast<int32>(column), .Y = static_cast<int32>(row) };
    return true;
}

uint32 ComputeIntegerScale(float32 lengthPixels, uint32 texels) noexcept
{
    if (texels == 0 || math::IsFinite(lengthPixels) == false || lengthPixels <= 0)
    {
        return 1;
    }
    // A length that is a whole multiple may arrive a rounding error short of it.
    constexpr float64 RELATIVE_TOLERANCE = 1.0e-5;
    const float64 scale = static_cast<float64>(lengthPixels) / texels * (1.0 + RELATIVE_TOLERANCE);
    return static_cast<uint32>(math::Clamp(math::Floor(scale), 1.0, static_cast<float64>(MAX_SPRITE_SCALE)));
}

bool TryPlaceSprite(const math::Matrix4& worldToClip,
                    const WorldSprite& sprite,
                    uint32 cellHeight,
                    uint32 width,
                    uint32 height,
                    SpriteInstance& outInstance) noexcept
{
    PixelPoint anchor;
    if (cellHeight == 0 || math::IsFinite(sprite.HeightWorld) == false || sprite.HeightWorld <= 0 ||
        TrySnapToPixel(worldToClip, sprite.PositionWorld, width, height, anchor) == false)
    {
        return false;
    }
    // Clip-space length of the cell's height at the pivot's depth. An orthographic view gives every sprite one scale.
    const math::Vector4 pivotClip =
        worldToClip * math::Vector4{sprite.PositionWorld.X, sprite.PositionWorld.Y, sprite.PositionWorld.Z, 1};
    const math::Vector4 upClip = worldToClip * math::Vector4{0, sprite.HeightWorld, 0, 0};
    const float32 columns = upClip.X / pivotClip.W * 0.5F * static_cast<float32>(width);
    const float32 rows = upClip.Y / pivotClip.W * 0.5F * static_cast<float32>(height);
    outInstance =
    {
        .Frame = sprite.Frame,
        .Anchor = anchor,
        .Scale = ComputeIntegerScale(math::Sqrt(columns * columns + rows * rows), cellHeight),
        .IsMirrored = sprite.IsMirrored,
        .Blend = sprite.Blend,
        .Tint = sprite.Tint,
        .Layer = sprite.Layer,
        .Order = sprite.Order,
    };
    return true;
}

Status AppendSprites(renderer::OverlayList& inoutList,
                     const atlas_content::SpriteAtlasView& atlas,
                     BorrowedView<const SpriteInstance> instances,
                     const SpriteTarget& target,
                     SpriteReport& outReport,
                     atlas_content::SpriteAtlasDiagnostic& outDiagnostic) noexcept
{
    if (inoutList.Vertices() == nullptr)
    {
        return Status::NotReady;
    }
    if (atlas.IsValid() == false || instances.IsValid() == false || target.Width == 0 || target.Height == 0)
    {
        return Status::InvalidDescription;
    }
    if (instances.GetSize() > MAX_SPRITES)
    {
        return Status::CapacityExceeded;
    }
    const atlas_content::SpriteAtlasInfo& info = atlas.GetInfo();
    StaticArray<uint32, MAX_SPRITES> order;
    StaticArray<uint32, MAX_SPRITES> scratch;
    for (usize i = 0; i < instances.GetSize(); ++i)
    {
        const SpriteInstance& sprite = instances[i];
        atlas_content::SpriteFrame frame;
        if (atlas.TryGetFrame(sprite.Frame, frame, outDiagnostic) != atlas_content::SpriteAtlasStatus::Ok ||
            sprite.Scale == 0 || sprite.Scale > MAX_SPRITE_SCALE || IsUnitColor(sprite.Tint) == false ||
            sprite.Blend > renderer::OverlayBlend::Additive)
        {
            return Status::InvalidDescription;
        }
        order[i] = static_cast<uint32>(i);
        scratch[i] = 0;
    }
    const SpriteInstance* sprites = instances.GetDataOrNull();
    [[maybe_unused]] const bool isSorted =
        foundation::StableSort(order.GetData(),
                               scratch.GetData(),
                               instances.GetSize(),
                               [sprites](const uint32& left, const uint32& right) noexcept {
                                   return sprites[left].Layer != sprites[right].Layer
                                              ? sprites[left].Layer < sprites[right].Layer
                                              : sprites[left].Order < sprites[right].Order;
                               });
    LUDUS_ASSERT(isSorted == true);

    // Count geometry and draws first, so a rejected call cannot leave some sprites in the list.
    const PixelRectangle visible = GetVisibleRectangle(target);
    SpriteReport report{ .Sprites = instances.GetSize() };
    renderer::OverlayStyle previous;
    if (inoutList.CommandCount() != 0)
    {
        previous = inoutList.Commands()[inoutList.CommandCount() - 1].Style;
    }
    for (usize i = 0; i < instances.GetSize(); ++i)
    {
        const SpriteInstance& sprite = instances[order[i]];
        atlas_content::SpriteFrame frame;
        (void)atlas.TryGetFrame(sprite.Frame, frame, outDiagnostic);
        const PixelRectangle pixels = Intersect(PlaceFrame(sprite, frame, info), visible);
        if (pixels.IsEmpty() == true)
        {
            ++report.Culled;
            continue;
        }
        const renderer::OverlayStyle style = MakeStyle(sprite, frame.Page, target);
        const bool isFirstCommand = report.Quads == 0 && inoutList.CommandCount() == 0;
        if (isFirstCommand == true || renderer::CanMergeOverlayStyles(previous, style) == false)
        {
            ++report.Runs;
            report.BatchBreaks += report.Quads != 0 ? 1 : 0;
        }
        previous = style;
        ++report.Quads;
        report.Fragments +=
            static_cast<uint64>(pixels.Right - pixels.Left) * static_cast<uint64>(pixels.Bottom - pixels.Top);
    }
    if (report.Quads * SPRITE_VERTEX_COUNT > renderer::OverlayList::MAX_VERTICES - inoutList.VertexCount() ||
        report.Runs > renderer::OverlayList::MAX_COMMANDS - inoutList.CommandCount())
    {
        return Status::CapacityExceeded;
    }
    for (usize i = 0; i < instances.GetSize(); ++i)
    {
        const SpriteInstance& sprite = instances[order[i]];
        atlas_content::SpriteFrame frame;
        (void)atlas.TryGetFrame(sprite.Frame, frame, outDiagnostic);
        const PixelRectangle pixels = PlaceFrame(sprite, frame, info);
        if (Intersect(pixels, visible).IsEmpty() == true)
        {
            continue;
        }
        const Status status = AppendQuad(inoutList, sprite, frame, atlas.GetPage(frame.Page), pixels, target);
        LUDUS_ASSERT(status == Status::Ready);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    outReport = report;
    return Status::Ready;
}
} // namespace ludus::graphics::sprites
