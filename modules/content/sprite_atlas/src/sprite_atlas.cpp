#include <ludus/content/sprite_atlas/sprite_atlas.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>

namespace ludus::content::sprite_atlas
{
namespace format = sprite_format;

namespace
{
using foundation::BorrowedView;
using foundation::uint16;

template <typename ValueType>
[[nodiscard]] ValueType ReadField(BorrowedView<const uint8> bytes, usize offset) noexcept
{
    ValueType value{};
    [[maybe_unused]] const bool isRead =
        foundation::TryReadLittleEndian(BorrowedView<const uint8>{&bytes[offset], sizeof(ValueType)}, value);
    LUDUS_ASSERT(isRead == true);
    return value;
}

[[nodiscard]] SpriteAtlasStatus Fail(SpriteAtlasDiagnostic& outDiagnostic,
                                     SpriteAtlasStatus status,
                                     usize index = 0,
                                     uint32 value = 0,
                                     uint32 limit = 0) noexcept
{
    outDiagnostic = { .Status = status, .Index = static_cast<uint32>(index), .Value = value, .Limit = limit };
    return status;
}

[[nodiscard]] usize GetFrameTableOffset(const SpriteAtlasInfo& info) noexcept
{
    return format::HEADER_BYTES + usize{info.PageCount} * format::PAGE_RECORD_BYTES;
}

[[nodiscard]] usize GetClipTableOffset(const SpriteAtlasInfo& info) noexcept
{
    return GetFrameTableOffset(info) + usize{info.FrameCount} * format::FRAME_RECORD_BYTES;
}

[[nodiscard]] usize GetTexelOffset(const SpriteAtlasInfo& info) noexcept
{
    return GetClipTableOffset(info) + usize{info.ClipCount} * format::CLIP_RECORD_BYTES;
}

[[nodiscard]] SpriteFrame ReadFrame(BorrowedView<const uint8> bytes, const SpriteAtlasInfo& info, uint32 slot) noexcept
{
    const usize record = GetFrameTableOffset(info) + usize{slot} * format::FRAME_RECORD_BYTES;
    return
    {
        .Page = ReadField<uint16>(bytes, record + format::FRAME_PAGE_FIELD),
        .X = ReadField<uint16>(bytes, record + format::FRAME_X_FIELD),
        .Y = ReadField<uint16>(bytes, record + format::FRAME_Y_FIELD),
        .Width = ReadField<uint16>(bytes, record + format::FRAME_WIDTH_FIELD),
        .Height = ReadField<uint16>(bytes, record + format::FRAME_HEIGHT_FIELD),
        .OffsetX = ReadField<uint16>(bytes, record + format::FRAME_OFFSET_X_FIELD),
        .OffsetY = ReadField<uint16>(bytes, record + format::FRAME_OFFSET_Y_FIELD),
    };
}

/// Bytes before the first zero of a clip name field, or npos when the padding holds other bytes.
[[nodiscard]] usize GetNameLength(BorrowedView<const uint8> bytes, usize field) noexcept
{
    usize length = 0;
    while (length < format::CLIP_NAME_FIELD_BYTES && bytes[field + length] != 0)
    {
        const uint8 letter = bytes[field + length];
        const bool isAllowed = (letter >= 'a' && letter <= 'z') || (letter >= '0' && letter <= '9') || letter == '-';
        if (isAllowed == false)
        {
            return std::string_view::npos;
        }
        ++length;
    }
    for (usize i = length; i < format::CLIP_NAME_FIELD_BYTES; ++i)
    {
        if (bytes[field + i] != 0)
        {
            return std::string_view::npos;
        }
    }
    return length == 0 || length > format::MAX_CLIP_NAME_BYTES ? std::string_view::npos : length;
}

[[nodiscard]] SpriteClip ReadClip(BorrowedView<const uint8> bytes, const SpriteAtlasInfo& info, uint32 index) noexcept
{
    const usize record = GetClipTableOffset(info) + usize{index} * format::CLIP_RECORD_BYTES;
    const usize length = GetNameLength(bytes, record + format::CLIP_NAME_FIELD);
    return
    {
        .Name = {reinterpret_cast<const char*>(&bytes[record + format::CLIP_NAME_FIELD]),
                 length == std::string_view::npos ? 0 : length},
        .FirstFrame = ReadField<uint32>(bytes, record + format::CLIP_FIRST_FRAME_FIELD),
        .FrameCount = ReadField<uint32>(bytes, record + format::CLIP_FRAME_COUNT_FIELD),
        .FrameNanoseconds = ReadField<uint64>(bytes, record + format::CLIP_FRAME_NANOSECONDS_FIELD),
        .IsLooping = ReadField<uint32>(bytes, record + format::CLIP_FLAGS_FIELD) == format::CLIP_FLAG_LOOP,
    };
}

[[nodiscard]] SpriteAtlasStatus
ReadHeader(BorrowedView<const uint8> bytes, SpriteAtlasInfo& outInfo, SpriteAtlasDiagnostic& outDiagnostic) noexcept
{
    if (bytes.GetSize() < format::HEADER_BYTES)
    {
        return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, bytes.GetSize());
    }
    for (usize i = 0; i < format::MAGIC.size(); ++i)
    {
        if (bytes[i] != static_cast<uint8>(format::MAGIC[i]))
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, i);
        }
    }
    const uint32 version = ReadField<uint32>(bytes, format::FORMAT_VERSION_OFFSET);
    if (version != format::FORMAT_VERSION_1)
    {
        return Fail(outDiagnostic,
                    SpriteAtlasStatus::UnsupportedVersion,
                    format::FORMAT_VERSION_OFFSET,
                    version,
                    format::CURRENT_FORMAT_VERSION);
    }
    const uint32 flags = ReadField<uint32>(bytes, format::FLAGS_OFFSET);
    const uint32 filter = ReadField<uint32>(bytes, format::FILTER_OFFSET);
    const SpriteAtlasInfo info
    {
        .CellWidth = ReadField<uint32>(bytes, format::CELL_WIDTH_OFFSET),
        .CellHeight = ReadField<uint32>(bytes, format::CELL_HEIGHT_OFFSET),
        .PivotX = ReadField<uint32>(bytes, format::PIVOT_X_OFFSET),
        .PivotY = ReadField<uint32>(bytes, format::PIVOT_Y_OFFSET),
        .Columns = ReadField<uint32>(bytes, format::COLUMNS_OFFSET),
        .Rows = ReadField<uint32>(bytes, format::ROWS_OFFSET),
        .PageCount = ReadField<uint32>(bytes, format::PAGE_COUNT_OFFSET),
        .FrameCount = ReadField<uint32>(bytes, format::FRAME_COUNT_OFFSET),
        .ClipCount = ReadField<uint32>(bytes, format::CLIP_COUNT_OFFSET),
        .GutterTexels = ReadField<uint32>(bytes, format::GUTTER_OFFSET),
        .IsLinear = filter == format::FILTER_LINEAR,
        .IsTrimmed = (flags & format::FLAG_TRIMMED) != 0,
    };
    struct HeaderLimit final
    {
        usize Offset;
        uint32 Value;
        uint32 Minimum;
        uint32 Maximum;
    };
    const HeaderLimit limits[]{
        {format::CELL_WIDTH_OFFSET, info.CellWidth, 1, format::MAX_CELL_EXTENT},
        {format::CELL_HEIGHT_OFFSET, info.CellHeight, 1, format::MAX_CELL_EXTENT},
        {format::COLUMNS_OFFSET, info.Columns, 1, format::MAX_FRAMES},
        {format::ROWS_OFFSET, info.Rows, 1, format::MAX_FRAMES},
        {format::PAGE_COUNT_OFFSET, info.PageCount, 1, format::MAX_PAGES},
        {format::FRAME_COUNT_OFFSET, info.FrameCount, 1, format::MAX_FRAMES},
        {format::CLIP_COUNT_OFFSET, info.ClipCount, 0, format::MAX_CLIPS},
        {format::GUTTER_OFFSET, info.GutterTexels, format::MIN_GUTTER_TEXELS, format::MAX_GUTTER_TEXELS},
    };
    for (const HeaderLimit& limit : limits)
    {
        if (limit.Value < limit.Minimum)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, limit.Offset);
        }
        if (limit.Value > limit.Maximum)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::LimitExceeded, limit.Offset, limit.Value, limit.Maximum);
        }
    }
    if ((flags & ~format::FLAG_TRIMMED) != 0 || filter > format::FILTER_LINEAR || info.PivotX > info.CellWidth ||
        info.PivotY > info.CellHeight || info.FrameCount > info.Columns * info.Rows ||
        ReadField<uint32>(bytes, format::NORMAL_PAGE_COUNT_OFFSET) != 0)
    {
        return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, format::FLAGS_OFFSET);
    }
    outInfo = info;
    return SpriteAtlasStatus::Ok;
}

