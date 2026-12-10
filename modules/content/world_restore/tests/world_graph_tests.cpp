#include <ludus/content/world_restore/world_graph.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <span>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::content;
using namespace ludus::content::world_restore;
using namespace ludus::foundation;
using namespace ludus::foundation::identity;
using ludus::gameplay::world::EntityId;

namespace
{
constexpr WorldGraphTypeId GROUP{1};
constexpr WorldGraphTypeId VALUE{2};
constexpr WorldGraphTypeId CONSUMER{3};
constexpr WorldGraphRecordId ROOT{9};
constexpr WorldGraphRecordId PARENT{19};
constexpr WorldGraphRecordId TARGET{29};
constexpr WorldGraphRecordId READER{39};
constexpr WorldGraphType TYPES[] = {{GROUP, {}, true, false},
                                    {VALUE, {}, false, true},
                                    {CONSUMER, VALUE, false, false}};

Uuid MakeUuid(uint32 value)
{
    Uuid uuid;
    uuid.Bytes[UUID_VERSION_BYTE_INDEX] = 0x40;
    uuid.Bytes[UUID_VARIANT_BYTE_INDEX] = 0x80;
    REQUIRE(TryWriteLittleEndian(value, {uuid.Bytes, sizeof(value)}));
    return uuid;
}

struct Fixture
{
    const WorldGraphSchema Schema{MakeUuid(1000), 1, TYPES};
    const InstanceId Instance{MakeUuid(1001)};
    const AssetId Asset{MakeUuid(1002)};
    WorldGraphRecord Records[4] = {
        { .Id = READER, .Object = {MakeUuid(4)}, .Type = CONSUMER, .Input = TARGET },
        { .Id = PARENT, .Object = {MakeUuid(2)}, .Type = GROUP, .Parent = ROOT },
        { .Id = TARGET, .Object = {MakeUuid(3)}, .Type = VALUE, .Parent = PARENT, .Value = 0x12345678 },
        { .Id = ROOT, .Object = {MakeUuid(1)}, .Type = GROUP },
    };
};

struct ResourceRead
{
    AssetId Expected;
    usize Calls = 0;
    usize Size = 1;
    bool ShouldFail = false;
    uint8 Byte = 42;

    static bool Read(void* context, AssetId asset, BorrowedView<uint8> destination, usize& outWritten) noexcept
    {
        ResourceRead& reader = *static_cast<ResourceRead*>(context);
        ++reader.Calls;
        if (reader.ShouldFail == true || asset != reader.Expected)
        {
            return false;
        }
        outWritten = reader.Size;
        for (usize index = 0; index < destination.GetSize(); ++index)
        {
            destination[index] = reader.Byte;
        }
        return true;
    }
};
} // namespace

