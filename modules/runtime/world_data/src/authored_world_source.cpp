#include <ludus/runtime/world_data/authored_world_source.hpp>

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/sort.hpp>

#include <string_view>

namespace ludus::runtime::world_data
{
namespace
{
using content::identity_records::IdentityRecordError;
using content::identity_records::IdentityRecordStatus;
using content::identity_records::WorldQuery;
using content::identity_records::WorldQueryResult;
using foundation::float64;
using foundation::parsing::JsonArrayReader;
using foundation::parsing::JsonValue;
using render_script_staging::HostType;
using render_script_staging::HostValue;

constexpr uint64 UUID_WORLD_VERSION = 2;

[[nodiscard]] std::string_view ReadText(JsonValue value) noexcept
{
    std::string_view text;
    return value.String(text) == true ? text : std::string_view{};
}

IdentityRecordStatus Fail(IdentityRecordError& outError, IdentityRecordStatus status, std::string_view message) noexcept
{
    outError.Status = status;
    LUDUS_REQUIRE(outError.Message.Set(message) == true);
    return status;
}

[[nodiscard]] JsonValue FindDefinition(JsonValue definitions, std::string_view id) noexcept
{
    JsonArrayReader reader(definitions);
    for (JsonValue definition = reader.ReadNext(); definition.Valid() == true; definition = reader.ReadNext())
    {
        if (ReadText(definition.Get("id")) == id)
        {
            return definition;
        }
    }
    return {};
}

[[nodiscard]] bool ReadLane(JsonValue value, HostType type, HostValue& outLane) noexcept
{
    float64 number = 0;
    bool isSet = false;
    if (type == HostType::UInt32 && value.Boolean(isSet) == true)
    {
        number = isSet == true ? 1 : 0;
    }
    else if (value.Number(number) == false)
    {
        return false;
    }
    outLane = { .Type = type, .Number = number };
    return true;
}
} // namespace

IdentityRecordStatus
AuthoredWorldSource::Bind(JsonValue world, JsonValue schema, IdentityRecordError& outError) noexcept
{
    const JsonValue entities = world.Get("entities");
    uint64 version = 0;
    if (world.Get("version").Integer(version) == false || version == 0 || version > UUID_WORLD_VERSION ||
        entities.Array() == false || schema.Get("components").Array() == false)
    {
        return Fail(outError,
                    IdentityRecordStatus::Malformed,
                    "Open a version-one or version-two World with its component schema");
    }
    foundation::Array<Entity> index;
    if (index.TryResize(entities.Count()) == false)
    {
        return Fail(outError, IdentityRecordStatus::OutOfMemory, "Free memory and reload the World");
    }
    JsonArrayReader reader(entities);
    for (Entity& item : index)
    {
        const JsonValue entity = reader.ReadNext();
        item.Key = ReadText(entity.Get(version == UUID_WORLD_VERSION ? "uuid" : "id"));
        item.Components = entity.Get("components");
        item.Scene = entity.Get("scene");
        const JsonValue renderable = item.Components.Get("renderable");
        if (item.Scene.Valid() == false && renderable.Get("parent").Valid() == true)
        {
            item.Scene = renderable;
        }
        if (item.Key.empty() == true || item.Key.size() > content::MAX_RESOURCE_ID_BYTES ||
            item.Components.Object() == false)
        {
            return Fail(outError,
                        IdentityRecordStatus::InvalidIdentity,
                        "Restore a valid World key and components object on every entity");
        }
    }
    foundation::Sort(index.GetData(), index.GetSize(), [](const Entity& left, const Entity& right) noexcept {
        return left.Key < right.Key;
    });
    for (usize i = 1; i < index.GetSize(); ++i)
    {
        if (index[i - 1].Key == index[i].Key)
        {
            return Fail(outError, IdentityRecordStatus::DuplicateIdentity, "Give every World entity its own key");
        }
    }
    mEntities.Swap(index);
    mWorld = world;
    mSchema = schema;
    outError = {};
    return IdentityRecordStatus::Success;
}

const AuthoredWorldSource::Entity* AuthoredWorldSource::findOrNull(std::string_view key) const noexcept
{
    usize first = 0;
    usize last = mEntities.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (mEntities[middle].Key < key)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    return first < mEntities.GetSize() && mEntities[first].Key == key ? &mEntities[first] : nullptr;
}

IdentityRecordStatus AuthoredWorldSource::Select(const WorldQuery& query,
                                                 WorldQueryResult& outResult,
                                                 IdentityRecordError& outError) noexcept
{
    return content::identity_records::ResolveWorldQuery(mWorld, mSchema, query, outResult, outError);
}

WorldDataStatus AuthoredWorldSource::ReadParent(std::string_view entity, content::ResourceId& outParent) noexcept
{
    const Entity* itemOrNull = findOrNull(entity);
    if (itemOrNull == nullptr)
    {
        return WorldDataStatus::Unresolved;
    }
    return outParent.Set(ReadText(itemOrNull->Scene.Get("parent"))) == true ? WorldDataStatus::Ready
                                                                            : WorldDataStatus::Unresolved;
}

WorldDataStatus AuthoredWorldSource::ReadProperty(const WorldPropertyPath& path,
                                                  HostType type,
                                                  BorrowedView<HostValue> outLanes) noexcept
{
    const Entity* itemOrNull = findOrNull(path.Entity);
    const JsonValue values = itemOrNull == nullptr ? JsonValue{} : itemOrNull->Components.Get(path.Component);
    if (values.Object() == false)
    {
        return WorldDataStatus::Unresolved;
    }
    JsonValue value = values.Get(path.Property);
    if (value.Valid() == false)
    {
        const JsonValue definition = FindDefinition(mSchema.Get("components"), path.Component);
        value = FindDefinition(definition.Get("properties"), path.Property).Get("default");
    }
    if (value.Array() == false)
    {
        return outLanes.GetSize() == 1 && ReadLane(value, type, outLanes[0]) == true ? WorldDataStatus::Ready
                                                                                     : WorldDataStatus::InvalidValue;
    }
    if (value.Count() != outLanes.GetSize())
    {
        return WorldDataStatus::InvalidValue;
    }
    JsonArrayReader reader(value);
    for (HostValue& lane : outLanes)
    {
        if (ReadLane(reader.ReadNext(), type, lane) == false)
        {
            return WorldDataStatus::InvalidValue;
        }
    }
    return WorldDataStatus::Ready;
}
} // namespace ludus::runtime::world_data
