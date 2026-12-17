// S7 reference measurement harness, not an engine scheduler/capacity promise.
// Original equivalent native handler and paired-authored text/sequence inputs;
// see docs/architecture/behavior-s7.md. Timing and allocator counting run in
// different executables so the counting replacement never affects timings.
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/target.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/runtime/behavior/behavior.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <new>
#include <span>

#include "contract.h"
#include "door_replay.h"
#include "door_trace.h"
#include "package.h"
#include "probe.h"

namespace
{
using namespace ludus::foundation;
namespace behavior = ludus::runtime::behavior;
namespace project = ludus::sample;
constexpr uint32 SAMPLES = LUDUS_S7_SAMPLES;
constexpr uint32 WARMUP = LUDUS_S7_WARMUP;
constexpr uint32 ACTIVE = LUDUS_S7_ACTIVE;
constexpr uint32 INACTIVE = LUDUS_S7_INACTIVE;
constexpr uint32 TOTAL = ACTIVE + INACTIVE;
static_assert(SAMPLES >= 100 && SAMPLES <= 1000 && WARMUP >= 1 && WARMUP <= 1000);
static_assert(ACTIVE >= 1 && TOTAL <= 4096);
static_assert(LUDUS_S7_HEAP >= 65536 && LUDUS_S7_HEAP <= 64 * 1024 * 1024);
static_assert(LUDUS_S7_SAFEPOINTS > 0);
uint64 entityChecks = 0;
/// Heap-peak fixture: no effects, short-lived VM allocations within each invocation.
constexpr uint64 TRANSIENT_ASSET = 0x105;
enum class Role : uint8
{
    Empty,
    Scalar,
    Operation,
    Encounter
};
struct Case
{
    const char* Name;
    Role Handler;
    uint64 Asset;
    uint32 Ready;
};
constexpr Case CASES[] = {
    {"native.empty", Role::Empty, 0, 1},
    {"luau.empty", Role::Empty, 0x102, 1},
    {"native.scalar", Role::Scalar, 0, 1},
    {"luau.scalar", Role::Scalar, 0x103, 1},
    {"native.operation", Role::Operation, 0, 1},
    {"luau.operation", Role::Operation, 0x104, 1},
    {"luau.transient", Role::Empty, TRANSIENT_ASSET, 1},
    {"native.encounter", Role::Encounter, 0, ACTIVE},
    {"luau.encounter", Role::Encounter, 0x101, ACTIVE},
    {"graph.encounter", Role::Encounter, 0x100, ACTIVE},
    {"native.dormant", Role::Encounter, 0, 0},
    {"luau.dormant", Role::Encounter, 0x101, 0},
    {"graph.dormant", Role::Encounter, 0x100, 0},
};
void Text(const char* text) noexcept
{
    (void)std::fwrite(text, 1, std::strlen(text), stdout);
}
void Number(uint64 value) noexcept
{
    char digits[20];
    usize offset = sizeof(digits);
    do
    {
        digits[--offset] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    (void)std::fwrite(digits + offset, 1, sizeof(digits) - offset, stdout);
}
bool Alive(void*, behavior::EntityRef ref) noexcept
{
    ++entityChecks;
    return ref.World == 2 && ref.Session == 3 && ref.Execution == 4 && ref.Slot < TOTAL && ref.Generation == 1;
}
behavior::Invocation Input() noexcept
{
    behavior::Invocation input
    {
        .Asset = 0x101,
        .Revision = 1,
        .Instance = 1,
        .World = 2,
        .Session = 3,
        .Execution = 4,
        .Tick = 1,
        .Phase = 3,
        .Capabilities = 1,
    };
    input.Config = project::MakeConfig({});
    input.State = project::MakeState({});
    input.Event = project::MakeEvent({ .Target = {2, 3, 4, 0, 1}, .Amount = 1 });
    return input;
}
behavior::Status Native(behavior::Transaction& transaction, void* user) noexcept
{
    const auto role = *static_cast<const Role*>(user);
    if (role == Role::Empty)
    {
        return behavior::Status::Completed;
    }
    project::State state;
    project::Event event;
    if (project::TryReadState(transaction.State(), state) == false ||
        project::TryReadEvent(transaction.Input().Event, event) == false)
    {
        return behavior::Status::InvalidInput;
    }
    if (role == Role::Scalar || role == Role::Encounter)
    {
        state.Interactions += event.Amount;
    }
    if (role == Role::Operation || (role == Role::Encounter && state.Interactions >= 2 && state.OpenRequested == false))
    {
        const auto result = project::RequestDoorOpen(transaction, event.Target, event.Amount);
        if (role == Role::Encounter && result.Status == behavior::CommandStatus::Accepted)
        {
            state.OpenRequested = true;
        }
    }
    transaction.State() = project::MakeState(state);
    return behavior::Status::Completed;
}
bool Equal(const behavior::Value& left, const behavior::Value& right) noexcept
{
    return left.Type == right.Type && left.Scalar == right.Scalar && left.Entity.World == right.Entity.World &&
           left.Entity.Session == right.Entity.Session && left.Entity.Execution == right.Entity.Execution &&
           left.Entity.Slot == right.Entity.Slot && left.Entity.Generation == right.Entity.Generation;
}
bool Equal(const behavior::Outcome& left, const behavior::Outcome& right) noexcept
{
    if (left.State.Count != right.State.Count || left.Count != right.Count)
    {
        return false;
    }
    for (uint32 i = 0; i < left.State.Count; ++i)
    {
        if (left.State.Items[i].Id != right.State.Items[i].Id ||
            Equal(left.State.Items[i].Data, right.State.Items[i].Data) == false)
        {
            return false;
        }
    }
    for (uint32 i = 0; i < left.Count; ++i)
    {
        if (left.Commands[i].Operation != right.Commands[i].Operation ||
            left.Commands[i].Token != right.Commands[i].Token || left.Commands[i].Count != right.Commands[i].Count)
        {
            return false;
        }
        for (uint32 j = 0; j < left.Commands[i].Count; ++j)
        {
            if (Equal(left.Commands[i].Arguments[j], right.Commands[i].Arguments[j]) == false)
            {
                return false;
            }
        }
    }
    return true;
}
bool Load(behavior::LuauProvider& provider) noexcept
{
    return provider.Load(project::SCHEMA, project::PACKAGE, LUDUS_S7_HEAP, LUDUS_S7_SAFEPOINTS) ==
           behavior::Status::Completed;
}
bool Verify() noexcept
{
    behavior::LuauProvider provider;
    if (Load(provider) == false)
    {
        return false;
    }
    for (Role role : {Role::Empty, Role::Scalar, Role::Operation, Role::Encounter})
    {
        for (const uint32 initial : {0U, 1U, 2U, 89U})
        {
            for (const uint32 amount : {1U, 2U, 10U})
            {
                for (const bool opened : {false, true})
                {
                    for (const uint64 capabilities : {uint64{0}, uint64{1}})
                    {
                        auto input = Input();
                        input.Capabilities = capabilities;
                        input.State = project::MakeState({ .Interactions = initial, .OpenRequested = opened });
                        input.Event = project::MakeEvent({ .Target = {2, 3, 4, 0, 1}, .Amount = amount });
                        behavior::Outcome native;
                        if (behavior::ExecuteNative(project::SCHEMA, input, {nullptr, Alive}, Native, &role, native) !=
                            behavior::Status::Completed)
                        {
                            return false;
                        }
                        const uint64 asset = role == Role::Empty       ? 0x102
                                             : role == Role::Scalar    ? 0x103
                                             : role == Role::Operation ? 0x104
                                                                       : 0x101;
                        const uint64 alternate = role == Role::Encounter ? uint64{0x100}
                                                 : role == Role::Empty   ? TRANSIENT_ASSET
                                                                         : asset;
                        for (const uint64 candidate : {asset, alternate})
                        {
                            input.Asset = candidate;
                            behavior::Outcome actual;
                            behavior::Diagnostic diagnostic;
                            if (provider.Invoke(input, {nullptr, Alive}, actual, diagnostic) !=
                                    behavior::Status::Completed ||
                                Equal(native, actual) == false)
                            {
                                return false;
                            }
                        }
                    }
                }
            }
        }
    }
    return provider.Close() == behavior::Status::Completed && provider.LiveBytes() == 0;
}
/// Largest cooked package file a replay or edit observation reads.
constexpr int64 MAX_PACKAGE_FILE_BYTES = int64{8} * 1024 * 1024;
/// Reads a cooked package file into a new[] allocation that the caller deletes.
bool ReadPackage(const char* path, uint8*& outBytes, usize& outSize) noexcept
{
    std::FILE* fileOrNull = std::fopen(path, "rb");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    if (std::fseek(fileOrNull, 0, SEEK_END) != 0)
    {
        (void)std::fclose(fileOrNull);
        return false;
    }
    const int64 length = std::ftell(fileOrNull);
    if (length <= 0 || length > MAX_PACKAGE_FILE_BYTES || std::fseek(fileOrNull, 0, SEEK_SET) != 0)
    {
        (void)std::fclose(fileOrNull);
        return false;
    }
    const usize size = static_cast<usize>(length);
    uint8* bytesOrNull = new (std::nothrow) uint8[size];
    if (bytesOrNull == nullptr)
    {
        (void)std::fclose(fileOrNull);
        return false;
    }
    const bool isRead = std::fread(bytesOrNull, 1, size, fileOrNull) == size;
    const bool isClosed = std::fclose(fileOrNull) == 0;
    if (isRead == false || isClosed == false)
    {
        delete[] bytesOrNull;
        return false;
    }
    outBytes = bytesOrNull;
    outSize = size;
    return true;
}
bool ObserveEdit(const char* path) noexcept
{
    uint8* bytesOrNull = nullptr;
    usize size = 0;
    if (ReadPackage(path, bytesOrNull, size) == false)
    {
        return false;
    }
    behavior::LuauProvider provider;
    bool isOk = provider.Load(project::SCHEMA, {bytesOrNull, size}, LUDUS_S7_HEAP, LUDUS_S7_SAFEPOINTS) ==
                behavior::Status::Completed;
    behavior::Invocation input = Input();
    for (uint32 tick = 1; isOk == true && tick <= 3; ++tick)
    {
        input.Tick = tick;
        behavior::Outcome output;
        behavior::Diagnostic diagnostic;
        isOk = provider.Invoke(input, {nullptr, Alive}, output, diagnostic) == behavior::Status::Completed;
        project::State state;
        isOk = isOk == true && project::TryReadState(output.State, state) && state.Interactions == tick &&
               state.OpenRequested == (tick == 3) && output.Count == (tick == 3 ? 1U : 0U);
        input.State = output.State;
    }
    isOk = provider.Close() == behavior::Status::Completed && provider.LiveBytes() == 0 && isOk == true;
    delete[] bytesOrNull;
    return isOk;
}
/// Asset the sample game invokes on a fresh interaction: the structured encounter sequence.
constexpr uint64 GAME_ASSET = 0x100;
/// Largest encoded checkpoint state the replay keeps.
constexpr usize MAX_CHECKPOINT_STATE_BYTES = 256;
/// Isolated provider replay of the door fixture. It mirrors the game's input
/// edge and publication, never the authored rule, and loads a fresh VM for
/// every generation so a candidate runs without touching a running game.
struct ProviderReplay
{
    std::span<const uint8> Package;
    behavior::LuauProvider Provider;
    behavior::Record State;
    uint64 Execution = 0;
    uint64 Tick = 0;
    uint32 PreviousActions = 0;
    uint32 Commands = 0;
    StaticArray<uint8, MAX_CHECKPOINT_STATE_BYTES> SavedState = {};
    usize SavedStateBytes = 0;
    uint32 SavedPreviousActions = 0;
    uint32 SavedCommands = 0;
};
bool IsReplayEntityAlive(void* user, behavior::EntityRef reference) noexcept
{
    const ProviderReplay& replay = *static_cast<const ProviderReplay*>(user);
    return reference.World == 2 && reference.Session == 3 && reference.Execution == replay.Execution &&
           reference.Slot == 0 && reference.Generation == 1;
}
bool LoadReplayGeneration(ProviderReplay& inoutReplay) noexcept
{
    if (inoutReplay.Provider.Close() != behavior::Status::Completed || inoutReplay.Provider.LiveBytes() != 0)
    {
        return false;
    }
    ++inoutReplay.Execution;
    inoutReplay.Tick = 0;
    return inoutReplay.Provider.Load(project::SCHEMA, inoutReplay.Package, LUDUS_S7_HEAP, LUDUS_S7_SAFEPOINTS) ==
           behavior::Status::Completed;
}
bool BeginProviderReplay(void* user) noexcept
{
    ProviderReplay& replay = *static_cast<ProviderReplay*>(user);
    replay.State = project::MakeState({});
    replay.PreviousActions = 0;
    replay.Commands = 0;
    return LoadReplayGeneration(replay);
}
bool SaveProviderReplay(void* user) noexcept
{
    ProviderReplay& replay = *static_cast<ProviderReplay*>(user);
    replay.SavedPreviousActions = replay.PreviousActions;
    replay.SavedCommands = replay.Commands;
    return behavior::EncodeState(project::SCHEMA,
                                 replay.State,
                                 {replay.SavedState.GetData(), replay.SavedState.GetSize()},
                                 replay.SavedStateBytes);
}
bool RestoreProviderReplay(void* user) noexcept
{
    ProviderReplay& replay = *static_cast<ProviderReplay*>(user);
    replay.PreviousActions = replay.SavedPreviousActions;
    replay.Commands = replay.SavedCommands;
    return LoadReplayGeneration(replay) &&
           behavior::DecodeState(project::SCHEMA, {replay.SavedState.GetData(), replay.SavedStateBytes}, replay.State);
}
bool StepProviderReplay(void* user,
                        uint32 heldActions,
                        const ludus::s7::door::Conditions& conditions,
                        ludus::s7::door::TickRecord& outRecord) noexcept
{
    ProviderReplay& replay = *static_cast<ProviderReplay*>(user);
    const behavior::Operation* doorOrNull = ludus::s7::door::FindDoorOperationOrNull(project::SCHEMA);
    if (doorOrNull == nullptr)
    {
        return false;
    }
    outRecord = {};
    outRecord.Request = ludus::s7::door::RequestEvidence::None;
    outRecord.Execution = replay.Execution;
    // Like the game, a quiesced encounter consumes the input edge without invoking the rule.
    if (ludus::sample::IsFreshInteraction(heldActions, replay.PreviousActions) == true &&
        conditions.IsQuiesced == false)
    {
        behavior::Invocation input = Input();
        input.Asset = GAME_ASSET;
        input.Execution = replay.Execution;
        input.Tick = ++replay.Tick;
        input.State = replay.State;
        input.Event = project::MakeEvent({ .Target = {2, 3, replay.Execution, 0, 1}, .Amount = 1 });
        // A locked door withholds the capability the door request requires.
        if (conditions.IsDoorLocked == true)
        {
            input.Capabilities &= ~doorOrNull->Capability;
        }
        behavior::Outcome outcome;
        behavior::Diagnostic diagnostic;
        if (replay.Provider.Invoke(input, {&replay, IsReplayEntityAlive}, outcome, diagnostic) !=
            behavior::Status::Completed)
        {
            return false;
        }
        // The game applies every admitted command; the sample contract's only
        // phase-3 operation that the sequence requests is the door opening.
        replay.State = outcome.State;
        replay.Commands += outcome.Count;
        outRecord.IsEvaluated = true;
        if (diagnostic.Operation == doorOrNull->Id)
        {
            outRecord.Request = ludus::s7::door::RequestEvidence::Requested;
            outRecord.RequestStatus = static_cast<behavior::CommandStatus>(diagnostic.NativeStatus);
        }
    }
    replay.PreviousActions = heldActions;
    project::State state;
    if (project::TryReadState(replay.State, state) == false)
    {
        return false;
    }
    outRecord.Observed =
    {
        .Interactions = state.Interactions,
        .Commands = replay.Commands,
        .IsDoorOpen = replay.Commands != 0,
    };
    return true;
}
namespace door = ludus::s7::door;
/// Isolated provider replay of the two-instance variant: one VM per generation,
/// one declared state and one door slot per instance, the same sequence asset.
struct InstanceReplay
{
    ProviderReplay Vm;
    /// Default-constructed: Record initializes its own items.
    StaticArray<behavior::Record, door::INSTANCE_COUNT> States;
    StaticArray<uint32, door::INSTANCE_COUNT> Commands = {};
    StaticArray<StaticArray<uint8, MAX_CHECKPOINT_STATE_BYTES>, door::INSTANCE_COUNT> SavedStates = {};
    StaticArray<usize, door::INSTANCE_COUNT> SavedStateBytes = {};
    StaticArray<uint32, door::INSTANCE_COUNT> SavedCommands = {};
};
/// Door slot of a variant instance: the instance's index in the fixture.
uint32 GetInstanceSlot(usize instance) noexcept
{
    return static_cast<uint32>(instance);
}
bool IsInstanceDoorAlive(void* user, behavior::EntityRef reference) noexcept
{
    const InstanceReplay& replay = *static_cast<const InstanceReplay*>(user);
    return reference.World == 2 && reference.Session == 3 && reference.Execution == replay.Vm.Execution &&
           reference.Slot < door::INSTANCE_COUNT && reference.Generation == 1;
}
bool BeginInstanceReplay(void* user) noexcept
{
    InstanceReplay& replay = *static_cast<InstanceReplay*>(user);
    for (usize instance = 0; instance < door::INSTANCE_COUNT; ++instance)
    {
        replay.States[instance] = project::MakeState({});
        replay.Commands[instance] = 0;
    }
    return LoadReplayGeneration(replay.Vm);
}
bool SaveInstanceReplay(void* user) noexcept
{
    InstanceReplay& replay = *static_cast<InstanceReplay*>(user);
    bool isOk = true;
    for (usize instance = 0; instance < door::INSTANCE_COUNT; ++instance)
    {
        replay.SavedCommands[instance] = replay.Commands[instance];
        isOk = isOk == true &&
               behavior::EncodeState(project::SCHEMA,
                                     replay.States[instance],
                                     {replay.SavedStates[instance].GetData(), replay.SavedStates[instance].GetSize()},
                                     replay.SavedStateBytes[instance]) == true;
    }
    return isOk;
}
bool RestoreInstanceReplay(void* user) noexcept
{
    InstanceReplay& replay = *static_cast<InstanceReplay*>(user);
    bool isOk = LoadReplayGeneration(replay.Vm);
    for (usize instance = 0; instance < door::INSTANCE_COUNT; ++instance)
    {
        replay.Commands[instance] = replay.SavedCommands[instance];
        isOk = isOk == true &&
               behavior::DecodeState(project::SCHEMA,
                                     {replay.SavedStates[instance].GetData(), replay.SavedStateBytes[instance]},
                                     replay.States[instance]) == true;
    }
    return isOk;
}
bool InteractInstanceReplay(void* user,
                            usize instance,
                            door::InstanceObservations& outObservations,
                            bool& outIsTargetOwn) noexcept
{
    InstanceReplay& replay = *static_cast<InstanceReplay*>(user);
    if (instance >= door::INSTANCE_COUNT)
    {
        return false;
    }
    const uint32 slot = GetInstanceSlot(instance);
    behavior::Invocation input = Input();
    input.Asset = GAME_ASSET;
    input.Instance = door::INSTANCE_IDS[instance];
    input.Execution = replay.Vm.Execution;
    input.Tick = ++replay.Vm.Tick;
    input.State = replay.States[instance];
    input.Event = project::MakeEvent({ .Target = {2, 3, replay.Vm.Execution, slot, 1}, .Amount = 1 });
    behavior::Outcome outcome;
    behavior::Diagnostic diagnostic;
    if (replay.Vm.Provider.Invoke(input, {&replay, IsInstanceDoorAlive}, outcome, diagnostic) !=
        behavior::Status::Completed)
    {
        return false;
    }
    replay.States[instance] = outcome.State;
    replay.Commands[instance] += outcome.Count;
    // The sequence's only phase-3 request is the door opening; its first argument names the door.
    outIsTargetOwn = true;
    for (uint32 i = 0; i < outcome.Count; ++i)
    {
        const behavior::Command& command = outcome.Commands[i];
        outIsTargetOwn = outIsTargetOwn == true && command.Count != 0 &&
                         command.Arguments[0].Type == behavior::Kind::Entity &&
                         command.Arguments[0].Entity.Slot == slot;
    }
    for (usize index = 0; index < door::INSTANCE_COUNT; ++index)
    {
        project::State state;
        if (project::TryReadState(replay.States[index], state) == false)
        {
            return false;
        }
        outObservations[index] =
        {
            .Interactions = state.Interactions,
            .Commands = replay.Commands[index],
            .IsDoorOpen = replay.Commands[index] != 0,
        };
    }
    return true;
}
/// Exit status when a replay ran but differed from the reviewed fixture.
constexpr int REPLAY_DIVERGED = 7;
/// @brief Replays a captured trace's frames in an isolated provider, as the game delivers them.
///
/// A fresh edge of the interact action invokes the door its frame selects, without the door capability while
/// the lock action is held. Each admitted command counts on the door its entity argument names.
int ReplayTrace(std::span<const uint8> package, const char* text) noexcept
{
    door::TraceFrames frames;
    if (door::TryParseTraceFrames(text, frames) == false)
    {
        return 2;
    }
    const behavior::Operation* doorOrNull = door::FindDoorOperationOrNull(project::SCHEMA);
    InstanceReplay replay;
    replay.Vm.Package = package;
    door::TraceReplay result;
    uint32 previousActions = 0;
    bool isComplete = doorOrNull != nullptr && BeginInstanceReplay(&replay) == true;
    for (usize frame = 0; frame < frames.Count && isComplete == true; ++frame)
    {
        const uint32 heldActions = frames.HeldActions[frame];
        const bool isFresh = project::IsFreshInteraction(heldActions, previousActions);
        previousActions = heldActions;
        if (isFresh == false)
        {
            continue;
        }
        const usize doorIndex = project::GetInteractionDoor(heldActions);
        behavior::Invocation input = Input();
        input.Asset = GAME_ASSET;
        input.Instance = door::INSTANCE_IDS[doorIndex];
        input.Execution = replay.Vm.Execution;
        input.Tick = ++replay.Vm.Tick;
        input.State = replay.States[doorIndex];
        input.Event =
            project::MakeEvent({ .Target = {2, 3, replay.Vm.Execution, GetInstanceSlot(doorIndex), 1}, .Amount = 1 });
        if (project::IsDoorLocked(heldActions) == true)
        {
            input.Capabilities &= ~doorOrNull->Capability;
        }
        behavior::Outcome outcome;
        behavior::Diagnostic diagnostic;
        if (replay.Vm.Provider.Invoke(input, {&replay, IsInstanceDoorAlive}, outcome, diagnostic) !=
            behavior::Status::Completed)
        {
            isComplete = false;
            break;
        }
        replay.States[doorIndex] = outcome.State;
        for (uint32 i = 0; i < outcome.Count; ++i)
        {
            const behavior::Command& command = outcome.Commands[i];
            const bool isDoorTarget = command.Count != 0 && command.Arguments[0].Type == behavior::Kind::Entity &&
                                      command.Arguments[0].Entity.Slot < door::INSTANCE_COUNT;
            ++replay.Commands[isDoorTarget == true ? command.Arguments[0].Entity.Slot : doorIndex];
        }
        project::State state;
        isComplete = project::TryReadState(replay.States[doorIndex], state) == true &&
                     result.Append(
                     {
                         .Tick = replay.Vm.Tick,
                         .Door = doorIndex,
                         .Interactions = state.Interactions,
                         .Applied = replay.Commands[doorIndex],
                         .RequestOperation = diagnostic.Operation,
                         .RequestStatus = diagnostic.NativeStatus,
                     }) == true;
    }
    if (replay.Vm.Provider.Close() != behavior::Status::Completed || replay.Vm.Provider.LiveBytes() != 0 ||
        isComplete == false)
    {
        return 3;
    }
    Text("{\"version\":1,\"asset\":");
    Number(GAME_ASSET);
    Text(",\"trace\":");
    door::WriteTraceReplay(frames, result);
    Text("}\n");
    return std::ferror(stdout) == 0 ? 0 : 4;
}
/// Replays the door fixture against a package, before it may replace an active
/// generation, and prints the report; returns REPLAY_DIVERGED on a difference.
int ReplayPackage(std::span<const uint8> package, uint32 threshold) noexcept
{
    ProviderReplay replay;
    replay.Package = package;
    const ludus::s7::door::Driver driver
    {
        .User = &replay,
        .Begin = BeginProviderReplay,
        .Save = SaveProviderReplay,
        .Restore = RestoreProviderReplay,
        .Step = StepProviderReplay,
        .HasRequestEvidence = true,
        .CanLockDoor = true,
    };
    ludus::s7::door::Report report;
    const bool isComplete = ludus::s7::door::RunReplays(driver, threshold, report);
    InstanceReplay instances;
    instances.Vm.Package = package;
    const door::InstanceDriver instanceDriver
    {
        .User = &instances,
        .Begin = BeginInstanceReplay,
        .Save = SaveInstanceReplay,
        .Restore = RestoreInstanceReplay,
        .Interact = InteractInstanceReplay,
    };
    door::InstanceReport instanceReport;
    const bool areInstancesComplete =
        isComplete == true && door::RunInstanceReplays(instanceDriver, threshold, instanceReport) == true;
    if (replay.Provider.Close() != behavior::Status::Completed || replay.Provider.LiveBytes() != 0 ||
        instances.Vm.Provider.Close() != behavior::Status::Completed || instances.Vm.Provider.LiveBytes() != 0 ||
        areInstancesComplete == false)
    {
        return 3;
    }
    Text("{\"version\":1,\"asset\":");
    Number(GAME_ASSET);
    Text(",\"report\":");
    ludus::s7::door::WriteReport(report);
    Text(",\"instances\":");
    door::WriteInstanceReport(instanceReport);
    Text(",\"live_after_close\":0}\n");
    if (std::ferror(stdout) != 0)
    {
        return 5;
    }
    return report.HasPassed() == true && instanceReport.HasPassed() == true ? 0 : REPLAY_DIVERGED;
}
/// Parses a single-digit threshold argument.
bool TryParseThreshold(const char* text, uint32& outThreshold) noexcept
{
    if (std::strlen(text) != 1 || text[0] < '0' || text[0] > '9')
    {
        return false;
    }
    outThreshold = static_cast<uint32>(text[0] - '0');
    return ludus::s7::door::IsSupportedThreshold(outThreshold);
}
bool Batch(const Case& item, behavior::LuauProvider& provider, behavior::Record* states, uint64& commands) noexcept
{
    for (uint32 slot = 0; slot < item.Ready; ++slot)
    {
        if (states[slot].Items[0].Data.Scalar >= 100)
        {
            states[slot] = project::MakeState({});
        }
        auto input = Input();
        input.Asset = item.Asset == 0 ? 0x101 : item.Asset;
        input.Instance = uint64{slot} + 1;
        input.State = states[slot];
        input.Event = project::MakeEvent({ .Target = {2, 3, 4, slot, 1}, .Amount = 1 });
        behavior::Outcome output;
        behavior::Diagnostic diagnostic;
        Role role = item.Handler;
        const auto status =
            item.Asset == 0 ? behavior::ExecuteNative(project::SCHEMA, input, {nullptr, Alive}, Native, &role, output)
                            : provider.Invoke(input, {nullptr, Alive}, output, diagnostic);
        if (status != behavior::Status::Completed)
        {
            return false;
        }
        states[slot] = output.State;
        commands += output.Count;
    }
    return true;
}
/// Percentiles the report publishes, out of PERCENT.
constexpr uint32 PERCENT = 100;
constexpr uint32 MEDIAN_PERCENTILE = 50;
constexpr uint32 HIGH_PERCENTILE = 95;
constexpr uint32 TAIL_PERCENTILE = 99;
/// Nearest-rank percentile of SAMPLES sorted values, as qualify.py recomputes it.
uint64 GetNearestRank(const uint64* sorted, uint32 percentile) noexcept
{
    return sorted[(SAMPLES * percentile + PERCENT - 1) / PERCENT - 1];
}
bool Measure(const Case& item) noexcept
{
    behavior::LuauProvider provider;
    if (item.Asset != 0 && Load(provider) == false)
    {
        return false;
    }
    auto* states = new (std::nothrow) behavior::Record[TOTAL];
    if (states == nullptr)
    {
        return false;
    }
    for (uint32 i = 0; i < TOTAL; ++i)
    {
        states[i] = project::MakeState({});
    }
    uint64 commands = 0;
    for (uint32 i = 0; i < WARMUP; ++i)
    {
        if (Batch(item, provider, states, commands) == false)
        {
            delete[] states;
            return false;
        }
    }
    for (uint32 i = 0; i < TOTAL; ++i)
    {
        states[i] = project::MakeState({});
    }
    commands = entityChecks = 0;
    uint64 timings[SAMPLES] = {};
    usize liveMaximum = provider.LiveBytes();
    // VM-accounted bytes only: the high water inside each batch, separate from
    // the between-batch samples. Process memory is not measured here.
    usize batchPeakMaximum = liveMaximum;
    uint32 batchesAboveBoundaries = 0;
    uint32 ledgerCheckedBatches = 0;
    // Collector pause time per batch, a third quantity beside live bytes and allocation traffic.
    uint64 collectorPauses[SAMPLES] = {};
    uint64 collectorSteps = 0;
    uint64 collectorStepMaximum = 0;
    uint32 batchesWithCollection = 0;
    ludus::s7::BeginAllocations();
    for (uint32 i = 0; i < SAMPLES; ++i)
    {
        const usize liveBefore = provider.LiveBytes();
        provider.ResetPeakLiveBytes();
        provider.ResetCollectorPauses();
        ludus::s7::ResetLedgerPeak();
        const ludus::s7::Ledger ledgerBefore = ludus::s7::GetLedger();
        const uint64 begin = time::NowTicks();
        const bool isBatchComplete = Batch(item, provider, states, commands);
        const uint64 end = time::NowTicks();
        const usize peak = provider.PeakLiveBytes();
        const behavior::CollectorPauses pauses = provider.GetCollectorPauses();
        const ludus::s7::Ledger ledgerAfter = ludus::s7::GetLedger();
        if (isBatchComplete == false || end < begin)
        {
            (void)ludus::s7::EndAllocations();
            delete[] states;
            return false;
        }
        timings[i] = end - begin;
        // A batch cannot pause longer than it ran, and steps without time or time without steps are inconsistent.
        if (pauses.TotalNanoseconds > timings[i] || pauses.MaxStepNanoseconds > pauses.TotalNanoseconds ||
            (pauses.Steps == 0 && pauses.TotalNanoseconds != 0))
        {
            (void)ludus::s7::EndAllocations();
            delete[] states;
            return false;
        }
        collectorPauses[i] = pauses.TotalNanoseconds;
        collectorSteps += pauses.Steps;
        batchesWithCollection += pauses.Steps != 0 ? 1 : 0;
        if (pauses.MaxStepNanoseconds > collectorStepMaximum)
        {
            collectorStepMaximum = pauses.MaxStepNanoseconds;
        }
        const usize live = provider.LiveBytes();
        if (live > liveMaximum)
        {
            liveMaximum = live;
        }
        if (peak > batchPeakMaximum)
        {
            batchPeakMaximum = peak;
        }
        if (peak > liveBefore && peak > live)
        {
            ++batchesAboveBoundaries;
        }
        // The ledger charges the same bytes at the same boundary; only VM
        // allocations happen inside a batch, so both high waters rise equally.
        if constexpr (ludus::s7::HAS_LEDGER == true)
        {
            if (ledgerAfter.IsOverflowed == true || peak < liveBefore ||
                ledgerAfter.PeakBytes - ledgerBefore.LiveBytes != peak - liveBefore)
            {
                (void)ludus::s7::EndAllocations();
                delete[] states;
                return false;
            }
            ++ledgerCheckedBatches;
        }
    }
    const auto allocations = ludus::s7::EndAllocations();
    uint64 interactions = 0;
    uint64 opened = 0;
    for (uint32 i = 0; i < TOTAL; ++i)
    {
        project::State state;
        if (project::TryReadState(states[i], state) == false)
        {
            delete[] states;
            return false;
        }
        if (i >= item.Ready && (state.Interactions != 0 || state.OpenRequested))
        {
            delete[] states;
            return false;
        }
        interactions += state.Interactions;
        opened += state.OpenRequested ? 1U : 0U;
    }
    delete[] states;
    const uint64 expectedCommands = item.Handler == Role::Operation   ? uint64{SAMPLES} * item.Ready
                                    : item.Handler == Role::Encounter ? uint64{(SAMPLES + 98) / 100} * item.Ready
                                                                      : 0;
    if (commands != expectedCommands || (item.Asset == 0 && allocations.Requests != 0) ||
        (item.Asset == TRANSIENT_ASSET && (batchesAboveBoundaries == 0 || collectorSteps == 0)) ||
        (item.Asset == 0 && collectorSteps != 0) ||
        (item.Ready == 0 && (allocations.Requests != 0 || entityChecks != 0)))
    {
        return false;
    }
    if (provider.Close() != behavior::Status::Completed || provider.LiveBytes() != 0)
    {
        return false;
    }
    Text("{\"name\":\"");
    Text(item.Name);
    Text("\",\"ready\":");
    Number(item.Ready);
    Text(",\"dormant\":");
    Number(TOTAL - item.Ready);
    Text(",\"commands\":");
    Number(commands);
    Text(",\"interactions\":");
    Number(interactions);
    Text(",\"opened\":");
    Number(opened);
    Text(",\"entity_checks\":");
    Number(entityChecks);
    Text(",\"aligned_requests\":");
    Number(allocations.Requests);
    Text(",\"aligned_requested_bytes\":");
    Number(allocations.RequestedBytes);
    Text(",\"boundary_live_max_bytes\":");
    Number(liveMaximum);
    Text(",\"vm_batch_peak_max_bytes\":");
    Number(batchPeakMaximum);
    Text(",\"batches_above_boundaries\":");
    Number(batchesAboveBoundaries);
    Text(",\"ledger_checked_batches\":");
    Number(ledgerCheckedBatches);
    std::sort(collectorPauses, collectorPauses + SAMPLES);
    Text(",\"collector_steps\":");
    Number(collectorSteps);
    Text(",\"batches_with_collection\":");
    Number(batchesWithCollection);
    Text(",\"collector_step_max_ns\":");
    Number(collectorStepMaximum);
    Text(",\"collector_batch_p99_ns\":");
    Number(GetNearestRank(collectorPauses, TAIL_PERCENTILE));
    Text(",\"collector_batch_max_ns\":");
    Number(collectorPauses[SAMPLES - 1]);
    Text(",\"samples_ns\":[");
    for (uint32 i = 0; i < SAMPLES; ++i)
    {
        if (i != 0)
        {
            Text(",");
        }
        Number(timings[i]);
    }
    std::sort(timings, timings + SAMPLES);
    Text("],\"p50_ns\":");
    Number(GetNearestRank(timings, MEDIAN_PERCENTILE));
    Text(",\"p95_ns\":");
    Number(GetNearestRank(timings, HIGH_PERCENTILE));
    Text(",\"p99_ns\":");
    Number(GetNearestRank(timings, TAIL_PERCENTILE));
    Text(",\"worst_ns\":");
    Number(timings[SAMPLES - 1]);
    Text("}");
    return true;
}
} // namespace
int main(int argc, char** argv)
{
    uint32 threshold = 0;
    if (argc == 3 && std::strcmp(argv[1], "--replay-embedded") == 0)
    {
        return TryParseThreshold(argv[2], threshold) == true
                   ? ReplayPackage({project::PACKAGE, sizeof(project::PACKAGE)}, threshold)
                   : 2;
    }
    if (argc == 4 && std::strcmp(argv[1], "--replay") == 0)
    {
        uint8* bytesOrNull = nullptr;
        usize size = 0;
        if (TryParseThreshold(argv[3], threshold) == false || ReadPackage(argv[2], bytesOrNull, size) == false)
        {
            return 2;
        }
        const int status = ReplayPackage({bytesOrNull, size}, threshold);
        delete[] bytesOrNull;
        return status;
    }
    if (argc == 4 && std::strcmp(argv[1], "--replay-trace") == 0)
    {
        uint8* bytesOrNull = nullptr;
        usize size = 0;
        if (ReadPackage(argv[2], bytesOrNull, size) == false)
        {
            return 2;
        }
        const int status = ReplayTrace({bytesOrNull, size}, argv[3]);
        delete[] bytesOrNull;
        return status;
    }
    if (argc == 3 && std::strcmp(argv[1], "--observe-edit") == 0)
    {
        if (ObserveEdit(argv[2]) == false)
        {
            return 6;
        }
        Text("S7 saved threshold-three outcome observed PASS\n");
        return 0;
    }
    const bool verifyOnly = argc == 2 && std::strcmp(argv[1], "--verify") == 0;
    if (argc != 2 || (verifyOnly == false && std::strcmp(argv[1], "--measure") != 0))
    {
        return 2;
    }
    if (Verify() == false)
    {
        return 3;
    }
    if (verifyOnly)
    {
        Text("S7 native/text/sequence state and command equivalence PASS\n");
        return 0;
    }
    Text("{\"version\":1,\"instrumented\":");
#if defined(LUDUS_S7_ALLOCATION_PROBE)
    Text("true");
#else
    Text("false");
#endif
    Text(",\"target\":{\"os\":\"");
    Text(TargetOsName(kTarget.Os));
    Text("\",\"arch\":\"");
    Text(TargetArchName(kTarget.Arch));
    Text("\",\"pointer_bits\":");
    Number(kTarget.PointerBits);
    Text("},\"samples\":");
    Number(SAMPLES);
    Text(",\"warmup\":");
    Number(WARMUP);
    Text(",\"active\":");
    Number(ACTIVE);
    Text(",\"inactive\":");
    Number(INACTIVE);
    Text(",\"contract\":\"");
    Text(project::SCHEMA.Digest);
    Text("\",\"package\":\"");
    Text(project::PACKAGE_KEY);
    Text("\",\"cases\":[");
    bool first = true;
    for (const auto& item : CASES)
    {
        if (first == false)
        {
            Text(",");
        }
        first = false;
        if (Measure(item) == false)
        {
            return 4;
        }
    }
    Text("],\"equivalence\":true,\"live_after_close\":0}\n");
    return std::ferror(stdout) == 0 ? 0 : 5;
}
