#include "node_metadata.h"

#include "../front_end_support.h"
#include "../imported_objects.h"

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::scene_cook::importers::gltf
{
namespace
{
using foundation::StringStatus;
using foundation::core::uint64;
using foundation::core::uint8;
using foundation::parsing::JsonArrayReader;
using foundation::parsing::JsonValue;

/// Every property the vocabulary owns starts with this prefix; other properties belong to other tools.
constexpr std::string_view PROPERTY_PREFIX = "ludus_";
constexpr std::string_view VERSION_PROPERTY = "ludus_version";
constexpr std::string_view IDENTITY_PROPERTY = "ludus_id";
/// Longest part of a source name that a message repeats.
constexpr usize MAX_DESCRIBED_NAME_BYTES = 80;
/// First byte value above the ASCII control characters, and DEL.
constexpr uint8 FIRST_PRINTABLE_BYTE = 0x20;
constexpr uint8 DELETE_BYTE = 0x7f;
/// The top two bits of a UTF-8 continuation byte are 10.
constexpr uint8 CONTINUATION_MASK = 0xc0;
constexpr uint8 CONTINUATION_BITS = 0x80;

[[nodiscard]] bool AppendAll(String& inoutText, std::initializer_list<std::string_view> parts) noexcept
{
    for (const std::string_view part : parts)
    {
        if (inoutText.TryAppend(part) != StringStatus::Ok)
        {
            return false;
        }
    }
    return true;
}

/// Text cut at a UTF-8 character boundary.
[[nodiscard]] std::string_view ShortenText(std::string_view text) noexcept
{
    if (text.size() <= MAX_DESCRIBED_NAME_BYTES)
    {
        return text;
    }
    usize size = MAX_DESCRIBED_NAME_BYTES;
    while (size > 0 && (static_cast<uint8>(text[size]) & CONTINUATION_MASK) == CONTINUATION_BITS)
    {
        --size;
    }
    return text.substr(0, size);
}

[[nodiscard]] std::string_view GetName(JsonValue object) noexcept
{
    std::string_view name;
    (void)object.Get("name").String(name);
    return name;
}

/// Blender versions before 3.0 export a Boolean custom property as 0 or 1, so both spellings are accepted.
[[nodiscard]] bool ReadFlag(JsonValue value, bool& outIsSet) noexcept
{
    float64 number = 0.0;
    if (value.Boolean(outIsSet) == true)
    {
        return true;
    }
    if (value.Number(number) == false || (number != 0.0 && number != 1.0))
    {
        return false;
    }
    outIsSet = number == 1.0;
    return true;
}

[[nodiscard]] bool IsIdentityUsable(std::string_view identity) noexcept
{
    if (identity.empty() == true || identity.size() > MAX_NODE_IDENTITY_BYTES)
    {
        return false;
    }
    for (const char character : identity)
    {
        const uint8 value = static_cast<uint8>(character);
        if (value < FIRST_PRINTABLE_BYTE || value == DELETE_BYTE)
        {
            return false;
        }
    }
    return true;
}

/// First `ludus_` property of an object's extras; empty when it has none.
[[nodiscard]] std::string_view FindLudusProperty(JsonValue object) noexcept
{
    const JsonValue extras = object.Get("extras");
    for (usize i = 0; extras.Object() == true && i < extras.MemberCount(); ++i)
    {
        std::string_view key;
        JsonValue value;
        if (extras.MemberAt(i, key, value) == true && key.starts_with(PROPERTY_PREFIX) == true)
        {
            return key;
        }
    }
    return {};
}
} // namespace

NodeMetadataReader::NodeMetadataReader(JsonValue root,
                                       std::string_view entryName,
                                       const Array<uint32>& parents,
                                       const Array<uint8>& isVisited,
                                       DiagnosticLog& inoutLog) noexcept
    : mRoot(root), mEntryName(entryName), mParents(parents), mIsVisited(isVisited), mLog(inoutLog)
{
}

bool NodeMetadataReader::warn(std::string_view code, std::initializer_list<std::string_view> parts) noexcept
{
    String message;
    return AppendAll(message, parts) == true &&
           mLog.Add(DiagnosticSeverity::Warning, code, mEntryName, 0, message.GetView()) == true;
}

bool NodeMetadataReader::describeNode(usize node, String& outText) const noexcept
{
    const std::string_view name = GetName(mNodes[node]);
    if (name.empty() == false)
    {
        return AppendAll(outText, {"node \"", ShortenText(name), "\""});
    }
    MessageBuilder text;
    (void)text.Append("the unnamed node nodes[").AppendUnsigned(node).Append("]");
    return AppendAll(outText, {text.GetView()});
}

bool NodeMetadataReader::warnMisplaced() noexcept
{
    struct Owner final
    {
        std::string_view Member;
        std::string_view Description;
    };
    static constexpr Owner OWNERS[]{Owner{"meshes", "mesh"}, Owner{"materials", "material"}, Owner{"scenes", "scene"}};
    for (const Owner& owner : OWNERS)
    {
        JsonArrayReader reader(mRoot.Get(owner.Member));
        for (JsonValue object = reader.ReadNext(); object.Valid() == true; object = reader.ReadNext())
        {
            const std::string_view property = FindLudusProperty(object);
            if (property.empty() == false &&
                warn(codes::METADATA_IGNORED,
                     {owner.Description,
                      " \"",
                      ShortenText(GetName(object)),
                      "\": ",
                      ShortenText(property),
                      " applies to a node only. In Blender, add it under Object Properties > Custom Properties"}) ==
                    false)
            {
                return false;
            }
        }
    }
    return true;
}

bool NodeMetadataReader::readProperties(usize node, Metadata& outMetadata) noexcept
{
    const JsonValue object = mNodes[node];
    const JsonValue extras = object.Get("extras");
    if (FindLudusProperty(object).empty() == true)
    {
        return true;
    }
    String label;
    if (describeNode(node, label) == false)
    {
        return false;
    }
    if (object.Get("mesh").Valid() == false)
    {
        return warn(codes::METADATA_IGNORED,
                    {label.GetView(),
                     " has no mesh, so its ludus_ properties are ignored. Set them on the mesh objects below it"});
    }
    outMetadata.HasProperties = true;
    const JsonValue version = extras.Get(VERSION_PROPERTY);
    uint64 number = SOURCE_METADATA_VERSION;
    if (version.Valid() == true && (version.Integer(number) == false || number != SOURCE_METADATA_VERSION))
    {
        for (const SourceComponentDefinition& definition : SOURCE_COMPONENTS)
        {
            outMetadata.UnreadComponents |= static_cast<uint32>(definition.Component);
        }
        return warn(codes::METADATA_INVALID,
                    {label.GetView(),
                     ": this Ludus reads ludus_version 1 only, so the node's other ludus_ properties are ignored. Set "
                     "ludus_version to 1 or remove it"});
    }
    for (usize i = 0; i < extras.MemberCount(); ++i)
    {
        std::string_view key;
        JsonValue value;
        if (extras.MemberAt(i, key, value) == false || key.starts_with(PROPERTY_PREFIX) == false ||
            key == VERSION_PROPERTY)
        {
            continue;
        }
        if (key == IDENTITY_PROPERTY)
        {
            std::string_view identity;
            if (value.String(identity) == false || IsIdentityUsable(identity) == false)
            {
                if (warn(codes::METADATA_INVALID,
                         {label.GetView(),
                          ": ludus_id must be text of 1 to 64 bytes without control characters. Correct it, or remove "
                          "it to identify the node by its name"}) == false)
                {
                    return false;
                }
                continue;
            }
            outMetadata.Identity = identity;
            continue;
        }
        const SourceComponentDefinition* definitionOrNull = nullptr;
        for (const SourceComponentDefinition& definition : SOURCE_COMPONENTS)
        {
            definitionOrNull = definition.Property == key ? &definition : definitionOrNull;
        }
        if (definitionOrNull == nullptr)
        {
            if (warn(codes::METADATA_IGNORED,
                     {label.GetView(),
                      ": unknown property ",
                      ShortenText(key),
                      ". Remove it or use ludus_static_collider, ludus_always_loaded, ludus_id or ludus_version"}) ==
                false)
            {
                return false;
            }
            continue;
        }
        bool isSet = false;
        if (ReadFlag(value, isSet) == false)
        {
            outMetadata.UnreadComponents |= static_cast<uint32>(definitionOrNull->Component);
            if (warn(codes::METADATA_INVALID,
                     {label.GetView(),
                      ": ",
                      key,
                      " must be true or false, so it is ignored. In Blender, set the custom property's type to "
                      "Boolean"}) == false)
            {
                return false;
            }
            continue;
        }
        outMetadata.Components |= isSet == true ? static_cast<uint32>(definitionOrNull->Component) : 0;
    }
    return true;
}

bool NodeMetadataReader::countSiblings() noexcept
{
    if (mSiblingNumbers.TryResize(mNodes.GetSize(), 0) == false ||
        mSiblingCounts.TryResize(mNodes.GetSize(), 0) == false)
    {
        return false;
    }
    NameIndex groups;
    Array<uint32> counts;
    Array<uint32> groupOfNode;
    if (groupOfNode.TryResize(mNodes.GetSize(), IR_NONE) == false)
    {
        return false;
    }
    for (usize node = 0; node < mNodes.GetSize(); ++node)
    {
        const std::string_view name = GetName(mNodes[node]);
        if (mIsVisited[node] == 0 || name.empty() == true)
        {
            continue;
        }
        MessageBuilder parent;
        (void)parent.AppendUnsigned(mParents[node]).Append("/");
        String group;
        if (AppendAll(group, {parent.GetView(), name}) == false)
        {
            return false;
        }
        uint32 index = groups.Find(group.GetView());
        if (index == NameIndex::NOT_FOUND)
        {
            index = static_cast<uint32>(counts.GetSize());
            if (groups.TryAdd(group.GetView(), index) == false || counts.TryAdd(0) == false)
            {
                return false;
            }
        }
        groupOfNode[node] = index;
        mSiblingNumbers[node] = ++counts[index];
    }
    for (usize node = 0; node < mNodes.GetSize(); ++node)
    {
        mSiblingCounts[node] = groupOfNode[node] == IR_NONE ? 0 : counts[groupOfNode[node]];
    }
    return true;
}

bool NodeMetadataReader::makePathKey(usize node, String& outKey, bool& outIsStable) const noexcept
{
    Array<uint32> ancestors;
    // The traversal visited every ancestor once, so the chain is finite and ends at a root.
    for (uint32 current = static_cast<uint32>(node); current != IR_NONE; current = mParents[current])
    {
        if (ancestors.TryAdd(current) == false)
        {
            return false;
        }
    }
    outIsStable = true;
    String key;
    for (usize i = ancestors.GetSize(); i > 0; --i)
    {
        const uint32 current = ancestors[i - 1];
        const std::string_view name = GetName(mNodes[current]);
        outIsStable = outIsStable == true && name.empty() == false && mSiblingCounts[current] == 1;
        MessageBuilder ordinal;
        if (name.empty() == true)
        {
            (void)ordinal.Append("#").AppendUnsigned(current);
        }
        else if (mSiblingNumbers[current] > 1)
        {
            (void)ordinal.Append("#").AppendUnsigned(mSiblingNumbers[current]);
        }
        if (AppendAll(key, {i == ancestors.GetSize() ? "node:" : "/"}) == false ||
            AppendEscapedKeyText(name, key) == false || AppendAll(key, {ordinal.GetView()}) == false)
        {
            return false;
        }
    }
    outKey = static_cast<String&&>(key);
    return BoundSourceKey("node", outKey);
}

bool NodeMetadataReader::addSourceNode(usize node,
                                       const Metadata& metadata,
                                       String& inoutPathKey,
                                       Array<IrSourceNode>& inoutNodes) noexcept
{
    IrSourceNode* sourceOrNull = inoutNodes.TryAddInPlace();
    if (sourceOrNull == nullptr || AppendAll(sourceOrNull->Name, {GetName(mNodes[node])}) == false)
    {
        return false;
    }
    sourceOrNull->Components = metadata.Components;
    sourceOrNull->UnreadComponents = metadata.UnreadComponents;
    if (metadata.Identity.empty() == false)
    {
        const uint32 owner = mIdentities.Find(metadata.Identity);
        if (owner == NameIndex::NOT_FOUND)
        {
            sourceOrNull->PathKey = static_cast<String&&>(inoutPathKey);
            return mIdentities.TryAdd(metadata.Identity, static_cast<uint32>(node)) == true &&
                   AppendAll(sourceOrNull->Key, {"id:"}) == true &&
                   AppendEscapedKeyText(metadata.Identity, sourceOrNull->Key) == true;
        }
        String label;
        String ownerLabel;
        if (describeNode(node, label) == false || describeNode(owner, ownerLabel) == false ||
            warn(codes::METADATA_INVALID,
                 {label.GetView(),
                  ": ludus_id \"",
                  metadata.Identity,
                  "\" already belongs to ",
                  ownerLabel.GetView(),
                  ". Give each node its own ludus_id; this node is identified by its name"}) == false)
        {
            return false;
        }
    }
    sourceOrNull->Key = static_cast<String&&>(inoutPathKey);
    return true;
}

Status NodeMetadataReader::Read(foundation::BorrowedView<const std::string_view> separateNodeKeys,
                                Array<IrSourceNode>& outSourceNodes,
                                Array<uint32>& outSourceNodeOfNode) noexcept
{
    Array<IrSourceNode> sources;
    Array<uint32> sourceOfNode;
    Array<Metadata> metadata;
    if (sourceOfNode.TryResize(mParents.GetSize(), IR_NONE) == false || metadata.TryResize(mParents.GetSize()) == false)
    {
        return Status::OutOfMemory;
    }
    JsonArrayReader reader(mRoot.Get("nodes"));
    for (usize node = 0; node < mParents.GetSize(); ++node)
    {
        if (mNodes.TryAdd(reader.ReadNext()) == false)
        {
            return Status::OutOfMemory;
        }
    }
    bool hasMetadata = false;
    for (usize node = 0; node < mNodes.GetSize(); ++node)
    {
        if (mIsVisited[node] != 0 && readProperties(node, metadata[node]) == false)
        {
            return Status::OutOfMemory;
        }
        hasMetadata = hasMetadata == true || metadata[node].HasProperties == true;
    }
    if (warnMisplaced() == false)
    {
        return Status::OutOfMemory;
    }
    NameIndex separate;
    for (const std::string_view key : separateNodeKeys)
    {
        // A further material part of a node ends in `/#<number>`; names in a path escape `#`.
        const std::string_view whole = key.substr(0, key.find("/#"));
        if (whole.starts_with("node") == true && separate.Find(whole) == NameIndex::NOT_FOUND &&
            separate.TryAdd(whole, 0) == false)
        {
            return Status::OutOfMemory;
        }
    }
    const bool isKeyed = hasMetadata == true || separate.GetSize() != 0;
    if (isKeyed == true && countSiblings() == false)
    {
        return Status::OutOfMemory;
    }
    for (usize node = 0; isKeyed == true && node < mNodes.GetSize(); ++node)
    {
        if (mIsVisited[node] == 0 || mNodes[node].Get("mesh").Valid() == false ||
            (metadata[node].HasProperties == false && separate.GetSize() == 0))
        {
            continue;
        }
        String key;
        bool isStable = false;
        if (makePathKey(node, key, isStable) == false)
        {
            return Status::OutOfMemory;
        }
        if (metadata[node].HasProperties == false && separate.Find(key.GetView()) == NameIndex::NOT_FOUND)
        {
            continue;
        }
        sourceOfNode[node] = static_cast<uint32>(sources.GetSize());
        String label;
        if (addSourceNode(node, metadata[node], key, sources) == false || describeNode(node, label) == false)
        {
            return Status::OutOfMemory;
        }
        if (isStable == false && metadata[node].Identity.empty() == true &&
            warn(codes::NODE_IDENTITY_UNSTABLE,
                 {label.GetView(),
                  " or a parent is unnamed or shares its name with a sibling, so a reimport matches it by its order in "
                  "the file. Give it a unique name or a ludus_id"}) == false)
        {
            return Status::OutOfMemory;
        }
    }
    outSourceNodes = static_cast<Array<IrSourceNode>&&>(sources);
    outSourceNodeOfNode = static_cast<Array<uint32>&&>(sourceOfNode);
    return Status::Ok;
}
} // namespace ludus::content::scene_cook::importers::gltf