TEST_CASE("World graphs use explicit versioned framing and retain durable identity", "[restore][world-graph]")
{
    Fixture fixture;
    REQUIRE(fixture.Records[2].Name.TryAssign("target") == StringStatus::Ok);
    WorldGraph graph;
    WorldGraphError error;
    Bytes bytes;
    REQUIRE(TrySaveWorldGraph(graph, bytes) == WorldGraphStatus::NoWorld);
    REQUIRE(TryBuildWorldGraph(fixture.Schema, fixture.Instance, fixture.Records, {}, graph, error) ==
            WorldGraphStatus::Success);
    REQUIRE(TrySaveWorldGraph(graph, bytes) == WorldGraphStatus::Success);

    // Independently pin the first v1 header and the record field offsets.
    constexpr uint8 HEADER[] = {
        'L',  'W', 'G', 'R', 1, 0, 0,    0, 0xe8, 3, 0, 0, 0, 0, 0x40, 0, 0x80, 0, 0, 0, 0, 0, 0, 0,
        0xe9, 3,   0,   0,   0, 0, 0x40, 0, 0x80, 0, 0, 0, 0, 0, 0,    0, 1,    0, 0, 0, 4, 0, 0, 0,
    };
    constexpr usize RECORD_BYTES = 120;
    REQUIRE(bytes.Data().size() == sizeof(HEADER) + 4 * RECORD_BYTES);
    for (usize index = 0; index < sizeof(HEADER); ++index)
    {
        CHECK(bytes.Data()[index] == HEADER[index]);
    }
    const std::span<const uint8> target = bytes.Data().subspan(sizeof(HEADER) + 2 * RECORD_BYTES, RECORD_BYTES);
    CHECK(target[0] == 29);
    CHECK(target[24] == 19);
    CHECK(target[48] == 0x78);
    CHECK(target[49] == 0x56);
    CHECK(target[50] == 0x34);
    CHECK(target[51] == 0x12);
    CHECK(target[52] == 6);
    CHECK(target[56] == 't');
    CHECK(target[62] == 0);

    const EntityId oldTarget = graph.GetNodes()[2].Entity;
    const BorrowedView<const uint8> source = MakeBorrowedView(bytes.Data());
    REQUIRE(TryLoadWorldGraph(source, fixture.Schema, {}, graph, error) == WorldGraphStatus::Success);
    CHECK(graph.GetInstance() == fixture.Instance);
    CHECK(graph.FindNodeOrNull(oldTarget) == nullptr);
    EntityId resolved;
    REQUIRE(graph.TryResolve(fixture.Records[2].Object, resolved));
    CHECK(resolved == graph.GetNodes()[0].Input);
    CHECK(graph.GetNodes()[2].Parent == graph.GetNodes()[1].Entity);
    CHECK(graph.GetNodes()[2].Record.Id == TARGET);
    CHECK(graph.GetNodes()[2].Record.Name.GetView() == "target");

    for (usize length = 0; length < source.GetSize(); ++length)
    {
        CHECK(TryLoadWorldGraph({source.GetDataOrNull(), length}, fixture.Schema, {}, graph, error) ==
              WorldGraphStatus::Malformed);
    }
    Bytes padded;
    REQUIRE(padded.Resize(source.GetSize() + 1));
    for (usize index = 0; index < source.GetSize(); ++index)
    {
        padded.Data()[index] = source[index];
    }
    CHECK(TryLoadWorldGraph(MakeBorrowedView(padded.Data()), fixture.Schema, {}, graph, error) ==
          WorldGraphStatus::Malformed);
    CHECK(graph.FindNodeOrNull(resolved) != nullptr);

    bytes.Data()[4] = 2;
    CHECK(TryLoadWorldGraph(source, fixture.Schema, {}, graph, error) == WorldGraphStatus::UnsupportedVersion);
    bytes.Data()[4] = 1;
    bytes.Data()[44] = 1;
    bytes.Data()[45] = 1;
    CHECK(TryLoadWorldGraph(source, fixture.Schema, {}, graph, error) == WorldGraphStatus::LimitExceeded);
    CHECK(graph.FindNodeOrNull(resolved) != nullptr);
    bytes.Data()[44] = 4;
    bytes.Data()[45] = 0;
    constexpr usize TARGET_NAME_BYTES = sizeof(HEADER) + 2 * RECORD_BYTES + 56;
    bytes.Data()[TARGET_NAME_BYTES] = 0xff;
    CHECK(TryLoadWorldGraph(source, fixture.Schema, {}, graph, error) == WorldGraphStatus::Malformed);
    CHECK(error.Record == TARGET);
    CHECK(error.Field == WorldGraphField::Name);
    CHECK(graph.FindNodeOrNull(resolved) != nullptr);
}

TEST_CASE("World graph rejects invalid ownership and typed input before staging resources", "[restore][world-graph]")
{
    Fixture fixture;
    WorldGraph graph;
    WorldGraphError error;
    ResourceRead reader{fixture.Asset};
    const WorldGraphResourceSource resources{ResourceRead::Read, &reader};

    fixture.Records[2].Resource = fixture.Asset;
    REQUIRE(TryBuildWorldGraph(fixture.Schema, fixture.Instance, fixture.Records, resources, graph, error) ==
            WorldGraphStatus::Success);
    const WorldGraphNode* accepted = graph.GetNodes().GetDataOrNull();
    REQUIRE(accepted != nullptr);
    reader.Calls = 0;

    SECTION("Multi-record ownership cycle")
    {
        fixture.Records[3].Parent = PARENT;
        CHECK(TryBuildWorldGraph(fixture.Schema, fixture.Instance, fixture.Records, resources, graph, error) ==
              WorldGraphStatus::OwnershipCycle);
        CHECK(error.Field == WorldGraphField::Parent);
    }

    SECTION("A live non-owner cannot be the parent")
    {
        fixture.Records[1].Parent = TARGET;
        CHECK(TryBuildWorldGraph(fixture.Schema, fixture.Instance, fixture.Records, resources, graph, error) ==
              WorldGraphStatus::TypeMismatch);
        CHECK(error.Record == PARENT);
        CHECK(error.Field == WorldGraphField::Parent);
    }

    SECTION("Authored UUIDs are unique within the instance")
    {
        fixture.Records[3].Object = fixture.Records[1].Object;
        CHECK(TryBuildWorldGraph(fixture.Schema, fixture.Instance, fixture.Records, resources, graph, error) ==
              WorldGraphStatus::InvalidIdentity);
        CHECK(error.Record == ROOT);
        CHECK(error.Field == WorldGraphField::Object);
    }

    SECTION("Local IDs are unique as well")
    {
        fixture.Records[3].Id = READER;
        CHECK(TryBuildWorldGraph(fixture.Schema, fixture.Instance, fixture.Records, resources, graph, error) ==
              WorldGraphStatus::InvalidIdentity);
        CHECK(error.Record == READER);
        CHECK(error.Field == WorldGraphField::Id);
    }

    SECTION("A required input cannot be unset")
    {
        fixture.Records[0].Input = WorldGraphRecordId{};
        CHECK(TryBuildWorldGraph(fixture.Schema, fixture.Instance, fixture.Records, resources, graph, error) ==
              WorldGraphStatus::MissingReference);
        CHECK(error.Record == READER);
        CHECK(error.Field == WorldGraphField::Input);
    }

    CHECK(reader.Calls == 0);
    CHECK(graph.GetNodes().GetDataOrNull() == accepted);
    CHECK(graph.FindNodeOrNull(accepted->Entity) == accepted);
}

