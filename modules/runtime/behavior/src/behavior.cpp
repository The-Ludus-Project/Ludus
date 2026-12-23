// Thanks to Celes/de Figueiredo/Ierusalimschy, "Binding C/C++ Objects to Lua",
// Game Programming Gems 6, §4.2, pp.341–355: copied identities and scoped
// facades separate host state from VM object ownership. Thanks to Roblox,
// "Embedding a sandboxed Luau virtual machine", https://luau.org/sandbox/:
// only owner-admitted paired-compiler bytecode enters the interpreter.
// This original generic adapter reuses S1's POD bridge and reviewed loader.
// See docs/architecture/behavior-s4.md for the installed contract and limits.
#include <ludus/runtime/behavior/behavior.h>
#include <ludus/runtime/behavior/references.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/logging/debug_text.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <cstring>
#include <new>
#include <type_traits>

#include <lua.h>
#include <lualib.h>

#include "internal/command_validation.h"
#include "internal/package_layout.h"
#include "internal/runtime.h"

namespace ludus::runtime::behavior
{
namespace
{
using detail::DIGEST_BYTES;
using detail::DIGEST_HEX_CHARACTERS;
/// Most operations one contract declares, and most arguments one operation takes.
constexpr usize MAX_OPERATIONS = 16;
constexpr usize MAX_OPERATION_ARGUMENTS = 4;
/// Highest operation phase; phases are stored in one byte.
constexpr uint32 MAX_OPERATION_PHASE = 255;
/// Most fields one state record holds.
constexpr uint32 MAX_STATE_FIELDS = 16;
/// Encoded state: magic, version, contract digest and field count before the fields.
constexpr usize STATE_HEADER_BYTES = 44;
constexpr uint32 STATE_MAGIC = 0x34534842;
constexpr usize STATE_VERSION_OFFSET = sizeof(uint32);
constexpr usize STATE_DIGEST_OFFSET = STATE_VERSION_OFFSET + sizeof(uint32);
constexpr usize STATE_COUNT_OFFSET = STATE_DIGEST_OFFSET + DIGEST_BYTES;
constexpr usize STATE_FIELD_KIND_OFFSET = sizeof(uint32);
constexpr usize STATE_FIELD_VALUE_OFFSET = STATE_FIELD_KIND_OFFSET + sizeof(uint32);
/// Encoded bytes of one state field: identifier, type and value words.
constexpr usize STATE_FIELD_BYTES = 12;
/// Largest Luau number accepted for a uint32 field.
constexpr float64 MAX_UINT32_NUMBER = 4294967295.0;
/// Most programs one package carries.
constexpr uint32 MAX_PACKAGE_PROGRAMS = 8;
constexpr usize PROGRAM_REVISION_OFFSET = sizeof(uint64);
constexpr usize PROGRAM_SIZE_OFFSET = PROGRAM_REVISION_OFFSET + sizeof(uint64);
constexpr usize PROGRAM_FLAGS_OFFSET = PROGRAM_SIZE_OFFSET + sizeof(uint32);
constexpr usize PROGRAM_DEPENDENCIES_OFFSET = PROGRAM_FLAGS_OFFSET + sizeof(uint32);

// Bounded contract/value admission shared by native and Luau execution.
bool Name(const char* text) noexcept
{
    if (text == nullptr)
    {
        return false;
    }
    for (usize i = 0; i < 64; ++i)
    {
        const char c = text[i];
        if (c == 0)
        {
            return i != 0;
        }
        if ((c < 'a' || c > 'z') && (c < 'A' || c > 'Z') && (i == 0 || ((c < '0' || c > '9') && c != '_')))
        {
            return false;
        }
    }
    return false;
}
/// Contract record that declares a field; it decides which reference kinds the field may use.
enum class FieldRole : uint8
{
    Config,
    State,
    Event,
    Arguments,
};
bool IsReference(Kind kind) noexcept
{
    return kind == Kind::Asset || kind == Kind::WorldEntity;
}
/// Named references: a configuration default is a one-based package table index, and an argument has none.
bool IsReferenceSpecValid(const FieldSpec& field, FieldRole role) noexcept
{
    const usize capacity = field.Type == Kind::Asset ? MAX_ASSET_REFERENCES : MAX_WORLD_ENTITY_REFERENCES;
    const bool isDefaultValid =
        role == FieldRole::Config ? field.Default != 0 && field.Default <= capacity : field.Default == 0;
    return (role == FieldRole::Config || role == FieldRole::Arguments) && field.Min == 0 && field.Max == 0 &&
           isDefaultValid == true &&
           (field.ResourceKindOrNull == nullptr || (field.Type == Kind::Asset && field.ResourceKindOrNull[0] != '\0'));
}
bool Specs(std::span<const FieldSpec> specs, FieldRole role) noexcept
{
    if (specs.size() > 16)
    {
        return false;
    }
    for (usize i = 0; i < specs.size(); ++i)
    {
        const auto& field = specs[i];
        if (field.Id == 0 || Name(field.Name) == false)
        {
            return false;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (field.Id == specs[j].Id || std::strcmp(field.Name, specs[j].Name) == 0)
            {
                return false;
            }
        }
        if (IsReference(field.Type) == true)
        {
            if (IsReferenceSpecValid(field, role) == false)
            {
                return false;
            }
            continue;
        }
        if (field.Min > field.Max || field.Default < field.Min || field.Default > field.Max ||
            field.ResourceKindOrNull != nullptr)
        {
            return false;
        }
        if (field.Type == Kind::Entity)
        {
            if ((role != FieldRole::Event && role != FieldRole::Arguments) || field.Min != 0 || field.Max != 0)
            {
                return false;
            }
            continue;
        }
        if ((field.Type != Kind::Uint32 && field.Type != Kind::Boolean) ||
            (field.Type == Kind::Boolean && field.Max > 1))
        {
            return false;
        }
    }
    return true;
}
bool ValidContract(const Contract& contract) noexcept
{
    uint8 hash[32]{};
    if (contract.Digest == nullptr || std::strlen(contract.Digest) != DIGEST_HEX_CHARACTERS ||
        detail::TryReadDigest(contract.Digest, hash) == false || contract.State.empty() ||
        Specs(contract.Config, FieldRole::Config) == false || Specs(contract.State, FieldRole::State) == false ||
        Specs(contract.Event, FieldRole::Event) == false || contract.Operations.size() > MAX_OPERATIONS)
    {
        return false;
    }
    for (usize i = 0; i < contract.Operations.size(); ++i)
    {
        const auto& op = contract.Operations[i];
        if (op.Id == 0 || Name(op.Name) == false || op.Phase == 0 || op.Phase > MAX_OPERATION_PHASE ||
            op.Capability == 0 || op.Arguments.size() > MAX_OPERATION_ARGUMENTS ||
            Specs(op.Arguments, FieldRole::Arguments) == false)
        {
            return false;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (op.Id == contract.Operations[j].Id || std::strcmp(op.Name, contract.Operations[j].Name) == 0)
            {
                return false;
            }
        }
    }
    return true;
}
bool Empty(EntityRef ref) noexcept
{
    return ref.World == 0 && ref.Session == 0 && ref.Execution == 0 && ref.Slot == 0 && ref.Generation == 0;
}
bool ValidValue(Value value, const FieldSpec& spec, const Invocation& input, Services services) noexcept
{
    if (value.Type != spec.Type)
    {
        return false;
    }
    if (spec.Type == Kind::Asset)
    {
        const AssetReference* assetOrNull = services.ReferencesOrNull == nullptr
                                                ? nullptr
                                                : services.ReferencesOrNull->GetAssetOrNull({ .Index = value.Scalar });
        return Empty(value.Entity) == true && assetOrNull != nullptr &&
               (spec.ResourceKindOrNull == nullptr || assetOrNull->ResourceKind == spec.ResourceKindOrNull);
    }
    if (spec.Type != Kind::Entity && spec.Type != Kind::WorldEntity)
    {
        return Empty(value.Entity) && value.Scalar >= spec.Min && value.Scalar <= spec.Max;
    }
    if (spec.Type == Kind::WorldEntity &&
        (services.ReferencesOrNull == nullptr ||
         services.ReferencesOrNull->FindWorldEntityReferenceOrNull(value.Entity) == nullptr))
    {
        return false;
    }
    const auto ref = value.Entity;
    return value.Scalar == 0 && ref.World == input.World && ref.Session == input.Session &&
           ref.Execution == input.Execution && ref.Generation != 0 && services.IsAlive != nullptr &&
           services.IsAlive(services.User, ref);
}
bool ValidRecord(const Record& record,
                 std::span<const FieldSpec> specs,
                 const Invocation& input,
                 Services services) noexcept
{
    if (record.Count != specs.size())
    {
        return false;
    }
    for (usize i = 0; i < specs.size(); ++i)
    {
        uint32 found = 0;
        for (uint32 j = 0; j < record.Count; ++j)
        {
            if (record.Items[j].Id == specs[i].Id)
            {
                ++found;
                if (ValidValue(record.Items[j].Data, specs[i], input, services) == false)
                {
                    return false;
                }
            }
        }
        if (found != 1)
        {
            return false;
        }
    }
    return true;
}
bool ValidInput(const Contract& contract, const Invocation& input, Services services) noexcept
{
    return input.Asset != 0 && input.Revision != 0 && input.Instance != 0 && input.World != 0 && input.Session != 0 &&
           input.Execution != 0 && input.Phase != 0 && input.Phase <= 255 &&
           ValidRecord(input.Config, contract.Config, input, services) &&
           ValidRecord(input.State, contract.State, input, services) &&
           ValidRecord(input.Event, contract.Event, input, services);
}
CommandStatus Admit(const Contract& contract,
                    const Invocation& input,
                    Services services,
                    uint32 operation,
                    std::span<const Value> arguments) noexcept
{
    const Operation* operationOrNull = detail::FindOperation(contract, operation);
    if (operationOrNull == nullptr || operationOrNull->Arguments.size() != arguments.size())
    {
        return CommandStatus::InvalidValue;
    }
    if (input.Phase != operationOrNull->Phase)
    {
        return CommandStatus::InvalidPhase;
    }
    if ((input.Capabilities & operationOrNull->Capability) != operationOrNull->Capability)
    {
        return CommandStatus::MissingCapability;
    }
    for (usize i = 0; i < arguments.size(); ++i)
    {
        if (ValidValue(arguments[i], operationOrNull->Arguments[i], input, services) == false)
        {
            const Kind kind = operationOrNull->Arguments[i].Type;
            return kind == Kind::Entity || kind == Kind::WorldEntity ? CommandStatus::InvalidEntity
                                                                     : CommandStatus::InvalidValue;
        }
    }
    return CommandStatus::Accepted;
}
Value FieldValue(const Record& record, uint32 id) noexcept
{
    for (uint32 i = 0; i < record.Count; ++i)
    {
        if (record.Items[i].Id == id)
        {
            return record.Items[i].Data;
        }
    }
    return {};
}
Status Convert(scripting::Status code) noexcept
{
    switch (code)
    {
        case scripting::Status::Completed:
            return Status::Completed;
        case scripting::Status::InvalidArtifact:
            return Status::InvalidPackage;
        case scripting::Status::NotReady:
            return Status::NotReady;
        case scripting::Status::Reentrant:
            return Status::Reentrant;
        case scripting::Status::AllocationFailure:
            return Status::AllocationFailure;
        case scripting::Status::Interrupted:
            return Status::Interrupted;
        case scripting::Status::Paused:
            return Status::Paused;
        default:
            return Status::ScriptFault;
    }
}
} // namespace

const Operation* detail::FindOperation(const Contract& contract, uint32 id) noexcept
{
    for (const Operation& operation : contract.Operations)
    {
        if (operation.Id == id)
        {
            return &operation;
        }
    }
    return nullptr;
}

bool detail::TryReadDigest(std::string_view text, uint8* output) noexcept
{
    constexpr int32 DECIMAL_DIGITS = 10;
    constexpr uint32 NIBBLE_BITS = 4;
    if (text.size() != DIGEST_HEX_CHARACTERS)
    {
        return false;
    }
    for (usize index = 0; index < DIGEST_HEX_CHARACTERS; ++index)
    {
        const char character = text[index];
        if ((character < '0' || character > '9') && (character < 'a' || character > 'f'))
        {
            return false;
        }
        const uint8 digit = static_cast<uint8>(character <= '9' ? character - '0' : character - 'a' + DECIMAL_DIGITS);
        if (index % 2 == 0)
        {
            output[index / 2] = static_cast<uint8>(digit << NIBBLE_BITS);
        }
        else
        {
            output[index / 2] |= digit;
        }
    }
    return true;
}

bool detail::AreEntitiesEqual(EntityRef first, EntityRef second) noexcept
{
    return first.World == second.World && first.Session == second.Session && first.Execution == second.Execution &&
           first.Slot == second.Slot && first.Generation == second.Generation;
}

bool detail::IsContractValid(const Contract& contract) noexcept
{
    return ValidContract(contract);
}

CommandStatus detail::ValidateCommand(const Contract& contract,
                                      const Invocation& invocation,
                                      Services services,
                                      const Command& command) noexcept
{
    return Admit(contract, invocation, services, command.Operation, {command.Arguments, command.Count});
}

Transaction::Transaction(const Contract& contract, const Invocation& input, Services services) noexcept
    : mContract(contract), mInput(input), mServices(services),
      mCandidate
      {
          .State = input.State,
          .Debug = logging::DebugTextSink({input.Session, input.View, input.Instance, input.Execution}),
      }
{
}
Record& Transaction::State() noexcept
{
    return mCandidate.State;
}
const Invocation& Transaction::Input() const noexcept
{
    return mInput;
}
CommandResult Transaction::Request(uint32 operation, std::span<const Value> arguments) noexcept
{
    auto status = Admit(mContract, mInput, mServices, operation, arguments);
    if (status == CommandStatus::Accepted && mCandidate.Count == 16)
    {
        status = CommandStatus::CapacityExceeded;
    }
    mOperation = operation;
    mNativeStatus = static_cast<uint32>(status);
    if (status != CommandStatus::Accepted)
    {
        return { .Status = status };
    }
    auto& command = mCandidate.Commands[mCandidate.Count++];
    command.Operation = operation;
    command.Token = mCandidate.Count;
    command.Count = static_cast<uint32>(arguments.size());
    for (usize i = 0; i < arguments.size(); ++i)
    {
        command.Arguments[i] = arguments[i];
    }
    return { .Status = status, .Token = command.Token };
}
Status ExecuteNative(const Contract& contract,
                     const Invocation& input,
                     Services services,
                     NativeHandler handler,
                     void* user,
                     Outcome& output) noexcept
{
    if (ValidContract(contract) == false)
    {
        return Status::InvalidContract;
    }
    if (handler == nullptr || ValidInput(contract, input, services) == false)
    {
        return Status::InvalidInput;
    }
    Transaction candidate(contract, input, services);
    const auto status = handler(candidate, user);
    if (status != Status::Completed)
    {
        return status;
    }
    if (ValidRecord(candidate.mCandidate.State, contract.State, input, services) == false)
    {
        return Status::InvalidInput;
    }
    output = candidate.mCandidate;
    return Status::Completed;
}
std::string_view LuauProfile() noexcept
{
    return LUDUS_BEHAVIOR_PROFILE;
}

// Declared scalar state only; wire records never serialize native object layout.
bool EncodeState(const Contract& contract, const Record& state, std::span<uint8> output, usize& written) noexcept
{
    if (ValidContract(contract) == false || ValidRecord(state, contract.State, {}, {}) == false)
    {
        return false;
    }
    const usize size = STATE_HEADER_BYTES + static_cast<usize>(state.Count) * STATE_FIELD_BYTES;
    if (output.size() < size)
    {
        return false;
    }
    uint8 bytes[236]{};
    auto data = std::span<uint8>{bytes};
    (void)TryWriteLittleEndian(STATE_MAGIC, {data.data(), data.size()});
    (void)TryWriteLittleEndian(uint32{1}, {data.data() + STATE_VERSION_OFFSET, data.size() - STATE_VERSION_OFFSET});
    (void)detail::TryReadDigest(contract.Digest, bytes + STATE_DIGEST_OFFSET);
    (void)TryWriteLittleEndian(state.Count, {data.data() + STATE_COUNT_OFFSET, data.size() - STATE_COUNT_OFFSET});
    // Descriptor order makes equivalent record permutations serialize identically.
    for (usize i = 0; i < contract.State.size(); ++i)
    {
        const auto field = contract.State[i];
        const auto value = FieldValue(state, field.Id);
        auto destination = data.subspan(44 + i * 12, 12);
        (void)TryWriteLittleEndian(field.Id, {destination.data(), destination.size()});
        (void)TryWriteLittleEndian(
            static_cast<uint32>(value.Type),
            {destination.data() + STATE_FIELD_KIND_OFFSET, destination.size() - STATE_FIELD_KIND_OFFSET});
        (void)TryWriteLittleEndian(
            value.Scalar,
            {destination.data() + STATE_FIELD_VALUE_OFFSET, destination.size() - STATE_FIELD_VALUE_OFFSET});
    }
    std::memcpy(output.data(), bytes, size);
    written = size;
    return true;
}
bool DecodeState(const Contract& contract, std::span<const uint8> bytes, Record& output) noexcept
{
    if (ValidContract(contract) == false || bytes.size() < STATE_HEADER_BYTES)
    {
        return false;
    }
    uint32 magic = 0, version = 0;
    uint8 digest[32]{};
    Record candidate;
    (void)TryReadLittleEndian({bytes.data(), bytes.size()}, magic);
    (void)TryReadLittleEndian({bytes.data() + STATE_VERSION_OFFSET, bytes.size() - STATE_VERSION_OFFSET}, version);
    (void)TryReadLittleEndian({bytes.data() + STATE_COUNT_OFFSET, bytes.size() - STATE_COUNT_OFFSET}, candidate.Count);
    (void)detail::TryReadDigest(contract.Digest, digest);
    if (magic != STATE_MAGIC || version != 1 ||
        std::memcmp(bytes.data() + STATE_DIGEST_OFFSET, digest, DIGEST_BYTES) != 0 ||
        candidate.Count > MAX_STATE_FIELDS ||
        bytes.size() != STATE_HEADER_BYTES + static_cast<usize>(candidate.Count) * STATE_FIELD_BYTES)
    {
        return false;
    }
    for (uint32 i = 0; i < candidate.Count; ++i)
    {
        const auto data = bytes.subspan(44 + static_cast<usize>(i) * 12, 12);
        uint32 kind = 0;
        (void)TryReadLittleEndian({data.data(), data.size()}, candidate.Items[i].Id);
        (void)TryReadLittleEndian({data.data() + STATE_FIELD_KIND_OFFSET, data.size() - STATE_FIELD_KIND_OFFSET}, kind);
        if (kind != 1 && kind != 2)
        {
            return false;
        }
        candidate.Items[i].Data.Type = static_cast<Kind>(kind);
        (void)TryReadLittleEndian({data.data() + STATE_FIELD_VALUE_OFFSET, data.size() - STATE_FIELD_VALUE_OFFSET},
                                  candidate.Items[i].Data.Scalar);
    }
    if (ValidRecord(candidate, contract.State, {}, {}) == false)
    {
        return false;
    }
    output = candidate;
    return true;
}
bool MigrateState(const Record& source, const Contract& target, Record& output) noexcept
{
    if (ValidContract(target) == false || source.Count > MAX_STATE_FIELDS)
    {
        return false;
    }
    Record candidate;
    candidate.Count = static_cast<uint32>(target.State.size());
    for (usize i = 0; i < target.State.size(); ++i)
    {
        const auto spec = target.State[i];
        candidate.Items[i] = { .Id = spec.Id, .Data = { .Type = spec.Type, .Scalar = spec.Default } };
        for (uint32 j = 0; j < source.Count; ++j)
        {
            if (source.Items[j].Id == spec.Id)
            {
                candidate.Items[i] = source.Items[j];
            }
        }
    }
    for (uint32 i = 0; i < source.Count; ++i)
    {
        bool found = false;
        for (const auto& spec : target.State)
        {
            found |= source.Items[i].Id == spec.Id;
        }
        if (found == false)
        {
            return false;
        }
        for (uint32 j = 0; j < i; ++j)
        {
            if (source.Items[j].Id == source.Items[i].Id)
            {
                return false;
            }
        }
    }
    if (ValidRecord(candidate, target.State, {}, {}) == false)
    {
        return false;
    }
    output = candidate;
    return true;
}

// Protected VM calls keep POD-only bridge values and invocation-scoped facades.
struct LuauProvider::Impl
{
    struct Context
    {
        Impl* Owner = nullptr;
        Transaction* Candidate = nullptr;
    };
    struct StateFacade
    {
        uint64 Epoch = 0;
    };
    static_assert(std::is_trivially_destructible_v<Context>);
    static_assert(std::is_trivially_destructible_v<StateFacade>);
    scripting::Runtime Vm;
    Contract Schema;
    scripting::Program Programs[8];
    char Names[8][32]{};
    uint8 PackageKey[DIGEST_BYTES]{};
    bool Busy = false;
    Invocation DebugInput;
    Transaction* Pending = nullptr;
    Context DebugContext;
    uint64 DebugStop = 0;
    ~Impl() noexcept
    {
        Vm.Close(); // Retire all callbacks before releasing their candidate/input storage.
        delete Pending;
    }
    /// Bindings of another package could give the same name a different asset or entity.
    [[nodiscard]] bool HasForeignReferences(Services services) const noexcept
    {
        return services.ReferencesOrNull != nullptr && services.ReferencesOrNull->isBoundTo(PackageKey) == false;
    }
    static constexpr int32 ENTITY_TAG = 1;
    static constexpr int32 STATE_TAG = 2;

