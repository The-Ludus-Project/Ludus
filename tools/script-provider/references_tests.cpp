// Named references of tools/script-provider/reference-fixtures, bound to a small fixed World.
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/runtime/behavior/behavior.h>
#include <ludus/runtime/behavior/references.h>

#include <cstring>
#include <span>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

#include LUDUS_REFERENCE_CONTRACT
#include LUDUS_REFERENCE_PACKAGE

namespace
{
using namespace ludus::runtime::behavior;
namespace contract = ludus_test::references;

constexpr uint64 NAMED_PROGRAM = 0x10;
constexpr uint64 UNTYPED_PROGRAM = 0x20;
constexpr uint64 WORLD = 60;
constexpr uint64 SESSION = 7;
constexpr uint64 EXECUTION = 9;
constexpr usize REFERENCE_BYTES_OFFSET = 116;

/// Two authored doors. Clearing an ID removes that door from the loaded World.
struct TestWorld
{
    std::string_view North = "door/north";
    std::string_view South = "door/south";
    uint32 Lookups = 0;
    bool IsSouthAlive = true;
};

bool FindDoor(void* user, std::string_view id, EntityRef& outEntity) noexcept
{
    TestWorld& world = *static_cast<TestWorld*>(user);
    ++world.Lookups;
    if (id != world.North && id != world.South)
    {
        return false;
    }
    outEntity = {WORLD, SESSION, EXECUTION, id == world.North ? 0U : 1U, 1};
    return true;
}

bool IsDoorAlive(void* user, EntityRef entity) noexcept
{
    const TestWorld& world = *static_cast<const TestWorld*>(user);
    return entity.Generation == 1 && (entity.Slot == 0 || (entity.Slot == 1 && world.IsSouthAlive == true));
}

Invocation MakeInput(uint64 asset, const ReferenceBindings& references, uint32 mode)
{
    Invocation input
    {
        .Asset = asset,
        .Revision = 1,
        .Instance = 50,
        .World = WORLD,
        .Session = SESSION,
        .Execution = EXECUTION,
        .Tick = 1,
        .Phase = 1,
        .Capabilities = 1,
    };
    input.Config = contract::MakeConfig(contract::MakeDefaultConfig(references));
    input.State = contract::MakeState({});
    input.Event = contract::MakeEvent({ .Mode = mode, .Target = {WORLD, SESSION, EXECUTION, 0, 1} });
    return input;
}

std::string_view GetAssetId(const ReferenceBindings& references, const Value& value)
{
    REQUIRE(value.Type == Kind::Asset);
    const AssetReference* assetOrNull = references.GetAssetOrNull({ .Index = value.Scalar });
    REQUIRE(assetOrNull != nullptr);
    return assetOrNull->Id;
}

std::string_view GetWorldId(const ReferenceBindings& references, const Value& value)
{
    REQUIRE(value.Type == Kind::WorldEntity);
    const WorldEntityReference* referenceOrNull = references.FindWorldEntityReferenceOrNull(value.Entity);
    REQUIRE(referenceOrNull != nullptr);
    return referenceOrNull->Id;
}
} // namespace

TEST_CASE("World load binds named references and scripts read them as IDs", "[behavior][references]")
{
    TestWorld world;
    ReferenceBindings references;
    Diagnostic diagnostic;
    REQUIRE(references.Bind(contract::SCHEMA, contract::PACKAGE, {&world, FindDoor}, diagnostic) == Status::Completed);
    CHECK(references.GetAssetCount() == 3);
    CHECK(references.GetWorldEntityCount() == 2);
    CHECK(references.GetAssetOrNull({}) == nullptr);
    CHECK(references.GetAssetOrNull({ .Index = 4 }) == nullptr);
    CHECK(references.FindAsset("mesh/handle").Index != 0);
    CHECK(references.FindAsset("mesh/none").Index == 0);
    CHECK(references.FindWorldEntity("door/none").Generation == 0);
    CHECK(references.GetWorldEntity(3).Generation == 0);

    LuauProvider provider;
    REQUIRE(provider.Load(contract::SCHEMA, contract::PACKAGE) == Status::Completed);
    const Services services{&world, IsDoorAlive, &references};
    Outcome output;
    SECTION("contract defaults reach the script and return as typed values")
    {
        REQUIRE(provider.Invoke(MakeInput(NAMED_PROGRAM, references, 0), services, output, diagnostic) ==
                Status::Completed);
        REQUIRE(output.Count == 1);
        CHECK(GetWorldId(references, output.Commands[0].Arguments[0]) == "door/north");
        CHECK(GetAssetId(references, output.Commands[0].Arguments[1]) == "material/brass");
    }
    SECTION("script literals resolve")
    {
        REQUIRE(provider.Invoke(MakeInput(NAMED_PROGRAM, references, 1), services, output, diagnostic) ==
                Status::Completed);
        REQUIRE(output.Count == 2);
        CHECK(GetWorldId(references, output.Commands[1].Arguments[0]) == "door/south");
        CHECK(output.Commands[1].Arguments[0].Entity.Slot == 1);
        CHECK(GetAssetId(references, output.Commands[1].Arguments[1]) == "material/paint");
    }
    SECTION("an unrestricted asset accepts any kind")
    {
        REQUIRE(provider.Invoke(MakeInput(NAMED_PROGRAM, references, 2), services, output, diagnostic) ==
                Status::Completed);
        REQUIRE(output.Count == 2);
        CHECK(GetAssetId(references, output.Commands[1].Arguments[0]) == "mesh/handle");
    }
    SECTION("a removed entity is refused without ending the script")
    {
        world.IsSouthAlive = false;
        REQUIRE(provider.Invoke(MakeInput(NAMED_PROGRAM, references, 1), services, output, diagnostic) ==
                Status::Completed);
        CHECK(output.Count == 1);
        CHECK(diagnostic.NativeStatus == static_cast<uint32>(CommandStatus::InvalidEntity));
    }
}

