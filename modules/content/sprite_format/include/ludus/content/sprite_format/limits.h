#pragma once

#include <ludus/foundation/base/types.h>

/// @file
/// Admission limits for LUSPR cooked sprite atlases (Ludus::SpriteFormat).
///
/// These constants are the single owner of sprite atlas admission policy (docs/architecture/content-resources.md,
/// "Limit ownership"). The cooker, the validating reader and the renderer adapter reuse them. The texel ceiling
/// bounds decoded GPU memory; the encoded file adds only its tables.
namespace ludus::content::sprite_format
{
using foundation::uint32;
using foundation::usize;

/// Largest page side in texels, a size every supported GPU backend creates.
inline constexpr uint32 MAX_PAGE_EXTENT = 2048;
/// Most pages in one atlas; the renderer binds each as one overlay page.
inline constexpr uint32 MAX_PAGES = 8;
/// Most frames in one atlas.
inline constexpr uint32 MAX_FRAMES = 1024;
/// Most named clips in one atlas.
inline constexpr uint32 MAX_CLIPS = 64;
/// Longest clip name in bytes, excluding its zero padding.
inline constexpr usize MAX_CLIP_NAME_BYTES = 31;
/// Largest source cell side in texels. A cell and its gutters always fit one page.
inline constexpr uint32 MAX_CELL_EXTENT = 1024;
/// Widest gutter around a frame, in texels.
inline constexpr uint32 MAX_GUTTER_TEXELS = 16;
/// Narrowest gutter. Bilinear magnification reads at most half a texel beyond a frame, and version 1 has no mips.
inline constexpr uint32 MIN_GUTTER_TEXELS = 1;

static_assert(MAX_CELL_EXTENT + 2 * MAX_GUTTER_TEXELS <= MAX_PAGE_EXTENT, "every admitted cell fits one page");
} // namespace ludus::content::sprite_format