[[nodiscard]] SpriteAtlasStatus ValidatePages(BorrowedView<const uint8> bytes,
                                              const SpriteAtlasInfo& info,
                                              SpriteAtlasDiagnostic& outDiagnostic) noexcept
{
    usize size = GetTexelOffset(info);
    if (bytes.GetSize() < size)
    {
        return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, bytes.GetSize());
    }
    for (uint32 i = 0; i < info.PageCount; ++i)
    {
        const usize record = format::HEADER_BYTES + usize{i} * format::PAGE_RECORD_BYTES;
        const uint32 width = ReadField<uint32>(bytes, record + format::PAGE_WIDTH_FIELD);
        const uint32 height = ReadField<uint32>(bytes, record + format::PAGE_HEIGHT_FIELD);
        if (width == 0 || height == 0)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, record);
        }
        if (width > format::MAX_PAGE_EXTENT || height > format::MAX_PAGE_EXTENT)
        {
            return Fail(outDiagnostic,
                        SpriteAtlasStatus::OversizedPage,
                        i,
                        width > height ? width : height,
                        format::MAX_PAGE_EXTENT);
        }
        // Bounded page counts and extents keep the sum below MAX_ATLAS_BYTES.
        size += usize{width} * height * format::TEXEL_BYTES;
    }
    return bytes.GetSize() == size ? SpriteAtlasStatus::Ok
                                   : Fail(outDiagnostic, SpriteAtlasStatus::Malformed, bytes.GetSize());
}

