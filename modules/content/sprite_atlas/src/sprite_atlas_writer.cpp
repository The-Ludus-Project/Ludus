#include <ludus/content/sprite_atlas/sprite_atlas_writer.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

// Thanks to Andrew Maximov (Naughty Dog), "The Technical Art of Uncharted 4", SIGGRAPH 2016 Talks, slides 124 and 127
// (with Raymond Popka and Lauren Simpson), for trimming sprite frames to their visible texels and packing the uneven
// rectangles. Ludus keeps the trimmed offset beside the atlas rectangle so a frame lands on the source cell's pixels,
// grows a bilinear frame by one transparent texel, and packs plain shelves instead of the talk's own packer.
// Measurements: docs/architecture/renderer-systems.md#atlas-backed-sprites.

namespace ludus::content::sprite_atlas
{
namespace format = sprite_format;
namespace math = foundation::math;

namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::float32;
using foundation::uint16;

constexpr usize ALPHA_CHANNEL = format::TEXEL_BYTES - 1;
constexpr uint8 OPAQUE_ALPHA = 255;
constexpr float32 CHANNEL_MAXIMUM = 255;
constexpr float32 ROUNDING_OFFSET = 0.5F;

/// Texel rectangle inside one source cell.
struct CellRectangle final
{
    uint32 X = 0;
    uint32 Y = 0;
    uint32 Width = 0;
    uint32 Height = 0;
};

struct PageExtent final
{
    uint32 Width = 0;
    uint32 Height = 0;
};

[[nodiscard]] SpriteAtlasStatus Fail(SpriteAtlasDiagnostic& outDiagnostic,
                                     SpriteAtlasStatus status,
                                     uint32 index = 0,
                                     uint32 value = 0,
                                     uint32 limit = 0) noexcept
{
    outDiagnostic = { .Status = status, .Index = index, .Value = value, .Limit = limit };
    return status;
}

template <typename ValueType>
void WriteField(Array<uint8>& inoutBytes, usize offset, ValueType value) noexcept
{
    [[maybe_unused]] const bool isWritten =
        foundation::TryWriteLittleEndian(value, BorrowedView<uint8>{&inoutBytes[offset], sizeof(ValueType)});
    LUDUS_ASSERT(isWritten == true);
}

/// Encodes one straight-alpha sRGB channel as the sRGB encoding of linear colour times coverage.
[[nodiscard]] uint8 PremultiplyChannel(uint8 channel, uint8 alpha) noexcept
{
    if (alpha == OPAQUE_ALPHA || channel == 0)
    {
        return channel;
    }
    const float32 coverage = static_cast<float32>(alpha) / CHANNEL_MAXIMUM;
    const float32 linear = math::DecodeSrgb(static_cast<float32>(channel) / CHANNEL_MAXIMUM) * coverage;
    return static_cast<uint8>(math::EncodeSrgb(linear) * CHANNEL_MAXIMUM + ROUNDING_OFFSET);
}

/// Cooks one sheet. Holds the working rectangles so each step reads and writes named state.
class AtlasCooker final
{
public:
    AtlasCooker(const SpriteSheet& sheet, const SpriteCookOptions& options) noexcept
        : mSheet(sheet), mOptions(options), mCellWidth(sheet.Columns == 0 ? 0 : sheet.Width / sheet.Columns),
          mCellHeight(sheet.Rows == 0 ? 0 : sheet.Height / sheet.Rows)
    {
    }

