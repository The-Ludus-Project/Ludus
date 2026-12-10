#include <ludus/content/world_restore/world_graph.h>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/utf8.hpp>

#include <string_view>

namespace ludus::content::world_restore
{
using namespace foundation;
using namespace foundation::identity;
using gameplay::world::BindingCandidate;
using gameplay::world::EntityId;
using gameplay::world::EntityRegistry;
using gameplay::world::ResolveStatus;
using gameplay::world::WorldBindingTable;
using WorldStatus = gameplay::world::Status;

namespace
{
[[nodiscard]] WorldGraphStatus FailRecord(const WorldGraphRecord& record,
                                          WorldGraphField field,
                                          WorldGraphStatus status,
                                          WorldGraphError& outError) noexcept
{
    outError = {record.Id, record.Object, field};
    return status;
}

[[nodiscard]] const WorldGraphType* FindTypeOrNull(BorrowedView<const WorldGraphType> types,
                                                   WorldGraphTypeId id) noexcept
{
    for (const WorldGraphType& type : types)
    {
        if (type.Id == id)
        {
            return &type;
        }
    }
    return nullptr;
}

[[nodiscard]] WorldGraphStatus ValidateSchema(const WorldGraphSchema& schema) noexcept
{
    if (schema.Types.GetSize() > MAX_WORLD_GRAPH_TYPES)
    {
        return WorldGraphStatus::LimitExceeded;
    }
    if (schema.Types.IsValid() == false || schema.Version == 0 ||
        ValidateUuid(schema.Id, UuidPolicy::RequireVersion4) != UuidStatus::Success)
    {
        return WorldGraphStatus::InvalidSchema;
    }
    for (usize index = 0; index < schema.Types.GetSize(); ++index)
    {
        const WorldGraphType& type = schema.Types[index];
        const BorrowedView<const WorldGraphType> earlier{schema.Types.GetDataOrNull(), index};
        if (type.Id == WorldGraphTypeId{} || FindTypeOrNull(earlier, type.Id) != nullptr ||
            (type.InputType != WorldGraphTypeId{} && FindTypeOrNull(schema.Types, type.InputType) == nullptr))
        {
            return WorldGraphStatus::InvalidSchema;
        }
    }
    return WorldGraphStatus::Success;
}

[[nodiscard]] const WorldGraphNode* FindRecordOrNull(BorrowedView<const WorldGraphNode> nodes,
                                                     WorldGraphRecordId id) noexcept
{
    for (const WorldGraphNode& node : nodes)
    {
        if (node.Record.Id == id)
        {
            return &node;
        }
    }
    return nullptr;
}

[[nodiscard]] WorldGraphStatus CreateEntities(const WorldGraphSchema& schema,
                                              InstanceId instance,
                                              BorrowedView<const WorldGraphRecord> records,
                                              EntityRegistry& inoutRegistry,
                                              BorrowedView<WorldGraphNode> nodes,
                                              BorrowedView<BindingCandidate> bindings,
                                              BorrowedView<usize> nodeIndices,
                                              WorldGraphError& outError) noexcept
{
    for (usize index = 0; index < records.GetSize(); ++index)
    {
        const WorldGraphRecord& record = records[index];
        const BorrowedView<const WorldGraphNode> earlier{nodes.GetDataOrNull(), index};
        if (record.Id == WorldGraphRecordId{} || FindRecordOrNull(earlier, record.Id) != nullptr)
        {
            return FailRecord(record, WorldGraphField::Id, WorldGraphStatus::InvalidIdentity, outError);
        }
        if (ValidateUuid(record.Object.Value, UuidPolicy::RequireVersion4) != UuidStatus::Success)
        {
            return FailRecord(record, WorldGraphField::Object, WorldGraphStatus::InvalidIdentity, outError);
        }
        for (const WorldGraphNode& existing : earlier)
        {
            if (existing.Record.Object == record.Object)
            {
                return FailRecord(record, WorldGraphField::Object, WorldGraphStatus::InvalidIdentity, outError);
            }
        }
        const WorldGraphType* typeOrNull = FindTypeOrNull(schema.Types, record.Type);
        if (typeOrNull == nullptr)
        {
            return FailRecord(record, WorldGraphField::Type, WorldGraphStatus::InvalidSchema, outError);
        }
        if (record.Resource.IsNil() == false &&
            (typeOrNull->CanReferenceResource == false ||
             ValidateUuid(record.Resource.Value, UuidPolicy::RequireVersion4) != UuidStatus::Success))
        {
            return FailRecord(record, WorldGraphField::Resource, WorldGraphStatus::Malformed, outError);
        }
        const std::string_view name = record.Name.GetView();
        Utf8View validatedName;
        usize invalidByte = 0;
        if (ValidateUtf8(name, validatedName, invalidByte) != StringStatus::Ok ||
            ValidateCString(name) != StringStatus::Ok)
        {
            return FailRecord(record, WorldGraphField::Name, WorldGraphStatus::Malformed, outError);
        }
        WorldGraphNode& node = nodes[index];
        if (inoutRegistry.TryCreate(node.Entity) != WorldStatus::Success)
        {
            return FailRecord(record, WorldGraphField::Id, WorldGraphStatus::IdentityExhausted, outError);
        }
        nodeIndices[node.Entity.Slot] = index;
        node.Record = record;
        bindings[index] = {PersistentObjectKey{instance, record.Object}, node.Entity};
    }
    return WorldGraphStatus::Success;
}

[[nodiscard]] WorldGraphStatus
FixLinks(const WorldGraphSchema& schema, BorrowedView<WorldGraphNode> nodes, WorldGraphError& outError) noexcept
{
    for (WorldGraphNode& node : nodes)
    {
        const WorldGraphRecord& record = node.Record;
        if (record.Parent != WorldGraphRecordId{})
        {
            const WorldGraphNode* parentOrNull = FindRecordOrNull(nodes, record.Parent);
            if (parentOrNull == nullptr)
            {
                return FailRecord(record, WorldGraphField::Parent, WorldGraphStatus::MissingReference, outError);
            }
            const WorldGraphType* parentType = FindTypeOrNull(schema.Types, parentOrNull->Record.Type);
            LUDUS_ASSERT(parentType != nullptr);
            if (parentType->CanOwnChildren == false)
            {
                return FailRecord(record, WorldGraphField::Parent, WorldGraphStatus::TypeMismatch, outError);
            }
            node.Parent = parentOrNull->Entity;
        }

        const WorldGraphType* type = FindTypeOrNull(schema.Types, record.Type);
        LUDUS_ASSERT(type != nullptr);
        if (type->InputType == WorldGraphTypeId{})
        {
            if (record.Input != WorldGraphRecordId{})
            {
                return FailRecord(record, WorldGraphField::Input, WorldGraphStatus::TypeMismatch, outError);
            }
            continue;
        }
        const WorldGraphNode* inputOrNull = FindRecordOrNull(nodes, record.Input);
        if (inputOrNull == nullptr)
        {
            return FailRecord(record, WorldGraphField::Input, WorldGraphStatus::MissingReference, outError);
        }
        if (inputOrNull->Record.Type != type->InputType)
        {
            return FailRecord(record, WorldGraphField::Input, WorldGraphStatus::TypeMismatch, outError);
        }
        node.Input = inputOrNull->Entity;
    }
    return WorldGraphStatus::Success;
}

// Mark each parent chain with its starting record index plus one. A previously
// marked chain is safe unless it has the current walk's mark.
[[nodiscard]] WorldGraphStatus ValidateOwnership(BorrowedView<const WorldGraphNode> nodes,
                                                 BorrowedView<const usize> nodeIndices,
                                                 WorldGraphError& outError) noexcept
{
    StaticArray<usize, MAX_WORLD_GRAPH_RECORDS> visits{};
    for (usize index = 0; index < nodes.GetSize(); ++index)
    {
        const usize visit = index + 1;
        EntityId current = nodes[index].Entity;
        while (current.World != 0 && visits[current.Slot] == 0)
        {
            visits[current.Slot] = visit;
            current = nodes[nodeIndices[current.Slot]].Parent;
        }
        if (current.World != 0 && visits[current.Slot] == visit)
        {
            return FailRecord(nodes[nodeIndices[current.Slot]].Record,
                              WorldGraphField::Parent,
                              WorldGraphStatus::OwnershipCycle,
                              outError);
        }
    }
    return WorldGraphStatus::Success;
}

[[nodiscard]] WorldGraphStatus StageResources(const WorldGraphResourceSource& source,
                                              BorrowedView<const WorldGraphNode> nodes,
                                              BorrowedView<Bytes> resources,
                                              WorldGraphError& outError) noexcept
{
    StaticArray<uint8, MAX_WORLD_GRAPH_RESOURCE_BYTES> scratch{};
    usize total = 0;
    for (usize index = 0; index < nodes.GetSize(); ++index)
    {
        const WorldGraphRecord& record = nodes[index].Record;
        if (record.Resource.IsNil() == true)
        {
            continue;
        }
        usize written = 0;
        if (source.ReadOrNull == nullptr ||
            source.ReadOrNull(source.ContextOrNull, record.Resource, scratch, written) == false)
        {
            return FailRecord(record, WorldGraphField::Resource, WorldGraphStatus::ResourceUnavailable, outError);
        }
        if (written > scratch.GetSize() || written > MAX_WORLD_GRAPH_STAGED_BYTES - total)
        {
            return FailRecord(record, WorldGraphField::Resource, WorldGraphStatus::LimitExceeded, outError);
        }
        Bytes& resource = resources[index];
        if (resource.Resize(written) == false)
        {
            return FailRecord(record, WorldGraphField::Resource, WorldGraphStatus::AllocationFailure, outError);
        }
        for (usize byte = 0; byte < written; ++byte)
        {
            resource.Data()[byte] = scratch[byte];
        }
        total += written;
    }
    return WorldGraphStatus::Success;
}
} // namespace

InstanceId WorldGraph::GetInstance() const noexcept
{
    return mInstance;
}

BorrowedView<const WorldGraphNode> WorldGraph::GetNodes() const noexcept
{
    return mNodes;
}

bool WorldGraph::TryResolve(SourceObjectId object, EntityId& outEntity) noexcept
{
    return mBindings.TryResolve(mRegistry, PersistentObjectKey{mInstance, object}, outEntity) ==
           ResolveStatus::Resolved;
}

const WorldGraphNode* WorldGraph::FindNodeOrNull(EntityId entity) const noexcept
{
    return mRegistry.IsAlive(entity) == true ? &mNodes[mNodeIndices[entity.Slot]] : nullptr;
}

bool WorldGraph::TryGetResource(EntityId entity, BorrowedView<const uint8>& outBytes) const noexcept
{
    const WorldGraphNode* nodeOrNull = FindNodeOrNull(entity);
    if (nodeOrNull == nullptr || nodeOrNull->Record.Resource.IsNil() == true)
    {
        return false;
    }
    outBytes = MakeBorrowedView(mResources[mNodeIndices[entity.Slot]].Data());
    return true;
}

WorldGraphStatus TryBuildWorldGraph(const WorldGraphSchema& schema,
                                    InstanceId instance,
                                    BorrowedView<const WorldGraphRecord> records,
                                    const WorldGraphResourceSource& resources,
                                    WorldGraph& inoutGraph,
                                    WorldGraphError& outError) noexcept
{
    outError = {};
    const WorldGraphStatus schemaStatus = ValidateSchema(schema);
    if (schemaStatus != WorldGraphStatus::Success)
    {
        return schemaStatus;
    }
    if (records.IsValid() == false)
    {
        return WorldGraphStatus::Malformed;
    }
    const usize count = records.GetSize();
    if (count > MAX_WORLD_GRAPH_RECORDS)
    {
        return WorldGraphStatus::LimitExceeded;
    }
    if (ValidateUuid(instance.Value, UuidPolicy::RequireVersion4) != UuidStatus::Success)
    {
        return WorldGraphStatus::InvalidIdentity;
    }

    WorldGraph candidate;
    candidate.mInstance = instance;
    candidate.mSchema = schema.Id;
    candidate.mSchemaVersion = schema.Version;
    const uint32 capacity = count == 0 ? 1 : static_cast<uint32>(count);
    const WorldStatus initialized = candidate.mRegistry.TryInitialize(capacity);
    if (initialized != WorldStatus::Success)
    {
        return initialized == WorldStatus::IdentityExhausted ? WorldGraphStatus::IdentityExhausted
                                                             : WorldGraphStatus::AllocationFailure;
    }

    Array<BindingCandidate> bindings;
    if (candidate.mNodes.TryResize(count) == false || candidate.mResources.TryResize(count) == false ||
        bindings.TryResize(count) == false || candidate.mNodeIndices.TryResize(capacity) == false ||
        candidate.mBindings.TryInitialize(capacity) != WorldStatus::Success)
    {
        return WorldGraphStatus::AllocationFailure;
    }

    WorldGraphStatus status = CreateEntities(schema,
                                             instance,
                                             records,
                                             candidate.mRegistry,
                                             candidate.mNodes,
                                             bindings,
                                             candidate.mNodeIndices,
                                             outError);
    if (status != WorldGraphStatus::Success)
    {
        return status;
    }
    status = FixLinks(schema, candidate.mNodes, outError);
    if (status != WorldGraphStatus::Success)
    {
        return status;
    }
    status = ValidateOwnership(candidate.mNodes, candidate.mNodeIndices, outError);
    if (status != WorldGraphStatus::Success)
    {
        return status;
    }
    if (candidate.mBindings.TryActivate(candidate.mRegistry, MakeSpan(bindings)) != WorldStatus::Success)
    {
        return WorldGraphStatus::AllocationFailure;
    }

    status = StageResources(resources, candidate.mNodes, candidate.mResources, outError);
    if (status == WorldGraphStatus::Success)
    {
        inoutGraph = Move(candidate);
    }
    return status;
}
} // namespace ludus::content::world_restore