[[nodiscard]] bool AreOverlapping(const SpriteFrame& first, const SpriteFrame& second, uint32 gutter) noexcept
{
    // Both rectangles grow by the gutter; compare one against the other grown twice.
    const uint32 reach = 2 * gutter;
    return first.Page == second.Page && first.X < second.X + second.Width + reach &&
           second.X < first.X + first.Width + reach && first.Y < second.Y + second.Height + reach &&
           second.Y < first.Y + first.Height + reach;
}

[[nodiscard]] SpriteAtlasStatus ValidateFrames(BorrowedView<const uint8> bytes,
                                               const SpriteAtlasInfo& info,
                                               SpriteAtlasDiagnostic& outDiagnostic) noexcept
{
    const uint32 gutter = info.GutterTexels;
    for (uint32 slot = 0; slot < info.FrameCount; ++slot)
    {
        const SpriteFrame frame = ReadFrame(bytes, info, slot);
        const usize record = GetFrameTableOffset(info) + usize{slot} * format::FRAME_RECORD_BYTES;
        if (frame.Page >= info.PageCount)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::FrameOutsidePage, slot, frame.Page, info.PageCount);
        }
        if (frame.Width == 0 || frame.Height == 0)
        {
            const uint32 fields =
                frame.Page | frame.X | frame.Y | frame.Width | frame.Height | frame.OffsetX | frame.OffsetY;
            if (info.IsTrimmed == false || fields != 0)
            {
                return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, record);
            }
            continue;
        }
        const bool isWholeCell = frame.OffsetX == 0 && frame.OffsetY == 0 && frame.Width == info.CellWidth &&
                                 frame.Height == info.CellHeight;
        if (frame.OffsetX + frame.Width > info.CellWidth || frame.OffsetY + frame.Height > info.CellHeight ||
            (info.IsTrimmed == false && isWholeCell == false))
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, record);
        }
        const usize page = format::HEADER_BYTES + usize{frame.Page} * format::PAGE_RECORD_BYTES;
        const uint32 width = ReadField<uint32>(bytes, page + format::PAGE_WIDTH_FIELD);
        const uint32 height = ReadField<uint32>(bytes, page + format::PAGE_HEIGHT_FIELD);
        const uint32 right = frame.X + frame.Width + gutter;
        const uint32 bottom = frame.Y + frame.Height + gutter;
        if (frame.X < gutter || right > width)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::FrameOutsidePage, slot, right, width);
        }
        if (frame.Y < gutter || bottom > height)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::FrameOutsidePage, slot, bottom, height);
        }
        for (uint32 other = 0; other < slot; ++other)
        {
            const SpriteFrame previous = ReadFrame(bytes, info, other);
            if (previous.Width != 0 && AreOverlapping(previous, frame, gutter) == true)
            {
                return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, record);
            }
        }
    }
    return SpriteAtlasStatus::Ok;
}

