#include "internal/extraction.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/hash/hash.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

#include "internal/schema_text.hpp"

#include <string_view>

namespace ludus::runtime::world_data::internal
{
namespace
{
using content::identity_records::IdentityRecordError;
using content::identity_records::IdentityRecordStatus;
using content::identity_records::WorldQueryCardinality;
using content::identity_records::WorldQueryEnabled;
using content::identity_records::WorldQueryMember;
using foundation::float32;
using foundation::math::Affine3;
using foundation::math::MathStatus;
using foundation::math::Vector3;

constexpr usize POSE_LANES = 3;

[[nodiscard]] bool IsPose(const Column& column) noexcept
{
    return column.Kind != WorldDataColumnKind::Property && column.Kind != WorldDataColumnKind::Element;
}

[[nodiscard]] WorldDataStatus GetStatus(IdentityRecordStatus status) noexcept
{
    switch (status)
    {
        case IdentityRecordStatus::Success:
            return WorldDataStatus::Ready;
        case IdentityRecordStatus::Limit:
            return WorldDataStatus::Limit;
        case IdentityRecordStatus::OutOfMemory:
            return WorldDataStatus::OutOfMemory;
        default:
            return WorldDataStatus::Unresolved;
    }
}

[[nodiscard]] WorldDataStatus CompileColumn(const WorldDataColumn& column,
                                            const ElementDefinition& elements,
                                            Column& outColumn,
                                            WorldDataError& outError) noexcept
{
    outColumn.Kind = column.Kind;
    outColumn.Type = column.Input.Type;
    outColumn.Lanes = column.Input.Lanes;
    if (outColumn.Component.Set(column.Component) == false || outColumn.Property.Set(column.Property) == false ||
        outColumn.Entity.Set(column.Entity) == false)
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    "Shorten the World Data column's component, property or entity ID");
    }
    if (column.Kind == WorldDataColumnKind::Property)
    {
        return column.Component.empty() == false && column.Property.empty() == false
                   ? WorldDataStatus::Ready
                   : Fail(outError,
                          WorldDataStatus::InvalidPlan,
                          "Name the component and property of the World Data column");
    }
    if (column.Kind == WorldDataColumnKind::Element)
    {
        return CompileElementColumn(column, elements, outColumn.ElementLane, outError);
    }
    const std::string_view unit = column.Kind == WorldDataColumnKind::PositionWorld ? "m" : "";
    if (column.Kind > WorldDataColumnKind::AxisZWorld || column.Component.empty() == false ||
        column.Property.empty() == false || column.Input.Lanes != POSE_LANES ||
        (column.Input.Type != HostType::Float32 && column.Input.Type != HostType::Float64) ||
        column.Input.Unit.IsValid() == false || column.Input.Space.IsValid() == false ||
        GetText(column.Input.Unit) != unit || GetText(column.Input.Space) != "World")
    {
        return Fail(
            outError,
            WorldDataStatus::InvalidPlan,
            "Declare a World pose column with three floating-point lanes, space World, and unit m for a position only");
    }
    return WorldDataStatus::Ready;
}

[[nodiscard]] Vector3 GetVector(const Affine3& entityToWorld, WorldDataColumnKind kind) noexcept
{
    switch (kind)
    {
        case WorldDataColumnKind::AxisXWorld:
            return entityToWorld.Columns[0];
        case WorldDataColumnKind::AxisYWorld:
            return entityToWorld.Columns[1];
        case WorldDataColumnKind::AxisZWorld:
            return entityToWorld.Columns[2];
        default:
            return entityToWorld.Translation;
    }
}

[[nodiscard]] WorldDataStatus ReadPoseLanes(const Column& column,
                                            const Affine3& entityToWorld,
                                            std::string_view entity,
                                            HostValue* outLanes,
                                            WorldDataError& outError) noexcept
{
    Vector3 vectorWorld = GetVector(entityToWorld, column.Kind);
    if (column.Kind != WorldDataColumnKind::PositionWorld &&
        foundation::math::TryNormalize(vectorWorld, vectorWorld) != MathStatus::Success)
    {
        return Fail(outError, WorldDataStatus::InvalidValue, "Give the entity a finite, nonzero scale", entity);
    }
    const StaticArray<float32, POSE_LANES> lanes{{vectorWorld.X, vectorWorld.Y, vectorWorld.Z}};
    for (usize lane = 0; lane < POSE_LANES; ++lane)
    {
        outLanes[lane] = { .Type = column.Type, .Number = static_cast<foundation::float64>(lanes[lane]) };
    }
    return WorldDataStatus::Ready;
}

