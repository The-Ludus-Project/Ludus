#include "source_reconciliation.h"

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::scene_cook::detail
{
namespace
{
using foundation::StringStatus;

constexpr std::string_view IMPORT_MEMBER = "import";
constexpr std::string_view KEY_MEMBER = "key";
constexpr std::string_view COMPONENTS_MEMBER = "components";
constexpr usize SOURCE_NODE_MEMBERS = 3;
/// Version of the plan JSON.
constexpr int64 SOURCE_PLAN_SCHEMA = 1;
/// Longest entity name, in characters, that a World accepts.
constexpr usize MAX_ENTITY_NAME_CODE_POINTS = 128;
/// No source object.
constexpr usize NO_OBJECT = ~usize{0};

/// One entity of the import being planned.
struct SourceEntity final
{
    JsonIndex Node = NO_JSON_NODE;
    bool IsHidden = false;
    /// Recorded key; for an entity imported before keys were recorded, the key its material implies.
    std::string_view Key;
    usize Object = NO_OBJECT;
};

[[nodiscard]] uint32 GetComponentBit(std::string_view name) noexcept
{
    for (const SourceComponentDefinition& definition : SOURCE_COMPONENTS)
    {
        if (definition.Name == name)
        {
            return static_cast<uint32>(definition.Component);
        }
    }
    return 0;
}

/// Components a source record lists; zero without a record.
[[nodiscard]] uint32 ReadComponents(const JsonTree& tree, JsonIndex sourceNode) noexcept
{
    uint32 components = 0;
    const JsonIndex list = sourceNode == NO_JSON_NODE ? NO_JSON_NODE : tree.GetMember(sourceNode, COMPONENTS_MEMBER);
    for (usize i = 0; list != NO_JSON_NODE && i < tree.GetCount(list); ++i)
    {
        components |= GetComponentBit(tree.GetText(tree.GetItem(list, i)));
    }
    return components;
}

[[nodiscard]] JsonIndex AddComponents(JsonTree& inoutTree, uint32 components) noexcept
{
    const JsonIndex list = inoutTree.AddArray();
    for (const SourceComponentDefinition& definition : SOURCE_COMPONENTS)
    {
        if ((components & static_cast<uint32>(definition.Component)) != 0)
        {
            inoutTree.Append(list, inoutTree.AddString(definition.Name));
        }
    }
    return list;
}

[[nodiscard]] const JsonTree& GetTree(const SourceEntities& entities, bool isHidden) noexcept
{
    return isHidden == true ? entities.HiddenOrNull->Tree : entities.Level.Tree;
}

/// Call visit(tree, object, isHidden) for every level object and then every hidden one while it returns true.
template <class Visitor>
[[nodiscard]] bool VisitObjects(const SourceEntities& entities, const Visitor& visit) noexcept
{
    const JsonTree& level = entities.Level.Tree;
    const JsonIndex objects = level.GetMember(entities.Level.Root, "objects");
    for (usize i = 0; i < level.GetCount(objects); ++i)
    {
        if (visit(level, level.GetItem(objects, i), false) == false)
        {
            return false;
        }
    }
    for (usize i = 0;
         entities.HiddenOrNull != nullptr && i < entities.HiddenOrNull->Tree.GetCount(entities.HiddenOrNull->Root);
         ++i)
    {
        const JsonTree& hidden = entities.HiddenOrNull->Tree;
        if (visit(hidden, hidden.GetItem(entities.HiddenOrNull->Root, i), true) == false)
        {
            return false;
        }
    }
    return true;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): the hashed name, then the ID prefix
[[nodiscard]] bool
MakeResourceId(const Uuid& space, std::string_view name, std::string_view prefix, String& outIdentity) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    Uuid value;
    if (MakeNameUuid(space, name, value) == false)
    {
        return false;
    }
    Array<uint8> bytes;
    ByteWriter writer(bytes);
    writer.Append(prefix);
    AppendUuid(writer, value);
    return writer.IsOk() == true && outIdentity.TryAssign(GetView(bytes)) == StringStatus::Ok;
}

/// Object that entity key names: by key, or by the path of a node that has gained a `ludus_id`.
[[nodiscard]] usize FindObject(const Array<ImportedObject>& objects, std::string_view key) noexcept
{
    usize found = NO_OBJECT;
    for (usize i = 0; i < objects.GetSize(); ++i)
    {
        if (objects[i].Key.GetView() == key)
        {
            return i;
        }
        if (found == NO_OBJECT && objects[i].PathKey.IsEmpty() == false && objects[i].PathKey.GetView() == key)
        {
            found = i;
        }
    }
    return found;
}
} // namespace