[[nodiscard]] SpriteAtlasStatus ValidateClips(BorrowedView<const uint8> bytes,
                                              const SpriteAtlasInfo& info,
                                              SpriteAtlasDiagnostic& outDiagnostic) noexcept
{
    for (uint32 i = 0; i < info.ClipCount; ++i)
    {
        const usize record = GetClipTableOffset(info) + usize{i} * format::CLIP_RECORD_BYTES;
        const SpriteClip clip = ReadClip(bytes, info, i);
        if (clip.Name.empty() == true || clip.FrameCount == 0 || clip.FrameNanoseconds == 0 ||
            ReadField<uint32>(bytes, record + format::CLIP_FLAGS_FIELD) > format::CLIP_FLAG_LOOP)
        {
            return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, record);
        }
        if (clip.FirstFrame >= info.FrameCount || clip.FrameCount > info.FrameCount - clip.FirstFrame)
        {
            const uint32 slot = clip.FirstFrame >= info.FrameCount ? clip.FirstFrame : info.FrameCount;
            return Fail(outDiagnostic, SpriteAtlasStatus::FrameUnavailable, i, slot, info.FrameCount);
        }
        for (uint32 other = 0; other < i; ++other)
        {
            if (ReadClip(bytes, info, other).Name == clip.Name)
            {
                return Fail(outDiagnostic, SpriteAtlasStatus::Malformed, record);
            }
        }
    }
    return SpriteAtlasStatus::Ok;
}

void AppendText(SpriteMessage& inoutMessage, std::string_view text) noexcept
{
    // A message that outgrows its capacity keeps its beginning, which names the problem.
    (void)inoutMessage.TryAppend(text);
}

void AppendNumber(SpriteMessage& inoutMessage, uint32 value) noexcept
{
    constexpr uint32 DECIMAL_BASE = 10;
    constexpr usize MAX_DECIMAL_DIGITS = 10;
    char digits[MAX_DECIMAL_DIGITS];
    usize first = MAX_DECIMAL_DIGITS;
    do
    {
        digits[--first] = static_cast<char>('0' + value % DECIMAL_BASE);
        value /= DECIMAL_BASE;
    } while (value != 0);
    AppendText(inoutMessage, {digits + first, MAX_DECIMAL_DIGITS - first});
}
} // namespace