/// Read either the shared or the per-row columns of one source row.
[[nodiscard]] WorldDataStatus ReadColumns(WorldDataSource& inoutSource,
                                          const Definition& definition,
                                          std::string_view rowEntity,
                                          HostValue* outLanes,
                                          WorldDataError& outError) noexcept
{
    const bool isShared = rowEntity.empty();
    Affine3 entityToWorld;
    bool hasRowPose = false;
    for (usize i = 0; i < definition.ColumnCount; ++i)
    {
        const Column& column = definition.Columns[i];
        if (column.Kind == WorldDataColumnKind::Element || (column.Entity.Length != 0) != isShared)
        {
            continue;
        }
        const std::string_view entity = isShared == true ? column.Entity.View() : rowEntity;
        HostValue* lanes = outLanes + column.FirstLane;
        if (IsPose(column) == false)
        {
            const WorldDataStatus status = inoutSource.ReadProperty(
                { .Entity = entity, .Component = column.Component.View(), .Property = column.Property.View() },
                column.Type,
                {lanes, column.Lanes});
            if (status != WorldDataStatus::Ready)
            {
                return Fail(
                    outError,
                    status,
                    status == WorldDataStatus::Unresolved
                        ? "Restore the entity and component that a World Data column reads, or rebind the column"
                        : "Set the mapped property to finite values of the declared type and lane count",
                    entity);
            }
            continue;
        }
        if (isShared == true || hasRowPose == false)
        {
            const WorldDataStatus status = inoutSource.ReadPose(entity, entityToWorld);
            if (status != WorldDataStatus::Ready)
            {
                return Fail(outError, status, "Restore the entity whose pose a World Data column reads", entity);
            }
            hasRowPose = true;
        }
        const WorldDataStatus status = ReadPoseLanes(column, entityToWorld, entity, lanes, outError);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
    }
    return WorldDataStatus::Ready;
}

/// Visit each scene ancestor of an entity, nearest first.
template <typename Visitor>
[[nodiscard]] WorldDataStatus VisitAncestors(WorldDataSource& inoutSource,
                                             std::string_view entity,
                                             const Visitor& visit,
                                             WorldDataError& outError) noexcept
{
    ResourceId current;
    if (current.Set(entity) == false)
    {
        return Fail(outError, WorldDataStatus::Limit, "Shorten the World key");
    }
    for (usize depth = 0; depth <= MAX_PARENT_DEPTH; ++depth)
    {
        ResourceId parent;
        const WorldDataStatus status = inoutSource.ReadParent(current.View(), parent);
        if (status != WorldDataStatus::Ready)
        {
            return Fail(outError, status, "Restore the missing entity or scene parent", current.View());
        }
        if (parent.Length == 0)
        {
            return WorldDataStatus::Ready;
        }
        if (visit(HashKey(parent.View())) == false)
        {
            return FailMemory(outError);
        }
        current = parent;
    }
    return Fail(outError, WorldDataStatus::Limit, "Shorten the parent chain or break its cycle", entity);
}

[[nodiscard]] bool UsesComponent(const Definition& definition, std::string_view component) noexcept
{
    if (component == definition.Query.Component.View() || component == definition.Query.Tag.View())
    {
        return true;
    }
    for (usize i = 0; i < definition.ColumnCount; ++i)
    {
        if (definition.Columns[i].Component.View() == component)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] usize FindFirstLink(const Array<AncestorLink>& links, uint64 ancestor) noexcept
{
    usize first = 0;
    usize last = links.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (links[middle].Ancestor < ancestor)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    return first;
}
} // namespace

void Index::Swap(Index& inoutOther) noexcept
{
    Selection.Members.Swap(inoutOther.Selection.Members);
    const content::Digest revision = Selection.MembershipRevision;
    Selection.MembershipRevision = inoutOther.Selection.MembershipRevision;
    inoutOther.Selection.MembershipRevision = revision;
    Ancestors.Swap(inoutOther.Ancestors);
    SharedPoses.Swap(inoutOther.SharedPoses);
}

