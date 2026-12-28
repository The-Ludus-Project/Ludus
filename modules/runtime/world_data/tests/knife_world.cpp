#include "knife_world.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <span>

namespace ludus::runtime::world_data::tests
{
namespace
{
using content::identity_records::IdentityRecordError;
using content::identity_records::IdentityRecordStatus;
using foundation::parsing::JsonWriter;
using foundation::parsing::ParseError;
using foundation::parsing::ParseStatus;

constexpr usize ENTITY_TEXT_BYTES = 512;
constexpr usize MAX_TEXT_BYTES = usize{16} * 1024 * 1024;
constexpr usize MAX_WORKSPACE_BYTES = usize{128} * 1024 * 1024;
constexpr std::string_view SCHEMA = R"({"id":"knife-world","scene_transform":{"component":"transform"},"components":[
{"id":"knife","properties":[{"id":"reach","type":"number","default":1},
{"id":"enabled","type":"boolean","default":true}]},
{"id":"light","properties":[]},{"id":"camera","properties":[]},{"id":"edge","properties":[]}]})";

void WriteEntity(JsonWriter& inoutWriter, const TestEntity& entity)
{
    inoutWriter.Raw(R"({"id":)");
    inoutWriter.String(entity.Key.View());
    inoutWriter.Raw(R"(,"components":{)");
    if (entity.IsKnife == true)
    {
        inoutWriter.Raw(R"("knife":{"reach":)");
        inoutWriter.Number(entity.Reach);
        inoutWriter.Raw(R"(,"enabled":)");
        inoutWriter.Boolean(entity.IsEnabled);
        inoutWriter.Raw("}");
    }
    if (entity.HasTag == true)
    {
        inoutWriter.Raw(entity.IsKnife == true ? R"(,"edge":{})" : R"("edge":{})");
    }
    inoutWriter.Raw(R"(},"scene":{"parent":)");
    inoutWriter.String(entity.Parent.View());
    inoutWriter.Raw("}}");
}
} // namespace

KnifeWorld::KnifeWorld()
{
    ParseError error;
    REQUIRE(mSchema.Read(SCHEMA, error) == ParseStatus::Ok);
    (void)Add("light", {}, false);
    (void)Add("camera", {}, false);
    (void)Add("arm", {}, false);
}

// The entity precedes its parent.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
TestEntity& KnifeWorld::Add(std::string_view key, std::string_view parent, bool isKnife)
{
    TestEntity entity;
    REQUIRE(entity.Key.Set(key) == true);
    REQUIRE(entity.Parent.Set(parent) == true);
    entity.IsKnife = isKnife;
    entity.HasTag = isKnife;
    REQUIRE(Entities.TryAdd(entity) == true);
    // Bulk setup adds ascending keys, which need no sort.
    const usize count = Entities.GetSize();
    if (count > 1 && (Entities[count - 2].Key.View() < key) == false)
    {
        foundation::Sort(Entities.GetData(), count, [](const TestEntity& left, const TestEntity& right) noexcept {
            return left.Key.View() < right.Key.View();
        });
    }
    return Get(key);
}

usize KnifeWorld::findIndex(std::string_view key) const noexcept
{
    usize first = 0;
    usize last = Entities.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (Entities[middle].Key.View() < key)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    return first < Entities.GetSize() && Entities[first].Key.View() == key ? first : Entities.GetSize();
}

TestEntity& KnifeWorld::Get(std::string_view key)
{
    const usize index = findIndex(key);
    REQUIRE(index < Entities.GetSize());
    return Entities[index];
}

void KnifeWorld::Remove(std::string_view key)
{
    const usize index = findIndex(key);
    REQUIRE(index < Entities.GetSize());
    for (usize i = index + 1; i < Entities.GetSize(); ++i)
    {
        Entities[i - 1] = Entities[i];
    }
    REQUIRE(Entities.TryResize(Entities.GetSize() - 1) == true);
}

void KnifeWorld::Save()
{
    REQUIRE(mText.TryResize((Entities.GetSize() + 1) * ENTITY_TEXT_BYTES) == true);
    JsonWriter writer({mText.GetData(), mText.GetSize()});
    writer.Raw(R"({"version":1,"schema":"knife-world","entities":[)");
    for (usize i = 0; i < Entities.GetSize(); ++i)
    {
        writer.Raw(i == 0 ? "" : ",");
        WriteEntity(writer, Entities[i]);
    }
    writer.Raw("]}");
    std::span<const uint8> text;
    REQUIRE(writer.Finish(text) == ParseStatus::Ok);
    ParseError parseError;
    REQUIRE(mDocument.Read({reinterpret_cast<const char*>(text.data()), text.size()},
                           parseError,
                           { .MaxInputBytes = MAX_TEXT_BYTES, .MaxWorkspaceBytes = MAX_WORKSPACE_BYTES }) ==
            ParseStatus::Ok);
    IdentityRecordError error;
    REQUIRE(Bind(mDocument.Root(), mSchema.Root(), error) == IdentityRecordStatus::Success);
}

