#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/voxel/voxel_grid.h>

#include <string_view>

/// @file
/// Hand-written voxel source (`.luvox.json`) parser of Ludus::ContentVoxel.
///
/// A voxel source is one JSON object:
///
///     {
///       "format": "ludus.voxel-source",
///       "version": 1,
///       "cellSizeMetres": 0.1,
///       "size": [16, 8, 16],
///       "palette": [
///         {"baseColor": [200, 180, 140], "roughness": 0.8},
///         {"baseColor": [255, 220, 120], "emission": 50}
///       ],
///       "boxes": [{"minimum": [0, 0, 0], "maximum": [16, 1, 16], "material": 1}],
///       "cells": [[3, 1, 4, 2]]
///     }
///
/// Palette entry i (from zero) defines index i + 1. Boxes fill the half-open cell range
/// [minimum, maximum); cells set one cell each as [x, y, z, material]. Every cell is assigned at
/// most once across boxes and cells, and unassigned cells are empty. The full schema, defaults and
/// rounding rules are in docs/modules/content/voxel.md, "Write a voxel source".
namespace ludus::content::voxel
{
/// Value of the source's "format" field.
inline constexpr std::string_view VOXEL_SOURCE_FORMAT = "ludus.voxel-source";
/// Version 1 of the voxel source schema.
inline constexpr uint32 VOXEL_SOURCE_VERSION_1 = 1;

/// Largest admitted source text in bytes (encoded-input ceiling).
inline constexpr usize MAX_VOXEL_SOURCE_BYTES = usize{4} << 20;
/// Most entries in a source's "boxes" list.
inline constexpr uint32 MAX_VOXEL_SOURCE_BOXES = uint32{1} << 16;
/// Most entries in a source's "cells" list.
inline constexpr uint32 MAX_VOXEL_SOURCE_CELLS = uint32{1} << 18;

/// @brief Parse a voxel source into a valid grid.
///
/// Rejects malformed JSON, duplicate keys, unknown fields, wrong types, values out of range,
/// a palette index above the palette size, and a cell assigned twice. Roughness and metallic
/// round to the nearest 8-bit unorm code and the cell size to the nearest micrometre; the
/// emission converts to binary32 with round-to-nearest. The result is independent of host.
/// @param text UTF-8 JSON text of at most MAX_VOXEL_SOURCE_BYTES bytes.
/// @param outGrid Receives the grid on success; unchanged on failure.
/// @return Success, or the first failure with its field and, where known, byte offset or entry index.
[[nodiscard]] VoxelResult TryParseVoxelSource(std::string_view text, VoxelGrid& outGrid) noexcept;
} // namespace ludus::content::voxel