TEST_CASE("World graph holds resource bytes in the candidate until successful replacement", "[restore][world-graph]")
{
    Fixture fixture;
    fixture.Records[2].Resource = fixture.Asset;
    WorldGraph graph;
    WorldGraphError error;
    ResourceRead reader{fixture.Asset};
    const WorldGraphResourceSource resources{ResourceRead::Read, &reader};
    REQUIRE(TryBuildWorldGraph(fixture.Schema, fixture.Instance, fixture.Records, resources, graph, error) ==
            WorldGraphStatus::Success);
    const EntityId target = graph.GetNodes()[2].Entity;
    BorrowedView<const uint8> resource;
    REQUIRE(graph.TryGetResource(target, resource));
    REQUIRE(resource.GetSize() == 1);
    const uint8* accepted = resource.GetDataOrNull();
    REQUIRE(accepted != nullptr);
    CHECK(resource[0] == 42);
    Bytes bytes;
    REQUIRE(TrySaveWorldGraph(graph, bytes) == WorldGraphStatus::Success);

    reader.ShouldFail = true;
    CHECK(TryLoadWorldGraph(MakeBorrowedView(bytes.Data()), fixture.Schema, resources, graph, error) ==
          WorldGraphStatus::ResourceUnavailable);
    CHECK(error.Record == TARGET);
    CHECK(error.Object == fixture.Records[2].Object);
    CHECK(error.Field == WorldGraphField::Resource);
    reader.ShouldFail = false;
    reader.Size = MAX_WORLD_GRAPH_RESOURCE_BYTES + 1;
    CHECK(TryLoadWorldGraph(MakeBorrowedView(bytes.Data()), fixture.Schema, resources, graph, error) ==
          WorldGraphStatus::LimitExceeded);
    REQUIRE(graph.TryGetResource(target, resource));
    CHECK(resource.GetDataOrNull() == accepted);
    CHECK(resource[0] == 42);

    reader.Size = 1;
    reader.Byte = 21;
    REQUIRE(TryLoadWorldGraph(MakeBorrowedView(bytes.Data()), fixture.Schema, resources, graph, error) ==
            WorldGraphStatus::Success);
    EntityId replacement;
    REQUIRE(graph.TryResolve(fixture.Records[2].Object, replacement));
    CHECK(replacement != target);
    CHECK_FALSE(graph.TryGetResource(target, resource));
    REQUIRE(graph.TryGetResource(replacement, resource));
    REQUIRE(resource.GetSize() == 1);
    CHECK(resource[0] == 21);
}

TEST_CASE("World graph bounds the total resource candidate and accepts empty graphs", "[restore][world-graph]")
{
    Fixture fixture;
    WorldGraph graph;
    WorldGraphError error;
    REQUIRE(TryBuildWorldGraph(fixture.Schema, fixture.Instance, {}, {}, graph, error) == WorldGraphStatus::Success);
    REQUIRE(graph.GetNodes().IsEmpty());
    Bytes bytes;
    REQUIRE(TrySaveWorldGraph(graph, bytes) == WorldGraphStatus::Success);
    REQUIRE(TryLoadWorldGraph(MakeBorrowedView(bytes.Data()), fixture.Schema, {}, graph, error) ==
            WorldGraphStatus::Success);
    CHECK(graph.GetNodes().IsEmpty());

    constexpr usize MAX_FULL_RESOURCES = MAX_WORLD_GRAPH_STAGED_BYTES / MAX_WORLD_GRAPH_RESOURCE_BYTES;
    StaticArray<WorldGraphRecord, MAX_FULL_RESOURCES + 1> records{};
    for (uint32 index = 0; index < records.GetSize(); ++index)
    {
        records[index].Id = WorldGraphRecordId{index + 1};
        records[index].Object = {MakeUuid(index + 1)};
        records[index].Type = VALUE;
        records[index].Resource = fixture.Asset;
    }
    ResourceRead reader{fixture.Asset, 0, MAX_WORLD_GRAPH_RESOURCE_BYTES};
    const WorldGraphResourceSource resources{ResourceRead::Read, &reader};
    CHECK(TryBuildWorldGraph(fixture.Schema, fixture.Instance, records, resources, graph, error) ==
          WorldGraphStatus::LimitExceeded);
    CHECK(error.Record == records.GetLast().Id);
    CHECK(graph.GetNodes().IsEmpty());
    REQUIRE(TryBuildWorldGraph(fixture.Schema,
                               fixture.Instance,
                               {records.GetData(), MAX_FULL_RESOURCES},
                               resources,
                               graph,
                               error) == WorldGraphStatus::Success);
    CHECK(graph.GetNodes().GetSize() == MAX_FULL_RESOURCES);
}