TEST_CASE("An unknown World entity fails the load with its name, location and repair", "[behavior][references]")
{
    TestWorld world;
    ReferenceBindings references;
    Diagnostic diagnostic;
    REQUIRE(references.Bind(contract::SCHEMA, contract::PACKAGE, {&world, FindDoor}, diagnostic) == Status::Completed);
    SECTION("named by a script")
    {
        world.South = "door/renamed";
        REQUIRE(references.Bind(contract::SCHEMA, contract::PACKAGE, {&world, FindDoor}, diagnostic) ==
                Status::UnresolvedReference);
        CHECK(diagnostic.Code == Status::UnresolvedReference);
        CHECK(std::string_view(diagnostic.Message) ==
              "named.luau:7:28: World has no entity \"door/south\". Add it or correct the name.");
    }
    SECTION("named by a contract default")
    {
        world.North = "door/renamed";
        REQUIRE(references.Bind(contract::SCHEMA, contract::PACKAGE, {&world, FindDoor}, diagnostic) ==
                Status::UnresolvedReference);
        CHECK(std::string_view(diagnostic.Message) ==
              "config.Home: World has no entity \"door/north\". Add it or correct the name.");
    }
    SECTION("without a resolver")
    {
        REQUIRE(references.Bind(contract::SCHEMA, contract::PACKAGE, {}, diagnostic) == Status::UnresolvedReference);
    }
    // Entities of the earlier World must not stay reachable.
    CHECK(references.GetAssetCount() == 0);
    CHECK(references.GetWorldEntityCount() == 0);
    CHECK(references.FindWorldEntity("door/north").Generation == 0);
}

TEST_CASE("Values hidden from the cook are rejected when the script runs", "[behavior][references]")
{
    TestWorld world;
    ReferenceBindings references;
    Diagnostic diagnostic;
    REQUIRE(references.Bind(contract::SCHEMA, contract::PACKAGE, {&world, FindDoor}, diagnostic) == Status::Completed);
    struct Rejection
    {
        uint32 Mode;
        const char* Message;
    };
    constexpr Rejection REJECTIONS[] = {
        {1, "asset is not named by this package; write its ID as a string literal"},
        {2, "World entity is not named by this package; write its ID as a string literal"},
        {4, "reference ID string required"},
        {5, "opaque EntityRef required"},
        {6, "reference ID string required"},
    };
    for (const Rejection& rejection : REJECTIONS)
    {
        CAPTURE(rejection.Mode);
        LuauProvider provider;
        REQUIRE(provider.Load(contract::SCHEMA, contract::PACKAGE) == Status::Completed);
        Outcome output;
        output.Count = 5;
        CHECK(provider.Invoke(MakeInput(UNTYPED_PROGRAM, references, rejection.Mode),
                              {&world, IsDoorAlive, &references},
                              output,
                              diagnostic) == Status::ScriptFault);
        CHECK(std::strstr(diagnostic.Message, rejection.Message) != nullptr);
        CHECK(output.Count == 5);
    }
    // A known name of the wrong kind is a refused command, like any other out-of-contract value.
    LuauProvider provider;
    REQUIRE(provider.Load(contract::SCHEMA, contract::PACKAGE) == Status::Completed);
    Outcome output;
    REQUIRE(provider.Invoke(MakeInput(UNTYPED_PROGRAM, references, 3),
                            {&world, IsDoorAlive, &references},
                            output,
                            diagnostic) == Status::Completed);
    CHECK(output.Count == 0);
    CHECK(diagnostic.NativeStatus == static_cast<uint32>(CommandStatus::InvalidValue));
}