    static Context& Current(lua_State* state) noexcept
    {
        auto& call = scripting::GetCallContext(state);
        if (call.Active == false || call.User == nullptr)
        {
            scripting::Reject(state, 1, "operation outside active invocation");
        }
        return *static_cast<Context*>(call.User);
    }
    /// Bindings that the caller supplied for this invocation. A script cannot name anything without them.
    static const ReferenceBindings& GetReferences(lua_State* state) noexcept
    {
        const ReferenceBindings* referencesOrNull = Current(state).Candidate->mServices.ReferencesOrNull;
        if (referencesOrNull == nullptr)
        {
            scripting::Reject(state, 1, "reference bindings required");
        }
        return *referencesOrNull;
    }
    static std::string_view ReadReferenceId(lua_State* state, int32 index) noexcept
    {
        // Check the type first: lua_tolstring would convert a number in place.
        if (lua_type(state, index) != LUA_TSTRING)
        {
            scripting::Reject(state, 1, "reference ID string required");
        }
        usize size = 0;
        const char* text = lua_tolstring(state, index, &size);
        return {text, size};
    }
    static Value Read(lua_State* state, int32 index, Kind kind) noexcept
    {
        Value value{ .Type = kind };
        if (kind == Kind::Asset)
        {
            value.Scalar = GetReferences(state).FindAsset(ReadReferenceId(state, index)).Index;
            if (value.Scalar == 0)
            {
                scripting::Reject(state, 1, "asset is not named by this package; write its ID as a string literal");
            }
            return value;
        }
        if (kind == Kind::WorldEntity)
        {
            value.Entity = GetReferences(state).FindWorldEntity(ReadReferenceId(state, index));
            if (value.Entity.Generation == 0)
            {
                scripting::Reject(state,
                                  1,
                                  "World entity is not named by this package; write its ID as a string literal");
            }
            return value;
        }
        if (kind == Kind::Entity)
        {
            const auto* ref = static_cast<const EntityRef*>(lua_touserdatatagged(state, index, ENTITY_TAG));
            if (ref == nullptr)
            {
                scripting::Reject(state, 1, "opaque EntityRef required");
            }
            value.Entity = *ref;
        }
        else if (kind == Kind::Boolean)
        {
            if (lua_type(state, index) != LUA_TBOOLEAN)
            {
                scripting::Reject(state, 1, "boolean required");
            }
            value.Scalar = lua_toboolean(state, index) != 0 ? 1U : 0U;
        }
        else
        {
            if (lua_type(state, index) != LUA_TNUMBER)
            {
                scripting::Reject(state, 1, "uint32 required");
            }
            const float64 number = lua_tonumber(state, index);
            if (foundation::math::IsFinite(number) == false || number < 0 || number > MAX_UINT32_NUMBER)
            {
                scripting::Reject(state, 1, "uint32 range");
            }
            value.Scalar = static_cast<uint32>(number);
            if (static_cast<float64>(value.Scalar) != number)
            {
                scripting::Reject(state, 1, "exact integer required");
            }
        }
        return value;
    }
    static void Push(lua_State* state, Value value) noexcept
    {
        if (value.Type == Kind::Boolean)
        {
            lua_pushboolean(state, value.Scalar != 0);
        }
        else if (value.Type == Kind::Uint32)
        {
            lua_pushnumber(state, value.Scalar);
        }
        else if (IsReference(value.Type) == true)
        {
            // Admission already matched the value with the bindings.
            const ReferenceBindings& references = GetReferences(state);
            const AssetReference* assetOrNull = references.GetAssetOrNull({ .Index = value.Scalar });
            const WorldEntityReference* entityOrNull = references.FindWorldEntityReferenceOrNull(value.Entity);
            std::string_view id;
            if (value.Type == Kind::Asset && assetOrNull != nullptr)
            {
                id = assetOrNull->Id;
            }
            else if (value.Type == Kind::WorldEntity && entityOrNull != nullptr)
            {
                id = entityOrNull->Id;
            }
            else
            {
                scripting::Reject(state, 1, "reference outside this package");
            }
            lua_pushlstring(state, id.data(), id.size());
        }
        else
        {
            auto* ref = static_cast<EntityRef*>(lua_newuserdatatagged(state, sizeof(EntityRef), ENTITY_TAG));
            new (ref) EntityRef(value.Entity);
        }
    }
    static void PushRecord(lua_State* state, const Record& record, std::span<const FieldSpec> specs) noexcept
    {
        lua_createtable(state, 0, static_cast<int32>(specs.size()));
        for (const auto& field : specs)
        {
            Push(state, FieldValue(record, field.Id));
            lua_setfield(state, -2, field.Name);
        }
        lua_setreadonly(state, -1, 1);
    }
    static const FieldSpec& StateField(lua_State* state) noexcept
    {
        auto& current = Current(state);
        const auto* facade = static_cast<const StateFacade*>(lua_touserdatatagged(state, 1, STATE_TAG));
        if (facade == nullptr || facade->Epoch != scripting::GetCallContext(state).Epoch)
        {
            scripting::Reject(state, 1, "expired state facade");
        }
        if (lua_type(state, 2) != LUA_TSTRING)
        {
            scripting::Reject(state, 1, "field name required");
        }
        usize length = 0;
        const char* name = lua_tolstring(state, 2, &length);
        for (const auto& field : current.Owner->Schema.State)
        {
            if (length == std::strlen(field.Name) && std::memcmp(name, field.Name, length) == 0)
            {
                return field;
            }
        }
        scripting::Reject(state, 1, "unknown state field");
    }
    static int32 ReadState(lua_State* state) noexcept
    {
        const auto& field = StateField(state);
        Push(state, FieldValue(Current(state).Candidate->State(), field.Id));
        return 1;
    }
    static int32 WriteState(lua_State* state) noexcept
    {
        const auto& field = StateField(state);
        const auto value = Read(state, 3, field.Type);
        if (value.Scalar < field.Min || value.Scalar > field.Max)
        {
            scripting::Reject(state, 1, "declared state range");
        }
        auto& record = Current(state).Candidate->State();
        for (uint32 i = 0; i < record.Count; ++i)
        {
            if (record.Items[i].Id == field.Id)
            {
                record.Items[i].Data = value;
            }
        }
        return 0;
    }
    static int32 Request(lua_State* state) noexcept
    {
        auto& current = Current(state);
        const auto index = static_cast<usize>(lua_tointeger(state, lua_upvalueindex(1)));
        const auto& op = current.Owner->Schema.Operations[index];
        scripting::GetCallContext(state).Operation = op.Id;
        if (lua_gettop(state) != static_cast<int32>(op.Arguments.size()))
        {
            scripting::Reject(state, 1, "operation arity");
        }
        // Value::Type defaults to Kind::Uint32; LLVM 23 overlooks that initializer
        // when checking value-initialized arrays. The provider regression checks it.
        // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
        Value values[4]{};
        for (usize i = 0; i < op.Arguments.size(); ++i)
        {
            values[i] = Read(state, static_cast<int32>(i + 1), op.Arguments[i].Type);
        }
        const auto result = current.Candidate->Request(op.Id, {values, op.Arguments.size()});
        scripting::GetCallContext(state).NativeStatus = static_cast<uint32>(result.Status);
        constexpr const char* NAMES[] =
            {"Accepted", "InvalidValue", "InvalidEntity", "InvalidPhase", "MissingCapability", "CapacityExceeded"};
        lua_createtable(state, 0, 2);
        lua_pushstring(state, NAMES[static_cast<uint8>(result.Status)]);
        lua_setfield(state, -2, "Status");
        lua_pushnumber(state, result.Token);
        lua_setfield(state, -2, "Token");
        lua_setreadonly(state, -1, 1);
        return 1;
    }
    static BorrowedView<const char> ReadText(lua_State* state, int32 index) noexcept
    {
        if (lua_type(state, index) != LUA_TSTRING)
        {
            scripting::Reject(state, 1, "Debug expects plain text");
        }
        usize size = 0;
        const char* bytes = lua_tolstring(state, index, &size);
        if (size != 0 && bytes[size - 1] == '\0')
        {
            return {nullptr, 1};
        }
        return {bytes, size};
    }

