#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::content::scene_format
{
/// Built-in World opt-in for shipping the saved centroid bake through Engine Raster.
inline constexpr char WORLD_COOKED_LIGHTING[] = "shipBakedLighting";

/// Little-endian tag for the cooked World lighting section ("LUWL").
inline constexpr foundation::uint32 COOKED_WORLD_LIGHTING_MAGIC = 0x4c57554c;
/// Section schema version. Integers and binary32 fields are little-endian. The section contains:
/// tag, version, lighting profile version, manifest SHA-256, object count, selected light count;
/// selected light IDs (u64); one chart per object in scene order (u64 ID, u32 width and height,
/// three scale values, tightly packed linear RGBA8 texels); atlas width and height; when nonempty,
/// grid origin (three values), spacing, three u32 axis counts, scale and tightly packed linear RGBA8
/// atlas texels. A zero-sized chart marks a probe receiver. A SHA-256 of the preceding section
/// bytes closes the section. The manifest digest covers the exact JSON bytes before the line feed.
inline constexpr foundation::uint32 COOKED_WORLD_LIGHTING_VERSION = 1;
/// Byte size of each SHA-256 in the lighting section.
inline constexpr foundation::usize COOKED_WORLD_LIGHTING_DIGEST_BYTES = 32;
/// Maximum encoded lighting section size, independently of the LUSCN and manifest limits.
inline constexpr foundation::usize MAX_COOKED_WORLD_LIGHTING_BYTES = foundation::usize{128} * 1024 * 1024;
} // namespace ludus::content::scene_format