TEST_CASE("References need the bindings of the invoked package", "[behavior][references]")
{
    TestWorld world;
    ReferenceBindings references;
    Diagnostic diagnostic;
    REQUIRE(references.Bind(contract::SCHEMA, contract::PACKAGE, {&world, FindDoor}, diagnostic) == Status::Completed);
    const Invocation input = MakeInput(NAMED_PROGRAM, references, 0);
    LuauProvider provider;
    REQUIRE(provider.Load(contract::SCHEMA, contract::PACKAGE) == Status::Completed);
    Outcome output;
    CHECK(provider.Invoke(input, {&world, IsDoorAlive}, output, diagnostic) == Status::InvalidInput);

    constexpr usize KEY_OFFSET = 80;
    Array<uint8> other;
    for (const uint8 byte : contract::PACKAGE)
    {
        other.Add(byte);
    }
    other[KEY_OFFSET] = static_cast<uint8>(other[KEY_OFFSET] ^ 1U);
    ReferenceBindings foreign;
    REQUIRE(foreign.Bind(contract::SCHEMA, {other.GetData(), other.GetSize()}, {&world, FindDoor}, diagnostic) ==
            Status::Completed);
    CHECK(provider.Invoke(input, {&world, IsDoorAlive, &foreign}, output, diagnostic) == Status::InvalidInput);
    CHECK(provider.BeginDebug(input, {&world, IsDoorAlive, &foreign}, output, diagnostic) == Status::InvalidInput);
    CHECK(provider.Invoke(input, {&world, IsDoorAlive, &references}, output, diagnostic) == Status::Completed);
}

TEST_CASE("Damaged reference tables fail before any World lookup", "[behavior][references]")
{
    TestWorld world;
    ReferenceBindings references;
    Diagnostic diagnostic;
    constexpr usize SIZE = sizeof(contract::PACKAGE);
    StaticArray<uint8, SIZE> bytes{};
    const auto reset = [&bytes] { std::memcpy(bytes.GetData(), contract::PACKAGE, SIZE); };
    const auto bind = [&](usize size) {
        return references.Bind(contract::SCHEMA, {bytes.GetData(), size}, {&world, FindDoor}, diagnostic);
    };
    reset();
    CHECK(bind(0) == Status::InvalidPackage);
    CHECK(bind(SIZE - 1) == Status::InvalidPackage);
    CHECK(references.Bind({}, contract::PACKAGE, {&world, FindDoor}, diagnostic) == Status::InvalidContract);
    LuauProvider provider;
    // Low byte of the table size, then the asset count, entity count and first name length at the table start.
    const usize tableBytes = contract::PACKAGE[REFERENCE_BYTES_OFFSET] +
                             (static_cast<usize>(contract::PACKAGE[REFERENCE_BYTES_OFFSET + 1]) << 8U);
    const usize table = SIZE - tableBytes;
    REQUIRE(contract::PACKAGE[table] == 3);
    for (const usize offset : {REFERENCE_BYTES_OFFSET, table, table + sizeof(uint32), table + 2 * sizeof(uint32)})
    {
        for (const uint8 value : {uint8{0}, uint8{1}, uint8{255}})
        {
            CAPTURE(offset, value);
            reset();
            bytes[offset] = value;
            CHECK(bind(SIZE) == Status::InvalidPackage);
        }
    }
    CHECK(world.Lookups == 0);
    reset();
    bytes[REFERENCE_BYTES_OFFSET] = static_cast<uint8>(bytes[REFERENCE_BYTES_OFFSET] - 1);
    CHECK(provider.Load(contract::SCHEMA, bytes) == Status::InvalidPackage);
}

TEST_CASE("Reference descriptors are limited to configuration and arguments", "[behavior][references]")
{
    ReferenceBindings references;
    Diagnostic diagnostic;
    constexpr FieldSpec STATE[] = {{1, "Count", Kind::Uint32, 0, 1, 0}};
    constexpr FieldSpec DEFAULTED[] = {{1, "Finish", Kind::Asset, 0, 0, 1, "material"}};
    constexpr FieldSpec UNNAMED[] = {{1, "Finish", Kind::Asset, 0, 0, 0}};
    constexpr FieldSpec KINDLESS[] = {{1, "Finish", Kind::Asset, 0, 0, 1, ""}};
    constexpr FieldSpec RESTRICTED_ENTITY[] = {{1, "Door", Kind::WorldEntity, 0, 0, 1, "mesh"}};
    constexpr FieldSpec RESTRICTED_NUMBER[] = {{1, "Count", Kind::Uint32, 0, 1, 0, "mesh"}};
    using Specs = std::span<const FieldSpec>;
    const auto isAccepted = [&](Specs config, Specs state, Specs event) {
        const Contract candidate{contract::SCHEMA.Digest, config, state, event, {}, 0};
        return references.Bind(candidate, contract::PACKAGE, {}, diagnostic) != Status::InvalidContract;
    };
    CHECK(isAccepted(DEFAULTED, STATE, {}));
    CHECK_FALSE(isAccepted(UNNAMED, STATE, {}));
    CHECK_FALSE(isAccepted(KINDLESS, STATE, {}));
    CHECK_FALSE(isAccepted(RESTRICTED_ENTITY, STATE, {}));
    CHECK_FALSE(isAccepted(RESTRICTED_NUMBER, STATE, {}));
    CHECK_FALSE(isAccepted({}, DEFAULTED, {}));
    CHECK_FALSE(isAccepted({}, STATE, UNNAMED));
}
