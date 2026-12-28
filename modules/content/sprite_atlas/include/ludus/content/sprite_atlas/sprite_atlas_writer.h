#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/sprite_atlas/sprite_atlas.h>
#include <ludus/content/sprite_format/luspr.h>

#include <string_view>

/// @file
/// Deterministic LUSPR sprite atlas writer for cookers (Ludus::SpriteAtlasWriter).
///
/// Runtime code reads atlases with Ludus::SpriteAtlas and never needs to link this writer. See
/// docs/architecture/renderer-systems.md, "Atlas-backed sprites".
namespace ludus::content::sprite_atlas
{
/// A decoded source sheet: a grid of equal cells with its origin at the top-left corner.
struct SpriteSheet final
{
    /// Sheet width in texels; Columns whole cells.
    uint32 Width = 0;
    /// Sheet height in texels; Rows whole cells.
    uint32 Height = 0;
    /// Width * Height straight-alpha sRGB RGBA8 texels, top row first. Borrowed during the call.
    foundation::BorrowedView<const uint8> Texels;
    /// Cells across the sheet.
    uint32 Columns = 0;
    /// Cells down the sheet.
    uint32 Rows = 0;
    /// Leading row-major slots to cook, 1..Columns * Rows.
    uint32 FrameCount = 0;
};

/// Cook policy of one atlas.
struct SpriteCookOptions final
{
    /// Pivot column in texels from the cell's left edge, at most the cell width.
    uint32 PivotX = 0;
    /// Pivot row in texels from the cell's top edge, at most the cell height.
    uint32 PivotY = 0;
    /// Extruded texels on every side of a frame, within the format's gutter limits.
    uint32 GutterTexels = sprite_format::MIN_GUTTER_TEXELS;
    /// Largest page side; at most sprite_format::MAX_PAGE_EXTENT.
    uint32 MaxPageExtent = sprite_format::MAX_PAGE_EXTENT;
    /// Sample pages bilinearly; otherwise nearest.
    bool IsLinear = false;
    /// Store only each frame's visible texels.
    bool ShouldTrim = true;
    /// Named frame sequences over the cooked slots. Borrowed during the call.
    // Without its initializer, a caller that names only other options is warned about a missing field.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const SpriteClip> Clips{};
};

/// Space the cooked frames use, in texels.
struct SpriteCookReport final
{
    /// Pages written.
    uint32 PageCount = 0;
    /// Texels of all pages.
    uint64 PageTexels = 0;
    /// Texels of all frame rectangles with their gutters. Divide by PageTexels for the occupancy.
    uint64 PaddedTexels = 0;
    /// Texels of all frame rectangles; a sprite draws this many fragments per frame at scale one.
    uint64 FrameTexels = 0;
    /// Texels with nonzero coverage.
    uint64 VisibleTexels = 0;
};

/// @brief Cook a source sheet into one canonical LUSPR atlas.
///
/// Converts each cell to premultiplied sRGB-encoded texels, optionally trims it, packs the rectangles by height on
/// shelves in the smallest single page that holds them (or several pages of at most MaxPageExtent), and extrudes
/// their edges into the gutters. Equal inputs produce equal bytes.
/// @param sheet Source texels and grid.
/// @param options Cook policy.
/// @param outBytes Replaced with the encoded atlas on Ok; unchanged on failure.
/// @param outReport Replaced on Ok.
/// @param outDiagnostic Written only on failure; DescribeSpriteAtlasProblem explains it.
/// @return Ok; InvalidArgument for a sheet that is not whole cells or an option outside its range; LimitExceeded
/// for too many frames, clips or pages; OversizedPage for a page extent above the limit or too small for one cell;
/// FrameUnavailable for a clip past the last frame; Malformed for an invalid clip; OutOfMemory.
[[nodiscard]] SpriteAtlasStatus CookSpriteAtlas(const SpriteSheet& sheet,
                                                const SpriteCookOptions& options,
                                                foundation::Array<uint8>& outBytes,
                                                SpriteCookReport& outReport,
                                                SpriteAtlasDiagnostic& outDiagnostic) noexcept;
} // namespace ludus::content::sprite_atlas
