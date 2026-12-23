// Original installed-SDK example. A generation owns its provider, checkpoint,
// safe debug copies and generated maps. GameHost's prepared reload protocol
// retires Destroy/VM callbacks before releasing the native module lease.
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
#    include <ludus/foundation/parsing/json.hpp>
#endif
#include <ludus/runtime/behavior/behavior.h>
#include <ludus/runtime/behavior/references.h>
#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_api/services.h>

#include <cstring>
#include <new>
#include <span>
#include <string_view>

#include "checkpoint_layout.h"
#include "contract.h"
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
#    include "debug_maps.h"
#endif
#include "door_input.h"
#include "package.h"
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
#    include "play_trace.h"
#endif

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::game_api;
namespace behavior = ludus::runtime::behavior;
namespace project = ludus::sample;
using project::CHECKPOINT_APPLIED_OFFSET;
using project::CHECKPOINT_EXECUTION_OFFSET;
using project::CHECKPOINT_FIRST_STATE_BYTES_OFFSET;
using project::CHECKPOINT_PREVIOUS_ACTIONS_OFFSET;
using project::CHECKPOINT_REQUEST_OPERATION_OFFSET;
using project::CHECKPOINT_REQUEST_STATUS_OFFSET;
using project::CHECKPOINT_SECOND_APPLIED_OFFSET;
using project::CHECKPOINT_STATE_OFFSET;
using project::DOOR_COUNT;
/// Behavior asset that a door interaction invokes.
constexpr uint64 DOOR_ASSET = 0x100;
/// Capability the contract's door request requires. The sample grants no other, so a locked door gets none.
constexpr uint64 DOOR_CAPABILITY = 1;
/// Simulation phase of door interactions.
constexpr uint32 DOOR_PHASE = 3;
/// Behavior asset that runs once when the World loads, with the phase and capability of the finish request.
constexpr uint64 FINISH_ASSET = 0x102;
constexpr uint32 WORLD_LOAD_PHASE = 1;
constexpr uint64 FINISH_CAPABILITY = 4;
constexpr uint32 DOOR_FINISH_OPERATION = 202;
/// Authored World entity ID of each door, indexed by door slot. Scripts name doors by these IDs.
constexpr StaticArray<std::string_view, DOOR_COUNT> DOOR_IDS = {{"door/entrance", "door/vault"}};
/// Clear colour of the first door: red while closed, green once opened, with more blue once it has a finish.
constexpr float32 CLOSED_RED = 0.3F;
constexpr float32 OPENED_GREEN = 0.6F;
constexpr float32 DOOR_BLUE = 0.15F;
constexpr float32 FINISHED_BLUE = 0.45F;
/// Checkpoint container format the sample writes.
constexpr uint32 CHECKPOINT_FORMAT_VERSION = 1;
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
/// Highest script line a breakpoint request may name.
constexpr uint64 MAX_BREAKPOINT_LINE = 65536;
/// Largest amount one interact request may apply.
constexpr uint64 MAX_INTERACT_AMOUNT = 10;
#endif
struct Owner
{
    behavior::LuauProvider Scripts;
    CreateInfo Info;
    /// Doors and materials that the cooked scripts name, resolved for this execution.
    behavior::ReferenceBindings References;
    /// Material of each door, chosen by the World-load script; an empty reference keeps the plain door.
    StaticArray<behavior::AssetRef, DOOR_COUNT> Finishes = {};
    /// Declared state of each door, indexed by door slot. Record initializes its own items.
    StaticArray<behavior::Record, DOOR_COUNT> States;
    behavior::Diagnostic Last;
    uint64 Execution = 0;
    uint64 Tick = 0;
    /// Door-open commands applied to each door.
    StaticArray<uint64, DOOR_COUNT> Applied = {};
    uint64 PreviousActions = 0;
    /// Door request of the last completed invocation: operation and CommandStatus, 0 when it made none.
    uint64 RequestOperation = 0;
    uint64 RequestStatus = 0;
    /// Door that the running or paused invocation targets.
    usize PendingDoor = 0;
    bool Quiesced = false;
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
    /// Inputs and door decisions since the door state began, for an editor's Play capture.
    project::PlayTrace Trace;
#endif
};
Owner* AsOwner(GameInstance* instance) noexcept
{
    return reinterpret_cast<Owner*>(instance);
}
bool Alive(void*, behavior::EntityRef ref) noexcept
{
    return ref.Slot < DOOR_COUNT && ref.Generation == 1;
}
behavior::Services GetServices(const Owner& owner) noexcept
{
    return { .IsAlive = Alive, .ReferencesOrNull = &owner.References };
}
/// Finds a door of this World by its authored ID.
bool FindDoor(void* user, std::string_view id, behavior::EntityRef& outEntity) noexcept
{
    const Owner& owner = *static_cast<const Owner*>(user);
    for (usize door = 0; door < DOOR_COUNT; ++door)
    {
        if (DOOR_IDS[door] == id)
        {
            outEntity = {owner.Info.ProjectId, owner.Info.GameId, owner.Execution, static_cast<uint32>(door), 1};
            return true;
        }
    }
    return false;
}
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
/// @brief Starts a new Play trace at the owner's current door state.
void BeginTrace(Owner& inoutOwner, bool isRestored) noexcept
{
    inoutOwner.Trace = {};
    inoutOwner.Trace.IsRestored = isRestored;
    inoutOwner.Trace.InitialTick = inoutOwner.Tick;
    for (usize door = 0; door < DOOR_COUNT; ++door)
    {
        inoutOwner.Trace.InitialInteractions[door] = inoutOwner.States[door].Items[0].Data.Scalar;
        inoutOwner.Trace.InitialApplied[door] = inoutOwner.Applied[door];
    }
}
#endif
void ResetDoors(Owner& outOwner) noexcept
{
    for (usize door = 0; door < DOOR_COUNT; ++door)
    {
        outOwner.States[door] = project::MakeState({});
        outOwner.Applied[door] = 0;
    }
    outOwner.RequestOperation = 0;
    outOwner.RequestStatus = 0;
}
/// @brief Builds the invocation of one door interaction; a locked door gets no capability.
behavior::Invocation
MakeDoorInvocation(const Owner& owner, uint64 asset, usize door, bool isLocked, uint32 amount) noexcept
{
    behavior::Invocation call
    {
        .Asset = asset,
        .Revision = 1,
        .Instance = door + 1,
        .World = owner.Info.ProjectId,
        .Session = owner.Info.GameId,
        .Execution = owner.Execution,
        .Tick = owner.Tick + 1,
        .Phase = DOOR_PHASE,
        .Capabilities = isLocked == true ? 0 : DOOR_CAPABILITY,
    };
    call.Config = project::MakeConfig({});
    call.State = owner.States[door];
    call.Event = project::MakeEvent(
    {
        .Target = {call.World, call.Session, call.Execution, static_cast<uint32>(door), 1},
        .Amount = amount,
    });
    return call;
}
/// @brief Loads the World for the current execution: resolves named references, then runs the finish script.
///
/// Door state, ticks and the Play trace belong to interactions and do not change here.
/// @return False after logging the cause, such as a script that names a door this World does not have.
bool LoadWorld(Owner& inoutOwner) noexcept
{
    behavior::Diagnostic diagnostic;
    behavior::Outcome outcome;
    behavior::Status status =
        inoutOwner.References.Bind(project::SCHEMA, project::PACKAGE, {&inoutOwner, FindDoor}, diagnostic);
    if (status == behavior::Status::Completed)
    {
        behavior::Invocation call = MakeDoorInvocation(inoutOwner, FINISH_ASSET, 0, false, 1);
        call.Phase = WORLD_LOAD_PHASE;
        call.Capabilities = FINISH_CAPABILITY;
        status = inoutOwner.Scripts.Invoke(call, GetServices(inoutOwner), outcome, diagnostic);
    }
    if (status != behavior::Status::Completed)
    {
        const HostServices* servicesOrNull = inoutOwner.Info.Services;
        if (servicesOrNull != nullptr && servicesOrNull->Log != nullptr)
        {
            const char* message =
                diagnostic.Message[0] == '\0' ? "The World load script failed without a message." : diagnostic.Message;
            servicesOrNull->Log(servicesOrNull->Context, LogSeverity::Error, message, std::strlen(message));
        }
        return false;
    }
    inoutOwner.Finishes = {};
    for (uint32 i = 0; i < outcome.Count; ++i)
    {
        const behavior::Command& command = outcome.Commands[i];
        if (command.Operation == DOOR_FINISH_OPERATION)
        {
            inoutOwner.Finishes[command.Arguments[0].Entity.Slot] = { .Index = command.Arguments[1].Scalar };
        }
    }
    return true;
}
/// @brief Publishes a completed invocation of the pending door.
///
/// Each admitted command applies to the door its entity argument names, so a rule that targets another door shows
/// on that door's count.
void PublishCompletion(Owner& inoutOwner, const behavior::Outcome& outcome) noexcept
{
    const usize door = inoutOwner.PendingDoor;
    inoutOwner.States[door] = outcome.State;
    for (uint32 i = 0; i < outcome.Count; ++i)
    {
        const behavior::Command& command = outcome.Commands[i];
        const bool isDoorTarget = command.Count != 0 && command.Arguments[0].Type == behavior::Kind::Entity &&
                                  command.Arguments[0].Entity.Slot < DOOR_COUNT;
        ++inoutOwner.Applied[isDoorTarget == true ? command.Arguments[0].Entity.Slot : door];
    }
    inoutOwner.RequestOperation = inoutOwner.Last.Operation;
    inoutOwner.RequestStatus = inoutOwner.Last.NativeStatus;
    ++inoutOwner.Tick;
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
    inoutOwner.Trace.Append(
    {
        .Kind = project::TraceKind::Decision,
        .Tick = inoutOwner.Tick,
        .Door = door,
        .Interactions = inoutOwner.States[door].Items[0].Data.Scalar,
        .Applied = inoutOwner.Applied[door],
        .RequestOperation = inoutOwner.RequestOperation,
        .RequestStatus = inoutOwner.RequestStatus,
    });
#endif
}
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
void Id(parsing::JsonWriter& writer, uint64 value) noexcept
{
    constexpr char HEX[] = "0123456789abcdef";
    char bytes[16] = {};
    for (usize i = 0; i < 16; ++i)
    {
        bytes[15 - i] = HEX[(value >> (i * 4)) & 15U];
    }
    writer.String({bytes, sizeof(bytes)});
}
bool Hex(std::string_view text, uint64& output) noexcept
{
    if (text.size() != 16)
    {
        return false;
    }
    uint64 value = 0;
    for (const char c : text)
    {
        if ((c < '0' || c > '9') && (c < 'a' || c > 'f'))
        {
            return false;
        }
        value = (value << 4U) | static_cast<uint64>(c <= '9' ? c - '0' : c - 'a' + 10);
    }
    output = value;
    return true;
}
#endif
// Thanks to Glenn Fowler, Landon Curt Noll and Phong Vo, "FNV Hash",
// "FNV-1a alternate algorithm" and "Parameters of the FNV-1/FNV-1a hash":
// https://www.isthe.com/chongo/tech/comp/fnv/ . Adopt the XOR/multiply sequence
// and published constants for a non-cryptographic hash; collisions remain possible.
uint64 Digest(ByteView bytes) noexcept
{
    uint64 value = 14695981039346656037ULL;
    for (usize i = 0; i < bytes.Size; ++i)
    {
        value = (value ^ bytes.Data[i]) * 1099511628211ULL;
    }
    return value;
}
Status Query(GameMetadata* out) noexcept
{
    if (out == nullptr)
    {
        return Status::InvalidArgument;
    }
    *out =
    {
        .StructSize = sizeof(GameMetadata),
        .AbiMajor = kAbiMajor,
        .AbiMinor = kAbiMinor,
        .Capabilities = static_cast<uint32>(Capability::Reload)
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
                        | static_cast<uint32>(Capability::ScriptDebug)
#endif
            ,
        .CheckpointSchemaVersion = project::CHECKPOINT_SCHEMA_VERSION,
        .IdentityLength = sizeof(LUDUS_EXAMPLE_IDENTITY) - 1,
    };
    std::memcpy(out->Identity, LUDUS_EXAMPLE_IDENTITY, out->IdentityLength);
    return Status::Ok;
}
Owner* Make(const CreateInfo* info) noexcept
{
    if (info == nullptr || info->StructSize < sizeof(CreateInfo) || info->ModuleGeneration == 0)
    {
        return nullptr;
    }
    auto* owner = new (std::nothrow) Owner;
    if (owner == nullptr)
    {
        return nullptr;
    }
    owner->Info = *info;
    owner->Info.AuthoredDocument = {};
    if (owner->Info.ProjectId == 0)
    {
        owner->Info.ProjectId = 1;
    }
    if (owner->Info.GameId == 0)
    {
        owner->Info.GameId = 1;
    }
    owner->Execution = info->ModuleGeneration;
    ResetDoors(*owner);
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
    BeginTrace(*owner, false);
#endif
    if (owner->Scripts.Load(project::SCHEMA, project::PACKAGE) != behavior::Status::Completed ||
        LoadWorld(*owner) == false)
    {
        delete owner;
        return nullptr;
    }
    return owner;
}
Status Create(const CreateInfo* info, GameInstance** out) noexcept
{
    if (out == nullptr)
    {
        return Status::InvalidArgument;
    }
    auto* owner = Make(info);
    if (owner == nullptr)
    {
        return Status::Internal;
    }
    *out = reinterpret_cast<GameInstance*>(owner);
    return Status::Ok;
}
void Destroy(GameInstance* instance) noexcept
{
    auto* owner = AsOwner(instance);
    if (owner == nullptr)
    {
        return;
    }
    (void)owner->Scripts.Close();
    LUDUS_REQUIRE(owner->Scripts.LiveBytes() == 0);
    if (owner->Info.Services != nullptr && owner->Info.Services->Log != nullptr)
    {
        constexpr char MESSAGE[] = "S5 behavior VM retired before native module lease release";
        owner->Info.Services->Log(owner->Info.Services->Context, LogSeverity::Info, MESSAGE, sizeof(MESSAGE) - 1);
    }
    delete owner;
}
Status Update(GameInstance* instance, const FrameInput* input, RenderParams* out) noexcept
{
    if (instance == nullptr || input == nullptr || out == nullptr)
    {
        return Status::InvalidArgument;
    }
    auto& owner = *AsOwner(instance);
    behavior::DebugSnapshot snapshot;
    if (owner.Scripts.Inspect(snapshot) && snapshot.Paused)
    {
        *out = {};
        return Status::ScriptPaused;
    }
    const bool isFreshInteraction =
        project::IsFreshInteraction(input->HeldActions, static_cast<uint32>(owner.PreviousActions));
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
    if (input->HeldActions != owner.PreviousActions)
    {
        owner.Trace.Append(
            { .Kind = project::TraceKind::Edge, .Frame = input->FrameIndex, .HeldActions = input->HeldActions });
    }
    owner.Trace.LastFrame = input->FrameIndex;
#endif
    owner.PreviousActions = input->HeldActions;
    if (isFreshInteraction == true && owner.Quiesced == false)
    {
        owner.PendingDoor = project::GetInteractionDoor(input->HeldActions);
        const behavior::Invocation call =
            MakeDoorInvocation(owner, DOOR_ASSET, owner.PendingDoor, project::IsDoorLocked(input->HeldActions), 1);
        behavior::Outcome outcome;
        // The same input path uses real break/step in an editor generation and
        // the synchronous provider in the statically linked shipping player.
#if defined(LUDUS_GAME_STATIC_DISPATCH)
        const behavior::Status result = owner.Scripts.Invoke(call, GetServices(owner), outcome, owner.Last);
#else
        const behavior::Status result = owner.Scripts.BeginDebug(call, GetServices(owner), outcome, owner.Last);
#endif
        if (result == behavior::Status::Completed)
        {
            PublishCompletion(owner, outcome);
        }
        else if (result == behavior::Status::Paused)
        {
            *out = {};
            return Status::ScriptPaused;
        }
        else
        {
            return Status::Internal;
        }
    }
    *out =
    {
        .ClearRed = owner.Applied[0] == 0 ? CLOSED_RED : 0.0F,
        .ClearGreen = owner.Applied[0] == 0 ? 0.0F : OPENED_GREEN,
        .ClearBlue = owner.Finishes[0].Index == 0 ? DOOR_BLUE : FINISHED_BLUE,
        .ClearAlpha = 1.0F,
    };
    return Status::Ok;
}
Status Quiesce(GameInstance* instance) noexcept
{
    if (instance == nullptr)
    {
        return Status::InvalidArgument;
    }
    AsOwner(instance)->Quiesced = true;
    return Status::Ok;
}
Status Resume(GameInstance* instance) noexcept
{
    if (instance == nullptr)
    {
        return Status::InvalidArgument;
    }
    AsOwner(instance)->Quiesced = false;
    return Status::Ok;
}
/// Sizes of the doors' encoded states, which follow the fixed checkpoint fields.
struct EncodedDoors final
{
    /// Bytes of the first door's state.
    usize FirstDoorBytes = 0;
    /// Bytes of every door's state together.
    usize TotalBytes = 0;
};
/// Encodes every door's state into outBytes and reports the sizes in outEncoded.
bool EncodeDoors(const Owner& owner, std::span<uint8> outBytes, EncodedDoors& outEncoded) noexcept
{
    usize offset = 0;
    for (usize door = 0; door < DOOR_COUNT; ++door)
    {
        usize encoded = 0;
        if (offset > outBytes.size() ||
            behavior::EncodeState(project::SCHEMA, owner.States[door], outBytes.subspan(offset), encoded) == false)
        {
            return false;
        }
        if (door == 0)
        {
            outEncoded.FirstDoorBytes = encoded;
        }
        offset += encoded;
    }
    outEncoded.TotalBytes = offset;
    return true;
}
Status Size(GameInstance* instance, usize* out) noexcept
{
    if (instance == nullptr || out == nullptr)
    {
        return Status::InvalidArgument;
    }
    behavior::DebugSnapshot snapshot;
    if (AsOwner(instance)->Scripts.Inspect(snapshot) == false || snapshot.Paused)
    {
        return Status::MigrationUnsupported;
    }
    StaticArray<uint8, DOOR_COUNT * project::MAX_DOOR_STATE_BYTES> bytes = {};
    EncodedDoors encoded;
    if (EncodeDoors(*AsOwner(instance), {bytes.GetData(), bytes.GetSize()}, encoded) == false)
    {
        return Status::Internal;
    }
    *out = CHECKPOINT_STATE_OFFSET + encoded.TotalBytes;
    return Status::Ok;
}
Status Write(GameInstance* instance, CheckpointHeader* header, ByteSpan body, usize* written) noexcept
{
    if (instance == nullptr || header == nullptr || body.Data == nullptr || written == nullptr ||
        body.Capacity < CHECKPOINT_STATE_OFFSET)
    {
        return Status::InvalidArgument;
    }
    auto& owner = *AsOwner(instance);
    EncodedDoors encoded;
    auto bytes = std::span<uint8>(body.Data, body.Capacity);
    if (EncodeDoors(owner, bytes.subspan(CHECKPOINT_STATE_OFFSET), encoded) == false)
    {
        return Status::Internal;
    }
    const StaticArray<uint64, CHECKPOINT_STATE_OFFSET / sizeof(uint64)> fields = {{
        owner.Tick,
        owner.Applied[0],
        owner.PreviousActions,
        owner.Execution,
        owner.Applied[1],
        owner.RequestOperation,
        owner.RequestStatus,
        encoded.FirstDoorBytes,
    }};
    for (usize i = 0; i < fields.GetSize(); ++i)
    {
        (void)TryWriteLittleEndian(fields[i], {bytes.data() + i * sizeof(uint64), sizeof(uint64)});
    }
    *written = encoded.TotalBytes + CHECKPOINT_STATE_OFFSET;
    *header =
    {
        .FormatVersion = CHECKPOINT_FORMAT_VERSION,
        .SchemaVersion = project::CHECKPOINT_SCHEMA_VERSION,
        .ProjectId = owner.Info.ProjectId,
        .GameId = owner.Info.GameId,
        .ModuleBuildId = owner.Info.ModuleGeneration,
        .BodyLength = *written,
        .BodyDigest = Digest({body.Data, *written}),
    };
    return Status::Ok;
}
bool ReadField(std::span<const uint8> bytes, usize offset, uint64& outValue) noexcept
{
    return TryReadLittleEndian({bytes.data() + offset, sizeof(uint64)}, outValue);
}
/// @brief Restores the fields both schemas share, then each schema's door states.
///
/// A schema 1 checkpoint has one door: it becomes the first door, and the second starts closed.
bool ReadCheckpoint(uint32 schema, std::span<const uint8> bytes, Owner& outOwner, uint64& outPreviousExecution) noexcept
{
    if (ReadField(bytes, project::CHECKPOINT_TICK_OFFSET, outOwner.Tick) == false ||
        ReadField(bytes, CHECKPOINT_APPLIED_OFFSET, outOwner.Applied[0]) == false ||
        ReadField(bytes, CHECKPOINT_PREVIOUS_ACTIONS_OFFSET, outOwner.PreviousActions) == false ||
        ReadField(bytes, CHECKPOINT_EXECUTION_OFFSET, outPreviousExecution) == false)
    {
        return false;
    }
    if (schema == project::SINGLE_DOOR_CHECKPOINT_SCHEMA_VERSION)
    {
        return behavior::DecodeState(project::SCHEMA,
                                     bytes.subspan(project::SINGLE_DOOR_CHECKPOINT_STATE_OFFSET),
                                     outOwner.States[0]) == true;
    }
    uint64 firstBytes = 0;
    if (bytes.size() < CHECKPOINT_STATE_OFFSET ||
        ReadField(bytes, CHECKPOINT_SECOND_APPLIED_OFFSET, outOwner.Applied[1]) == false ||
        ReadField(bytes, CHECKPOINT_REQUEST_OPERATION_OFFSET, outOwner.RequestOperation) == false ||
        ReadField(bytes, CHECKPOINT_REQUEST_STATUS_OFFSET, outOwner.RequestStatus) == false ||
        ReadField(bytes, CHECKPOINT_FIRST_STATE_BYTES_OFFSET, firstBytes) == false ||
        firstBytes > bytes.size() - CHECKPOINT_STATE_OFFSET)
    {
        return false;
    }
    const std::span<const uint8> states = bytes.subspan(CHECKPOINT_STATE_OFFSET);
    return behavior::DecodeState(project::SCHEMA, states.first(static_cast<usize>(firstBytes)), outOwner.States[0]) ==
               true &&
           behavior::DecodeState(project::SCHEMA, states.subspan(static_cast<usize>(firstBytes)), outOwner.States[1]) ==
               true;
}
Status Candidate(const CreateInfo* info, const CheckpointHeader* header, ByteView body, GameCandidate** out) noexcept
{
    if (info == nullptr || header == nullptr || out == nullptr || body.Data == nullptr ||
        body.Size < project::SINGLE_DOOR_CHECKPOINT_STATE_OFFSET ||
        header->FormatVersion != CHECKPOINT_FORMAT_VERSION ||
        (header->SchemaVersion != project::CHECKPOINT_SCHEMA_VERSION &&
         header->SchemaVersion != project::SINGLE_DOOR_CHECKPOINT_SCHEMA_VERSION) ||
        header->ProjectId != info->ProjectId || header->GameId != info->GameId || header->BodyLength != body.Size ||
        header->BodyDigest != Digest(body))
    {
        return Status::InvalidArgument;
    }
    auto* owner = Make(info);
    if (owner == nullptr)
    {
        return Status::Internal;
    }
    uint64 previousExecution = 0;
    if (ReadCheckpoint(header->SchemaVersion,
                       std::span<const uint8>(body.Data, body.Size),
                       *owner,
                       previousExecution) == false ||
        previousExecution == ~uint64{0})
    {
        Destroy(reinterpret_cast<GameInstance*>(owner));
        return Status::MigrationUnsupported;
    }
    // Preserve the execution namespace across module replacement, including
    // earlier VM restarts, so their stale cursors cannot alias the candidate.
    if (owner->Execution <= previousExecution)
    {
        owner->Execution = previousExecution + 1;
        // Entity references carry the execution, so the World's references resolve again.
        if (LoadWorld(*owner) == false)
        {
            Destroy(reinterpret_cast<GameInstance*>(owner));
            return Status::Internal;
        }
    }
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
    BeginTrace(*owner, true);
#endif
    owner->Quiesced = true;
    *out = reinterpret_cast<GameCandidate*>(owner);
    return Status::Ok;
}
Status Validate(GameCandidate* candidate) noexcept
{
    return candidate == nullptr ? Status::InvalidArgument : Status::Ok;
}
Status Commit(GameCandidate* candidate, GameInstance** out) noexcept
{
    if (candidate == nullptr || out == nullptr)
    {
        return Status::InvalidArgument;
    }
    *out = reinterpret_cast<GameInstance*>(candidate);
    return Status::Ok;
}
void Discard(GameCandidate* candidate) noexcept
{
    Destroy(reinterpret_cast<GameInstance*>(candidate));
}
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
/// Writes comma-separated unsigned values without brackets.
void WriteUnsignedList(parsing::JsonWriter& inoutWriter, std::span<const uint64> values) noexcept
{
    for (usize i = 0; i < values.size(); ++i)
    {
        if (i != 0)
        {
            inoutWriter.Raw(",");
        }
        inoutWriter.Integer(values[i]);
    }
}
void WriteUnsignedArray(parsing::JsonWriter& inoutWriter, std::span<const uint64> values) noexcept
{
    inoutWriter.Raw("[");
    WriteUnsignedList(inoutWriter, values);
    inoutWriter.Raw("]");
}
/// @brief Writes the Play trace reply: identities, the initial door state and every kept entry.
///
/// `pending` is true while an invocation is stopped in the debugger; its decision is not yet recorded.
/// Entries are arrays: `["edge", frame, held]`, `["interact", frame, amount]` and
/// `["decision", tick, door, interactions, applied, request, status]`.
Status WriteTrace(const Owner& owner, bool isPending, ByteSpan response, usize* written) noexcept
{
    const project::PlayTrace& trace = owner.Trace;
    parsing::JsonWriter writer({response.Data, response.Capacity});
    writer.Raw("{\"version\":1,\"action\":\"trace\",\"provider\":\"luau\",\"session\":");
    Id(writer, owner.Info.GameId);
    writer.Raw(",\"package\":");
    writer.String(project::PACKAGE_KEY);
    writer.Raw(",\"execution\":");
    Id(writer, owner.Execution);
    writer.Raw(",\"restored\":");
    writer.Boolean(trace.IsRestored);
    writer.Raw(",\"pending\":");
    writer.Boolean(isPending);
    writer.Raw(",\"initial\":{\"tick\":");
    writer.Integer(trace.InitialTick);
    writer.Raw(",\"interactions\":");
    WriteUnsignedArray(writer, {trace.InitialInteractions.GetData(), trace.InitialInteractions.GetSize()});
    writer.Raw(",\"applied\":");
    WriteUnsignedArray(writer, {trace.InitialApplied.GetData(), trace.InitialApplied.GetSize()});
    writer.Raw("},\"last_frame\":");
    writer.Integer(trace.LastFrame);
    writer.Raw(",\"dropped\":");
    writer.Integer(trace.Dropped);
    writer.Raw(",\"events\":[");
    for (usize i = 0; i < trace.Count; ++i)
    {
        const project::TraceEvent& event = trace.Events[i];
        writer.Raw(i == 0 ? "[" : ",[");
        if (event.Kind == project::TraceKind::Edge)
        {
            writer.Raw("\"edge\",");
            const StaticArray<uint64, 2> values = {{event.Frame, event.HeldActions}};
            WriteUnsignedList(writer, {values.GetData(), values.GetSize()});
        }
        else if (event.Kind == project::TraceKind::Interact)
        {
            writer.Raw("\"interact\",");
            const StaticArray<uint64, 2> values = {{event.Frame, event.Amount}};
            WriteUnsignedList(writer, {values.GetData(), values.GetSize()});
        }
        else
        {
            writer.Raw("\"decision\",");
            const StaticArray<uint64, project::TRACE_DECISION_FIELDS> values = {{
                event.Tick,
                event.Door,
                event.Interactions,
                event.Applied,
                event.RequestOperation,
                event.RequestStatus,
            }};
            WriteUnsignedList(writer, {values.GetData(), values.GetSize()});
        }
        writer.Raw("]");
    }
    writer.Raw("]}");
    std::span<const uint8> reply;
    if (writer.Finish(reply) != parsing::ParseStatus::Ok)
    {
        return Status::Internal;
    }
    *written = reply.size();
    return Status::Ok;
}
// Closed ABI 1.1 debugger vocabulary. Bytecode/source are never accepted here;
// code and node maps belong to the leased, paired-cooked native generation.
Status Control(GameInstance* instance, ByteView bytes, ByteSpan response, usize* written, uint32* paused) noexcept
{
    if (instance == nullptr || bytes.Data == nullptr || bytes.Size > 4096 || response.Capacity < 4096 ||
        response.Data == nullptr || written == nullptr || paused == nullptr)
    {
        return Status::InvalidArgument;
    }
    auto& owner = *AsOwner(instance);
    behavior::DebugSnapshot snapshot;
    if (owner.Scripts.Inspect(snapshot) == false)
    {
        return Status::InvalidArgument;
    }
    parsing::JsonDocument document;
    parsing::ParseError error;
    parsing::JsonLimits limits
    {
        .MaxInputBytes = 4096,
        .MaxWorkspaceBytes = 65536,
        .MaxDepth = 1,
        .MaxObjectMembers = 10,
        .MaxArrayElements = 0,
        .MaxValues = 12,
        .MaxStringBytes = 128,
    };
    if (document.Read({reinterpret_cast<const char*>(bytes.Data), bytes.Size}, error, limits) !=
        parsing::ParseStatus::Ok)
    {
        return Status::InvalidArgument;
    }
    const auto request = document.Root();
    std::string_view action;
    uint64 version = 0;
    if (request.Get("version").Integer(version) == false || version != 1 ||
        request.Get("action").String(action) == false)
    {
        return Status::InvalidArgument;
    }
    if (action == "trace")
    {
        if (request.Fields({"version", "action"}) == false)
        {
            return Status::InvalidArgument;
        }
        *paused = snapshot.Paused ? 1U : 0U;
        return WriteTrace(owner, snapshot.Paused, response, written);
    }
    int32 resolvedLine = 0;
    if (action == "inspect")
    {
        if (request.Fields({"version", "action"}) == false)
        {
            return Status::InvalidArgument;
        }
    }
    else
    {
        std::string_view session_text, execution_text, stop_text;
        uint64 session = 0, execution = 0, stop = 0;
        if (request.Get("session").String(session_text) == false ||
            request.Get("execution").String(execution_text) == false ||
            request.Get("stop").String(stop_text) == false || Hex(session_text, session) == false ||
            Hex(execution_text, execution) == false || Hex(stop_text, stop) == false || session != owner.Info.GameId ||
            execution != owner.Execution || stop != snapshot.Stop)
        {
            return Status::InvalidArgument;
        }
        if (action == "breakpoint")
        {
            uint64 asset = 0;
            uint64 line = 0;
            std::string_view assetText;
            bool isEnabled = false;
            if (request.Fields({"version", "action", "session", "execution", "stop", "asset", "line", "enabled"}) ==
                    false ||
                request.Get("asset").String(assetText) == false || Hex(assetText, asset) == false ||
                request.Get("line").Integer(line) == false || line == 0 || line > MAX_BREAKPOINT_LINE ||
                request.Get("enabled").Boolean(isEnabled) == false)
            {
                return Status::InvalidArgument;
            }
            resolvedLine = owner.Scripts.Breakpoint(asset, static_cast<int32>(line), isEnabled);
        }
        else if (action == "restart")
        {
            if (request.Fields({"version", "action", "session", "execution", "stop"}) == false ||
                owner.Execution == ~uint64{0})
            {
                return Status::InvalidArgument;
            }
            (void)owner.Scripts.Close();
            ++owner.Execution;
            ResetDoors(owner);
            owner.Tick = owner.PreviousActions = 0;
            BeginTrace(owner, false);
            if (owner.Scripts.Load(project::SCHEMA, project::PACKAGE) != behavior::Status::Completed ||
                LoadWorld(owner) == false)
            {
                return Status::Internal;
            }
        }
        else
        {
            behavior::Outcome outcome;
            behavior::Status status = behavior::Status::InvalidInput;
            if (action == "interact")
            {
                uint64 asset = 0, amount = 0;
                std::string_view asset_text;
                if (request.Fields({"version", "action", "session", "execution", "stop", "asset", "amount"}) == false ||
                    snapshot.Paused || owner.Quiesced || request.Get("asset").String(asset_text) == false ||
                    Hex(asset_text, asset) == false || request.Get("amount").Integer(amount) == false || amount == 0 ||
                    amount > MAX_INTERACT_AMOUNT)
                {
                    return Status::InvalidArgument;
                }
                // The debugger's interact request keeps targeting the first, unlocked door.
                owner.PendingDoor = 0;
                owner.Trace.Append(
                {
                    .Kind = project::TraceKind::Interact,
                    .Frame = owner.Trace.LastFrame,
                    .Amount = amount,
                });
                const behavior::Invocation input =
                    MakeDoorInvocation(owner, asset, owner.PendingDoor, false, static_cast<uint32>(amount));
                status = owner.Scripts.BeginDebug(input, GetServices(owner), outcome, owner.Last);
            }
            else
            {
                if (request.Fields({"version", "action", "session", "execution", "stop"}) == false ||
                    (action != "continue" && action != "into" && action != "over" && action != "out"))
                {
                    return Status::InvalidArgument;
                }
                const auto mode = action == "continue" ? behavior::DebugMode::Continue
                                  : action == "into"   ? behavior::DebugMode::Into
                                  : action == "over"   ? behavior::DebugMode::Over
                                                       : behavior::DebugMode::Out;
                status = owner.Scripts.ResumeDebug(stop, mode, outcome, owner.Last);
            }
            if (status == behavior::Status::Completed)
            {
                PublishCompletion(owner, outcome);
            }
            else if (status != behavior::Status::Paused && status != behavior::Status::ScriptFault &&
                     status != behavior::Status::Interrupted && status != behavior::Status::AllocationFailure)
            {
                return Status::InvalidArgument;
            }
        }
    }
    (void)owner.Scripts.Inspect(snapshot);
    *paused = snapshot.Paused ? 1U : 0U;
    parsing::JsonWriter writer({response.Data, response.Capacity});
    writer.Raw("{\"version\":1,\"provider\":\"luau\",\"session\":");
    Id(writer, owner.Info.GameId);
    writer.Raw(",\"package\":");
    writer.String(project::PACKAGE_KEY);
    writer.Raw(",\"execution\":");
    Id(writer, owner.Execution);
    writer.Raw(",\"stop\":");
    Id(writer, snapshot.Stop);
    writer.Raw(",\"partial\":");
    writer.Boolean(snapshot.Paused);
    writer.Raw(",\"tick\":");
    Id(writer, owner.Tick);
    if (snapshot.Paused == true)
    {
        writer.Raw(",\"reason\":");
        writer.String(snapshot.IsBreakpoint == true ? "breakpoint" : "step");
        writer.Raw(",\"invocation_tick\":");
        Id(writer, owner.Tick + 1);
    }
    writer.Raw(",\"applied\":");
    writer.Integer(owner.Applied[0]);
    writer.Raw(",\"door_open\":");
    writer.Boolean(owner.Applied[0] != 0);
    if (snapshot.Paused == true)
    {
        writer.Raw(",\"staged_commands\":");
        writer.Integer(snapshot.StagedCommandCount);
    }
    writer.Raw(",\"interactions\":");
    writer.Integer(owner.States[0].Items[0].Data.Scalar);
    writer.Raw(",\"faulted\":");
    writer.Boolean(owner.Last.Code == behavior::Status::ScriptFault || owner.Scripts.LiveBytes() == 0);
    writer.Raw(",\"diagnostic\":");
    writer.String(owner.Last.Message);
    writer.Raw(",\"resolved_line\":");
    writer.Number(resolvedLine);
    constexpr uint32 MAX_WIRE_FRAMES = 4;
    constexpr uint32 MAX_WIRE_LOCALS = 8;
    writer.Raw(",\"truncated\":");
    writer.Boolean(snapshot.Truncated == true || snapshot.FrameCount > MAX_WIRE_FRAMES ||
                   snapshot.LocalCount > MAX_WIRE_LOCALS);
    writer.Raw(",\"frames\":[");
    for (uint32 i = 0; i < snapshot.FrameCount && i < MAX_WIRE_FRAMES; ++i)
    {
        if (i != 0)
        {
            writer.Raw(",");
        }
        writer.Raw("{\"source\":");
        writer.String(snapshot.Frames[i].Source);
        writer.Raw(",\"function\":");
        writer.String(snapshot.Frames[i].Function);
        writer.Raw(",\"line\":");
        writer.Number(static_cast<float64>(snapshot.Frames[i].Line));
        writer.Raw(",\"node\":");
        std::string_view node;
        uint64 asset = 0;
        std::string_view source(snapshot.Frames[i].Source);
        if (source.starts_with('@') == true)
        {
            source.remove_prefix(1);
        }
        if (source.starts_with("asset/") && Hex(source.substr(6), asset))
        {
            for (const auto& span : project::SOURCE_SPANS)
            {
                if (span.Asset == asset && span.Line == snapshot.Frames[i].Line)
                {
                    node = span.Node;
                    break;
                }
            }
        }
        writer.String(node);
        writer.Raw("}");
    }
    writer.Raw("],\"locals\":[");
    for (uint32 i = 0; i < snapshot.LocalCount && i < MAX_WIRE_LOCALS; ++i)
    {
        if (i != 0)
        {
            writer.Raw(",");
        }
        writer.Raw("{\"name\":");
        writer.String(snapshot.Locals[i].Name);
        writer.Raw(",\"kind\":");
        writer.Integer(snapshot.Locals[i].Kind);
        writer.Raw(",\"number\":");
        writer.Number(snapshot.Locals[i].Number);
        writer.Raw(",\"boolean\":");
        writer.Boolean(snapshot.Locals[i].Boolean);
        writer.Raw(",\"bytes\":");
        writer.String(snapshot.Locals[i].Bytes);
        writer.Raw(",\"truncated\":");
        writer.Boolean(snapshot.Locals[i].Truncated);
        writer.Raw("}");
    }
    writer.Raw("]}");
    std::span<const uint8> reply;
    if (writer.Finish(reply) != parsing::ParseStatus::Ok)
    {
        return Status::Internal;
    }
    *written = reply.size();
    return Status::Ok;
}
#endif
} // namespace
// NOLINTBEGIN(bugprone-easily-swappable-parameters) -- fixed ABI signature
extern "C" LUDUS_GAME_API_EXPORT ludus::runtime::game_api::Status
LudusGetGameApi(ludus::foundation::uint32 hostAbiMajor,
                ludus::foundation::uint32 hostAbiMinor,
                ludus::runtime::game_api::GameApiTable* outTable) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    using namespace ludus::runtime::game_api;
    if (outTable == nullptr || outTable->StructSize < sizeof(GameApiTable) || hostAbiMajor != kAbiMajor ||
        hostAbiMinor < 1)
    {
        return Status::IncompatibleAbi;
    }
    *outTable =
    {
        .StructSize = sizeof(GameApiTable),
        .AbiMajor = kAbiMajor,
        .AbiMinor = kAbiMinor,
        .Query = Query,
        .Create = Create,
        .Destroy = Destroy,
        .Update = Update,
        .Quiesce = Quiesce,
        .Resume = Resume,
        .CheckpointSize = Size,
        .WriteCheckpoint = Write,
        .CreateCandidate = Candidate,
        .ValidateCandidate = Validate,
        .CommitCandidate = Commit,
        .DiscardCandidate = Discard,
#if !defined(LUDUS_GAME_STATIC_DISPATCH)
        .ProcessScriptDebug = Control,
#endif
    };
    return Status::Ok;
}
