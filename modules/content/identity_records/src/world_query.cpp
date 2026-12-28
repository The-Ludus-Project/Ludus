#include <ludus/content/identity_records/world_query.h>

#include "internal/record_json.h"

#include <ludus/content/identity_records/world_records.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/sort.hpp>

namespace ludus::content::identity_records
{
namespace
{
using foundation::parsing::JsonArrayReader;
using foundation::parsing::JsonValue;
using internal::Fail;
using Result = IdentityRecordStatus;

[[nodiscard]] std::string_view ReadText(JsonValue value) noexcept
{
    std::string_view text;
    static_cast<void>(value.String(text));
    return text;
}

[[nodiscard]] JsonValue FindDefinition(JsonValue definitions, std::string_view id) noexcept
{
    JsonArrayReader reader(definitions);
    for (JsonValue item = reader.ReadNext(); item.Valid() == true; item = reader.ReadNext())
    {
        if (ReadText(item.Get("id")) == id)
        {
            return item;
        }
    }
    return {};
}

[[nodiscard]] bool HasChoice(JsonValue property, std::string_view choice) noexcept
{
    JsonArrayReader reader(property.Get("choices"));
    for (JsonValue item = reader.ReadNext(); item.Valid() == true; item = reader.ReadNext())
    {
        if (ReadText(item) == choice)
        {
            return true;
        }
    }
    return false;
}

struct Filters final
{
    JsonValue Enabled;
    JsonValue Kind;
    std::string_view KindProperty = "kind";
};

[[nodiscard]] Result
CheckFilters(JsonValue schema, const WorldQuery& query, Filters& outFilters, IdentityRecordError& outError) noexcept
{
    const JsonValue definitions = schema.Get("components");
    const JsonValue component = FindDefinition(definitions, query.Component.View());
    if ((query.Source == WorldQuerySource::Component || query.Component.Length != 0) && component.Valid() == false)
    {
        return Fail(outError,
                    Result::UnresolvedReference,
                    "Choose a component declared in this World schema",
                    query.Component.View());
    }
    if (query.Tag.Length != 0)
    {
        const JsonValue properties = FindDefinition(definitions, query.Tag.View()).Get("properties");
        if (properties.Array() == false || properties.Count() != 0)
        {
            return Fail(outError,
                        Result::Unsupported,
                        "Choose a declared zero-field component for the tag",
                        query.Tag.View());
        }
    }
    const JsonValue properties = component.Get("properties");
    if (query.Enabled != WorldQueryEnabled::Any)
    {
        outFilters.Enabled = FindDefinition(properties, "enabled");
        if (ReadText(outFilters.Enabled.Get("type")) != "boolean")
        {
            return Fail(outError,
                        Result::Unsupported,
                        "Choose a component with boolean enabled or clear the filter",
                        query.Component.View());
        }
    }
    if (query.Kind.Length != 0)
    {
        outFilters.Kind = FindDefinition(properties, outFilters.KindProperty);
        if (outFilters.Kind.Valid() == false)
        {
            outFilters.KindProperty = "shape";
            outFilters.Kind = FindDefinition(properties, outFilters.KindProperty);
        }
        if (ReadText(outFilters.Kind.Get("type")) != "enum" || HasChoice(outFilters.Kind, query.Kind.View()) == false)
        {
            return Fail(outError,
                        Result::Unsupported,
                        "Choose an enum kind or shape declared on the component",
                        query.Kind.View());
        }
    }
    return Result::Success;
}

struct Candidate final
{
    std::string_view Key;
    JsonValue Components;
    JsonValue Scene;
    bool IsBound = false;
};

[[nodiscard]] usize FindKey(const Array<Candidate>& candidates, std::string_view key) noexcept
{
    usize first = 0;
    usize last = candidates.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (candidates[middle].Key < key)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    return first < candidates.GetSize() && candidates[first].Key == key ? first : candidates.GetSize();
}

[[nodiscard]] Result BindCandidates(JsonValue world,
                                    const WorldQuery& query,
                                    Array<Candidate>& outCandidates,
                                    IdentityRecordError& outError) noexcept
{
    uint64 version = 0;
    const JsonValue entities = world.Get("entities");
    if (world.Get("version").Integer(version) == false ||
        (version != WORLD_RECORD_VERSION_1 && version != WORLD_RECORD_VERSION_2) || entities.Array() == false)
    {
        return Fail(outError, Result::Malformed, "Open a version-one or version-two World with an entities array");
    }
    if (outCandidates.TryResize(entities.Count()) == false)
    {
        return Fail(outError, Result::OutOfMemory, "Free memory and retry the World query");
    }
    JsonArrayReader reader(entities);
    for (Candidate& candidate : outCandidates)
    {
        const JsonValue entity = reader.ReadNext();
        const JsonValue key = entity.Get(version == WORLD_RECORD_VERSION_1 ? "id" : "uuid");
        candidate.Key = ReadText(key);
        candidate.Components = entity.Get("components");
        foundation::identity::Uuid uuid;
        if ((version == WORLD_RECORD_VERSION_1 ? IsLegacyId(candidate.Key) : internal::TryReadIdentity(key, uuid)) ==
                false ||
            candidate.Components.Object() == false)
        {
            return Fail(outError,
                        Result::InvalidIdentity,
                        "Restore a valid World key and components object",
                        candidate.Key);
        }
        candidate.Scene = entity.Get("scene");
        if (candidate.Scene.Valid() == false && candidate.Components.Get("renderable").Get("parent").Valid() == true)
        {
            candidate.Scene = candidate.Components.Get("renderable");
        }
        candidate.IsBound = query.Source == WorldQuerySource::Component;
    }
    Sort(outCandidates.GetData(), outCandidates.GetSize(), [](const Candidate& left, const Candidate& right) noexcept {
        return left.Key < right.Key;
    });
    for (usize i = 1; i < outCandidates.GetSize(); ++i)
    {
        if (outCandidates[i].Key == outCandidates[i - 1].Key)
        {
            return Fail(outError, Result::DuplicateIdentity, "Restore distinct World keys", outCandidates[i].Key);
        }
    }
    if (query.Source == WorldQuerySource::Component)
    {
        return Result::Success;
    }
    const JsonValue keys =
        query.Source == WorldQuerySource::Collection ? query.Bindings.Get(query.Collection.View()) : query.Bindings;
    if (keys.Array() == false || (query.Source == WorldQuerySource::Collection && query.Collection.Length == 0))
    {
        return Fail(outError,
                    Result::UnresolvedReference,
                    "Rebind to a World entity list or named collection",
                    query.Collection.View());
    }
    JsonArrayReader bindings(keys);
    for (JsonValue key = bindings.ReadNext(); key.Valid() == true; key = bindings.ReadNext())
    {
        const usize index = FindKey(outCandidates, ReadText(key));
        if (index == outCandidates.GetSize())
        {
            return Fail(outError,
                        Result::UnresolvedReference,
                        "Rebind missing entity in the active World",
                        ReadText(key));
        }
        outCandidates[index].IsBound = true;
    }
    return Result::Success;
}

[[nodiscard]] JsonValue ReadProperty(JsonValue values, JsonValue property) noexcept
{
    const JsonValue value = values.Get(ReadText(property.Get("id")));
    return value.Valid() == true ? value : property.Get("default");
}

[[nodiscard]] Result Match(const Candidate& candidate,
                           const WorldQuery& query,
                           const Filters& filters,
                           bool& outIsMatch,
                           IdentityRecordError& outError) noexcept
{
    outIsMatch = false;
    const JsonValue values = candidate.Components.Get(query.Component.View());
    if (query.Component.Length != 0 && values.Object() == false)
    {
        if (query.Source == WorldQuerySource::Component && values.Valid() == false)
        {
            return Result::Success;
        }
        return Fail(outError, Result::Unsupported, "Rebind to an entity with the required component", candidate.Key);
    }
    if (query.Tag.Length != 0 && candidate.Components.Get(query.Tag.View()).Object() == false)
    {
        return Result::Success;
    }
    if (filters.Enabled.Valid() == true)
    {
        bool isEnabled = false;
        if (ReadProperty(values, filters.Enabled).Boolean(isEnabled) == false)
        {
            return Fail(outError, Result::Unsupported, "Set enabled to a boolean on entity", candidate.Key);
        }
        if (isEnabled != (query.Enabled == WorldQueryEnabled::Enabled))
        {
            return Result::Success;
        }
    }
    if (filters.Kind.Valid() == true)
    {
        const std::string_view kind = ReadText(ReadProperty(values, filters.Kind));
        if (HasChoice(filters.Kind, kind) == false)
        {
            return Fail(outError, Result::Unsupported, "Choose a declared kind on entity", candidate.Key);
        }
        if (kind != query.Kind.View())
        {
            return Result::Success;
        }
    }
    outIsMatch = true;
    return Result::Success;
}

// Encode the selected values and the same placement inputs as WorldDocument::ScenePlacement.
// Ancestors contribute pose only. Never follow a name or a row number across publications.
[[nodiscard]] Result ComputeFields(const Array<Candidate>& candidates,
                                   usize index,
                                   JsonValue schema,
                                   const WorldQuery& query,
                                   Digest& outRevision,
                                   IdentityRecordError& outError) noexcept
{
    constexpr usize INITIAL_SCRATCH_BYTES = 4096;
    constexpr usize MAX_SCRATCH_BYTES = usize{16} * 1024 * 1024;
    const std::string_view binding = ReadText(schema.Get("scene_transform").Get("component"));
    for (usize capacity = INITIAL_SCRATCH_BYTES; capacity <= MAX_SCRATCH_BYTES; capacity *= 2)
    {
        internal::IndentedWriter writer(capacity);
        writer.Open('[');
        if (query.Component.Length != 0)
        {
            writer.BeginElement();
            writer.WriteValue(candidates[index].Components.Get(query.Component.View()));
        }
        usize current = index;
        for (usize depth = 0; current != candidates.GetSize(); ++depth)
        {
            const Candidate& item = candidates[current];
            if (depth >= candidates.GetSize())
            {
                return Fail(outError, Result::Malformed, "Break the scene parent cycle at entity", item.Key);
            }
            writer.BeginElement();
            writer.Open('{');
            if (depth != 0)
            {
                writer.BeginMember("ancestor");
                writer.WriteString(item.Key);
            }
            const JsonValue transform = item.Components.Get(binding.empty() == true ? "transform" : binding);
            if (transform.Valid() == true)
            {
                writer.BeginMember("transform");
                writer.WriteValue(transform);
            }
            for (const char* field : {"position", "rotation", "scale", "basis"})
            {
                const JsonValue value = item.Scene.Get(field);
                if (value.Valid() == true)
                {
                    writer.BeginMember(field);
                    writer.WriteValue(value);
                }
            }
            writer.Close('}');
            const std::string_view parent = item.Scene.Valid() == true
                                                ? ReadText(item.Scene.Get("parent"))
                                                : ReadText(item.Components.Get("transformParent").Get("entity"));
            if (parent.empty() == true)
            {
                break;
            }
            current = FindKey(candidates, parent);
            if (current == candidates.GetSize())
            {
                return Fail(outError, Result::UnresolvedReference, "Rebind missing scene parent", parent);
            }
        }
        writer.Close(']');
        Bytes bytes;
        const Result status = writer.Finish(bytes);
        if (status == Result::Success)
        {
            outRevision = Hash(bytes.Data());
            return status;
        }
        if (status != Result::Limit)
        {
            return Fail(outError, status, "Free memory and retry the World query");
        }
    }
    return Fail(outError,
                Result::Limit,
                "Reduce the selected component or shorten its parent chain",
                candidates[index].Key);
}
} // namespace

IdentityRecordStatus ResolveWorldQuery(JsonValue world,
                                       JsonValue schema,
                                       const WorldQuery& query,
                                       WorldQueryResult& outResult,
                                       IdentityRecordError& outError) noexcept
{
    if (ReadText(schema.Get("id")).empty() == true || ReadText(world.Get("schema")) != ReadText(schema.Get("id")) ||
        schema.Get("components").Array() == false)
    {
        return Fail(outError, Result::Malformed, "Choose the active World's component schema");
    }
    Filters filters;
    Array<Candidate> candidates;
    if (CheckFilters(schema, query, filters, outError) != Result::Success ||
        BindCandidates(world, query, candidates, outError) != Result::Success)
    {
        return outError.Status;
    }
    WorldQueryResult result;
    Hasher membership;
    const bool isSingle = query.Cardinality == WorldQueryCardinality::ExactlyOne;
    const usize capacity = isSingle == true ? 1 : query.Capacity;
    if (capacity == 0)
    {
        return Fail(outError, Result::Limit, "Set a positive World query capacity");
    }
    for (usize index = 0; index < candidates.GetSize(); ++index)
    {
        const Candidate& candidate = candidates[index];
        if (candidate.IsBound == false)
        {
            continue;
        }
        bool isMatch = false;
        if (Match(candidate, query, filters, isMatch, outError) != Result::Success)
        {
            return outError.Status;
        }
        if (isMatch == false)
        {
            continue;
        }
        if (result.Members.GetSize() == capacity)
        {
            return Fail(outError,
                        Result::Limit,
                        isSingle == true ? "Multiple matches. Choose exactly one entity"
                                         : "Too many matches. Narrow the selection or raise capacity",
                        candidate.Key);
        }
        WorldQueryMember member;
        if (member.Key.Set(candidate.Key) == false ||
            membership.Add({reinterpret_cast<const uint8*>(member.Key.Data), member.Key.Length + 1}) == false)
        {
            return Fail(outError, Result::Limit, "Shorten the World key", candidate.Key);
        }
        if (ComputeFields(candidates, index, schema, query, member.FieldRevision, outError) != Result::Success)
        {
            return outError.Status;
        }
        // Same UTF-8 key as the World cooker, excluding the membership delimiter.
        const Digest digest = Hash({reinterpret_cast<const uint8*>(member.Key.Data), member.Key.Length});
        static_cast<void>(foundation::TryReadLittleEndian({digest.Data, sizeof(member.SourceId)}, member.SourceId));
        if (member.SourceId == 0)
        {
            member.SourceId = 1;
        }
        if (result.Members.TryAdd(member) == false)
        {
            return Fail(outError, Result::OutOfMemory, "Free memory and retry the World query");
        }
    }
    if (isSingle == true && result.Members.GetSize() == 0)
    {
        return Fail(outError, Result::UnresolvedReference, "No matches. Choose exactly one entity or clear filters");
    }
    result.MembershipRevision = membership.Finish();
    outResult = Move(result);
    outError = {};
    return Result::Success;
}
} // namespace ludus::content::identity_records