bool MakeSourceMaterialId(const Uuid& space,
                          std::string_view name,
                          uint32 identity,
                          uint64 emitter,
                          String& outIdentity) noexcept
{
    Array<uint8> text;
    ByteWriter writer(text);
    writer.Append(name.empty() == false ? "material/named/" : "material/inline/");
    if (name.empty() == false)
    {
        writer.Append(name);
    }
    else
    {
        AppendInteger(writer, identity);
    }
    if (emitter != 0)
    {
        writer.Append("/emitter/");
        AppendInteger(writer, static_cast<int64>(emitter));
    }
    return writer.IsOk() == true && MakeResourceId(space, GetView(text), "material/", outIdentity) == true;
}

bool MakeSourceMeshId(const Uuid& space, std::string_view key, String& outIdentity) noexcept
{
    String name;
    return Concatenate(name, {"mesh/source/", key}) == true &&
           MakeResourceId(space, name.GetView(), "mesh/", outIdentity) == true;
}

bool IsSourceNodeValid(const JsonTree& tree, JsonIndex sourceNode) noexcept
{
    if (sourceNode == NO_JSON_NODE)
    {
        return true;
    }
    if (tree.GetKind(sourceNode) != JsonKind::Object || tree.GetCount(sourceNode) != SOURCE_NODE_MEMBERS)
    {
        return false;
    }
    const JsonIndex import = tree.GetMember(sourceNode, IMPORT_MEMBER);
    const JsonIndex key = tree.GetMember(sourceNode, KEY_MEMBER);
    const JsonIndex components = tree.GetMember(sourceNode, COMPONENTS_MEMBER);
    if (import == NO_JSON_NODE || key == NO_JSON_NODE || components == NO_JSON_NODE ||
        tree.GetKind(import) != JsonKind::String || IsResourceIdText(tree.GetText(import), "scene") == false ||
        tree.GetKind(key) != JsonKind::String || tree.GetText(key).empty() == true ||
        tree.GetText(key).size() > MAX_SOURCE_KEY_BYTES || tree.GetKind(components) != JsonKind::Array)
    {
        return false;
    }
    uint32 seen = 0;
    for (usize i = 0; i < tree.GetCount(components); ++i)
    {
        const JsonIndex item = tree.GetItem(components, i);
        const uint32 bit = tree.GetKind(item) == JsonKind::String ? GetComponentBit(tree.GetText(item)) : 0;
        if (bit == 0 || (seen & bit) != 0)
        {
            return false;
        }
        seen |= bit;
    }
    return true;
}

bool ReadHiddenObjects(foundation::BorrowedView<const uint8> bytes,
                       Document& outDocument,
                       Failure& inoutFailure) noexcept
{
    if (bytes.IsValid() == false)
    {
        return inoutFailure.FailInvalid("Invalid hidden object list");
    }
    if (ParseDocument({bytes.GetDataOrNull(), bytes.GetSize()},
                      AssetErrorCode::InvalidScene,
                      outDocument,
                      inoutFailure) == false)
    {
        return false;
    }
    const JsonTree& tree = outDocument.Tree;
    bool isValid = tree.GetKind(outDocument.Root) == JsonKind::Array;
    for (usize i = 0; isValid == true && i < tree.GetCount(outDocument.Root); ++i)
    {
        const JsonIndex item = tree.GetItem(outDocument.Root, i);
        isValid = tree.GetKind(item) == JsonKind::Object;
        for (const std::string_view key : {"id", "name", "material"})
        {
            const JsonIndex value = isValid == true ? tree.GetMember(item, key) : NO_JSON_NODE;
            isValid = value != NO_JSON_NODE && tree.GetKind(value) == JsonKind::String;
        }
        isValid = isValid == true && IsSourceNodeValid(tree, tree.GetMember(item, SOURCE_NODE_KEY)) == true;
    }
    return isValid == true ? true : inoutFailure.FailInvalid("Invalid hidden object list");
}