WorldDataStatus
CompileDefinition(const WorldDataDeclaration& declaration, Definition& outDefinition, WorldDataError& outError) noexcept
{
    const WorldDataProducer* producerOrNull = declaration.ProducerOrNull;
    const BorrowedView<const WorldDataColumn> columns =
        producerOrNull == nullptr ? declaration.Columns : producerOrNull->Columns;
    const usize columnCount = columns.GetSize();
    if (columns.IsValid() == false || columnCount == 0 || columnCount > MAX_COLUMNS)
    {
        return Fail(outError, WorldDataStatus::InvalidPlan, "Declare 1 to 32 World Data columns");
    }
    Definition& definition = outDefinition;
    definition = {};
    const WorldDataStatus expanded = CompileElements(declaration.Elements, definition.Elements, outError);
    if (expanded != WorldDataStatus::Ready)
    {
        return expanded;
    }
    const usize selected =
        declaration.Query.Cardinality == WorldQueryCardinality::ExactlyOne ? 1 : declaration.Query.Capacity;
    const bool isExpanded = definition.Elements.IsActive();
    const bool isCollection = producerOrNull != nullptr && producerOrNull->Mode == ExtractionMode::Collection;
    if (selected == 0 || (isExpanded == false && isCollection == false && selected > declaration.Layout.Capacity))
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    isExpanded == true || isCollection == true
                        ? "Set a positive query capacity"
                        : "Set a positive query capacity within the record layout's capacity");
    }
    StaticArray<render_script_staging::WorldRecordInput, MAX_COLUMNS> inputs{};
    if ((producerOrNull == nullptr) != (declaration.ExecutorOrNull == nullptr) ||
        (producerOrNull != nullptr && declaration.Columns.IsEmpty() == false))
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    "Use either direct columns or a generated World Data producer with its own executor");
    }
    if (producerOrNull != nullptr && isExpanded == true)
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    "Use either an element expansion or a generated World Data producer");
    }
    definition.HasRowPose = definition.Elements.HasPose;
    if (producerOrNull != nullptr)
    {
        const WorldDataStatus status =
            CompileProducer(*producerOrNull, selected, declaration.Layout.Capacity, definition.Producer, outError);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
    }
    for (usize i = 0; i < columnCount; ++i)
    {
        Column& column = definition.Columns[i];
        const WorldDataStatus status = CompileColumn(columns[i], definition.Elements, column, outError);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
        inputs[i] = columns[i].Input;
        column.FirstLane = definition.RowWidth;
        definition.RowWidth += column.Lanes;
        definition.HasRowPose = definition.HasRowPose == true || (IsPose(column) == true && column.Entity.Length == 0);
    }
    const render_script_staging::WorldRecordResult compiled = definition.Plan.Compile(
        declaration.Layout,
        producerOrNull == nullptr
            ? BorrowedView<const render_script_staging::WorldRecordInput>{inputs.GetData(), columnCount}
            : producerOrNull->Outputs,
        declaration.Mappings);
    if (compiled.Code != render_script_staging::Status::Ready)
    {
        return Fail(outError, WorldDataStatus::InvalidPlan, compiled.Repair);
    }
    definition.Query = declaration.Query;
    definition.LayoutKey = declaration.Layout.Key;
    definition.Stride = declaration.Layout.Stride;
    definition.Capacity = declaration.Layout.Capacity;
    definition.MaxMembers = selected;
    definition.DeferredRows = declaration.DeferredRows;
    definition.ColumnCount = columnCount;
    return WorldDataStatus::Ready;
}

uint64 HashKey(std::string_view key) noexcept
{
    return foundation::TableHash64({reinterpret_cast<const uint8*>(key.data()), key.size()});
}

usize FindMember(BorrowedView<const WorldQueryMember> members, std::string_view key) noexcept
{
    usize first = 0;
    usize last = members.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (members[middle].Key.View() < key)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    return first < members.GetSize() && members[first].Key.View() == key ? first : members.GetSize();
}

WorldDataStatus BuildIndex(WorldDataSource& inoutSource,
                           const Definition& definition,
                           Index& outIndex,
                           WorldDataError& outError) noexcept
{
    IdentityRecordError queryError;
    const WorldDataStatus selected = GetStatus(inoutSource.Select(definition.Query, outIndex.Selection, queryError));
    if (selected != WorldDataStatus::Ready)
    {
        return Fail(outError, selected, queryError.Message.View());
    }
    outIndex.Ancestors.Clear();
    outIndex.SharedPoses.Clear();
    const Array<WorldQueryMember>& members = outIndex.Selection.Members;
    if (members.GetSize() > definition.MaxMembers)
    {
        return Fail(outError,
                    WorldDataStatus::Limit,
                    definition.Elements.IsActive() == true || definition.Producer.IsCollection == true
                        ? "Narrow the selection or raise the query capacity"
                        : "Narrow the selection or raise the record capacity");
    }
    for (usize row = 1; row < members.GetSize(); ++row)
    {
        if ((members[row - 1].Key.View() < members[row].Key.View()) == false)
        {
            return Fail(outError,
                        WorldDataStatus::Unresolved,
                        "Return unique World query members in ascending key order",
                        members[row].Key.View());
        }
    }
    for (usize row = 0; definition.HasRowPose == true && row < members.GetSize(); ++row)
    {
        const auto addLink = [&outIndex, row](uint64 ancestor) noexcept {
            return outIndex.Ancestors.TryAdd({ .Ancestor = ancestor, .Row = static_cast<uint32>(row) });
        };
        const WorldDataStatus status = VisitAncestors(inoutSource, members[row].Key.View(), addLink, outError);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
    }
    foundation::Sort(outIndex.Ancestors.GetData(),
                     outIndex.Ancestors.GetSize(),
                     [](const AncestorLink& left, const AncestorLink& right) noexcept {
                         return left.Ancestor != right.Ancestor ? left.Ancestor < right.Ancestor : left.Row < right.Row;
                     });
    for (usize i = 0; i < definition.ColumnCount; ++i)
    {
        const Column& column = definition.Columns[i];
        if (IsPose(column) == false || column.Entity.Length == 0)
        {
            continue;
        }
        const auto addPose = [&outIndex](uint64 entity) noexcept { return outIndex.SharedPoses.TryAdd(entity); };
        if (addPose(HashKey(column.Entity.View())) == false)
        {
            return FailMemory(outError);
        }
        const WorldDataStatus status = VisitAncestors(inoutSource, column.Entity.View(), addPose, outError);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
    }
    return WorldDataStatus::Ready;
}

