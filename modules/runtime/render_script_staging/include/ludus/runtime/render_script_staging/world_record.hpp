#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/render_script_staging/staging.hpp>

namespace ludus::runtime::render_script_staging
{
/// Maximum lanes in one LUSL vector.
inline constexpr usize MAX_VECTOR_LANES = 4;

/// A field of a generated PackedWords layout. Offsets exclude the record base.
struct WorldRecordField
{
    BorrowedView<const char> Name; ///< Case-sensitive LUSL member.
    ValueType Type{};              ///< Scalar representation of each lane.
    usize Lanes = 0;               ///< One for scalars, up to MAX_VECTOR_LANES for vectors.
    usize Offset = 0;              ///< Reflected byte offset of the first lane.
};

/// Generated identity of a resource, declaration, field layout, capacity and cooked target.
struct WorldRecordKey
{
    content::render_graph_format::ShaderTarget Target{};                       ///< Target of the named loads.
    StaticArray<uint8, content::render_graph_format::IDENTITY_BYTES> Digest{}; ///< SHA-256 from the graph compiler.
    /// True for the same target and complete layout digest.
    friend constexpr bool operator==(const WorldRecordKey&, const WorldRecordKey&) noexcept = default;
};

/// Borrow the generated descriptor for one graph buffer and target. Do not hand-author offsets.
struct WorldRecordLayout
{
    BorrowedView<const char> Resource;           ///< Qualified graph resource ID.
    WorldRecordKey Key;                          ///< Compare with the active graph before packing.
    usize Stride = 0;                            ///< Reflected record size in bytes, including tail padding.
    usize Capacity = 0;                          ///< Maximum record count, excluding allocation alignment.
    BorrowedView<const WorldRecordField> Fields; ///< In declaration order.
};

/// A typed source column. Rows concatenate the lanes of all columns in schema order.
struct WorldRecordInput
{
    BorrowedView<const char> Name; ///< Unique source ID. Auto projection matches the part after the last dot.
    HostType Type{};               ///< Required HostValue tag for each lane.
    usize Lanes = 1;               ///< Scalar or vector width.
    BorrowedView<const char> Unit{nullptr, 0};  ///< Exact unit ID, empty for dimensionless values.
    BorrowedView<const char> Space{nullptr, 0}; ///< Exact coordinate space ID, empty for non-spatial values.
};

/// Optional destination annotation. Without an entry, auto-project a dimensionless, non-spatial field.
struct WorldRecordMapping
{
    BorrowedView<const char> Destination;        ///< One reflected member. At most one entry per member.
    BorrowedView<const char> Source{nullptr, 0}; ///< Full source ID. Leave empty for automatic mapping or a constant.
    BorrowedView<const HostValue> Constant{nullptr, 0}; ///< One typed value per lane in destination units and space.
    BorrowedView<const char> Unit{nullptr, 0};  ///< Required unit. Convert the source before packing if different.
    BorrowedView<const char> Space{nullptr, 0}; ///< Required space. Apply transforms before packing.
    Conversion Convert = Conversion::Exact;     ///< Only Float64 to Float32 may opt into rounding.
};

/// Ready on success. On failure use Repair and the zero-based field or row index where applicable.
struct WorldRecordResult
{
    Status Code = Status::Ready; ///< InvalidPlan for schema errors, InvalidValue for data, Stale or Capacity otherwise.
    const char* Repair = "";     ///< Static diagnostic, never null.
    usize Field = 0;             ///< Destination index, or input/mapping index when the diagnostic names that list.
    usize Row = 0;               ///< Offending input row for a conversion failure.
};

/// Allocation-free mapping for one target. Synchronize Compile against readers. Concurrent Pack calls
/// may share a compiled plan with immutable inputs and distinct output ranges.
class WorldRecordPlan final
{
public:
    /// Resolve each destination exactly once. Borrow names (optionally NUL-terminated), schema and
    /// constants only during this call. Failure preserves the previously compiled plan.
    [[nodiscard]] WorldRecordResult Compile(const WorldRecordLayout& layout,
                                            BorrowedView<const WorldRecordInput> inputs,
                                            BorrowedView<const WorldRecordMapping> mappings = {}) noexcept;

    /// Pack count rows into count * stride little-endian bytes, zeroing padding. Supply the active
    /// generated key and exactly count rows of scalar values, including unused input columns.
    /// Inputs must remain immutable and disjoint from output during the call. Trailing storage and
    /// all output on failure are unchanged. A compiled plan accepts zero rows.
    [[nodiscard]] WorldRecordResult Pack(const WorldRecordKey& active,
                                         usize count,
                                         BorrowedView<const HostValue> values,
                                         BorrowedView<uint8> outBytes) const noexcept;

private:
    /// Compiled write for one reflected field. Store constant lanes inline or index a source row.
    struct Assignment
    {
        usize Offset = 0;                              ///< Destination byte offset within a record.
        usize Lanes = 0;                               ///< Number of consecutive words to write.
        usize Source = 0;                              ///< First scalar in a source row, unused for constants.
        HostType Input{};                              ///< Expected source tag for each lane.
        ValueType Output{};                            ///< Shader scalar representation.
        Conversion Convert{};                          ///< Checked conversion applied to source lanes.
        bool IsConstant = false;                       ///< Use preconverted lanes instead of the input row.
        StaticArray<uint32, MAX_VECTOR_LANES> Words{}; ///< Constant lanes in declaration order.
    };

    WorldRecordKey mKey{};
    usize mStride = 0;
    usize mCapacity = 0;
    usize mRowWidth = 0;
    usize mFieldCount = 0;
    StaticArray<Assignment, MAX_RECORD_FIELDS> mAssignments{};
};
} // namespace ludus::runtime::render_script_staging