    static logging::DebugSource GetSource(lua_State* state, const Context& context) noexcept
    {
        logging::DebugSource source;
        source.Serial = context.Candidate->Input().Tick;
        lua_Debug information{};
        if (lua_getinfo(state, 1, "sl", &information) != 0 && information.source != nullptr)
        {
            for (const scripting::Program& program : context.Owner->Programs)
            {
                if (program.Source != nullptr && std::strcmp(program.Source, information.source) == 0)
                {
                    source.Asset = program.Asset;
                    const uint32 offset = context.Owner->Schema.SourceLineOffset;
                    if (information.currentline > 0 && static_cast<uint32>(information.currentline) > offset)
                    {
                        source.Line = static_cast<uint32>(information.currentline) - offset;
                    }
                    break;
                }
            }
        }
        return source;
    }

    static int32 Print(lua_State* state) noexcept
    {
        const Context& context = Current(state);
        static_cast<void>(context.Candidate->GetDebugText().Print(ReadText(state, 1), GetSource(state, context)));
        return 0;
    }

    static int32 Watch(lua_State* state) noexcept
    {
        constexpr int32 VALUE_INDEX = 3;
        constexpr int32 UNIT_INDEX = 4;
        const Context& context = Current(state);
        logging::DebugValue value;
        switch (lua_type(state, VALUE_INDEX))
        {
            case LUA_TNUMBER:
                value.Number = lua_tonumber(state, VALUE_INDEX);
                break;
            case LUA_TBOOLEAN:
                value.Kind = logging::DebugValueKind::Boolean;
                value.Number = lua_toboolean(state, VALUE_INDEX) != 0 ? 1 : 0;
                break;
            case LUA_TSTRING:
                value.Kind = logging::DebugValueKind::Text;
                value.Text = ReadText(state, VALUE_INDEX);
                break;
            default:
                scripting::Reject(state, 1, "Debug.Watch expects a number, boolean or string");
        }
        BorrowedView<const char> unit;
        if (lua_isnoneornil(state, UNIT_INDEX) == 0)
        {
            unit = ReadText(state, UNIT_INDEX);
        }
        static_cast<void>(context.Candidate->GetDebugText()
                              .Watch(ReadText(state, 1), ReadText(state, 2), value, unit, GetSource(state, context)));
        return 0;
    }