bool SpriteAtlasView::IsValid() const noexcept
{
    return mInfo.FrameCount != 0;
}

const SpriteAtlasInfo& SpriteAtlasView::GetInfo() const noexcept
{
    return mInfo;
}

SpritePage SpriteAtlasView::GetPage(uint32 index) const noexcept
{
    LUDUS_ASSERT(index < mInfo.PageCount);
    usize offset = GetTexelOffset(mInfo);
    SpritePage page;
    for (uint32 i = 0; i <= index; ++i)
    {
        offset += page.Texels.GetSize();
        const usize record = format::HEADER_BYTES + usize{i} * format::PAGE_RECORD_BYTES;
        page.Width = ReadField<uint32>(mBytes, record + format::PAGE_WIDTH_FIELD);
        page.Height = ReadField<uint32>(mBytes, record + format::PAGE_HEIGHT_FIELD);
        page.Texels = {&mBytes[offset], usize{page.Width} * page.Height * format::TEXEL_BYTES};
    }
    return page;
}

SpriteClip SpriteAtlasView::GetClip(uint32 index) const noexcept
{
    LUDUS_ASSERT(index < mInfo.ClipCount);
    return ReadClip(mBytes, mInfo, index);
}

SpriteAtlasStatus
SpriteAtlasView::TryGetFrame(uint32 slot, SpriteFrame& outFrame, SpriteAtlasDiagnostic& outDiagnostic) const noexcept
{
    if (IsValid() == false)
    {
        return Fail(outDiagnostic, SpriteAtlasStatus::InvalidArgument);
    }
    if (slot >= mInfo.FrameCount)
    {
        return Fail(outDiagnostic, SpriteAtlasStatus::FrameUnavailable, 0, slot, mInfo.FrameCount);
    }
    outFrame = ReadFrame(mBytes, mInfo, slot);
    return SpriteAtlasStatus::Ok;
}

SpriteAtlasStatus SpriteAtlasView::TryFindClip(std::string_view name, SpriteClip& outClip) const noexcept
{
    if (IsValid() == false)
    {
        return SpriteAtlasStatus::InvalidArgument;
    }
    for (uint32 i = 0; i < mInfo.ClipCount; ++i)
    {
        const SpriteClip clip = ReadClip(mBytes, mInfo, i);
        if (clip.Name == name)
        {
            outClip = clip;
            return SpriteAtlasStatus::Ok;
        }
    }
    return SpriteAtlasStatus::ClipUnavailable;
}

SpriteAtlasStatus ReadSpriteAtlas(BorrowedView<const uint8> bytes,
                                  SpriteAtlasView& outView,
                                  SpriteAtlasDiagnostic& outDiagnostic) noexcept
{
    if (bytes.IsValid() == false || bytes.IsEmpty() == true)
    {
        return Fail(outDiagnostic, SpriteAtlasStatus::InvalidArgument);
    }
    if (bytes.GetSize() > format::MAX_ATLAS_BYTES)
    {
        return Fail(outDiagnostic, SpriteAtlasStatus::LimitExceeded);
    }
    SpriteAtlasInfo info;
    SpriteAtlasStatus status = ReadHeader(bytes, info, outDiagnostic);
    if (status == SpriteAtlasStatus::Ok)
    {
        status = ValidatePages(bytes, info, outDiagnostic);
    }
    if (status == SpriteAtlasStatus::Ok)
    {
        status = ValidateFrames(bytes, info, outDiagnostic);
    }
    if (status == SpriteAtlasStatus::Ok)
    {
        status = ValidateClips(bytes, info, outDiagnostic);
    }
    if (status == SpriteAtlasStatus::Ok)
    {
        outView.mBytes = bytes;
        outView.mInfo = info;
    }
    return status;
}