    [[nodiscard]] SpriteAtlasStatus Validate(SpriteAtlasDiagnostic& outDiagnostic) const noexcept
    {
        const usize texelBytes = usize{mSheet.Width} * mSheet.Height * format::TEXEL_BYTES;
        if (mSheet.Texels.IsValid() == false || mSheet.Texels.IsEmpty() == true ||
            mSheet.Texels.GetSize() != texelBytes || mCellWidth == 0 || mCellHeight == 0 ||
            mSheet.Width != mCellWidth * mSheet.Columns || mSheet.Height != mCellHeight * mSheet.Rows ||
            mOptions.PivotX > mCellWidth || mOptions.PivotY > mCellHeight || mOptions.Clips.IsValid() == false ||
            mOptions.GutterTexels < format::MIN_GUTTER_TEXELS || mSheet.FrameCount == 0)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::InvalidArgument);
        }
        const uint32 slots = mSheet.Columns * mSheet.Rows;
        if (mSheet.FrameCount > slots)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::FrameUnavailable, 0, mSheet.FrameCount - 1, slots);
        }
        struct Bound final
        {
            uint32 Value;
            uint32 Limit;
        };
        const Bound bounds[]{
            {mSheet.FrameCount, format::MAX_FRAMES},
            {static_cast<uint32>(mOptions.Clips.GetSize()), format::MAX_CLIPS},
            {math::Max(mCellWidth, mCellHeight), format::MAX_CELL_EXTENT},
            {mOptions.GutterTexels, format::MAX_GUTTER_TEXELS},
        };
        for (const Bound& bound : bounds)
        {
            if (bound.Value > bound.Limit)
            {
                return Fail(outDiagnostic, SpriteAtlasStatus::LimitExceeded, 0, bound.Value, bound.Limit);
            }
        }
        if (mOptions.MaxPageExtent > format::MAX_PAGE_EXTENT)
        {
            return Fail(outDiagnostic,
                        SpriteAtlasStatus::OversizedPage,
                        0,
                        mOptions.MaxPageExtent,
                        format::MAX_PAGE_EXTENT);
        }
        const uint32 paddedCell = math::Max(mCellWidth, mCellHeight) + 2 * mOptions.GutterTexels;
        if (paddedCell > mOptions.MaxPageExtent)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::OversizedPage, 0, paddedCell, mOptions.MaxPageExtent);
        }
        for (usize i = 0; i < mOptions.Clips.GetSize(); ++i)
        {
            if (mOptions.Clips[i].Name.size() > format::MAX_CLIP_NAME_BYTES)
            {
                return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, static_cast<uint32>(i));
            }
        }
        return SpriteAtlasStatus::Ok;
    }

    /// Choose each frame's rectangle in its cell and place it on a page.
    [[nodiscard]] SpriteAtlasStatus Pack(SpriteAtlasDiagnostic& outDiagnostic) noexcept
    {
        if (mFrames.TryResize(mSheet.FrameCount) == false || mOrder.TryResize(mSheet.FrameCount) == false)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::OutOfMemory);
        }
        for (uint32 slot = 0; slot < mSheet.FrameCount; ++slot)
        {
            const CellRectangle rectangle = computeCellRectangle(slot);
            mFrames[slot] =
            {
                .Width = rectangle.Width,
                .Height = rectangle.Height,
                .OffsetX = rectangle.X,
                .OffsetY = rectangle.Y,
            };
            mOrder[slot] = slot;
        }
        const SpriteFrame* frames = mFrames.GetData();
        foundation::Sort(mOrder.GetData(),
                         mOrder.GetSize(),
                         [frames](const uint32& left, const uint32& right) noexcept {
                             if (frames[left].Height != frames[right].Height)
                             {
                                 return frames[left].Height > frames[right].Height;
                             }
                             return frames[left].Width != frames[right].Width ? frames[left].Width > frames[right].Width
                                                                              : left < right;
                         });
        const uint32 width = chooseSinglePageWidth();
        if (placeFrames(width == 0 ? mOptions.MaxPageExtent : width) == false)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::LimitExceeded, 0, format::MAX_PAGES + 1, format::MAX_PAGES);
        }
        return SpriteAtlasStatus::Ok;
    }

    [[nodiscard]] SpriteAtlasStatus Encode(Array<uint8>& outBytes, SpriteAtlasDiagnostic& outDiagnostic) const noexcept
    {
        const usize pageTable = format::HEADER_BYTES;
        const usize frameTable = pageTable + usize{mPageCount} * format::PAGE_RECORD_BYTES;
        const usize clipTable = frameTable + mFrames.GetSize() * format::FRAME_RECORD_BYTES;
        const usize texelOffset = clipTable + mOptions.Clips.GetSize() * format::CLIP_RECORD_BYTES;
        usize size = texelOffset;
        for (uint32 i = 0; i < mPageCount; ++i)
        {
            size += usize{mPages[i].Width} * mPages[i].Height * format::TEXEL_BYTES;
        }
        if (outBytes.TryResize(size, uint8{0}) == false)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::OutOfMemory);
        }
        writeHeader(outBytes);
        for (uint32 i = 0; i < mPageCount; ++i)
        {
            const usize record = pageTable + usize{i} * format::PAGE_RECORD_BYTES;
            WriteField(outBytes, record + format::PAGE_WIDTH_FIELD, mPages[i].Width);
            WriteField(outBytes, record + format::PAGE_HEIGHT_FIELD, mPages[i].Height);
        }
        for (usize i = 0; i < mFrames.GetSize(); ++i)
        {
            const SpriteFrame& frame = mFrames[i];
            const usize record = frameTable + i * format::FRAME_RECORD_BYTES;
            WriteField(outBytes, record + format::FRAME_PAGE_FIELD, static_cast<uint16>(frame.Page));
            WriteField(outBytes, record + format::FRAME_X_FIELD, static_cast<uint16>(frame.X));
            WriteField(outBytes, record + format::FRAME_Y_FIELD, static_cast<uint16>(frame.Y));
            WriteField(outBytes, record + format::FRAME_WIDTH_FIELD, static_cast<uint16>(frame.Width));
            WriteField(outBytes, record + format::FRAME_HEIGHT_FIELD, static_cast<uint16>(frame.Height));
            WriteField(outBytes, record + format::FRAME_OFFSET_X_FIELD, static_cast<uint16>(frame.OffsetX));
            WriteField(outBytes, record + format::FRAME_OFFSET_Y_FIELD, static_cast<uint16>(frame.OffsetY));
        }
        for (usize i = 0; i < mOptions.Clips.GetSize(); ++i)
        {
            const SpriteClip& clip = mOptions.Clips[i];
            const usize record = clipTable + i * format::CLIP_RECORD_BYTES;
            for (usize letter = 0; letter < clip.Name.size(); ++letter)
            {
                outBytes[record + format::CLIP_NAME_FIELD + letter] = static_cast<uint8>(clip.Name[letter]);
            }
            WriteField(outBytes, record + format::CLIP_FIRST_FRAME_FIELD, clip.FirstFrame);
            WriteField(outBytes, record + format::CLIP_FRAME_COUNT_FIELD, clip.FrameCount);
            WriteField(outBytes, record + format::CLIP_FRAME_NANOSECONDS_FIELD, clip.FrameNanoseconds);
            WriteField(outBytes,
                       record + format::CLIP_FLAGS_FIELD,
                       clip.IsLooping == true ? format::CLIP_FLAG_LOOP : uint32{0});
        }
        for (uint32 slot = 0; slot < mSheet.FrameCount; ++slot)
        {
            writeFrameTexels(slot, outBytes, texelOffset);
        }
        return SpriteAtlasStatus::Ok;
    }

    [[nodiscard]] SpriteCookReport MakeReport() const noexcept
    {
        SpriteCookReport report{ .PageCount = mPageCount };
        for (uint32 i = 0; i < mPageCount; ++i)
        {
            report.PageTexels += uint64{mPages[i].Width} * mPages[i].Height;
        }
        const uint32 padding = 2 * mOptions.GutterTexels;
        for (uint32 slot = 0; slot < mSheet.FrameCount; ++slot)
        {
            const SpriteFrame& frame = mFrames[slot];
            if (frame.Width != 0)
            {
                report.PaddedTexels += uint64{frame.Width + padding} * (frame.Height + padding);
                report.FrameTexels += uint64{frame.Width} * frame.Height;
            }
            for (uint32 y = 0; y < mCellHeight; ++y)
            {
                for (uint32 x = 0; x < mCellWidth; ++x)
                {
                    report.VisibleTexels += isVisible(slot, x, y) == true ? 1 : 0;
                }
            }
        }
        return report;
    }