WorldDataStatus ReadShared(WorldDataSource& inoutSource,
                           const Definition& definition,
                           Array<HostValue>& outLanes,
                           WorldDataError& outError) noexcept
{
    outLanes.Clear();
    if (outLanes.TryResize(definition.RowWidth) == false)
    {
        return FailMemory(outError);
    }
    return ReadColumns(inoutSource, definition, {}, outLanes.GetData(), outError);
}

WorldDataStatus ReadRows(WorldDataSource& inoutSource,
                         const Definition& definition,
                         BorrowedView<const WorldQueryMember> members,
                         BorrowedView<const uint32> rowMembers,
                         BorrowedView<const HostValue> shared,
                         Array<HostValue>& outValues,
                         WorldDataError& outError) noexcept
{
    outValues.Clear();
    if (outValues.TryResize(rowMembers.GetSize() * definition.RowWidth) == false)
    {
        return FailMemory(outError);
    }
    for (usize i = 0; i < rowMembers.GetSize(); ++i)
    {
        HostValue* lanes = outValues.GetData() + i * definition.RowWidth;
        const bool isRepeated = i != 0 && rowMembers[i] == rowMembers[i - 1];
        const HostValue* initial = isRepeated == true ? lanes - definition.RowWidth : shared.GetDataOrNull();
        for (usize lane = 0; lane < definition.RowWidth; ++lane)
        {
            lanes[lane] = initial[lane];
        }
        if (isRepeated == true)
        {
            continue;
        }
        const WorldDataStatus status =
            ReadColumns(inoutSource, definition, members[rowMembers[i]].Key.View(), lanes, outError);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
    }
    return WorldDataStatus::Ready;
}

Impact ClassifyChange(const Definition& definition, const Index& index, const WorldChange& change) noexcept
{
    Impact impact;
    const bool isUnnamed = change.Component.empty();
    const bool isStructure = change.Kind == WorldChangeKind::Structure;
    if (isStructure == true && isUnnamed == false && UsesComponent(definition, change.Component) == false)
    {
        return impact;
    }
    impact.ShouldSelect = isStructure;
    if (change.Kind == WorldChangeKind::Placement || isUnnamed == true)
    {
        impact.IsRowAffected = definition.HasRowPose;
        impact.AreDescendantsAffected = definition.HasRowPose;
        const uint64 entity = HashKey(change.Entity);
        for (const uint64 pose : index.SharedPoses)
        {
            impact.IsSharedAffected = impact.IsSharedAffected == true || pose == entity;
        }
    }
    if (change.Kind == WorldChangeKind::Placement)
    {
        return impact;
    }
    const WorldQuery& query = definition.Query;
    const bool hasPredicate = query.Enabled != WorldQueryEnabled::Any || query.Kind.Length != 0;
    if (hasPredicate == true && (isUnnamed == true || change.Component == query.Component.View()))
    {
        impact.ShouldSelect = true;
    }
    for (usize i = 0; i < definition.ColumnCount; ++i)
    {
        const Column& column = definition.Columns[i];
        if (column.Kind != WorldDataColumnKind::Property ||
            (isUnnamed == false && change.Component != column.Component.View()))
        {
            continue;
        }
        if (column.Entity.Length == 0)
        {
            impact.IsRowAffected = true;
        }
        else if (column.Entity.View() == change.Entity)
        {
            impact.IsSharedAffected = true;
        }
    }
    return impact;
}

usize FindDescendantRows(const Index& index, std::string_view entity, usize& outCount) noexcept
{
    const uint64 ancestor = HashKey(entity);
    const usize first = FindFirstLink(index.Ancestors, ancestor);
    usize last = first;
    while (last < index.Ancestors.GetSize() && index.Ancestors[last].Ancestor == ancestor)
    {
        ++last;
    }
    outCount = last - first;
    return first;
}
} // namespace ludus::runtime::world_data::internal