    static int32 Clear(lua_State* state) noexcept
    {
        static_cast<void>(Current(state).Candidate->GetDebugText().Clear(ReadText(state, 1)));
        return 0;
    }

    static int32 Install(lua_State* state) noexcept
    {
        const auto* owner = static_cast<const Impl*>(scripting::GetCallContext(state).User);
        lua_createtable(state, 0, 3);
        lua_pushcfunction(state, ReadState, "State.__index");
        lua_setfield(state, -2, "__index");
        lua_pushcfunction(state, WriteState, "State.__newindex");
        lua_setfield(state, -2, "__newindex");
        lua_pushstring(state, "locked");
        lua_setfield(state, -2, "__metatable");
        lua_setreadonly(state, -1, 1);
        lua_setuserdatametatable(state, STATE_TAG);
        lua_createtable(state, 0, static_cast<int32>(owner->Schema.Operations.size()));
        for (usize i = 0; i < owner->Schema.Operations.size(); ++i)
        {
            lua_pushinteger(state, static_cast<int32>(i));
            lua_pushcclosure(state, Request, owner->Schema.Operations[i].Name, 1);
            lua_setfield(state, -2, owner->Schema.Operations[i].Name);
        }
        lua_setreadonly(state, -1, 1);
        lua_setglobal(state, "__ludus_api");
        constexpr int32 DEBUG_FUNCTIONS = 3;
        lua_createtable(state, 0, DEBUG_FUNCTIONS);
        lua_pushcfunction(state, Print, "Debug.Print");
        lua_setfield(state, -2, "Print");
        lua_pushcfunction(state, Watch, "Debug.Watch");
        lua_setfield(state, -2, "Watch");
        lua_pushcfunction(state, Clear, "Debug.Clear");
        lua_setfield(state, -2, "Clear");
        lua_setreadonly(state, -1, 1);
        lua_setglobal(state, "Debug");
        return 0;
    }
    static int32 Arguments(lua_State* state) noexcept
    {
        const auto& current = Current(state);
        const auto& input = current.Candidate->Input();
        PushRecord(state, input.Config, current.Owner->Schema.Config);
        auto* facade =
            static_cast<StateFacade*>(lua_newuserdatataggedwithmetatable(state, sizeof(StateFacade), STATE_TAG));
        new (facade) StateFacade{scripting::GetCallContext(state).Epoch};
        PushRecord(state, input.Event, current.Owner->Schema.Event);
        lua_getglobal(state, "__ludus_api");
        return 4;
    }
    bool Package(std::span<const uint8> bytes, usize& count) noexcept
    {
        using namespace detail;
        uint32 version = 0;
        uint32 total = 0;
        uint32 programs = 0;
        uint32 referenceBytes = 0;
        uint8 profile[32]{}, contract[32]{};
        if (bytes.size() < PACKAGE_HEADER_BYTES || bytes.size() > MAX_PACKAGE_BYTES ||
            std::memcmp(bytes.data(), PACKAGE_MAGIC, sizeof(PACKAGE_MAGIC)) != 0 ||
            TryReadLittleEndian({bytes.data() + PACKAGE_VERSION_OFFSET, bytes.size() - PACKAGE_VERSION_OFFSET},
                                version) == false ||
            version != PACKAGE_VERSION ||
            TryReadLittleEndian({bytes.data() + PACKAGE_TOTAL_OFFSET, bytes.size() - PACKAGE_TOTAL_OFFSET}, total) ==
                false ||
            total != bytes.size() ||
            TryReadLittleEndian(
                {bytes.data() + PACKAGE_PROGRAM_COUNT_OFFSET, bytes.size() - PACKAGE_PROGRAM_COUNT_OFFSET},
                programs) == false ||
            programs == 0 || programs > MAX_PACKAGE_PROGRAMS ||
            TryReadLittleEndian(
                {bytes.data() + PACKAGE_REFERENCE_BYTES_OFFSET, bytes.size() - PACKAGE_REFERENCE_BYTES_OFFSET},
                referenceBytes) == false ||
            referenceBytes > bytes.size() - PACKAGE_HEADER_BYTES ||
            detail::TryReadDigest(LuauProfile(), profile) == false ||
            detail::TryReadDigest(Schema.Digest, contract) == false ||
            std::memcmp(bytes.data() + PACKAGE_PROFILE_OFFSET, profile, DIGEST_BYTES) != 0 ||
            std::memcmp(bytes.data() + PACKAGE_CONTRACT_OFFSET, contract, DIGEST_BYTES) != 0)
        {
            return false;
        }
        std::memcpy(PackageKey, bytes.data() + PACKAGE_KEY_OFFSET, DIGEST_BYTES);
        // ReferenceBindings reads the table after the programs.
        bytes = bytes.first(bytes.size() - referenceBytes);
        usize cursor = PACKAGE_HEADER_BYTES;
        bool entrypoint = false;
        for (uint32 i = 0; i < programs; ++i)
        {
            if (bytes.size() - cursor < 88)
            {
                return false;
            }
            auto data = bytes.subspan(cursor, 88);
            auto& program = Programs[i];
            uint32 size = 0, flags = 0;
            (void)TryReadLittleEndian({data.data(), data.size()}, program.Asset);
            (void)TryReadLittleEndian({data.data() + PROGRAM_REVISION_OFFSET, data.size() - PROGRAM_REVISION_OFFSET},
                                      program.Revision);
            (void)TryReadLittleEndian({data.data() + PROGRAM_SIZE_OFFSET, data.size() - PROGRAM_SIZE_OFFSET}, size);
            (void)TryReadLittleEndian({data.data() + PROGRAM_FLAGS_OFFSET, data.size() - PROGRAM_FLAGS_OFFSET}, flags);
            if (program.Asset == 0 || program.Revision == 0 || size == 0 || size > 262144 ||
                (flags & ~uint32{0x10f}) != 0 || (flags & 15U) > 8)
            {
                return false;
            }
            for (uint32 j = 0; j < i; ++j)
            {
                if (program.Asset == Programs[j].Asset)
                {
                    return false;
                }
            }
            program.DependencyCount = static_cast<uint8>(flags & 15U);
            program.Entrypoint = (flags & 0x100U) != 0;
            entrypoint = entrypoint || program.Entrypoint;
            for (uint32 j = 0; j < 8; ++j)
            {
                (void)TryReadLittleEndian(
                    {data.data() + PROGRAM_DEPENDENCIES_OFFSET + static_cast<usize>(j) * sizeof(uint64),
                     sizeof(uint64)},
                    program.Dependencies[j]);
                if ((j < program.DependencyCount) == (program.Dependencies[j] == 0))
                {
                    return false;
                }
                if (j < program.DependencyCount)
                {
                    for (uint32 k = 0; k < j; ++k)
                    {
                        if (program.Dependencies[j] == program.Dependencies[k])
                        {
                            return false;
                        }
                    }
                }
            }
            cursor += 88;
            if (bytes.size() - cursor < size || bytes[cursor] == 0)
            {
                return false;
            }
            program.Code = bytes.data() + cursor;
            program.Bytes = size;
            constexpr char HEX[] = "0123456789abcdef";
            std::memcpy(Names[i], "@asset/", 7);
            for (usize j = 0; j < 16; ++j)
            {
                Names[i][22 - j] = HEX[(program.Asset >> (j * 4U)) & 15U];
            }
            program.Source = Names[i];
            cursor += size;
        }
        count = programs;
        return entrypoint && cursor == bytes.size();
    }
};
static_assert(std::is_trivially_destructible_v<Value>);
static_assert(std::is_trivially_destructible_v<Outcome>);
static_assert(std::is_trivially_destructible_v<EntityRef>);
static_assert(std::is_trivially_destructible_v<Record>);
static_assert(std::is_trivially_destructible_v<Services>);
static_assert(std::is_trivially_destructible_v<CommandResult>);
static_assert(std::is_trivially_destructible_v<Transaction>);

// Owner-thread acquisition, candidate publication and invocation retirement.
LuauProvider::~LuauProvider() noexcept
{
    LUDUS_REQUIRE(Close() != Status::Reentrant);
}
Status LuauProvider::Load(const Contract& contract,
                          std::span<const uint8> trusted_package,
                          usize heap_limit,
                          uint32 safepoints) noexcept
{
    if (mImpl != nullptr && mImpl->Busy)
    {
        return Status::Reentrant;
    }
    if (mImpl != nullptr && mImpl->Pending != nullptr)
    {
        return Status::Paused;
    }
    if (ValidContract(contract) == false)
    {
        return Status::InvalidContract;
    }
    if (heap_limit == 0 || safepoints == 0)
    {
        return Status::InvalidInput;
    }
    auto* candidate = new (std::nothrow) Impl;
    if (candidate == nullptr)
    {
        return Status::AllocationFailure;
    }
    candidate->Schema = contract;
    usize count = 0;
    Status status = Status::InvalidPackage;
    if (candidate->Package(trusted_package, count))
    {
        candidate->Vm.SetHeapLimit(heap_limit);
        candidate->Vm.SetSafepointLimit(safepoints);
        status = Convert(candidate->Vm.LoadPrograms(candidate->Programs, count, Impl::Install, candidate));
    }
    if (status != Status::Completed)
    {
        delete candidate;
        return status;
    }
    delete mImpl;
    mImpl = candidate;
    return Status::Completed;
}
Status
LuauProvider::Invoke(const Invocation& input, Services services, Outcome& output, Diagnostic& diagnostic) noexcept
{
    if (mImpl == nullptr)
    {
        diagnostic = { .Code = Status::NotReady };
        return Status::NotReady;
    }
    if (mImpl->Busy)
    {
        diagnostic = { .Code = Status::Reentrant };
        return Status::Reentrant;
    }
    if (mImpl->Pending != nullptr)
    {
        diagnostic = { .Code = Status::Paused };
        return Status::Paused;
    }
    mImpl->Vm.EnableDebugger(false);
    mImpl->Busy = true;
    if (mImpl->HasForeignReferences(services) == true || ValidInput(mImpl->Schema, input, services) == false)
    {
        mImpl->Busy = false;
        diagnostic = { .Code = Status::InvalidInput };
        return Status::InvalidInput;
    }
    bool found = false;
    for (const auto& program : mImpl->Programs)
    {
        found |= program.Entrypoint && program.Asset == input.Asset && program.Revision == input.Revision;
    }
    if (found == false)
    {
        mImpl->Busy = false;
        diagnostic = { .Code = Status::InvalidInput };
        return Status::InvalidInput;
    }
    Transaction candidate(mImpl->Schema, input, services);
    Impl::Context context{ .Owner = mImpl, .Candidate = &candidate };
    scripting::Diagnostic detail;
    mImpl->Busy = true;
    const auto result = mImpl->Vm.Invoke(
        {
            .Asset = input.Asset,
            .Revision = input.Revision,
            .Execution = input.Execution,
            .Instance = input.Instance,
            .World = input.World,
            .Session = input.Session,
            .Tick = input.Tick,
            .Phase = static_cast<uint8>(input.Phase),
        },
        &context,
        Impl::Arguments,
        detail);
    mImpl->Busy = false;
    diagnostic = { .Code = Convert(result), .Operation = detail.Operation, .NativeStatus = detail.NativeStatus };
    std::memcpy(diagnostic.Message, detail.Message, sizeof(diagnostic.Message));
    if (diagnostic.Code == Status::Completed)
    {
        output = candidate.mCandidate;
    }
    return diagnostic.Code;
}
Status LuauProvider::FinishDebug(Diagnostic& diagnostic, Outcome& output) noexcept
{
    mImpl->Busy = false;
    if (diagnostic.Code == Status::Paused)
    {
        if (mNextStop == ~uint64{0})
        {
            mImpl->Vm.Close();
            diagnostic.Code = Status::Interrupted;
        }
        else
        {
            mImpl->DebugStop = ++mNextStop;
        }
    }
    if (diagnostic.Code == Status::Completed)
    {
        output = mImpl->Pending->mCandidate;
    }
    if (diagnostic.Code != Status::Paused)
    {
        delete mImpl->Pending;
        mImpl->Pending = nullptr;
        mImpl->DebugContext = {};
    }
    return diagnostic.Code;
}
Status
LuauProvider::BeginDebug(const Invocation& input, Services services, Outcome& output, Diagnostic& diagnostic) noexcept
{
    if (mImpl == nullptr || mImpl->Busy || mImpl->Pending != nullptr)
    {
        diagnostic =
        {
            .Code = mImpl == nullptr ? Status::NotReady : (mImpl->Busy ? Status::Reentrant : Status::Paused),
        };
        return diagnostic.Code;
    }
    mImpl->Busy = true;
    bool found = false;
    for (const auto& program : mImpl->Programs)
    {
        found |= program.Entrypoint && program.Asset == input.Asset && program.Revision == input.Revision;
    }
    if (found == false || mImpl->HasForeignReferences(services) == true ||
        ValidInput(mImpl->Schema, input, services) == false)
    {
        mImpl->Busy = false;
        diagnostic = { .Code = Status::InvalidInput };
        return diagnostic.Code;
    }
    mImpl->DebugInput = input;
    mImpl->Pending = new (std::nothrow) Transaction(mImpl->Schema, mImpl->DebugInput, services);
    if (mImpl->Pending == nullptr)
    {
        mImpl->Busy = false;
        diagnostic = { .Code = Status::AllocationFailure };
        return diagnostic.Code;
    }
    mImpl->DebugContext = { .Owner = mImpl, .Candidate = mImpl->Pending };
    mImpl->Vm.EnableDebugger(true);
    scripting::Diagnostic detail;
    const auto status = mImpl->Vm.Invoke(
        {
            .Asset = input.Asset,
            .Revision = input.Revision,
            .Execution = input.Execution,
            .Instance = input.Instance,
            .World = input.World,
            .Session = input.Session,
            .Tick = input.Tick,
            .Phase = static_cast<uint8>(input.Phase),
        },
        &mImpl->DebugContext,
        Impl::Arguments,
        detail);
    diagnostic = { .Code = Convert(status), .Operation = detail.Operation, .NativeStatus = detail.NativeStatus };
    std::memcpy(diagnostic.Message, detail.Message, sizeof(diagnostic.Message));
    return FinishDebug(diagnostic, output);
}
Status LuauProvider::ResumeDebug(uint64 expected_stop, DebugMode mode, Outcome& output, Diagnostic& diagnostic) noexcept
{
    if (mImpl == nullptr || mImpl->Busy)
    {
        diagnostic = { .Code = mImpl == nullptr ? Status::NotReady : Status::Reentrant };
        return diagnostic.Code;
    }
    if (mImpl->Pending == nullptr || mImpl->Vm.IsPaused() == false || expected_stop == 0 ||
        expected_stop != mImpl->DebugStop || static_cast<uint8>(mode) > static_cast<uint8>(DebugMode::Out))
    {
        diagnostic = { .Code = Status::InvalidInput };
        return diagnostic.Code;
    }
    mImpl->Busy = true;
    scripting::Diagnostic detail;
    const auto status = mImpl->Vm.Resume(static_cast<scripting::ResumeMode>(mode), detail);
    diagnostic = { .Code = Convert(status), .Operation = detail.Operation, .NativeStatus = detail.NativeStatus };
    std::memcpy(diagnostic.Message, detail.Message, sizeof(diagnostic.Message));
    return FinishDebug(diagnostic, output);
}
int32 LuauProvider::Breakpoint(uint64 asset, int32 compiled_line, bool enabled) noexcept
{
    if (mImpl == nullptr || mImpl->Busy || compiled_line <= 0 || compiled_line > 65536)
    {
        return -1;
    }
    mImpl->Busy = true;
    mImpl->Vm.EnableDebugger(true);
    const auto result = mImpl->Vm.Breakpoint({ .Asset = asset, .Line = compiled_line, .Enabled = enabled });
    if (result < 0 && mImpl->Vm.GetMemory().Live == 0)
    {
        delete mImpl->Pending;
        mImpl->Pending = nullptr;
        mImpl->DebugStop = 0;
    }
    mImpl->Busy = false;
    return result;
}
bool LuauProvider::Inspect(DebugSnapshot& output) const noexcept
{
    if (mImpl == nullptr || mImpl->Busy)
    {
        return false;
    }
    const auto& source = mImpl->Vm.Inspect();
    DebugSnapshot candidate;
    candidate.Paused = mImpl->Vm.IsPaused();
    if (candidate.Paused)
    {
        candidate.Stop = mImpl->DebugStop;
        candidate.FrameCount = source.FrameCount;
        candidate.LocalCount = source.LocalCount;
        if (mImpl->Pending != nullptr)
        {
            candidate.StagedCommandCount = mImpl->Pending->mCandidate.Count;
        }
        candidate.Truncated = source.Truncated;
        candidate.IsBreakpoint = source.IsBreakpoint;
        for (uint32 i = 0; i < source.FrameCount; ++i)
        {
            std::memcpy(candidate.Frames[i].Source, source.Frames[i].Source, sizeof(candidate.Frames[i].Source));
            std::memcpy(candidate.Frames[i].Function, source.Frames[i].Function, sizeof(candidate.Frames[i].Function));
            candidate.Frames[i].Line = source.Frames[i].Line;
        }
        for (uint32 i = 0; i < source.LocalCount; ++i)
        {
            std::memcpy(candidate.Locals[i].Name, source.Locals[i].Name, sizeof(candidate.Locals[i].Name));
            candidate.Locals[i].Kind = static_cast<uint8>(source.Locals[i].Kind);
            candidate.Locals[i].Number = source.Locals[i].Number;
            candidate.Locals[i].Boolean = source.Locals[i].Boolean;
            std::memcpy(candidate.Locals[i].Bytes, source.Locals[i].Bytes, sizeof(candidate.Locals[i].Bytes));
            candidate.Locals[i].Truncated = source.Locals[i].Truncated;
        }
    }
    output = candidate;
    return true;
}
Status LuauProvider::Close() noexcept
{
    if (mImpl != nullptr && mImpl->Busy)
    {
        return Status::Reentrant;
    }
    delete mImpl;
    mImpl = nullptr;
    return Status::Completed;
}
usize LuauProvider::LiveBytes() const noexcept
{
    return mImpl == nullptr ? 0 : mImpl->Vm.GetMemory().Live;
}
usize LuauProvider::PeakLiveBytes() const noexcept
{
    return mImpl == nullptr ? 0 : mImpl->Vm.GetMemory().Peak;
}
void LuauProvider::ResetPeakLiveBytes() noexcept
{
    if (mImpl != nullptr && mImpl->Busy == false)
    {
        mImpl->Vm.ResetPeak();
    }
}
CollectorPauses LuauProvider::GetCollectorPauses() const noexcept
{
    if (mImpl == nullptr)
    {
        return {};
    }
    const scripting::CallContext& collector = mImpl->Vm.GetCollector();
    const CollectorPauses pauses
    {
        .Steps = collector.CollectorSteps,
        .TotalNanoseconds = collector.CollectorNanoseconds,
        .MaxStepNanoseconds = collector.CollectorMaxStepNanoseconds,
    };
    return pauses;
}
void LuauProvider::ResetCollectorPauses() noexcept
{
    if (mImpl != nullptr && mImpl->Busy == false)
    {
        mImpl->Vm.ResetCollector();
    }
}
} // namespace ludus::runtime::behavior
