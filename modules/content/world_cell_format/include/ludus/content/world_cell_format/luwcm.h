#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/world_cell_format/limits.h>

#include <string_view>

/// @file
/// LUWCM World cell manifest format (Ludus::WorldCellFormat).
///
/// This header is the single wire contract between the World cell cooker and the
/// validating reader (Ludus::WorldCells). It is owned by neither side and depends
/// on nothing but FoundationBase. The design is in
/// docs/architecture/world-partition.md, "Cooked cell manifest".
///
/// A manifest is little-endian and tightly packed, in this order:
///
///   1. A HEADER_BYTES header: magic, versions, the partition that addressed the
///      cells, the table counts, the content of the always-loaded set and digests.
///   2. StringCount string records (STRING_RECORD_BYTES each), strictly
///      increasing by unsigned bytes. Other records name a string by index.
///   3. CellCount cell records (CELL_RECORD_BYTES each), ordered by Z then X.
///   4. ObjectCount object records (OBJECT_RECORD_BYTES each), ordered by ID.
///   5. EntryCount cell entries (ENTRY_RECORD_BYTES each) in contiguous cell runs,
///      ordered by object index within a cell.
///   6. ReferenceCount references (REFERENCE_RECORD_BYTES each) in contiguous
///      object runs, ordered by relation, target then kind within an object.
///   7. DependencyCount dependencies (DEPENDENCY_RECORD_BYTES each), ordered by ID.
///   8. ObjectUseCount then CellUseCount dependency uses (USE_RECORD_BYTES each) in
///      contiguous object and cell runs, ordered by dependency index within a run.
///   9. StringBytes bytes of string data, in string order without gaps.
///
/// Every field is serialized individually at the offsets below, which are derived
/// from field widths rather than host structs, so host endianness and padding
/// never reach files. Signed fields are two's complement and float64 fields are
/// IEEE binary64 bit patterns, always finite.
///
/// Rules every version 1 manifest satisfies:
///
/// - A cell stores its own horizontal bounds [Minimum, Maximum), in metres in the
///   World root frame. Consumers select cells by these bounds, not by grid
///   arithmetic, so a manifest from another partition needs no other reader.
/// - Every object placed in cells has one owner cell, holds one Owned entry there,
///   and may hold Intersects or Required entries in other cells. An object with
///   several entries still activates once.
/// - An always-loaded object has no owner cell and no entry.
/// - If a cell holds an object, it also holds every object that object requires,
///   except always-loaded ones. Always-loaded objects require only always-loaded
///   ones. A cell's entries are therefore a complete activation set.
/// - A cell's dependency uses are the union over its entries. An always-loaded
///   object's dependencies are counted by the header, not by cells.
/// - A cell identity covers the content of that cell and names objects and
///   dependencies by ID, never by table index, so an unrelated edit keeps it.
namespace ludus::content::world_cell_format
{
using foundation::float64;
using foundation::int32;
using foundation::uint32;
using foundation::uint64;

/// Eight-byte file magic, including the trailing NUL.
inline constexpr std::string_view MAGIC{"LUWCM01\0", 8};
/// Version 1: the first manifest layout.
inline constexpr uint32 FORMAT_VERSION_1 = 1;
/// Version produced by the current encoder.
inline constexpr uint32 CURRENT_FORMAT_VERSION = FORMAT_VERSION_1;

/// Width of every digest and content key (SHA-256).
inline constexpr usize DIGEST_BYTES = 32;
/// Values that describe one partition strategy's configuration.
inline constexpr usize PARTITION_PARAMETER_COUNT = 4;
/// Axes of one position: X, Y then Z.
inline constexpr usize POSITION_AXIS_COUNT = 3;
/// Index stored where a record names no cell or object.
inline constexpr uint32 NO_INDEX = 0xffffffffU;

/// Partition kind 1: a regular planar grid. Parameters are cell size X, cell size Z, origin X, origin Z in metres.
inline constexpr uint32 PARTITION_REGULAR_GRID = 1;
/// First partition kind available to strategies the engine does not own.
inline constexpr uint32 FIRST_CUSTOM_PARTITION = uint32{1} << 16;

/// Object residency: the object belongs to cells.
inline constexpr uint32 RESIDENCY_CELL = 0;
/// Residency: always loaded because the object has no bounded location or carries whole-World state.
inline constexpr uint32 RESIDENCY_WORLD_WIDE = 1;
/// Residency: always loaded because the author pinned the object.
inline constexpr uint32 RESIDENCY_PINNED = 2;
/// Residency: always loaded because an always-loaded object requires this one.
inline constexpr uint32 RESIDENCY_REQUIRED_BY_ALWAYS_LOADED = 3;
/// Residency values; stored values are below this.
inline constexpr uint32 RESIDENCY_COUNT = 4;

/// Entry flag: this cell is the object's owner cell.
inline constexpr uint32 ENTRY_OWNED = 1U << 0U;
/// Entry flag: the object's bounds intersect this cell.
inline constexpr uint32 ENTRY_INTERSECTS = 1U << 1U;
/// Entry flag: another entry of this cell requires the object.
inline constexpr uint32 ENTRY_REQUIRED = 1U << 2U;
/// Every known entry flag.
inline constexpr uint32 ENTRY_FLAGS = ENTRY_OWNED | ENTRY_INTERSECTS | ENTRY_REQUIRED;

/// Reference kind: the target must be active whenever the object is.
inline constexpr uint32 REFERENCE_REQUIRED = 0;
/// Reference kind: the target exists in this World and may be inactive; consumers resolve it by ID.
inline constexpr uint32 REFERENCE_SYMBOLIC = 1;
/// Reference kind: the target is outside this World and is preserved without being resolved.
inline constexpr uint32 REFERENCE_EXTERNAL = 2;
/// Reference kinds; stored values are below this.
inline constexpr uint32 REFERENCE_KIND_COUNT = 3;

/// Dependency level: activation waits for it (Entities and Collision).
inline constexpr uint32 LEVEL_REQUIRED = 0;
/// Dependency level: activation does not wait for it (Visual).
inline constexpr uint32 LEVEL_OPTIONAL = 1;
/// Dependency levels; stored values are below this.
inline constexpr uint32 LEVEL_COUNT = 2;

/// Header field: MAGIC.size() bytes.
inline constexpr usize MAGIC_OFFSET = 0;
/// Header field: uint32 format version.
inline constexpr usize FORMAT_VERSION_OFFSET = MAGIC_OFFSET + MAGIC.size();
/// Header field: uint32 nonzero generator version; changes when cook output changes for unchanged inputs.
inline constexpr usize GENERATOR_VERSION_OFFSET = FORMAT_VERSION_OFFSET + sizeof(uint32);
/// Header field: uint32 nonzero partition kind.
inline constexpr usize PARTITION_KIND_OFFSET = GENERATOR_VERSION_OFFSET + sizeof(uint32);
/// Header field: uint32 nonzero version of the partition's addressing rules.
inline constexpr usize PARTITION_VERSION_OFFSET = PARTITION_KIND_OFFSET + sizeof(uint32);
/// Header field: PARTITION_PARAMETER_COUNT float64 values whose meaning the partition kind defines.
inline constexpr usize PARTITION_PARAMETERS_OFFSET = PARTITION_VERSION_OFFSET + sizeof(uint32);
/// Header field: uint32 string index of the World ID.
inline constexpr usize WORLD_ID_OFFSET = PARTITION_PARAMETERS_OFFSET + PARTITION_PARAMETER_COUNT * sizeof(float64);
/// Header field: uint32 string count.
inline constexpr usize STRING_COUNT_OFFSET = WORLD_ID_OFFSET + sizeof(uint32);
/// Header field: uint32 cell count.
inline constexpr usize CELL_COUNT_OFFSET = STRING_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint32 object count.
inline constexpr usize OBJECT_COUNT_OFFSET = CELL_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint32 cell entry count.
inline constexpr usize ENTRY_COUNT_OFFSET = OBJECT_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint32 reference count.
inline constexpr usize REFERENCE_COUNT_OFFSET = ENTRY_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint32 dependency count.
inline constexpr usize DEPENDENCY_COUNT_OFFSET = REFERENCE_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint32 object dependency use count.
inline constexpr usize OBJECT_USE_COUNT_OFFSET = DEPENDENCY_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint32 cell dependency use count.
inline constexpr usize CELL_USE_COUNT_OFFSET = OBJECT_USE_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint32 bytes of string data.
inline constexpr usize STRING_BYTES_OFFSET = CELL_USE_COUNT_OFFSET + sizeof(uint32);
/// Header field: uint64 bytes of Required dependencies of the always-loaded objects, each counted once.
inline constexpr usize ALWAYS_LOADED_REQUIRED_BYTES_OFFSET = STRING_BYTES_OFFSET + sizeof(uint32);
/// Header field: uint64 bytes of Optional dependencies of the always-loaded objects, each counted once.
inline constexpr usize ALWAYS_LOADED_OPTIONAL_BYTES_OFFSET = ALWAYS_LOADED_REQUIRED_BYTES_OFFSET + sizeof(uint64);
/// Header field: DIGEST_BYTES identifying the always-loaded objects and their dependencies.
inline constexpr usize ALWAYS_LOADED_IDENTITY_OFFSET = ALWAYS_LOADED_OPTIONAL_BYTES_OFFSET + sizeof(uint64);
/// Header field: DIGEST_BYTES identifying every cook input, independent of source object order.
inline constexpr usize SOURCE_DIGEST_OFFSET = ALWAYS_LOADED_IDENTITY_OFFSET + DIGEST_BYTES;
/// Header field: DIGEST_BYTES over every other byte of the manifest: the header before this field, then the tables.
inline constexpr usize CONTENT_DIGEST_OFFSET = SOURCE_DIGEST_OFFSET + DIGEST_BYTES;
/// Header size; the string table starts here.
inline constexpr usize HEADER_BYTES = CONTENT_DIGEST_OFFSET + DIGEST_BYTES;

/// String field: uint32 offset one past the string's last byte in the string data.
inline constexpr usize STRING_END_FIELD = 0;
/// Size of one string record.
inline constexpr usize STRING_RECORD_BYTES = STRING_END_FIELD + sizeof(uint32);

/// Cell field: int32 cell address X.
inline constexpr usize CELL_X_FIELD = 0;
/// Cell field: int32 cell address Z.
inline constexpr usize CELL_Z_FIELD = CELL_X_FIELD + sizeof(int32);
/// Cell field: float64 inclusive minimum X in metres.
inline constexpr usize CELL_MINIMUM_X_FIELD = CELL_Z_FIELD + sizeof(int32);
/// Cell field: float64 inclusive minimum Z in metres.
inline constexpr usize CELL_MINIMUM_Z_FIELD = CELL_MINIMUM_X_FIELD + sizeof(float64);
/// Cell field: float64 exclusive maximum X in metres.
inline constexpr usize CELL_MAXIMUM_X_FIELD = CELL_MINIMUM_Z_FIELD + sizeof(float64);
/// Cell field: float64 exclusive maximum Z in metres.
inline constexpr usize CELL_MAXIMUM_Z_FIELD = CELL_MAXIMUM_X_FIELD + sizeof(float64);
/// Cell field: uint32 index of the cell's first entry.
inline constexpr usize CELL_FIRST_ENTRY_FIELD = CELL_MAXIMUM_Z_FIELD + sizeof(float64);
/// Cell field: uint32 nonzero entry count.
inline constexpr usize CELL_ENTRY_COUNT_FIELD = CELL_FIRST_ENTRY_FIELD + sizeof(uint32);
/// Cell field: uint32 index of the cell's first dependency use in the cell use table.
inline constexpr usize CELL_FIRST_USE_FIELD = CELL_ENTRY_COUNT_FIELD + sizeof(uint32);
/// Cell field: uint32 dependency use count.
inline constexpr usize CELL_USE_COUNT_FIELD = CELL_FIRST_USE_FIELD + sizeof(uint32);
/// Cell field: uint64 bytes of the cell's Required dependencies.
inline constexpr usize CELL_REQUIRED_BYTES_FIELD = CELL_USE_COUNT_FIELD + sizeof(uint32);
/// Cell field: uint64 bytes of the cell's Optional dependencies.
inline constexpr usize CELL_OPTIONAL_BYTES_FIELD = CELL_REQUIRED_BYTES_FIELD + sizeof(uint64);
/// Cell field: DIGEST_BYTES cell identity.
inline constexpr usize CELL_IDENTITY_FIELD = CELL_OPTIONAL_BYTES_FIELD + sizeof(uint64);
/// Size of one cell record.
inline constexpr usize CELL_RECORD_BYTES = CELL_IDENTITY_FIELD + DIGEST_BYTES;

/// Object field: uint32 string index of the object ID, strictly increasing across the table.
inline constexpr usize OBJECT_ID_FIELD = 0;
/// Object field: uint32 residency.
inline constexpr usize OBJECT_RESIDENCY_FIELD = OBJECT_ID_FIELD + sizeof(uint32);
/// Object field: uint32 cell index of the owner, or NO_INDEX when always loaded.
inline constexpr usize OBJECT_OWNER_CELL_FIELD = OBJECT_RESIDENCY_FIELD + sizeof(uint32);
/// Object field: uint32 object index of the dependency group's anchor; an always-loaded object names itself.
inline constexpr usize OBJECT_ANCHOR_FIELD = OBJECT_OWNER_CELL_FIELD + sizeof(uint32);
/// Object field: uint32 index of the object's first reference.
inline constexpr usize OBJECT_FIRST_REFERENCE_FIELD = OBJECT_ANCHOR_FIELD + sizeof(uint32);
/// Object field: uint32 reference count.
inline constexpr usize OBJECT_REFERENCE_COUNT_FIELD = OBJECT_FIRST_REFERENCE_FIELD + sizeof(uint32);
/// Object field: uint32 index of the object's first dependency use in the object use table.
inline constexpr usize OBJECT_FIRST_USE_FIELD = OBJECT_REFERENCE_COUNT_FIELD + sizeof(uint32);
/// Object field: uint32 dependency use count.
inline constexpr usize OBJECT_USE_COUNT_FIELD = OBJECT_FIRST_USE_FIELD + sizeof(uint32);
/// Object field: three float64 pivot coordinates in metres, in the World root frame.
inline constexpr usize OBJECT_PIVOT_FIELD = OBJECT_USE_COUNT_FIELD + sizeof(uint32);
/// Object field: three float64 minimum bounds in metres; zero when the object has no bounded location.
inline constexpr usize OBJECT_MINIMUM_FIELD = OBJECT_PIVOT_FIELD + POSITION_AXIS_COUNT * sizeof(float64);
/// Object field: three float64 maximum bounds in metres, inclusive.
inline constexpr usize OBJECT_MAXIMUM_FIELD = OBJECT_MINIMUM_FIELD + POSITION_AXIS_COUNT * sizeof(float64);
/// Object field: DIGEST_BYTES identifying the object's authored state.
inline constexpr usize OBJECT_SOURCE_DIGEST_FIELD = OBJECT_MAXIMUM_FIELD + POSITION_AXIS_COUNT * sizeof(float64);
/// Size of one object record.
inline constexpr usize OBJECT_RECORD_BYTES = OBJECT_SOURCE_DIGEST_FIELD + DIGEST_BYTES;

/// Entry field: uint32 object index, strictly increasing within a cell.
inline constexpr usize ENTRY_OBJECT_FIELD = 0;
/// Entry field: uint32 nonzero ENTRY_FLAGS.
inline constexpr usize ENTRY_FLAGS_FIELD = ENTRY_OBJECT_FIELD + sizeof(uint32);
/// Size of one cell entry.
inline constexpr usize ENTRY_RECORD_BYTES = ENTRY_FLAGS_FIELD + sizeof(uint32);

/// Reference field: uint32 string index of the relation, for example "light.fixtureMesh".
inline constexpr usize REFERENCE_RELATION_FIELD = 0;
/// Reference field: uint32 string index of the target ID.
inline constexpr usize REFERENCE_TARGET_FIELD = REFERENCE_RELATION_FIELD + sizeof(uint32);
/// Reference field: uint32 reference kind.
inline constexpr usize REFERENCE_KIND_FIELD = REFERENCE_TARGET_FIELD + sizeof(uint32);
/// Reference field: uint32 object index of the target, or NO_INDEX for an external reference.
inline constexpr usize REFERENCE_OBJECT_FIELD = REFERENCE_KIND_FIELD + sizeof(uint32);
/// Size of one reference record.
inline constexpr usize REFERENCE_RECORD_BYTES = REFERENCE_OBJECT_FIELD + sizeof(uint32);

/// Dependency field: uint32 string index of the content ID, strictly increasing across the table.
inline constexpr usize DEPENDENCY_ID_FIELD = 0;
/// Dependency field: uint32 string index of the content kind, for example "mesh".
inline constexpr usize DEPENDENCY_KIND_FIELD = DEPENDENCY_ID_FIELD + sizeof(uint32);
/// Dependency field: uint64 stored bytes.
inline constexpr usize DEPENDENCY_BYTES_FIELD = DEPENDENCY_KIND_FIELD + sizeof(uint32);
/// Dependency field: DIGEST_BYTES immutable content key.
inline constexpr usize DEPENDENCY_KEY_FIELD = DEPENDENCY_BYTES_FIELD + sizeof(uint64);
/// Size of one dependency record.
inline constexpr usize DEPENDENCY_RECORD_BYTES = DEPENDENCY_KEY_FIELD + DIGEST_BYTES;

/// Use field: uint32 dependency index, strictly increasing within a run.
inline constexpr usize USE_DEPENDENCY_FIELD = 0;
/// Use field: uint32 dependency level.
inline constexpr usize USE_LEVEL_FIELD = USE_DEPENDENCY_FIELD + sizeof(uint32);
/// Size of one dependency use.
inline constexpr usize USE_RECORD_BYTES = USE_LEVEL_FIELD + sizeof(uint32);

// tests/world_cell_format_tests.cpp pins the version 1 field offsets and record widths.
} // namespace ludus::content::world_cell_format
