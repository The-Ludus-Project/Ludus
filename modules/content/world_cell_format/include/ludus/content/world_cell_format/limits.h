#pragma once

#include <ludus/foundation/base/types.h>

/// @file
/// Admission limits for LUWCM World cell manifests (Ludus::WorldCellFormat).
///
/// These constants are the single owner of cell manifest admission policy. The
/// cooker, the encoder and the validating reader reuse them, and a runtime
/// profile may only lower the byte ceiling it passes to the reader. How many
/// cells one dependency group may span is a cook setting, and how much a cell may
/// load at runtime belongs to the World budgets; neither is set here.
namespace ludus::content::world_cell_format
{
using foundation::uint32;
using foundation::usize;

/// Most cells in one manifest.
inline constexpr uint32 MAX_CELLS = uint32{1} << 18;
/// Most objects in one manifest.
inline constexpr uint32 MAX_OBJECTS = uint32{1} << 20;
/// Most cell entries: the activation sets of every cell added up.
inline constexpr uint32 MAX_ENTRIES = uint32{1} << 22;
/// Most object references.
inline constexpr uint32 MAX_REFERENCES = uint32{1} << 22;
/// Most distinct content dependencies.
inline constexpr uint32 MAX_DEPENDENCIES = uint32{1} << 20;
/// Most dependency uses, for the object table and for the cell table separately.
inline constexpr uint32 MAX_DEPENDENCY_USES = uint32{1} << 22;
/// Most distinct strings: IDs, relations and dependency kinds.
inline constexpr uint32 MAX_STRINGS = uint32{1} << 22;
/// Longest string in bytes; the capacity of a content resource path.
inline constexpr uint32 MAX_STRING_BYTES = 1024;
/// Largest admitted manifest in bytes; addressable on every target, including 32-bit WebAssembly.
inline constexpr usize MAX_MANIFEST_BYTES = usize{1} << 28;
} // namespace ludus::content::world_cell_format