WorldDataStatus KnifeWorld::ReadPose(std::string_view entity, Affine3& outEntityToWorld) noexcept
{
    Affine3 entityToWorld;
    while (entity.empty() == false)
    {
        const usize index = findIndex(entity);
        if (index == Entities.GetSize())
        {
            return WorldDataStatus::Unresolved;
        }
        const TestEntity& item = Entities[index];
        const float32 cosine = foundation::math::Cos(item.Angle);
        const float32 sine = foundation::math::Sin(item.Angle);
        const Affine3 entityToParent{{{cosine, sine, 0}, {-sine, cosine, 0}, {0, 0, 1}}, item.Position};
        entityToWorld = foundation::math::Compose(entityToParent, entityToWorld);
        entity = item.Parent.View();
    }
    outEntityToWorld = entityToWorld;
    return WorldDataStatus::Ready;
}

WorldDataDeclaration MakeKnifeDeclaration(usize capacity)
{
    WorldDataDeclaration declaration;
    REQUIRE(declaration.Query.Component.Set("knife") == true);
    REQUIRE(declaration.Query.Tag.Set("edge") == true);
    declaration.Query.Capacity = capacity;
    declaration.Layout = {"Main/edges", KNIFE_KEY, KNIFE_STRIDE, capacity, KNIFE_FIELDS};
    declaration.Columns = KNIFE_COLUMNS;
    declaration.Mappings = KNIFE_MAPPINGS;
    return declaration;
}

void Mirror::Follow(const WorldDataRecords& records)
{
    if (records.Activation == Activation && records.Version == Version)
    {
        return;
    }
    const bool canPatch = records.Activation == Activation && records.Version == Version + 1;
    Version = records.Version;
    Activation = records.Activation;
    REQUIRE(Bytes.TryResize(records.Bytes.GetSize()) == true);
    if (canPatch == false)
    {
        for (usize i = 0; i < Bytes.GetSize(); ++i)
        {
            Bytes[i] = records.Bytes[i];
        }
        return;
    }
    usize previousEnd = 0;
    for (const WorldDataRange& range : records.ChangedRows)
    {
        // Touching ranges must have been merged.
        REQUIRE((range.First > previousEnd || previousEnd == 0) == true);
        REQUIRE(range.Count != 0);
        previousEnd = range.First + range.Count;
        for (usize i = range.First * records.Stride; i < previousEnd * records.Stride; ++i)
        {
            Bytes[i] = records.Bytes[i];
        }
    }
}

bool Mirror::Matches(const WorldDataRecords& records) const
{
    if (Bytes.GetSize() != records.Bytes.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < Bytes.GetSize(); ++i)
    {
        if (Bytes[i] != records.Bytes[i])
        {
            return false;
        }
    }
    return true;
}

void RequireFullParity(KnifeWorld& inoutWorld, const WorldDataSession& session, const WorldDataDeclaration& declaration)
{
    WorldDataSession full;
    WorldDataError error;
    REQUIRE(full.Activate({&declaration, 1}, inoutWorld, nullptr, error) == WorldDataStatus::Ready);
    REQUIRE(full.Present(1) == Progress::Ready);
    const WorldDataRecords expected = full.GetRecords(0);
    const WorldDataRecords actual = session.GetRecords(0);
    REQUIRE(actual.Members.GetSize() == expected.Members.GetSize());
    REQUIRE(actual.Bytes.GetSize() == expected.Bytes.GetSize());
    REQUIRE(actual.Bytes.GetSize() == actual.Members.GetSize() * actual.Stride);
    bool isEqual = true;
    for (usize i = 0; i < expected.Bytes.GetSize(); ++i)
    {
        isEqual = isEqual == true && actual.Bytes[i] == expected.Bytes[i];
    }
    for (usize row = 0; row < expected.Members.GetSize(); ++row)
    {
        isEqual = isEqual == true && actual.Members[row].Key.View() == expected.Members[row].Key.View();
    }
    REQUIRE(isEqual == true);
}
} // namespace ludus::runtime::world_data::tests