private:
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a texel's column and row in its cell.
    [[nodiscard]] const uint8* getSourceTexel(uint32 slot, uint32 x, uint32 y) const noexcept
    {
        const usize column = usize{slot % mSheet.Columns} * mCellWidth + x;
        const usize row = usize{slot / mSheet.Columns} * mCellHeight + y;
        return &mSheet.Texels[(row * mSheet.Width + column) * format::TEXEL_BYTES];
    }

    [[nodiscard]] bool isVisible(uint32 slot, uint32 x, uint32 y) const noexcept
    {
        return getSourceTexel(slot, x, y)[ALPHA_CHANNEL] != 0;
    }

    /// The whole cell, or its visible texels grown by the filter's reach inside the cell.
    [[nodiscard]] CellRectangle computeCellRectangle(uint32 slot) const noexcept
    {
        if (mOptions.ShouldTrim == false)
        {
            return { .Width = mCellWidth, .Height = mCellHeight };
        }
        uint32 left = mCellWidth;
        uint32 top = mCellHeight;
        uint32 right = 0;
        uint32 bottom = 0;
        for (uint32 y = 0; y < mCellHeight; ++y)
        {
            for (uint32 x = 0; x < mCellWidth; ++x)
            {
                if (isVisible(slot, x, y) == true)
                {
                    left = math::Min(left, x);
                    top = math::Min(top, y);
                    right = math::Max(right, x + 1);
                    bottom = math::Max(bottom, y + 1);
                }
            }
        }
        if (right == 0)
        {
            return {};
        }
        // Bilinear magnification spreads an edge texel half a texel outwards; keep the transparent neighbour it
        // blends with, so the trimmed quad covers every pixel the whole cell would have touched.
        const uint32 reach = mOptions.IsLinear == true ? 1 : 0;
        left -= math::Min(left, reach);
        top -= math::Min(top, reach);
        right = math::Min(right + reach, mCellWidth);
        bottom = math::Min(bottom + reach, mCellHeight);
        return { .X = left, .Y = top, .Width = right - left, .Height = bottom - top };
    }

    /// Height of the shelves that hold every frame in one page of this width; 0 when they do not fit.
    [[nodiscard]] PageExtent measureSinglePage(uint32 width) const noexcept
    {
        const uint32 padding = 2 * mOptions.GutterTexels;
        PageExtent used{ .Width = 1, .Height = 1 };
        uint32 x = 0;
        uint32 y = 0;
        uint32 shelfHeight = 0;
        for (usize i = 0; i < mOrder.GetSize(); ++i)
        {
            const SpriteFrame& frame = mFrames[mOrder[i]];
            if (frame.Width == 0)
            {
                continue;
            }
            const uint32 paddedWidth = frame.Width + padding;
            const uint32 paddedHeight = frame.Height + padding;
            if (paddedWidth > width)
            {
                return {};
            }
            if (x + paddedWidth > width)
            {
                x = 0;
                y += shelfHeight;
                shelfHeight = 0;
            }
            if (y + paddedHeight > mOptions.MaxPageExtent)
            {
                return {};
            }
            x += paddedWidth;
            shelfHeight = math::Max(shelfHeight, paddedHeight);
            used.Width = math::Max(used.Width, x);
            used.Height = math::Max(used.Height, y + shelfHeight);
        }
        return used;
    }

    /// Width of the smallest single page, squarest among equals; 0 when the frames need several pages.
    [[nodiscard]] uint32 chooseSinglePageWidth() const noexcept
    {
        uint32 best = 0;
        uint64 bestArea = 0;
        uint32 bestSide = 0;
        for (uint32 width = 1; width <= mOptions.MaxPageExtent; ++width)
        {
            const PageExtent page = measureSinglePage(width);
            if (page.Width == 0)
            {
                continue;
            }
            const uint64 area = uint64{page.Width} * page.Height;
            const uint32 side = math::Max(page.Width, page.Height);
            if (best == 0 || area < bestArea || (area == bestArea && side < bestSide))
            {
                best = width;
                bestArea = area;
                bestSide = side;
            }
        }
        return best;
    }

    [[nodiscard]] bool placeFrames(uint32 width) noexcept
    {
        const uint32 gutter = mOptions.GutterTexels;
        mPageCount = 1;
        mPages[0] = { .Width = 1, .Height = 1 };
        uint32 x = 0;
        uint32 y = 0;
        uint32 shelfHeight = 0;
        for (usize i = 0; i < mOrder.GetSize(); ++i)
        {
            SpriteFrame& frame = mFrames[mOrder[i]];
            if (frame.Width == 0)
            {
                continue;
            }
            const uint32 paddedWidth = frame.Width + 2 * gutter;
            const uint32 paddedHeight = frame.Height + 2 * gutter;
            if (x + paddedWidth > width)
            {
                x = 0;
                y += shelfHeight;
                shelfHeight = 0;
            }
            if (y + paddedHeight > mOptions.MaxPageExtent)
            {
                if (mPageCount == format::MAX_PAGES)
                {
                    return false;
                }
                mPages[mPageCount++] = { .Width = 1, .Height = 1 };
                x = 0;
                y = 0;
                shelfHeight = 0;
            }
            frame.Page = mPageCount - 1;
            frame.X = x + gutter;
            frame.Y = y + gutter;
            x += paddedWidth;
            shelfHeight = math::Max(shelfHeight, paddedHeight);
            PageExtent& page = mPages[frame.Page];
            page.Width = math::Max(page.Width, x);
            page.Height = math::Max(page.Height, y + shelfHeight);
        }
        return true;
    }

    void writeHeader(Array<uint8>& inoutBytes) const noexcept
    {
        for (usize i = 0; i < format::MAGIC.size(); ++i)
        {
            inoutBytes[format::MAGIC_OFFSET + i] = static_cast<uint8>(format::MAGIC[i]);
        }
        WriteField(inoutBytes, format::FORMAT_VERSION_OFFSET, format::CURRENT_FORMAT_VERSION);
        WriteField(inoutBytes, format::FLAGS_OFFSET, mOptions.ShouldTrim == true ? format::FLAG_TRIMMED : uint32{0});
        WriteField(inoutBytes,
                   format::FILTER_OFFSET,
                   mOptions.IsLinear == true ? format::FILTER_LINEAR : format::FILTER_NEAREST);
        WriteField(inoutBytes, format::GUTTER_OFFSET, mOptions.GutterTexels);
        WriteField(inoutBytes, format::CELL_WIDTH_OFFSET, mCellWidth);
        WriteField(inoutBytes, format::CELL_HEIGHT_OFFSET, mCellHeight);
        WriteField(inoutBytes, format::PIVOT_X_OFFSET, mOptions.PivotX);
        WriteField(inoutBytes, format::PIVOT_Y_OFFSET, mOptions.PivotY);
        WriteField(inoutBytes, format::COLUMNS_OFFSET, mSheet.Columns);
        WriteField(inoutBytes, format::ROWS_OFFSET, mSheet.Rows);
        WriteField(inoutBytes, format::PAGE_COUNT_OFFSET, mPageCount);
        WriteField(inoutBytes, format::FRAME_COUNT_OFFSET, mSheet.FrameCount);
        WriteField(inoutBytes, format::CLIP_COUNT_OFFSET, static_cast<uint32>(mOptions.Clips.GetSize()));
        WriteField(inoutBytes, format::NORMAL_PAGE_COUNT_OFFSET, uint32{0});
    }

    /// Write a frame and its gutter, whose texels repeat the nearest edge texel of the frame.
    void writeFrameTexels(uint32 slot, Array<uint8>& inoutBytes, usize texelOffset) const noexcept
    {
        const SpriteFrame& frame = mFrames[slot];
        if (frame.Width == 0)
        {
            return;
        }
        usize pageOffset = texelOffset;
        for (uint32 i = 0; i < frame.Page; ++i)
        {
            pageOffset += usize{mPages[i].Width} * mPages[i].Height * format::TEXEL_BYTES;
        }
        const uint32 gutter = mOptions.GutterTexels;
        for (uint32 paddedY = 0; paddedY < frame.Height + 2 * gutter; ++paddedY)
        {
            const uint32 y = math::Min(paddedY - math::Min(paddedY, gutter), frame.Height - 1);
            for (uint32 paddedX = 0; paddedX < frame.Width + 2 * gutter; ++paddedX)
            {
                const uint32 x = math::Min(paddedX - math::Min(paddedX, gutter), frame.Width - 1);
                const uint8* source = getSourceTexel(slot, frame.OffsetX + x, frame.OffsetY + y);
                const usize row = usize{frame.Y} - gutter + paddedY;
                const usize column = usize{frame.X} - gutter + paddedX;
                const usize destination = pageOffset + (row * mPages[frame.Page].Width + column) * format::TEXEL_BYTES;
                const uint8 alpha = source[ALPHA_CHANNEL];
                for (usize channel = 0; channel < ALPHA_CHANNEL; ++channel)
                {
                    inoutBytes[destination + channel] = PremultiplyChannel(source[channel], alpha);
                }
                inoutBytes[destination + ALPHA_CHANNEL] = alpha;
            }
        }
    }

    const SpriteSheet& mSheet;
    const SpriteCookOptions& mOptions;
    uint32 mCellWidth = 0;
    uint32 mCellHeight = 0;
    Array<SpriteFrame> mFrames;
    /// Slots from the tallest frame to the shortest.
    Array<uint32> mOrder;
    PageExtent mPages[format::MAX_PAGES];
    uint32 mPageCount = 0;
};
} // namespace

SpriteAtlasStatus CookSpriteAtlas(const SpriteSheet& sheet,
                                  const SpriteCookOptions& options,
                                  Array<uint8>& outBytes,
                                  SpriteCookReport& outReport,
                                  SpriteAtlasDiagnostic& outDiagnostic) noexcept
{
    AtlasCooker cooker(sheet, options);
    SpriteAtlasStatus status = cooker.Validate(outDiagnostic);
    if (status == SpriteAtlasStatus::Ok)
    {
        status = cooker.Pack(outDiagnostic);
    }
    Array<uint8> bytes;
    if (status == SpriteAtlasStatus::Ok)
    {
        status = cooker.Encode(bytes, outDiagnostic);
    }
    if (status == SpriteAtlasStatus::Ok)
    {
        // The reader owns the format's rules, clip ranges and names included.
        SpriteAtlasView view;
        status = ReadSpriteAtlas(bytes, view, outDiagnostic);
    }
    if (status != SpriteAtlasStatus::Ok)
    {
        return status;
    }
    outReport = cooker.MakeReport();
    outBytes = foundation::Move(bytes);
    return SpriteAtlasStatus::Ok;
}
} // namespace ludus::content::sprite_atlas