uint32 GetClipFrame(const SpriteClip& clip, uint64 elapsedNanoseconds) noexcept
{
    if (clip.FrameCount == 0 || clip.FrameNanoseconds == 0)
    {
        return clip.FirstFrame;
    }
    const uint64 steps = elapsedNanoseconds / clip.FrameNanoseconds;
    if (clip.IsLooping == true)
    {
        return clip.FirstFrame + static_cast<uint32>(steps % clip.FrameCount);
    }
    return clip.FirstFrame + (steps < clip.FrameCount ? static_cast<uint32>(steps) : clip.FrameCount - 1);
}

void DescribeSpriteAtlasProblem(const SpriteAtlasDiagnostic& diagnostic, SpriteMessage& outMessage) noexcept
{
    outMessage = {};
    switch (diagnostic.Status)
    {
        case SpriteAtlasStatus::Ok:
            AppendText(outMessage, "The sprite atlas is valid.");
            return;
        case SpriteAtlasStatus::InvalidArgument:
            AppendText(outMessage, "The sprite atlas is empty. Cook it again with ludus-cook sprites.");
            return;
        case SpriteAtlasStatus::Malformed:
            AppendText(outMessage, "The file is not a valid sprite atlas (byte ");
            AppendNumber(outMessage, diagnostic.Index);
            AppendText(outMessage, "). Cook it again with ludus-cook sprites.");
            return;
        case SpriteAtlasStatus::UnsupportedVersion:
            AppendText(outMessage, "The sprite atlas has format version ");
            AppendNumber(outMessage, diagnostic.Value);
            AppendText(outMessage, "; this build reads version ");
            AppendNumber(outMessage, diagnostic.Limit);
            AppendText(outMessage, ". Cook it again with this build's ludus-cook sprites.");
            return;
        case SpriteAtlasStatus::LimitExceeded:
            AppendText(outMessage, "The sprite atlas needs ");
            AppendNumber(outMessage, diagnostic.Value);
            AppendText(outMessage, " where the limit is ");
            AppendNumber(outMessage, diagnostic.Limit);
            AppendText(outMessage, ". Split the sheet into several atlases.");
            return;
        case SpriteAtlasStatus::OversizedPage:
            AppendText(outMessage, "Sprite atlas page ");
            AppendNumber(outMessage, diagnostic.Index);
            AppendText(outMessage, " is ");
            AppendNumber(outMessage, diagnostic.Value);
            AppendText(outMessage, " texels on its longer side; the limit is ");
            AppendNumber(outMessage, diagnostic.Limit);
            AppendText(outMessage, ". Cook the sheet with a smaller page extent, so it uses several pages.");
            return;
        case SpriteAtlasStatus::FrameOutsidePage:
            AppendText(outMessage, "Sprite frame ");
            AppendNumber(outMessage, diagnostic.Index);
            AppendText(outMessage, " reaches ");
            AppendNumber(outMessage, diagnostic.Value);
            AppendText(outMessage, " outside its atlas, which ends at ");
            AppendNumber(outMessage, diagnostic.Limit);
            AppendText(outMessage, ". Cook the atlas again from its sheet.");
            return;
        case SpriteAtlasStatus::FrameUnavailable:
            AppendText(outMessage, "Sprite frame ");
            AppendNumber(outMessage, diagnostic.Value);
            AppendText(outMessage, " is outside the atlas, which has frames 0 to ");
            AppendNumber(outMessage, diagnostic.Limit == 0 ? 0 : diagnostic.Limit - 1);
            AppendText(outMessage, ". Choose one of those frames, or cook a sheet with more cells.");
            return;
        case SpriteAtlasStatus::ClipUnavailable:
            AppendText(outMessage,
                       "The sprite atlas has no clip of that name. Add it to the atlas recipe and cook again.");
            return;
        case SpriteAtlasStatus::OutOfMemory:
            AppendText(outMessage, "Memory for the sprite atlas is unavailable. Close other work and retry.");
            return;
    }
}
} // namespace ludus::content::sprite_atlas
