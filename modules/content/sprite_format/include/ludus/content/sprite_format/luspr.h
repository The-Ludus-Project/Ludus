#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/sprite_format/limits.h>

#include <string_view>

/// @file
/// LUSPR cooked sprite atlas format (Ludus::SpriteFormat).
///
/// This header is the single wire contract between the sprite cooker (Ludus::SpriteAtlasWriter) and the validating
/// runtime reader (Ludus::SpriteAtlas). It is owned by neither side and depends on nothing but FoundationBase. The
/// design is in docs/architecture/renderer-systems.md, "Atlas-backed sprites".
///
/// An atlas is little-endian and tightly packed, in this order:
///
/// 1. A HEADER_BYTES header.
/// 2. PageCount page records (PAGE_RECORD_BYTES each).
/// 3. FrameCount frame records (FRAME_RECORD_BYTES each) in authored slot order.
/// 4. ClipCount clip records (CLIP_RECORD_BYTES each).
/// 5. The pages' texels in page order, without gaps: rows top to bottom, TEXEL_BYTES per texel.
///
/// - A texel is RGBA8. RGB is the sRGB encoding of linear colour multiplied by coverage; A is linear coverage. A
///   renderer samples pages through an sRGB view, so decoding precedes filtering and a transparent edge cannot add
///   its hidden colour.
/// - Slots are zero-based and row-major over the source sheet, whose origin is its top-left corner.
/// - A frame record stores the atlas rectangle that is drawn and that rectangle's offset inside the source cell. An
///   untrimmed atlas stores whole cells with zero offsets. A trimmed atlas stores the visible texels, grown by one
///   texel inside the cell when the filter is Linear; a frame without visible texels is empty (zero extent).
/// - The gutter around a frame's rectangle repeats its edge texels, so filtering across the edge reads the frame.
/// - NormalPageCount is reserved and zero in version 1. A later version can store tangent-space normal pages with the
///   colour pages' extents and frame rectangles; docs/architecture/renderer-systems.md records that decision.
namespace ludus::content::sprite_format
{
using foundation::uint16;
using foundation::uint64;
using foundation::uint8;

/// Eight-byte file magic, including the trailing NUL.
inline constexpr std::string_view MAGIC{"LUSPR01\0", 8};
/// Version 1: the first sprite atlas layout.
inline constexpr uint32 FORMAT_VERSION_1 = 1;
/// Version produced by the current cooker.
inline constexpr uint32 CURRENT_FORMAT_VERSION = FORMAT_VERSION_1;

/// Header flag: frame rectangles are trimmed to their visible texels.
inline constexpr uint32 FLAG_TRIMMED = 1;
/// Filter field value: nearest texel.
inline constexpr uint32 FILTER_NEAREST = 0;
/// Filter field value: bilinear.
inline constexpr uint32 FILTER_LINEAR = 1;
/// Clip flag: playback returns to the first frame after the last.
inline constexpr uint32 CLIP_FLAG_LOOP = 1;
/// Bytes in one RGBA8 texel.
inline constexpr usize TEXEL_BYTES = 4;
/// Clip name field width: the name and at least one zero byte.
inline constexpr usize CLIP_NAME_FIELD_BYTES = MAX_CLIP_NAME_BYTES + 1;

/// Header field: MAGIC.size() bytes.
inline constexpr usize MAGIC_OFFSET = 0;
/// Header field: uint32 format version.
inline constexpr usize FORMAT_VERSION_OFFSET = MAGIC_OFFSET + MAGIC.size();
/// Header field: uint32 FLAG_* bits; other bits are zero.
inline constexpr usize FLAGS_OFFSET = FORMAT_VERSION_OFFSET + sizeof(uint32);
/// Header field: uint32 FILTER_*.
inline constexpr usize FILTER_OFFSET = FLAGS_OFFSET + sizeof(uint32);
/// Header field: uint32 gutter texels on every side of a frame rectangle.
inline constexpr usize GUTTER_OFFSET = FILTER_OFFSET + sizeof(uint32);
/// Header field: uint32 source cell width in texels.
inline constexpr usize CELL_WIDTH_OFFSET = GUTTER_OFFSET + sizeof(uint32);
/// Header field: uint32 source cell height in texels.
inline constexpr usize CELL_HEIGHT_OFFSET = CELL_WIDTH_OFFSET + sizeof(uint32);
/// Header field: uint32 pivot column in texels from the cell's left edge, at most the cell width.
inline constexpr usize PIVOT_X_OFFSET = CELL_HEIGHT_OFFSET + sizeof(uint32);
/// Header field: uint32 pivot row in texels from the cell's top edge, at most the cell height.
inline constexpr usize PIVOT_Y_OFFSET = PIVOT_X_OFFSET + sizeof(uint32);
/// Header field: uint32 source sheet columns.
inline constexpr usize COLUMNS_OFFSET = PIVOT_Y_OFFSET + sizeof(uint32);
/// Header field: uint32 source sheet rows.
inline constexpr usize ROWS_OFFSET = COLUMNS_OFFSET + sizeof(uint32);
/// Header field: uint32 page record count.
inline constexpr usize PAGE_COUNT_OFFSET = ROWS_OFFSET + sizeof(uint32);
/// Header field: uint32 frame record count, at most columns times rows.
inline constexpr usize FRAME_COUNT_OFFSET = PAGE_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint32 clip record count.
inline constexpr usize CLIP_COUNT_OFFSET = FRAME_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint32 reserved normal page count, zero in version 1.
inline constexpr usize NORMAL_PAGE_COUNT_OFFSET = CLIP_COUNT_OFFSET + sizeof(uint32);
/// Header size; the page table starts here.
inline constexpr usize HEADER_BYTES = NORMAL_PAGE_COUNT_OFFSET + sizeof(uint32);

/// Page field: uint32 width in texels.
inline constexpr usize PAGE_WIDTH_FIELD = 0;
/// Page field: uint32 height in texels.
inline constexpr usize PAGE_HEIGHT_FIELD = PAGE_WIDTH_FIELD + sizeof(uint32);
/// Size of one page record.
inline constexpr usize PAGE_RECORD_BYTES = PAGE_HEIGHT_FIELD + sizeof(uint32);

/// Frame field: uint16 page index.
inline constexpr usize FRAME_PAGE_FIELD = 0;
/// Frame field: uint16 left texel of the rectangle in the page, inside its gutter.
inline constexpr usize FRAME_X_FIELD = FRAME_PAGE_FIELD + sizeof(uint16);
/// Frame field: uint16 top texel of the rectangle in the page, inside its gutter.
inline constexpr usize FRAME_Y_FIELD = FRAME_X_FIELD + sizeof(uint16);
/// Frame field: uint16 rectangle width in texels.
inline constexpr usize FRAME_WIDTH_FIELD = FRAME_Y_FIELD + sizeof(uint16);
/// Frame field: uint16 rectangle height in texels.
inline constexpr usize FRAME_HEIGHT_FIELD = FRAME_WIDTH_FIELD + sizeof(uint16);
/// Frame field: uint16 column of the rectangle's left texel in the source cell.
inline constexpr usize FRAME_OFFSET_X_FIELD = FRAME_HEIGHT_FIELD + sizeof(uint16);
/// Frame field: uint16 row of the rectangle's top texel in the source cell.
inline constexpr usize FRAME_OFFSET_Y_FIELD = FRAME_OFFSET_X_FIELD + sizeof(uint16);
/// Size of one frame record.
inline constexpr usize FRAME_RECORD_BYTES = FRAME_OFFSET_Y_FIELD + sizeof(uint16);

/// Clip field: CLIP_NAME_FIELD_BYTES of lower-case letters, digits and hyphens, zero padded and unique.
inline constexpr usize CLIP_NAME_FIELD = 0;
/// Clip field: uint32 first frame slot.
inline constexpr usize CLIP_FIRST_FRAME_FIELD = CLIP_NAME_FIELD + CLIP_NAME_FIELD_BYTES;
/// Clip field: uint32 frame count, at least one.
inline constexpr usize CLIP_FRAME_COUNT_FIELD = CLIP_FIRST_FRAME_FIELD + sizeof(uint32);
/// Clip field: uint64 nonzero duration of each frame in nanoseconds.
inline constexpr usize CLIP_FRAME_NANOSECONDS_FIELD = CLIP_FRAME_COUNT_FIELD + sizeof(uint32);
/// Clip field: uint32 CLIP_FLAG_* bits; other bits are zero.
inline constexpr usize CLIP_FLAGS_FIELD = CLIP_FRAME_NANOSECONDS_FIELD + sizeof(uint64);
/// Size of one clip record.
inline constexpr usize CLIP_RECORD_BYTES = CLIP_FLAGS_FIELD + sizeof(uint32);

/// Largest admitted atlas in bytes.
inline constexpr usize MAX_ATLAS_BYTES =
    HEADER_BYTES + usize{MAX_PAGES} * PAGE_RECORD_BYTES + usize{MAX_FRAMES} * FRAME_RECORD_BYTES +
    usize{MAX_CLIPS} * CLIP_RECORD_BYTES +
    usize{MAX_PAGES} * usize{MAX_PAGE_EXTENT} * usize{MAX_PAGE_EXTENT} * TEXEL_BYTES;

/// Byte count every supported target can address, including 32-bit WebAssembly.
inline constexpr usize MAX_ADDRESSABLE_BYTES = usize{1} << 31;
/// First value that a uint16 frame field cannot store.
inline constexpr usize FRAME_FIELD_VALUE_COUNT = usize{1} << 16;

// tests/sprite_format_tests.cpp pins the version 1 field offsets and record widths.
static_assert(MAX_ATLAS_BYTES < MAX_ADDRESSABLE_BYTES, "sprite atlases must be addressable on 32-bit targets");
static_assert(MAX_PAGE_EXTENT < FRAME_FIELD_VALUE_COUNT, "frame rectangles are stored in 16 bits");
} // namespace ludus::content::sprite_format
