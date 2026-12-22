// Production-provider recovery tests supplement the static nonlocal-jump audit
// in docs/architecture/behavior-s6.md; ASan alone cannot prove that C++ rule.
#include <ludus/runtime/behavior/behavior.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/target.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#include <cstring>

#include "fault_allocator.h"

#include "contract.h"
#include "package.h"

namespace
{
using namespace ludus::runtime::behavior;
using namespace ludus::foundation;
constexpr usize HEAP_LIMIT = usize{8} * 1024 * 1024;
constexpr logging::LogCategory CATEGORY{"BehaviorS6"};

bool Check(bool valid, const char* name) noexcept
{
    if (valid)
    {
        LUDUS_LOG_INFO(CATEGORY, "S6 PASS {}", name);
    }
    else
    {
        LUDUS_LOG_ERROR(CATEGORY, "S6 FAIL {}", name);
    }
    return valid;
}
bool Alive(void*, EntityRef reference) noexcept
{
    return reference.Slot == 0 && reference.Generation == 1;
}
Invocation Input(uint64 asset) noexcept
{
    Invocation input
    {
        .Asset = asset,
        .Revision = 1,
        .Instance = 1,
        .World = 2,
        .Session = 3,
        .Execution = 4,
        .Tick = 1,
        .Phase = 3,
        .Capabilities = 3,
    };
    input.Config = ludus::sample::MakeConfig({});
    input.State = ludus::sample::MakeState({});
    input.Event = ludus::sample::MakeEvent({ .Target = {2, 3, 4, 0, 1}, .Amount = 1 });
    return input;
}
Status Load(LuauProvider& provider, uint32 safepoints = 100000) noexcept
{
    return provider.Load(ludus::sample::SCHEMA, ludus::sample::PACKAGE, HEAP_LIMIT, safepoints);
}
bool Boundaries() noexcept
{
    LuauProvider provider;
    Outcome output;
    Diagnostic diagnostic;
    if (Load(provider) != Status::Completed ||
        provider.Invoke(Input(0x1001), {nullptr, Alive}, output, diagnostic) != Status::Completed ||
        output.Count != 1 || output.State.Items[0].Data.Scalar != 1)
    {
        return Check(false, "explicit-frozen-environment");
    }
    Check(true, "explicit-frozen-environment");
    constexpr uint64 FAULT_ASSETS[] = {0x1003, 0x1004};
    for (uint64 asset : FAULT_ASSETS)
    {
        constexpr uint32 READONLY_CASES = 5;
        constexpr uint32 NUMERIC_CASES = 8;
        const uint32 cases = asset == 0x1003 ? READONLY_CASES : NUMERIC_CASES;
        for (uint32 amount = 1; amount <= cases; ++amount)
        {
            if (Load(provider) != Status::Completed)
            {
                return false;
            }
            auto input = Input(asset);
            input.Event = ludus::sample::MakeEvent({ .Target = {2, 3, 4, 0, 1}, .Amount = amount });
            output.Count = 13;
            output.State.Items[0].Data.Scalar = 77;
            if (provider.Invoke(input, {nullptr, Alive}, output, diagnostic) != Status::ScriptFault ||
                output.Count != 13 || output.State.Items[0].Data.Scalar != 77 || provider.LiveBytes() != 0)
            {
                return Check(false, "readonly-numeric-forged-value-boundaries");
            }
        }
    }
    return Check(true, "readonly-numeric-forged-value-boundaries");
}
bool InterruptAndLifetime() noexcept
{
    LuauProvider provider;
    Outcome output;
    output.Count = 13;
    Diagnostic diagnostic;
    if (Load(provider, 32) != Status::Completed ||
        provider.Invoke(Input(0x1006), {nullptr, Alive}, output, diagnostic) != Status::Interrupted ||
        output.Count != 13 || provider.LiveBytes() != 0)
    {
        return Check(false, "uncatchable-interrupt-discards-effects");
    }
    Check(true, "uncatchable-interrupt-discards-effects");
    // runaway.luau overflows the stack for event amount 2 before its unbounded loop.
    Invocation overflow = Input(0x1006);
    overflow.Event = ludus::sample::MakeEvent({ .Target = {2, 3, 4, 0, 1}, .Amount = 2 });
    if (Load(provider) != Status::Completed ||
        provider.Invoke(overflow, {nullptr, Alive}, output, diagnostic) != Status::ScriptFault || output.Count != 13 ||
        provider.LiveBytes() != 0)
    {
        return Check(false, "stack-fault-discards-effects");
    }
    Check(true, "stack-fault-discards-effects");
    if (Load(provider) != Status::Completed ||
        provider.Invoke(Input(0x1008), {nullptr, Alive}, output, diagnostic) != Status::Completed)
    {
        return false;
    }
    output.Count = 13;
    return Check(provider.Invoke(Input(0x1008), {nullptr, Alive}, output, diagnostic) == Status::ScriptFault &&
                     output.Count == 13 && provider.LiveBytes() == 0,
                 "retained-state-facade-expires");
}
bool SteppingBudget() noexcept
{
    LuauProvider provider;
    Outcome output;
    output.Count = 13;
    Diagnostic diagnostic;
    if (Load(provider, 32) != Status::Completed || provider.Breakpoint(0x1006, 1) < 1)
    {
        return false;
    }
    auto status = provider.BeginDebug(Input(0x1006), {nullptr, Alive}, output, diagnostic);
    for (uint32 i = 0; status == Status::Paused && i < 128; ++i)
    {
        DebugSnapshot snapshot;
        if (provider.Inspect(snapshot) == false || snapshot.Paused == false || output.Count != 13)
        {
            return false;
        }
        status = provider.ResumeDebug(snapshot.Stop, DebugMode::Into, output, diagnostic);
    }
    return Check(status == Status::Interrupted && output.Count == 13 && provider.LiveBytes() == 0,
                 "debug-resumes-share-one-safepoint-budget");
}
bool MetadataAndEntities() noexcept
{
    constexpr usize PACKAGE_TOTAL_OFFSET = 3 * sizeof(uint32);
    LuauProvider provider;
    if (Load(provider) != Status::Completed)
    {
        return false;
    }
    const usize live = provider.LiveBytes();
    uint8 bytes[sizeof(ludus::sample::PACKAGE)];
    std::memcpy(bytes, ludus::sample::PACKAGE, sizeof(bytes));
    // Fuzz only bounded metadata. Arbitrary bytecode is outside owner admission.
    for (usize size = 0; size < sizeof(bytes); ++size)
    {
        if (size >= 16)
        {
            (void)TryWriteLittleEndian(static_cast<uint32>(size), {bytes + PACKAGE_TOTAL_OFFSET, sizeof(uint32)});
        }
        if (provider.Load(ludus::sample::SCHEMA, {bytes, size}) != Status::InvalidPackage ||
            provider.LiveBytes() != live)
        {
            return Check(false, "metadata-rejection-retains-active-package");
        }
    }
    Check(true, "metadata-rejection-retains-active-package");
    for (uint32 field = 0; field < 5; ++field)
    {
        auto input = Input(0x1001);
        auto& reference = input.Event.Items[0].Data.Entity;
        switch (field)
        {
            case 0:
                ++reference.World;
                break;
            case 1:
                ++reference.Session;
                break;
            case 2:
                ++reference.Execution;
                break;
            case 3:
                ++reference.Slot;
                break;
            default:
                ++reference.Generation;
                break;
        }
        Outcome output;
        output.Count = 13;
        Diagnostic diagnostic;
        if (provider.Invoke(input, {nullptr, Alive}, output, diagnostic) != Status::InvalidInput ||
            output.Count != 13 || provider.LiveBytes() != live)
        {
            return false;
        }
    }
    return Check(true, "all-entity-identity-boundaries");
}
struct ServiceContext
{
    LuauProvider* Provider = nullptr;
    uint32 Acquired = 0;
    uint32 Released = 0;
    bool Fenced = true;
};
struct ServiceResource
{
    ServiceContext& Context;
    ~ServiceResource() noexcept
    {
        ++Context.Released;
    }
};
bool CheckedService(void* user, EntityRef reference) noexcept
{
    auto& context = *static_cast<ServiceContext*>(user);
    ++context.Acquired;
    ServiceResource resource{context}; // Completes before the next allocating VM operation.
    Outcome output;
    Diagnostic diagnostic;
    DebugSnapshot snapshot;
    context.Fenced = context.Fenced && Load(*context.Provider) == Status::Reentrant &&
                     context.Provider->Close() == Status::Reentrant &&
                     context.Provider->Invoke(Input(0x1001), {}, output, diagnostic) == Status::Reentrant &&
                     context.Provider->BeginDebug(Input(0x1001), {}, output, diagnostic) == Status::Reentrant &&
                     context.Provider->ResumeDebug(1, DebugMode::Continue, output, diagnostic) == Status::Reentrant &&
                     context.Provider->Breakpoint(0x1001, 1) == -1 && context.Provider->Inspect(snapshot) == false;
    return Alive(nullptr, reference);
}
bool ServiceBoundary() noexcept
{
    LuauProvider provider;
    if (Load(provider) != Status::Completed)
    {
        return false;
    }
    ServiceContext context{&provider};
    Outcome output;
    output.Count = 13;
    Diagnostic diagnostic;
    const auto status = provider.Invoke(Input(0x1004), {&context, CheckedService}, output, diagnostic);
    return Check(status == Status::ScriptFault && output.Count == 13 && provider.LiveBytes() == 0 && context.Fenced &&
                     context.Acquired >= 2 && context.Released == context.Acquired,
                 "native-service-resources-finish-before-vm-recovery");
}
Status Journey(LuauProvider& provider, bool debug, Outcome& output, Diagnostic& diagnostic) noexcept
{
    auto status = Load(provider);
    if (status != Status::Completed)
    {
        return status;
    }
    if (debug == false)
    {
        return provider.Invoke(Input(0x1002), {nullptr, Alive}, output, diagnostic);
    }
    if (provider.Breakpoint(0x1005, 1) < 1)
    {
        return provider.LiveBytes() == 0 ? Status::AllocationFailure : Status::InvalidInput;
    }
    status = provider.BeginDebug(Input(0x1005), {nullptr, Alive}, output, diagnostic);
    for (uint32 stops = 0; status == Status::Paused && stops < 32; ++stops)
    {
        DebugSnapshot snapshot;
        if (provider.Inspect(snapshot) == false || snapshot.Paused == false || snapshot.FrameCount == 0 ||
            output.Count != 13)
        {
            return Status::InvalidInput;
        }
        status = provider.ResumeDebug(snapshot.Stop, DebugMode::Into, output, diagnostic);
    }
    return status;
}
bool AllocationSweep(bool debug) noexcept
{
    usize attempts = 0;
    {
        LuauProvider provider;
        Outcome output;
        output.Count = 13;
        Diagnostic diagnostic;
        ludus::s6::FailAllocationsFrom(0);
        const auto status = Journey(provider, debug, output, diagnostic);
        attempts = ludus::s6::AllocationAttempts();
        ludus::s6::StopAllocationFailure();
        if (status != Status::Completed || output.Count != 1 || output.State.Items[0].Data.Scalar != 1 ||
            provider.Close() != Status::Completed || provider.LiveBytes() != 0 || attempts == 0)
        {
            return false;
        }
    }
    for (usize attempt = 1; attempt <= attempts; ++attempt)
    {
        LuauProvider provider;
        Outcome output;
        output.Count = 13;
        output.State.Items[0].Data.Scalar = 77;
        Diagnostic diagnostic;
        ludus::s6::FailAllocationsFrom(attempt);
        const auto status = Journey(provider, debug, output, diagnostic);
        ludus::s6::StopAllocationFailure();
        if (status != Status::AllocationFailure || output.Count != 13 || output.State.Items[0].Data.Scalar != 77 ||
            provider.LiveBytes() != 0 || provider.Close() != Status::Completed)
        {
            LUDUS_LOG_ERROR(CATEGORY,
                            "S6 allocation failure point {} / {}, status {}",
                            attempt,
                            attempts,
                            static_cast<uint32>(status));
            return false;
        }
    }
    LUDUS_LOG_INFO(CATEGORY, "S6 METRIC {}-allocation-points={}", debug ? "debug" : "invoke", attempts);
    return Check(true, debug ? "production-debug-allocation-sweep" : "production-invoke-allocation-sweep");
}
bool ReplacementSweep() noexcept
{
    usize attempts = 0;
    {
        LuauProvider provider;
        if (Load(provider) != Status::Completed)
        {
            return false;
        }
        ludus::s6::FailAllocationsFrom(0);
        const auto status = Load(provider);
        attempts = ludus::s6::AllocationAttempts();
        ludus::s6::StopAllocationFailure();
        if (status != Status::Completed || attempts == 0)
        {
            return false;
        }
    }
    for (usize attempt = 1; attempt <= attempts; ++attempt)
    {
        LuauProvider provider;
        if (Load(provider) != Status::Completed)
        {
            return false;
        }
        const usize live = provider.LiveBytes();
        ludus::s6::FailAllocationsFrom(attempt);
        const auto status = Load(provider);
        ludus::s6::StopAllocationFailure();
        Outcome output;
        Diagnostic diagnostic;
        if (status != Status::AllocationFailure || provider.LiveBytes() != live ||
            provider.Invoke(Input(0x1001), {nullptr, Alive}, output, diagnostic) != Status::Completed ||
            output.Count != 1 || provider.Close() != Status::Completed || provider.LiveBytes() != 0)
        {
            return false;
        }
    }
    LUDUS_LOG_INFO(CATEGORY, "S6 METRIC replacement-allocation-points={}", attempts);
    return Check(true, "failed-candidate-allocation-retains-active-provider");
}
// Shared helpers for the isolation, binding and selected-injection cases.
const char* GetStatusName(Status status) noexcept
{
    switch (status)
    {
        case Status::Completed:
            return "Completed";
        case Status::InvalidContract:
            return "InvalidContract";
        case Status::InvalidPackage:
            return "InvalidPackage";
        case Status::InvalidInput:
            return "InvalidInput";
        case Status::NotReady:
            return "NotReady";
        case Status::Reentrant:
            return "Reentrant";
        case Status::AllocationFailure:
            return "AllocationFailure";
        case Status::ScriptFault:
            return "ScriptFault";
        case Status::Interrupted:
            return "Interrupted";
        case Status::Paused:
            return "Paused";
        case Status::UnresolvedReference:
            return "UnresolvedReference";
    }
    return "Unknown";
}
bool AreValuesEqual(const Value& first, const Value& second) noexcept
{
    return first.Type == second.Type && first.Scalar == second.Scalar && first.Entity.World == second.Entity.World &&
           first.Entity.Session == second.Entity.Session && first.Entity.Execution == second.Entity.Execution &&
           first.Entity.Slot == second.Entity.Slot && first.Entity.Generation == second.Entity.Generation;
}
bool AreRecordsEqual(const Record& first, const Record& second) noexcept
{
    if (first.Count != second.Count)
    {
        return false;
    }
    for (uint32 i = 0; i < first.Count; ++i)
    {
        if (first.Items[i].Id != second.Items[i].Id ||
            AreValuesEqual(first.Items[i].Data, second.Items[i].Data) == false)
        {
            return false;
        }
    }
    return true;
}
// Field-by-field: copies need not preserve padding bytes, so memcmp is not an oracle.
bool AreOutcomesEqual(const Outcome& first, const Outcome& second) noexcept
{
    if (AreRecordsEqual(first.State, second.State) == false || first.Count != second.Count)
    {
        return false;
    }
    for (uint32 i = 0; i < first.Count; ++i)
    {
        const Command& left = first.Commands[i];
        const Command& right = second.Commands[i];
        if (left.Operation != right.Operation || left.Token != right.Token || left.Count != right.Count)
        {
            return false;
        }
        for (uint32 j = 0; j < left.Count; ++j)
        {
            if (AreValuesEqual(left.Arguments[j], right.Arguments[j]) == false)
            {
                return false;
            }
        }
    }
    return true;
}
// Per-provider native service: counts every entity liveness query it answers.
struct AliveCounter
{
    uint32 Calls = 0;
};
bool CountAlive(void* user, EntityRef reference) noexcept
{
    ++static_cast<AliveCounter*>(user)->Calls;
    return Alive(nullptr, reference);
}

// Czajkowski, "Application Isolation in the Java Virtual Machine", OOPSLA 2000,
// https://doi.org/10.1145/353171.353195, separates shared immutable code from
// application-local mutable state. That distinction is the oracle here: two live
// providers load the same immutable cooked bytes, each with its own declared
// state, service context, heap limit and safepoint budget. Provider A exceeds its
// documented safepoint limit and closes; provider B must match a B-only control.
constexpr uint64 ENCOUNTER_ASSET = 0x1009;
constexpr uint32 ENCOUNTER_TICKS = 6;
constexpr uint32 ENCOUNTER_AMOUNT_CYCLE = 3;      // Event amounts 1, 2, 3, 1, 2, 3.
constexpr uint32 FIRST_INITIAL_INTERACTIONS = 45; // encounter.luau works hard at 50.
constexpr uint32 FIRST_INTERRUPTED_TICK = 3;      // 45 + 1 + 2 + 3 = 51 interactions.
constexpr uint32 FIRST_SAFEPOINTS = 1024;         // Below the fixture's 4096-iteration loop.
constexpr usize FIRST_HEAP_LIMIT = usize{4} * 1024 * 1024;
constexpr uint32 SECOND_SAFEPOINTS = 100000;
constexpr uint64 FIRST_INSTANCE = 1;
constexpr uint64 SECOND_INSTANCE = 2;
struct EncounterLane
{
    const char* Name = "";
    uint64 Instance = 0;
    usize HeapLimit = 0;
    uint32 Safepoints = 0;
    LuauProvider Provider;
    AliveCounter Alive;
    Record State{};
    Outcome Published{};
    Status Last = Status::NotReady;
};
// Each lane owns its identity, budgets, service context and initial declared state.
struct LaneSetup
{
    const char* Name = "";
    uint64 Instance = 0;
    usize HeapLimit = 0;
    uint32 Safepoints = 0;
    uint32 Interactions = 0;
};
void StartLane(EncounterLane& outLane, const LaneSetup& setup) noexcept
{
    outLane.Name = setup.Name;
    outLane.Instance = setup.Instance;
    outLane.HeapLimit = setup.HeapLimit;
    outLane.Safepoints = setup.Safepoints;
    outLane.State = ludus::sample::MakeState({ .Interactions = setup.Interactions });
    outLane.Published.State = outLane.State;
}
// Every lane loads the same immutable cooked bytes with its own budgets.
bool LoadLane(EncounterLane& inoutLane) noexcept
{
    return inoutLane.Provider.Load(ludus::sample::SCHEMA,
                                   ludus::sample::PACKAGE,
                                   inoutLane.HeapLimit,
                                   inoutLane.Safepoints) == Status::Completed;
}
Status StepLane(EncounterLane& inoutLane, uint32 tick) noexcept
{
    Invocation input = Input(ENCOUNTER_ASSET);
    input.Instance = inoutLane.Instance;
    input.Tick = tick;
    input.State = inoutLane.State;
    input.Event =
        ludus::sample::MakeEvent({ .Target = {2, 3, 4, 0, 1}, .Amount = ((tick - 1) % ENCOUNTER_AMOUNT_CYCLE) + 1 });
    Outcome output = inoutLane.Published;
    Diagnostic diagnostic;
    inoutLane.Last = inoutLane.Provider.Invoke(input, {&inoutLane.Alive, CountAlive}, output, diagnostic);
    if (inoutLane.Last == Status::Completed)
    {
        inoutLane.Published = output;
        inoutLane.State = output.State;
    }
    else if (AreOutcomesEqual(output, inoutLane.Published) == false)
    {
        // A failed invocation must leave the caller's published outcome untouched.
        inoutLane.Last = Status::InvalidInput;
    }
    LUDUS_LOG_INFO(CATEGORY,
                   "S6 ISOLATION provider={} tick={} status={} commands={} live_bytes={} service_calls={}",
                   inoutLane.Name,
                   tick,
                   GetStatusName(inoutLane.Last),
                   inoutLane.Published.Count,
                   inoutLane.Provider.LiveBytes(),
                   inoutLane.Alive.Calls);
    return inoutLane.Last;
}
bool ProviderIsolation() noexcept
{
    EncounterLane first;
    EncounterLane second;
    EncounterLane control;
    StartLane(first,
              {
                  .Name = "A",
                  .Instance = FIRST_INSTANCE,
                  .HeapLimit = FIRST_HEAP_LIMIT,
                  .Safepoints = FIRST_SAFEPOINTS,
                  .Interactions = FIRST_INITIAL_INTERACTIONS,
              });
    const LaneSetup secondSetup
    {
        .Name = "B",
        .Instance = SECOND_INSTANCE,
        .HeapLimit = HEAP_LIMIT,
        .Safepoints = SECOND_SAFEPOINTS,
        .Interactions = 0,
    };
    StartLane(second, secondSetup);
    StartLane(control, secondSetup);
    control.Name = "B-control";
    if (LoadLane(first) == false || LoadLane(second) == false || LoadLane(control) == false)
    {
        return Check(false, "two-providers-same-package-isolation");
    }
    bool isIsolated = true;
    bool isFirstClosed = false;
    for (uint32 tick = 1; tick <= ENCOUNTER_TICKS && isIsolated; ++tick)
    {
        if (isFirstClosed == false)
        {
            const Status expected = tick < FIRST_INTERRUPTED_TICK ? Status::Completed : Status::Interrupted;
            isIsolated = StepLane(first, tick) == expected;
            if (tick == FIRST_INTERRUPTED_TICK)
            {
                // Interrupted retires the VM; Close must still succeed and hold no VM bytes.
                isIsolated = isIsolated && first.Provider.LiveBytes() == 0 &&
                             first.Provider.Close() == Status::Completed && first.Provider.LiveBytes() == 0;
                isFirstClosed = true;
            }
        }
        const uint32 firstCalls = first.Alive.Calls;
        isIsolated = isIsolated && StepLane(second, tick) == Status::Completed &&
                     StepLane(control, tick) == Status::Completed &&
                     AreOutcomesEqual(second.Published, control.Published) &&
                     second.Provider.LiveBytes() == control.Provider.LiveBytes() &&
                     second.Alive.Calls == control.Alive.Calls && first.Alive.Calls == firstCalls;
    }
    // Provider A's last published outcome is its tick-2 result; the interrupted tick staged nothing.
    isIsolated = isIsolated && isFirstClosed && first.Last == Status::Interrupted && second.Published.Count > 0 &&
                 second.Provider.Close() == Status::Completed && second.Provider.LiveBytes() == 0 &&
                 control.Provider.Close() == Status::Completed && control.Provider.LiveBytes() == 0;
    return Check(isIsolated, "two-providers-same-package-isolation");
}

// Furr and Foster, "Checking Type Safety of Foreign Function Calls", PLDI 2005,
// https://doi.org/10.1145/1065010.1065019, §§1-2: one language's type system cannot
// establish a foreign-call contract alone. Pin one generated binding from the
// checked-in contract (tools/script-provider/fixtures/contract.json) independently
// of the generator, then check the declaration and the runtime trampoline.
// numeric.luau stages Signal and a valid RequestDoorOpen(Target, 1) on every call.
constexpr uint64 BINDING_ASSET = 0x1004;
constexpr uint32 DOOR_OPERATION = 200;
constexpr uint32 SIGNAL_OPERATION = 201;
constexpr uint32 DOOR_PHASE = 3;
constexpr uint64 DOOR_CAPABILITY = 1;
constexpr usize DOOR_ARGUMENT_COUNT = 2;
constexpr uint32 DOOR_POWER_MIN = 1;
constexpr uint32 DOOR_POWER_MAX = 10;
constexpr uint32 DOOR_VALID_POWER = 1;
constexpr uint32 DOOR_COMMAND_TOKEN = 2;        // After the Signal command.
constexpr uint32 BINDING_COMPLETED_CALLS = 2;   // Signal, then RequestDoorOpen.
constexpr uint32 BINDING_WRONG_KIND_CALL = 7;   // A table where EntityRef is declared.
constexpr uint32 BINDING_OUT_OF_RANGE_CALL = 9; // Power 11, outside [1, 10].
constexpr uint32 BINDING_VALID_CALL = 10;
bool BindingDeclaration() noexcept
{
    const Operation* doorOrNull = nullptr;
    for (const Operation& operation : ludus::sample::SCHEMA.Operations)
    {
        if (operation.Id == DOOR_OPERATION)
        {
            doorOrNull = &operation;
        }
    }
    const bool isPinned =
        doorOrNull != nullptr && std::strcmp(doorOrNull->Name, "RequestDoorOpen") == 0 &&
        doorOrNull->Phase == DOOR_PHASE && doorOrNull->Capability == DOOR_CAPABILITY &&
        doorOrNull->Arguments.size() == DOOR_ARGUMENT_COUNT && doorOrNull->Arguments[0].Type == Kind::Entity &&
        doorOrNull->Arguments[1].Type == Kind::Uint32 && doorOrNull->Arguments[1].Min == DOOR_POWER_MIN &&
        doorOrNull->Arguments[1].Max == DOOR_POWER_MAX;
    LuauProvider provider;
    // Activation admits the cooked package against the same generated declaration.
    const bool isActivated = isPinned && Load(provider) == Status::Completed;
    LUDUS_LOG_INFO(
        CATEGORY,
        "S6 BINDING stage=before-activation operation={} name=RequestDoorOpen arguments=Entity,Uint32[{},{}] "
        "declaration={} activation={}",
        DOOR_OPERATION,
        DOOR_POWER_MIN,
        DOOR_POWER_MAX,
        isPinned ? "matches-contract" : "differs",
        isActivated ? "Completed" : "rejected");
    return Check(isActivated && provider.Close() == Status::Completed,
                 "generated-binding-declaration-matches-contract");
}
Status InvokeBinding(LuauProvider& inoutProvider,
                     uint32 call,
                     AliveCounter& inoutAlive,
                     Outcome& inoutOutput,
                     Diagnostic& outDiagnostic) noexcept
{
    inoutAlive.Calls = 0;
    if (inoutProvider.Load(ludus::sample::SCHEMA, ludus::sample::PACKAGE) != Status::Completed)
    {
        return Status::NotReady;
    }
    Invocation input = Input(BINDING_ASSET);
    input.Event = ludus::sample::MakeEvent({ .Target = {2, 3, 4, 0, 1}, .Amount = call });
    return inoutProvider.Invoke(input, {&inoutAlive, CountAlive}, inoutOutput, outDiagnostic);
}
bool BindingExecution() noexcept
{
    LuauProvider provider;
    AliveCounter alive;
    Outcome output;
    Diagnostic diagnostic;
    if (InvokeBinding(provider, BINDING_VALID_CALL, alive, output, diagnostic) != Status::Completed ||
        output.Count != BINDING_COMPLETED_CALLS)
    {
        return Check(false, "generated-binding-execution-boundary");
    }
    // The valid call reaches the native operation with the exact copied values.
    const Command& command = output.Commands[1];
    const Value expectedTarget{ .Type = Kind::Entity, .Entity = {2, 3, 4, 0, 1} };
    const Value expectedPower{ .Type = Kind::Uint32, .Scalar = DOOR_VALID_POWER };
    const bool isValidCallExact =
        output.Commands[0].Operation == SIGNAL_OPERATION && command.Operation == DOOR_OPERATION &&
        command.Token == DOOR_COMMAND_TOKEN && command.Count == DOOR_ARGUMENT_COUNT &&
        AreValuesEqual(command.Arguments[0], expectedTarget) && AreValuesEqual(command.Arguments[1], expectedPower) &&
        diagnostic.Operation == DOOR_OPERATION &&
        diagnostic.NativeStatus == static_cast<uint32>(CommandStatus::Accepted);
    // Input validation and the valid entity argument each ask the liveness service once.
    const uint32 validCalls = alive.Calls;
    LUDUS_LOG_INFO(CATEGORY,
                   "S6 BINDING stage=execution call=valid status=Completed operation={} token={} power={} exact={}",
                   command.Operation,
                   command.Token,
                   command.Arguments[1].Scalar,
                   isValidCallExact ? "yes" : "no");
    const Outcome published = output;

    // Wrong kind: the trampoline rejects the table before admission, so the liveness
    // service sees no additional call and no command is staged or published.
    Status status = InvokeBinding(provider, BINDING_WRONG_KIND_CALL, alive, output, diagnostic);
    const bool isWrongKindRejected = status == Status::ScriptFault && AreOutcomesEqual(output, published) &&
                                     diagnostic.Operation == DOOR_OPERATION && alive.Calls == validCalls &&
                                     std::strstr(diagnostic.Message, "EntityRef") != nullptr &&
                                     provider.LiveBytes() == 0;
    LUDUS_LOG_INFO(CATEGORY,
                   "S6 BINDING stage=execution call=wrong-kind status={} operation={} service_calls={} "
                   "published=unchanged:{}",
                   GetStatusName(status),
                   diagnostic.Operation,
                   alive.Calls,
                   AreOutcomesEqual(output, published) ? "yes" : "no");

    // Out of range: admission checks the entity argument, then rejects Power explicitly.
    status = InvokeBinding(provider, BINDING_OUT_OF_RANGE_CALL, alive, output, diagnostic);
    const bool isOutOfRangeRejected = status == Status::ScriptFault && AreOutcomesEqual(output, published) &&
                                      diagnostic.Operation == DOOR_OPERATION &&
                                      diagnostic.NativeStatus == static_cast<uint32>(CommandStatus::InvalidValue) &&
                                      alive.Calls == validCalls + 1 && provider.LiveBytes() == 0;
    LUDUS_LOG_INFO(CATEGORY,
                   "S6 BINDING stage=execution call=out-of-range status={} operation={} native_status={} "
                   "service_calls={} published=unchanged:{}",
                   GetStatusName(status),
                   diagnostic.Operation,
                   diagnostic.NativeStatus,
                   alive.Calls,
                   AreOutcomesEqual(output, published) ? "yes" : "no");
    return Check(isValidCallExact && isWrongKindRejected && isOutOfRangeRejected &&
                     provider.Close() == Status::Completed,
                 "generated-binding-execution-boundary");
}

// One named allocation denial for target qualification: the selected point lies
// inside an invocation of the allocation-heavy fixture, after a published result.
constexpr uint64 ENVELOPE_ASSET = 0x1001;
constexpr uint64 ALLOCATION_ASSET = 0x1002;
bool SelectedAllocationDenial() noexcept
{
    usize attempts = 0;
    {
        LuauProvider provider;
        Outcome output;
        Diagnostic diagnostic;
        if (Load(provider) != Status::Completed)
        {
            return Check(false, "selected-invoke-allocation-denial-recovers");
        }
        ludus::s6::FailAllocationsFrom(0);
        const Status status = provider.Invoke(Input(ALLOCATION_ASSET), {nullptr, Alive}, output, diagnostic);
        attempts = ludus::s6::AllocationAttempts();
        ludus::s6::StopAllocationFailure();
        if (status != Status::Completed || attempts == 0)
        {
            return Check(false, "selected-invoke-allocation-denial-recovers");
        }
    }
    const usize point = (attempts + 1) / 2;
    LuauProvider provider;
    Outcome output;
    Diagnostic diagnostic;
    if (Load(provider) != Status::Completed ||
        provider.Invoke(Input(ENVELOPE_ASSET), {nullptr, Alive}, output, diagnostic) != Status::Completed)
    {
        return Check(false, "selected-invoke-allocation-denial-recovers");
    }
    const Outcome published = output;
    ludus::s6::FailAllocationsFrom(point);
    const Status denied = provider.Invoke(Input(ALLOCATION_ASSET), {nullptr, Alive}, output, diagnostic);
    ludus::s6::StopAllocationFailure();
    const bool isPreserved = AreOutcomesEqual(output, published);
    // The documented recovery is an explicit fresh load, then a successful invocation.
    const Status reloaded = Load(provider);
    const Status recovered = reloaded == Status::Completed
                                 ? provider.Invoke(Input(ALLOCATION_ASSET), {nullptr, Alive}, output, diagnostic)
                                 : reloaded;
    LUDUS_LOG_INFO(CATEGORY,
                   "S6 INJECTION scenario=invoke-allocation-denial point={}/{} status={} published=unchanged:{} "
                   "recovery={}",
                   point,
                   attempts,
                   GetStatusName(denied),
                   isPreserved ? "yes" : "no",
                   GetStatusName(recovered));
    return Check(denied == Status::AllocationFailure && isPreserved && recovered == Status::Completed &&
                     output.Count == 1 && output.State.Items[0].Data.Scalar == 1 &&
                     provider.Close() == Status::Completed && provider.LiveBytes() == 0,
                 "selected-invoke-allocation-denial-recovers");
}
} // namespace

int main()
{
    logging::LogConfig config;
    config.EnableFile = false;
    config.EnableDebugger = false;
    if (logging::LogSystem::Initialize(config).Status != logging::LogStatus::Ok)
    {
        return 2;
    }
    LUDUS_LOG_INFO(CATEGORY,
                   "S6 TARGET os={} arch={} pointer_bits={}",
                   TargetOsName(kTarget.Os),
                   TargetArchName(kTarget.Arch),
                   kTarget.PointerBits);
    const bool passed = Boundaries() && InterruptAndLifetime() && SteppingBudget() && MetadataAndEntities() &&
                        ServiceBoundary() && AllocationSweep(false) && AllocationSweep(true) && ReplacementSweep() &&
                        ProviderIsolation() && BindingDeclaration() && BindingExecution() && SelectedAllocationDenial();
    logging::LogSystem::Shutdown();
    return passed ? 0 : 1;
}
