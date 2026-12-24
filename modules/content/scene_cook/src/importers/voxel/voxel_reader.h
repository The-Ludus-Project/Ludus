#pragma once

// Voxel asset reader into SceneIR (voxel-chunk-mesh-v1): a MagicaVoxel .vox file or a hand-written voxel
// source (.luvox.json) becomes the exposed faces of its chunks, one mesh per palette entry in use.
// Ludus::ContentVoxel parses the files and builds the chunk meshes; this front-end only maps the palette
// and the triangles onto the IR. See docs/development/best-effort-scene-import.md, "Voxel mapping".

#include "../import_diagnostics.h"
#include "../scene_ir.h"

#include <ludus/content/scene_cook/scene_cook.h>
#include <ludus/content/voxel/magica_voxel.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/foundation/math/scalar.hpp>

#include <span>
#include <string_view>

namespace ludus::content::scene_cook::importers::voxel_asset
{
/// Largest admitted entry file: the larger of the two formats' own document limits.
inline constexpr usize MAX_ENTRY_BYTES = math::Max(voxel::MAX_MAGICA_VOXEL_BYTES, voxel::MAX_VOXEL_SOURCE_BYTES);
/// File name extension of a MagicaVoxel file.
inline constexpr std::string_view MAGICA_VOXEL_EXTENSION = ".vox";
/// File name extension of a hand-written voxel source.
inline constexpr std::string_view VOXEL_SOURCE_EXTENSION = ".luvox.json";
/// Cell edge given to MagicaVoxel files, which carry no scale: one decimetre.
inline constexpr uint32 DEFAULT_MAGICA_VOXEL_CELL_SIZE_MICROMETRES = 100000;

/// True when the leading bytes of a file carry the MagicaVoxel magic.
[[nodiscard]] bool IsMagicaVoxelPrefix(std::string_view prefix) noexcept;

/// True when the leading bytes of a JSON document name the voxel source format, in any member order.
[[nodiscard]] bool IsVoxelSourcePrefix(std::string_view prefix) noexcept;

/// Read a voxel entry file into outScene.
/// @param entryBytes Complete entry file; the MagicaVoxel magic selects .vox, anything else is a voxel source.
/// @param entryName Root-relative name recorded for the entry.
/// @param outScene Replaced. Positions stay in cells with the grid's minimum corner at the origin; each
/// shape's transform scales them to metres, so a corner shared by two chunks cooks to one position.
/// SceneIr::Voxels records the grid.
/// @param inoutLog Receives the parse failure and the assumptions made for .vox files.
/// @param cancelOrNull Optional hook polled per chunk.
/// @return Ok; Invalid when the file is not a valid voxel asset, has no filled cell or cannot fit the
/// import bundle limit; Cancelled; OutOfMemory.
[[nodiscard]] Status ReadScene(std::span<const uint8> entryBytes,
                               std::string_view entryName,
                               SceneIr& outScene,
                               DiagnosticLog& inoutLog,
                               const Cancellation* cancelOrNull = nullptr) noexcept;
} // namespace ludus::content::scene_cook::importers::voxel_asset