bool CollectSourceKeys(const SourceEntities& entities,
                       std::string_view importId,
                       Array<std::string_view>& outKeys,
                       Failure& inoutFailure) noexcept
{
    const auto collect = [importId, &outKeys](const JsonTree& tree, JsonIndex object, bool) noexcept -> bool {
        const JsonIndex source = tree.GetMember(object, SOURCE_NODE_KEY);
        return source == NO_JSON_NODE || tree.IsString(tree.GetMember(source, IMPORT_MEMBER), importId) == false ||
               outKeys.TryAdd(tree.GetText(tree.GetMember(source, KEY_MEMBER))) == true;
    };
    return VisitObjects(entities, collect) == true ? true : inoutFailure.FailOutOfMemory();
}

bool PlanSourceEntities(const SourceEntities& entities,
                        std::string_view importId,
                        const Array<ImportedObject>& objects,
                        const Array<SourceResources>& resources,
                        Array<SourcePlanEntry>& outEntries,
                        Failure& inoutFailure) noexcept
{
    Array<SourceEntity> candidates;
    const auto collect = [&](const JsonTree& tree, JsonIndex object, bool isHidden) noexcept -> bool {
        SourceEntity entity;
        entity.Node = object;
        entity.IsHidden = isHidden;
        const JsonIndex source = tree.GetMember(object, SOURCE_NODE_KEY);
        if (source != NO_JSON_NODE)
        {
            if (tree.IsString(tree.GetMember(source, IMPORT_MEMBER), importId) == false)
            {
                return true;
            }
            entity.Key = tree.GetText(tree.GetMember(source, KEY_MEMBER));
        }
        else
        {
            // Material IDs derive from the import's namespace, so a shared one proves the entity came from this
            // source. Imports without records had one entity per material.
            const std::string_view material = tree.GetText(tree.GetMember(object, "material"));
            for (usize i = 0; i < objects.GetSize() && entity.Key.empty() == true; ++i)
            {
                entity.Key =
                    resources[i].Material.GetView() == material ? objects[i].MaterialKey.GetView() : std::string_view{};
            }
            if (entity.Key.empty() == true)
            {
                return true;
            }
        }
        entity.Object = FindObject(objects, entity.Key);
        return candidates.TryAdd(entity);
    };
    Array<uint8> isMatched;
    if (VisitObjects(entities, collect) == false || isMatched.TryResize(objects.GetSize(), uint8{0}) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    for (const SourceEntity& entity : candidates)
    {
        if (entity.Object != NO_OBJECT)
        {
            isMatched[entity.Object] = 1;
        }
    }
    // A node with a `ludus_id` can take the name of a removed node. The entity that recorded the `ludus_id` owns the
    // node then, and the removed node's entity must not draw it a second time.
    for (SourceEntity& entity : candidates)
    {
        if (entity.Object == NO_OBJECT || objects[entity.Object].Key.GetView() == entity.Key)
        {
            continue;
        }
        for (const SourceEntity& other : candidates)
        {
            if (entity.Object != NO_OBJECT && other.Key == objects[entity.Object].Key.GetView())
            {
                entity.Object = NO_OBJECT;
            }
        }
    }
    // Every node of a merged group can move to its own object. The group's entity then continues as the first new
    // object of its material: keeping it beside them would draw the same triangles twice.
    for (usize i = 0; i < objects.GetSize(); ++i)
    {
        std::string_view successorOf;
        for (SourceEntity& entity : candidates)
        {
            if (isMatched[i] == 0 && entity.Object == NO_OBJECT && entity.Key == objects[i].MaterialKey.GetView() &&
                (successorOf.empty() == true || successorOf == entity.Key))
            {
                entity.Object = i;
                successorOf = entity.Key;
            }
        }
        isMatched[i] = successorOf.empty() == false ? uint8{1} : isMatched[i];
    }
    Array<SourcePlanEntry> entries;
    for (usize i = 0; i <= objects.GetSize(); ++i)
    {
        // The last round lists the entities without an object.
        const bool isMissing = i == objects.GetSize();
        const usize wanted = isMissing == true ? NO_OBJECT : i;
        if (isMissing == false && isMatched[i] == 0)
        {
            SourcePlanEntry entry;
            entry.Object = i;
            if (entries.TryAdd(entry) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
        }
        for (const SourceEntity& entity : candidates)
        {
            if (entity.Object != wanted)
            {
                continue;
            }
            SourcePlanEntry entry;
            entry.Action = isMissing == true ? SourceAction::Missing : SourceAction::Update;
            entry.Object = isMissing == true ? 0 : i;
            entry.Entity = entity.Node;
            entry.IsHidden = entity.IsHidden;
            if (entries.TryAdd(entry) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
        }
    }
    outEntries = std::move(entries);
    return true;
}

JsonIndex AddSourceNode(JsonTree& inoutTree,
                        std::string_view importId,
                        const ImportedObject& object,
                        const JsonTree& source,
                        JsonIndex previous) noexcept
{
    const uint32 components = object.Components | (object.UnreadComponents & ReadComponents(source, previous));
    const JsonIndex node = inoutTree.AddObject();
    inoutTree.SetMember(node, IMPORT_MEMBER, inoutTree.AddString(importId));
    inoutTree.SetMember(node, KEY_MEMBER, inoutTree.AddString(object.Key.GetView()));
    inoutTree.SetMember(node, COMPONENTS_MEMBER, AddComponents(inoutTree, components));
    return node;
}

bool MakeSourceEntityName(const ImportedObject& object, usize place, String& outName) noexcept
{
    const std::string_view name = object.Name.GetView();
    if (name.empty() == false && CountCodePoints(name) <= MAX_ENTITY_NAME_CODE_POINTS)
    {
        return outName.TryAssign(name) == StringStatus::Ok;
    }
    importers::MessageBuilder text;
    (void)text.Append("Imported object ").AppendUnsigned(place);
    return outName.TryAssign(text.GetView()) == StringStatus::Ok;
}

bool WriteSourcePlan(const SourceEntities& entities,
                     std::string_view importId,
                     const Array<ImportedObject>& objects,
                     const Array<SourceResources>& resources,
                     const Array<SourcePlanEntry>& entries,
                     const Array<String>& entityIds,
                     JsonTree& inoutTree,
                     JsonIndex& outPlan,
                     Failure& inoutFailure) noexcept
{
    const JsonIndex list = inoutTree.AddArray();
    for (usize i = 0; i < entries.GetSize(); ++i)
    {
        const SourcePlanEntry& entry = entries[i];
        const JsonTree& tree = GetTree(entities, entry.IsHidden);
        const JsonIndex previous =
            entry.Action == SourceAction::Add ? NO_JSON_NODE : tree.GetMember(entry.Entity, SOURCE_NODE_KEY);
        const JsonIndex item = inoutTree.AddObject();
        inoutTree.SetMember(item,
                            "action",
                            inoutTree.AddString(entry.Action == SourceAction::Add      ? "add"
                                                : entry.Action == SourceAction::Update ? "update"
                                                                                       : "missing"));
        if (entry.Action == SourceAction::Add)
        {
            String name;
            if (MakeSourceEntityName(objects[entry.Object], entry.Object + 1, name) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
            inoutTree.SetMember(item, "name", inoutTree.AddString(name.GetView()));
            if (entityIds.IsEmpty() == false)
            {
                inoutTree.SetMember(item, "id", inoutTree.AddString(entityIds[i].GetView()));
            }
        }
        else
        {
            inoutTree.SetMember(item, "id", inoutTree.CopyFrom(tree, tree.GetMember(entry.Entity, "id")));
            inoutTree.SetMember(item, "name", inoutTree.CopyFrom(tree, tree.GetMember(entry.Entity, "name")));
        }
        inoutTree.SetMember(item, "previous", AddComponents(inoutTree, ReadComponents(tree, previous)));
        if (entry.Action != SourceAction::Missing)
        {
            const ImportedObject& object = objects[entry.Object];
            inoutTree.SetMember(item, "mesh", inoutTree.AddString(resources[entry.Object].Mesh.GetView()));
            inoutTree.SetMember(item, "material", inoutTree.AddString(resources[entry.Object].Material.GetView()));
            inoutTree.SetMember(item, "declared", AddComponents(inoutTree, object.Components));
            inoutTree.SetMember(item, "unread", AddComponents(inoutTree, object.UnreadComponents));
            inoutTree.SetMember(item, SOURCE_NODE_KEY, AddSourceNode(inoutTree, importId, object, tree, previous));
        }
        inoutTree.Append(list, item);
    }
    outPlan = inoutTree.AddObject();
    inoutTree.SetMember(outPlan, "schema", inoutTree.AddInteger(SOURCE_PLAN_SCHEMA));
    inoutTree.SetMember(outPlan, "entities", list);
    return inoutTree.IsOk() == true ? true : inoutFailure.FailOutOfMemory();
}
} // namespace ludus::content::scene_cook::detail
