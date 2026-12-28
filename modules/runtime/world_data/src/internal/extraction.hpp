#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/runtime/world_data/session.hpp>

#include "element_definition.hpp"
#include "failure.hpp"

#include <string_view>

namespace ludus::runtime::world_data::internal
{
using content::ResourceId;
using content::identity_records::WorldQuery;
using content::identity_records::WorldQueryResult;
using foundation::Array;
using foundation::StaticArray;
using render_script_staging::HostType;
using render_script_staging::HostValue;
using render_script_staging::WorldRecordKey;
using render_script_staging::WorldRecordPlan;

/// Origin of a row that must be read instead of copied.
inline constexpr uint32 NO_ROW = ~uint32{0};

struct Column final
{
    WorldDataColumnKind Kind{};
    HostType Type{};
    usize Lanes = 0;
    usize FirstLane = 0;
    /// First lane within the element, for an Element column.
    usize ElementLane = 0;
    ResourceId Component;
    ResourceId Property;
    ResourceId Entity;
};

/// Value-only wire layout for one RV4 operation. The executor belongs to the host, outside the plan.
struct ProducerPlan final
{
    StaticArray<uint8, render_callbacks::DIGEST_BYTES> Digest{};
    usize InputBytes = 0;
    usize OutputBytes = 0;
    usize InputCapacity = 0;
    usize OutputCapacity = 0;
    usize OutputWidth = 0;
    StaticArray<HostType, render_script_staging::MAX_RECORD_FIELDS * render_script_staging::MAX_VECTOR_LANES> Types{};
    bool IsCollection = false;
};

[[nodiscard]] WorldDataStatus CompileProducer(const WorldDataProducer& producer,
                                              usize selected,
                                              usize capacity,
                                              ProducerPlan& outPlan,
                                              WorldDataError& outError) noexcept;

/// Compiled declaration.
struct Definition final
{
    WorldQuery Query;
    ProducerPlan Producer;
    WorldRecordPlan Plan;
    WorldRecordKey LayoutKey;
    usize Stride = 0;
    usize Capacity = 0;
    /// Largest number of selected entities.
    usize MaxMembers = 0;
    usize RowWidth = 0;
    usize DeferredRows = 0;
    usize ColumnCount = 0;
    StaticArray<Column, MAX_COLUMNS> Columns{};
    /// Whether a column or an extracted element follows the pose of the row's own entity.
    bool HasRowPose = false;
    ElementDefinition Elements;
};

/// Reverse edge from a hashed ancestor key to a row that inherits its pose. Equal hashes of different keys
/// only cause an extra visit.
struct AncestorLink final
{
    uint64 Ancestor = 0;
    uint32 Row = 0;
};

/// Membership, whose sorted keys map identity to row, and the reverse dependencies of its rows.
struct Index final
{
    WorldQueryResult Selection;
    /// Ascending by ancestor, then row.
    Array<AncestorLink> Ancestors;
    /// Hashed keys of shared entities with pose columns, and of their ancestors.
    Array<uint64> SharedPoses;

    void Swap(Index& inoutOther) noexcept;
};

/// Compile a declaration. A failure leaves a partial definition to discard.
[[nodiscard]] WorldDataStatus CompileDefinition(const WorldDataDeclaration& declaration,
                                                Definition& outDefinition,
                                                WorldDataError& outError) noexcept;

[[nodiscard]] uint64 HashKey(std::string_view key) noexcept;

/// Binary search in ascending member keys. Returns the member count when the key is absent.
[[nodiscard]] usize FindMember(BorrowedView<const content::identity_records::WorldQueryMember> members,
                               std::string_view key) noexcept;

/// Resolve the query and rebuild the reverse dependencies.
[[nodiscard]] WorldDataStatus BuildIndex(WorldDataSource& inoutSource,
                                         const Definition& definition,
                                         Index& outIndex,
                                         WorldDataError& outError) noexcept;

/// Read the shared-entity columns into one row of lanes. Other lanes stay zero.
[[nodiscard]] WorldDataStatus ReadShared(WorldDataSource& inoutSource,
                                         const Definition& definition,
                                         Array<HostValue>& outLanes,
                                         WorldDataError& outError) noexcept;

/// Read consecutive source rows, except their Element columns.
/// @param rowMembers The member behind each row to read. Consecutive rows of one member read it once.
[[nodiscard]] WorldDataStatus ReadRows(WorldDataSource& inoutSource,
                                       const Definition& definition,
                                       BorrowedView<const content::identity_records::WorldQueryMember> members,
                                       BorrowedView<const uint32> rowMembers,
                                       BorrowedView<const HostValue> shared,
                                       Array<HostValue>& outValues,
                                       WorldDataError& outError) noexcept;

/// Which parts of a declaration a committed change reaches.
struct Impact final
{
    bool ShouldSelect = false;
    bool IsSharedAffected = false;
    /// Whether the entity's own row changed.
    bool IsRowAffected = false;
    /// Whether rows that inherit the entity's pose changed.
    bool AreDescendantsAffected = false;
};

/// Find the consecutive ancestor links whose rows inherit an entity's pose. Returns the first link.
[[nodiscard]] usize FindDescendantRows(const Index& index, std::string_view entity, usize& outCount) noexcept;

[[nodiscard]] Impact
ClassifyChange(const Definition& definition, const Index& index, const WorldChange& change) noexcept;
} // namespace ludus::runtime::world_data::internal
