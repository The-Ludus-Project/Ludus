// Thanks to Helm, Holland and Gangopadhyay, "Contracts: Specifying Behavioral
// Compositions in Object-Oriented Systems", ECOOP 1990, abstract. The two
// providers propose through one contract. The game owns validation, commit
// and the outcome that observers consume from a completed tick.
// https://d3ccyth396mz21.cloudfront.net/publications/contracts-specifying-behavioral-compositions-in-object-oriented-systems--1
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/world/entity_registry.h>
#include <ludus/runtime/behavior/behavior.h>

#include "contract.h"
#include "internal/addressed_mailbox.h"
#include "package.h"

namespace
{
using namespace ludus::foundation;
using ludus::gameplay::world::EntityId;
using ludus::gameplay::world::EntityRegistry;
using ludus::world_demo::CancellationScopes;
using ludus::world_demo::CancellationToken;
using ludus::world_demo::MessageProducer;
using WorldStatus = ludus::gameplay::world::Status;
namespace behavior = ludus::runtime::behavior;
namespace contract = ludus::unlock_fixture;

enum class ActorId : uint8
{
    A = 1,
    B = 2,
};

enum class Provider : uint8
{
    Native,
    Luau,
};

enum class Application : uint8
{
    Applied,
    MissingKey,
    DoorChanged,
    Duplicate,
    Cancelled,
    RetiredExecution,
    StaleTarget,
};

constexpr usize ACTOR_COUNT = 2;
constexpr uint32 ENTITY_CAPACITY = ACTOR_COUNT + 1;
constexpr usize COMMAND_CAPACITY = ACTOR_COUNT;
constexpr uint32 DEFAULT_WAIT_COST = 3;
constexpr uint64 SESSION = 1;
constexpr uint64 FIRST_EXECUTION = 1;
constexpr uint64 ASSET = 1;
constexpr uint64 REVISION = 1;
constexpr uint32 REQUEST_TOKEN = 1; // The fixture contract offers one operation per actor per tick.
constexpr behavior::Operation UNLOCK_OPERATION = contract::Operations[0];

struct Inventory
{
    uint32 KeysA = 0;
    uint32 KeysB = 0;
    [[nodiscard]] constexpr bool operator==(const Inventory&) const noexcept = default;
};

struct EncounterState
{
    Inventory Keys{};
    uint32 DoorRevision = 1;
    bool IsDoorOpen = false;
    [[nodiscard]] constexpr bool operator==(const EncounterState&) const noexcept = default;
};

struct UnlockRequest
{
    ActorId Actor = ActorId::A;
    uint64 Execution = 0;
    uint64 RequestedTick = 0;
    uint32 Token = 0;
    uint32 DoorRevision = 0;
    EntityId Door{};
    CancellationToken Scope{};
};

struct CommandOutcome
{
    ActorId Actor;
    Application Result;
    uint64 Execution;
    uint64 RequestedTick;
    uint32 Token;
    uint64 AppliedTick;
    [[nodiscard]] constexpr bool operator==(const CommandOutcome&) const noexcept = default;
};

struct Decision
{
    ActorId Actor;
    bool HasChosenUnlock;
    bool HasSeenOpenDoor;
    bool HasSeenAppliedUnlock;
    [[nodiscard]] constexpr bool operator==(const Decision&) const noexcept = default;
};

struct TickInput
{
    bool ShouldRunA = true;
    bool ShouldRunB = true;
    bool ShouldForceB = false;
    bool ShouldFault = false;
    uint32 WaitCost = DEFAULT_WAIT_COST;
};

// Thanks to Kapadia, Singh, Reinman and Faloutsos, "A Behavior Authoring
// Framework for Multi-Actor Simulations", IEEE CG&A 31(6), section 2. The
// key and lock state filter the candidates before costs rank their choices.
// https://people.cs.rutgers.edu/~mk1353/pdfs/2011-cga-behavior.pdf
behavior::Status ProposeNative(behavior::Transaction& inoutTransaction, void*) noexcept
{
    contract::Event event;
    contract::Config configuration;
    if (contract::TryReadEvent(inoutTransaction.Input().Event, event) == false ||
        contract::TryReadConfig(inoutTransaction.Input().Config, configuration) == false)
    {
        return behavior::Status::InvalidInput;
    }

    const bool canUnlock = event.HasKey == true && event.IsDoorOpen == false;
    const bool shouldUnlock =
        event.ForceProposal == true || (canUnlock == true && configuration.UnlockCost < configuration.WaitCost);
    inoutTransaction.State() = contract::MakeState(
    {
        .ChoseUnlock = shouldUnlock,
        .SawOpenDoor = event.IsDoorOpen,
        .SawAppliedUnlock = event.WasUnlockApplied,
    });
    if (shouldUnlock == true)
    {
        const behavior::CommandResult staged =
            contract::RequestUnlockWithKey(inoutTransaction, event.Door, event.DoorRevision);
        if (staged.Status != behavior::CommandStatus::Accepted)
        {
            return behavior::Status::InvalidInput;
        }
        return event.InjectFault == true ? behavior::Status::ScriptFault : behavior::Status::Completed;
    }
    return behavior::Status::Completed;
}

class Encounter final
{
public:
    void Initialize(Provider provider, Inventory keys, bool shouldReverseInsertion) noexcept
    {
        mProvider = provider;
        LUDUS_REQUIRE(mRegistry.TryInitialize(ENTITY_CAPACITY) == WorldStatus::Success);
        LUDUS_REQUIRE(mRegistry.TryCreate(mDoor) == WorldStatus::Success);
        const Actor first{ .Id = ActorId::A, .UnlockCost = 2 };
        const Actor second{ .Id = ActorId::B, .UnlockCost = 1 };
        mActors = shouldReverseInsertion == true ? Actors{{second, first}} : Actors{{first, second}};
        for (Actor& actor : mActors)
        {
            LUDUS_REQUIRE(mRegistry.TryCreate(actor.Entity) == WorldStatus::Success);
        }
        // Equal-priority participants dispatch in stable authored identity order, as in the native agent replay.
        Sort(mActors.GetData(), mActors.GetSize(), [](const Actor& left, const Actor& right) {
            return left.Id < right.Id;
        });
        reset(keys);
    }

    void Replace(Inventory keys) noexcept
    {
        for (Actor& actor : mActors)
        {
            LUDUS_REQUIRE(mScopes.Close(actor.Scope) == WorldStatus::Success);
        }
        LUDUS_REQUIRE(mScripts.Close() == behavior::Status::Completed);
        LUDUS_REQUIRE(mScripts.LiveBytes() == 0);
        mMailbox.Clear();
        ++mExecution;
        reset(keys);
    }

    // Gameplay uses one completed snapshot for both actors. The staged
    // decisions and requests leave this method together after every invocation succeeds.
    [[nodiscard]] behavior::Status StageTick(TickInput input) noexcept
    {
        LUDUS_REQUIRE(mTickState != TickState::Captured);
        if (mTickState == TickState::Faulted)
        {
            return behavior::Status::NotReady;
        }
        Plan candidate;
        for (const Actor& actor : mActors)
        {
            const bool shouldRun = actor.Id == ActorId::A ? input.ShouldRunA : input.ShouldRunB;
            if (shouldRun == false)
            {
                continue;
            }
            const behavior::Status result = propose(actor, input, candidate);
            if (result != behavior::Status::Completed)
            {
                mTickState = TickState::Faulted;
                return result;
            }
        }

        for (usize index = 0; index < candidate.RequestCount; ++index)
        {
            Enqueue(candidate.Requests[index]);
        }
        mStaged = candidate;
        LUDUS_REQUIRE(mMailbox.Capture() == WorldStatus::Success);
        mTickState = TickState::Captured;
        return behavior::Status::Completed;
    }

    // The owner thread also admits copied results from outside the current
    // invocation. Scope and execution are rechecked during delivery.
    void Enqueue(const UnlockRequest& request) noexcept
    {
        uint64 mailboxToken = 0;
        LUDUS_REQUIRE(mTickState == TickState::Idle);
        LUDUS_REQUIRE(
            mMailbox.Admit(request.Door, request.Scope, MessageProducer::Gameplay, mTick, request, mailboxToken) ==
            WorldStatus::Success);
    }

    // EndTick publishes the game state and ordered application outcomes.
    // Later behavior invocations can observe these through their copied phase inputs.
    void CommitTick() noexcept
    {
        LUDUS_REQUIRE(mTickState == TickState::Captured);
        const uint64 applicationTick = mTick + 1;
        EncounterState candidate = mState;
        mOutcomeCount = 0;
        for (const Mailbox::Message& message : mMailbox.GetCaptured())
        {
            const UnlockRequest& request = message.Value;
            mOutcomes[mOutcomeCount++] = {
                request.Actor,
                apply(candidate, message),
                request.Execution,
                request.RequestedTick,
                request.Token,
                applicationTick,
            };
        }
        for (usize index = 0; index < mStaged.DecisionCount; ++index)
        {
            const Decision& decision = mStaged.Decisions[index];
            getActor(decision.Actor).State =
            {
                .ChoseUnlock = decision.HasChosenUnlock,
                .SawOpenDoor = decision.HasSeenOpenDoor,
                .SawAppliedUnlock = decision.HasSeenAppliedUnlock,
            };
        }
        mState = candidate;
        mDecisions = mStaged.Decisions;
        mDecisionCount = mStaged.DecisionCount;
        mStaged = {};
        mTick = applicationTick;
        mMailbox.ReleaseCaptured();
        mTickState = TickState::Idle;
    }

    void Cancel(ActorId actor) noexcept
    {
        LUDUS_REQUIRE(mScopes.Cancel(getActor(actor).Scope) == true);
    }

    [[nodiscard]] LUDUS_INLINE uint64 GetTick() const noexcept
    {
        return mTick;
    }
    [[nodiscard]] LUDUS_INLINE EncounterState GetState() const noexcept
    {
        return mState;
    }
    [[nodiscard]] LUDUS_INLINE usize GetOccupancy() const noexcept
    {
        return mMailbox.GetOccupancy();
    }
    [[nodiscard]] LUDUS_INLINE usize GetProviderBytes() const noexcept
    {
        return mScripts.LiveBytes();
    }
    [[nodiscard]] LUDUS_INLINE const behavior::Diagnostic& GetDiagnostic() const noexcept
    {
        return mDiagnostic;
    }
    [[nodiscard]] BorrowedView<const Decision> GetDecisions() const noexcept
    {
        return {mDecisions.GetData(), mDecisionCount};
    }
    [[nodiscard]] BorrowedView<const CommandOutcome> GetOutcomes() const noexcept
    {
        return {mOutcomes.GetData(), mOutcomeCount};
    }
    [[nodiscard]] UnlockRequest GetCapturedRequest() const noexcept
    {
        LUDUS_REQUIRE(mMailbox.GetCaptured().GetSize() == 1);
        return mMailbox.GetCaptured()[0].Value;
    }

private:
    enum class TickState : uint8
    {
        Idle,
        Captured,
        Faulted,
    };

    struct Actor
    {
        ActorId Id;
        uint32 UnlockCost;
        EntityId Entity{};
        CancellationToken Scope{};
        contract::State State{};
        uint64 TerminalRequestTick = 0;
    };
    struct Plan
    {
        StaticArray<Decision, ACTOR_COUNT> Decisions{};
        StaticArray<UnlockRequest, ACTOR_COUNT> Requests{};
        usize DecisionCount = 0;
        usize RequestCount = 0;
    };

    using Actors = StaticArray<Actor, ACTOR_COUNT>;
    using Mailbox = ludus::world_demo::AddressedMailbox<UnlockRequest, COMMAND_CAPACITY>;

    void reset(Inventory keys) noexcept
    {
        for (Actor& actor : mActors)
        {
            LUDUS_REQUIRE(mScopes.Open(actor.Entity, actor.Scope) == WorldStatus::Success);
            actor.TerminalRequestTick = 0;
            actor.State = {};
        }
        mState = { .Keys = keys };
        mTick = 0;
        mOutcomeCount = 0;
        mTickState = TickState::Idle;
        mStaged = {};
        mDecisionCount = 0;
        mDiagnostic = {};
        if (mProvider == Provider::Luau)
        {
            LUDUS_REQUIRE(mScripts.Load(contract::SCHEMA, contract::PACKAGE) == behavior::Status::Completed);
        }
    }

    [[nodiscard]] Actor& getActor(ActorId actor) noexcept
    {
        return mActors[actor == ActorId::A ? 0 : 1];
    }

    [[nodiscard]] behavior::Status propose(const Actor& actor, TickInput tickInput, Plan& inoutPlan) noexcept
    {
        const uint32 keys = actor.Id == ActorId::A ? mState.Keys.KeysA : mState.Keys.KeysB;
        bool wasUnlockApplied = false;
        for (const CommandOutcome& outcome : GetOutcomes())
        {
            wasUnlockApplied = wasUnlockApplied == true || outcome.Result == Application::Applied;
        }
        const behavior::Invocation input
        {
            .Asset = ASSET,
            .Revision = REVISION,
            .Instance = static_cast<uint64>(actor.Id),
            .World = mRegistry.GetWorld(),
            .Session = SESSION,
            .Execution = mExecution,
            .Tick = mTick + 1,
            .Phase = UNLOCK_OPERATION.Phase,
            .Capabilities = UNLOCK_OPERATION.Capability,
            .Config = contract::MakeConfig({ .UnlockCost = actor.UnlockCost, .WaitCost = tickInput.WaitCost }),
            .State = contract::MakeState(actor.State),
            .Event = contract::MakeEvent(
            {
                .Door = {mDoor.World, SESSION, mExecution, mDoor.Slot, mDoor.Generation},
                .DoorRevision = mState.DoorRevision,
                .IsDoorOpen = mState.IsDoorOpen,
                .HasKey = keys != 0,
                .ForceProposal = actor.Id == ActorId::B && tickInput.ShouldForceB == true,
                .InjectFault = tickInput.ShouldFault,
                .WasUnlockApplied = wasUnlockApplied,
            }),
        };
        const behavior::Services services
        {
            .User = this,
            .IsAlive =
                [](void* user, behavior::EntityRef reference) noexcept {
                    const Encounter& encounter = *static_cast<const Encounter*>(user);
                    return reference.Session == SESSION && reference.Execution == encounter.mExecution &&
                           encounter.mRegistry.IsActive({reference.World, reference.Slot, reference.Generation});
                },
        };
        behavior::Outcome outcome;
        const behavior::Status status =
            mProvider == Provider::Luau
                ? mScripts.Invoke(input, services, outcome, mDiagnostic)
                : behavior::ExecuteNative(contract::SCHEMA, input, services, ProposeNative, nullptr, outcome);
        if (status != behavior::Status::Completed)
        {
            return status;
        }

        contract::State state;
        LUDUS_REQUIRE(contract::TryReadState(outcome.State, state) == true);
        LUDUS_REQUIRE(outcome.Count == (state.ChoseUnlock == true ? 1U : 0U));
        inoutPlan.Decisions[inoutPlan.DecisionCount++] = {actor.Id,
                                                          state.ChoseUnlock,
                                                          state.SawOpenDoor,
                                                          state.SawAppliedUnlock};
        if (outcome.Count == 1)
        {
            const behavior::Command& command = outcome.Commands[0];
            LUDUS_REQUIRE(command.Operation == UNLOCK_OPERATION.Id && command.Count == 2 &&
                          command.Token == REQUEST_TOKEN);
            const behavior::EntityRef door = command.Arguments[0].Entity;
            inoutPlan.Requests[inoutPlan.RequestCount++] =
            {
                .Actor = actor.Id,
                .Execution = input.Execution,
                .RequestedTick = input.Tick,
                .Token = command.Token,
                .DoorRevision = command.Arguments[1].Scalar,
                .Door = {door.World, door.Slot, door.Generation},
                .Scope = actor.Scope,
            };
        }
        return behavior::Status::Completed;
    }

    [[nodiscard]] Application apply(EncounterState& inoutState, const Mailbox::Message& message) noexcept
    {
        const UnlockRequest& request = message.Value;
        if (request.Execution != mExecution)
        {
            return Application::RetiredExecution;
        }
        Actor& actor = getActor(request.Actor);
        // One token per actor and tick, executed in tick order. The high-water
        // mark remembers terminal requests for this execution, including rejections.
        if (request.RequestedTick <= actor.TerminalRequestTick)
        {
            return Application::Duplicate;
        }
        actor.TerminalRequestTick = request.RequestedTick;
        if (mScopes.IsCancelled(message.Scope) == true)
        {
            return Application::Cancelled;
        }
        if (mRegistry.IsActive(actor.Entity) == false || message.Target != mDoor ||
            mRegistry.IsActive(message.Target) == false)
        {
            return Application::StaleTarget;
        }
        if (inoutState.IsDoorOpen == true || request.DoorRevision != inoutState.DoorRevision)
        {
            return Application::DoorChanged;
        }
        uint32& keys = request.Actor == ActorId::A ? inoutState.Keys.KeysA : inoutState.Keys.KeysB;
        if (keys == 0)
        {
            return Application::MissingKey;
        }
        --keys;
        inoutState.IsDoorOpen = true;
        ++inoutState.DoorRevision;
        return Application::Applied;
    }

    Provider mProvider = Provider::Native;
    EntityRegistry mRegistry;
    EntityId mDoor{};
    Actors mActors{};
    CancellationScopes<ACTOR_COUNT> mScopes;
    Mailbox mMailbox;
    behavior::LuauProvider mScripts;
    behavior::Diagnostic mDiagnostic{};
    EncounterState mState{};
    Plan mStaged{};
    StaticArray<Decision, ACTOR_COUNT> mDecisions{};
    usize mDecisionCount = 0;
    StaticArray<CommandOutcome, COMMAND_CAPACITY> mOutcomes{};
    usize mOutcomeCount = 0;
    uint64 mTick = 0;
    uint64 mExecution = FIRST_EXECUTION;
    TickState mTickState = TickState::Idle;
};

constexpr uint64 REPLACEMENT_EXECUTION = 2;
constexpr uint64 FIRST_TICK = 1;
constexpr uint64 SECOND_TICK = 2;
constexpr uint64 THIRD_TICK = 3;
constexpr TickInput ONLY_A{ .ShouldRunB = false };
constexpr TickInput ONLY_B{ .ShouldRunA = false };
constexpr TickInput NO_ACTORS{ .ShouldRunA = false, .ShouldRunB = false };

void ExpectState(const Encounter& encounter, uint64 tick, Inventory keys, bool isDoorOpen) noexcept
{
    const EncounterState expected
    {
        .Keys = keys,
        .DoorRevision = isDoorOpen == true ? 2U : 1U,
        .IsDoorOpen = isDoorOpen,
    };
    LUDUS_REQUIRE(encounter.GetTick() == tick && encounter.GetState() == expected);
}

void ExpectDecision(const Encounter& encounter, usize index, Decision expected) noexcept
{
    const BorrowedView<const Decision> decisions = encounter.GetDecisions();
    LUDUS_REQUIRE(index < decisions.GetSize() && decisions[index] == expected);
}

void ExpectOutcome(const Encounter& encounter, usize index, const CommandOutcome& expected) noexcept
{
    const BorrowedView<const CommandOutcome> outcomes = encounter.GetOutcomes();
    LUDUS_REQUIRE(index < outcomes.GetSize() && outcomes[index] == expected);
}

// These traces are fixed against the authored IDs, independent of the registry slots.
void VerifyKeyOwnership(Provider provider, bool shouldReverseInsertion) noexcept
{
    Encounter first;
    first.Initialize(provider, {2, 0}, shouldReverseInsertion);
    LUDUS_REQUIRE(first.StageTick({}) == behavior::Status::Completed);
    const UnlockRequest completedRequest = first.GetCapturedRequest();
    ExpectState(first, 0, {2, 0}, false);
    LUDUS_REQUIRE(first.GetOutcomes().GetSize() == 0 && first.GetDecisions().GetSize() == 0);

    first.CommitTick();
    ExpectState(first, FIRST_TICK, {1, 0}, true);
    LUDUS_REQUIRE(first.GetDecisions().GetSize() == 2 && first.GetOutcomes().GetSize() == 1);
    ExpectDecision(first, 0, {ActorId::A, true, false, false});
    ExpectDecision(first, 1, {ActorId::B, false, false, false});
    ExpectOutcome(first, 0, {ActorId::A, Application::Applied, FIRST_EXECUTION, FIRST_TICK, REQUEST_TOKEN, FIRST_TICK});

    // Cancellation after application cannot reverse it. An exact redelivery is a duplicate.
    first.Cancel(ActorId::A);
    first.Enqueue(completedRequest);
    LUDUS_REQUIRE(first.StageTick({}) == behavior::Status::Completed);
    first.CommitTick();
    ExpectState(first, SECOND_TICK, {1, 0}, true);
    LUDUS_REQUIRE(first.GetDecisions().GetSize() == 2 && first.GetOutcomes().GetSize() == 1);
    ExpectDecision(first, 0, {ActorId::A, false, true, true});
    ExpectDecision(first, 1, {ActorId::B, false, true, true});
    ExpectOutcome(first,
                  0,
                  {ActorId::A, Application::Duplicate, FIRST_EXECUTION, FIRST_TICK, REQUEST_TOKEN, SECOND_TICK});

    Encounter swapped;
    swapped.Initialize(provider, {0, 2}, shouldReverseInsertion);
    LUDUS_REQUIRE(swapped.StageTick({}) == behavior::Status::Completed);
    swapped.CommitTick();
    ExpectState(swapped, FIRST_TICK, {0, 1}, true);
    LUDUS_REQUIRE(swapped.GetDecisions().GetSize() == 2 && swapped.GetOutcomes().GetSize() == 1);
    ExpectDecision(swapped, 0, {ActorId::A, false, false, false});
    ExpectDecision(swapped, 1, {ActorId::B, true, false, false});
    ExpectOutcome(swapped,
                  0,
                  {ActorId::B, Application::Applied, FIRST_EXECUTION, FIRST_TICK, REQUEST_TOKEN, FIRST_TICK});
    LUDUS_REQUIRE(swapped.StageTick({}) == behavior::Status::Completed);
    swapped.CommitTick();
    ExpectState(swapped, SECOND_TICK, {0, 1}, true);
    LUDUS_REQUIRE(swapped.GetDecisions().GetSize() == 2 && swapped.GetOutcomes().GetSize() == 0);
    ExpectDecision(swapped, 0, {ActorId::A, false, true, true});
    ExpectDecision(swapped, 1, {ActorId::B, false, true, true});
}

void VerifyForcedProposal(Provider provider, bool shouldReverseInsertion) noexcept
{
    Encounter encounter;
    encounter.Initialize(provider, {1, 0}, shouldReverseInsertion);
    LUDUS_REQUIRE(encounter.StageTick({ .ShouldRunA = false, .ShouldForceB = true }) == behavior::Status::Completed);
    encounter.CommitTick();
    ExpectState(encounter, FIRST_TICK, {1, 0}, false);
    LUDUS_REQUIRE(encounter.GetDecisions().GetSize() == 1 && encounter.GetOutcomes().GetSize() == 1);
    ExpectDecision(encounter, 0, {ActorId::B, true, false, false});
    ExpectOutcome(encounter,
                  0,
                  {ActorId::B, Application::MissingKey, FIRST_EXECUTION, FIRST_TICK, REQUEST_TOKEN, FIRST_TICK});

    LUDUS_REQUIRE(encounter.StageTick({}) == behavior::Status::Completed);
    encounter.CommitTick();
    ExpectState(encounter, SECOND_TICK, {0, 0}, true);
    LUDUS_REQUIRE(encounter.GetDecisions().GetSize() == 2 && encounter.GetOutcomes().GetSize() == 1);
    ExpectDecision(encounter, 0, {ActorId::A, true, false, false});
    ExpectDecision(encounter, 1, {ActorId::B, false, false, false});
    ExpectOutcome(encounter,
                  0,
                  {ActorId::A, Application::Applied, FIRST_EXECUTION, SECOND_TICK, REQUEST_TOKEN, SECOND_TICK});

    LUDUS_REQUIRE(encounter.StageTick(ONLY_B) == behavior::Status::Completed);
    encounter.CommitTick();
    ExpectState(encounter, THIRD_TICK, {0, 0}, true);
    LUDUS_REQUIRE(encounter.GetDecisions().GetSize() == 1 && encounter.GetOutcomes().GetSize() == 0);
    ExpectDecision(encounter, 0, {ActorId::B, false, true, true});
}

void VerifyContestedDoor(Provider provider, bool shouldReverseInsertion) noexcept
{
    Encounter encounter;
    encounter.Initialize(provider, {1, 1}, shouldReverseInsertion);
    LUDUS_REQUIRE(encounter.StageTick({}) == behavior::Status::Completed);
    encounter.CommitTick();
    ExpectState(encounter, FIRST_TICK, {0, 1}, true);
    LUDUS_REQUIRE(encounter.GetDecisions().GetSize() == 2 && encounter.GetOutcomes().GetSize() == 2);
    ExpectDecision(encounter, 0, {ActorId::A, true, false, false});
    ExpectDecision(encounter, 1, {ActorId::B, true, false, false});
    ExpectOutcome(encounter,
                  0,
                  {ActorId::A, Application::Applied, FIRST_EXECUTION, FIRST_TICK, REQUEST_TOKEN, FIRST_TICK});
    ExpectOutcome(encounter,
                  1,
                  {ActorId::B, Application::DoorChanged, FIRST_EXECUTION, FIRST_TICK, REQUEST_TOKEN, FIRST_TICK});
}

// Thanks to Youichiro Miyake, The History of Game AI: From Rule-Based to Deep Learning,
// GDC 2025 Game AI Summit, slides 8, 23 and 50. Vary a shared cost across ticks to
// separate encounter timing from each actor's choice under the same conditions.
// https://gdcvault.com/play/1035586/Game-AI-Summit-The-History
void VerifyChangingWaitCost(Provider provider, bool shouldReverseInsertion) noexcept
{
    Encounter encounter;
    encounter.Initialize(provider, {1, 1}, shouldReverseInsertion);

    // Waiting is cheaper for A and ties for B. Both still have keys.
    LUDUS_REQUIRE(encounter.StageTick({ .WaitCost = 1 }) == behavior::Status::Completed);
    encounter.CommitTick();
    ExpectState(encounter, FIRST_TICK, {1, 1}, false);
    LUDUS_REQUIRE(encounter.GetDecisions().GetSize() == ACTOR_COUNT && encounter.GetOutcomes().GetSize() == 0);
    ExpectDecision(encounter, 0, {ActorId::A, false, false, false});
    ExpectDecision(encounter, 1, {ActorId::B, false, false, false});

    // A now ties. Only B prefers unlocking, despite being dispatched second.
    LUDUS_REQUIRE(encounter.StageTick({ .WaitCost = 2 }) == behavior::Status::Completed);
    encounter.CommitTick();
    ExpectState(encounter, SECOND_TICK, {1, 0}, true);
    LUDUS_REQUIRE(encounter.GetDecisions().GetSize() == ACTOR_COUNT && encounter.GetOutcomes().GetSize() == 1);
    ExpectDecision(encounter, 0, {ActorId::A, false, false, false});
    ExpectDecision(encounter, 1, {ActorId::B, true, false, false});
    ExpectOutcome(encounter,
                  0,
                  {ActorId::B, Application::Applied, FIRST_EXECUTION, SECOND_TICK, REQUEST_TOKEN, SECOND_TICK});

    // At the default cost A would prefer unlocking, but the door is already open.
    LUDUS_REQUIRE(encounter.StageTick({}) == behavior::Status::Completed);
    encounter.CommitTick();
    ExpectState(encounter, THIRD_TICK, {1, 0}, true);
    LUDUS_REQUIRE(encounter.GetDecisions().GetSize() == ACTOR_COUNT && encounter.GetOutcomes().GetSize() == 0);
    ExpectDecision(encounter, 0, {ActorId::A, false, true, true});
    ExpectDecision(encounter, 1, {ActorId::B, false, true, true});
}

void VerifyFault(Provider provider) noexcept
{
    Encounter encounter;
    encounter.Initialize(provider, {1, 0}, false);
    LUDUS_REQUIRE(encounter.StageTick(ONLY_B) == behavior::Status::Completed);
    encounter.CommitTick();

    LUDUS_REQUIRE(encounter.StageTick({ .ShouldRunB = false, .ShouldFault = true }) == behavior::Status::ScriptFault);
    ExpectState(encounter, FIRST_TICK, {1, 0}, false);
    LUDUS_REQUIRE(encounter.GetOccupancy() == 0 && encounter.GetOutcomes().GetSize() == 0 &&
                  encounter.GetDecisions().GetSize() == 1);
    ExpectDecision(encounter, 0, {ActorId::B, false, false, false});
    if (provider == Provider::Luau)
    {
        const behavior::Diagnostic& diagnostic = encounter.GetDiagnostic();
        LUDUS_REQUIRE(diagnostic.Code == behavior::Status::ScriptFault && diagnostic.Operation == UNLOCK_OPERATION.Id &&
                      diagnostic.NativeStatus == static_cast<uint32>(behavior::CommandStatus::Accepted));
        LUDUS_REQUIRE(encounter.GetProviderBytes() == 0);
    }
    LUDUS_REQUIRE(encounter.StageTick(ONLY_A) == behavior::Status::NotReady);

    encounter.Replace({1, 0});
    LUDUS_REQUIRE(encounter.StageTick(ONLY_A) == behavior::Status::Completed);
    encounter.CommitTick();
    ExpectState(encounter, FIRST_TICK, {0, 0}, true);
    LUDUS_REQUIRE(encounter.GetOutcomes().GetSize() == 1);
    ExpectOutcome(encounter,
                  0,
                  {ActorId::A, Application::Applied, REPLACEMENT_EXECUTION, FIRST_TICK, REQUEST_TOKEN, FIRST_TICK});
}

void VerifyCancellation(Provider provider) noexcept
{
    Encounter encounter;
    encounter.Initialize(provider, {1, 0}, false);
    LUDUS_REQUIRE(encounter.StageTick(ONLY_A) == behavior::Status::Completed);
    LUDUS_REQUIRE(encounter.GetCapturedRequest().Actor == ActorId::A);
    encounter.Cancel(ActorId::A);
    encounter.CommitTick();
    ExpectState(encounter, FIRST_TICK, {1, 0}, false);
    LUDUS_REQUIRE(encounter.GetOutcomes().GetSize() == 1);
    ExpectOutcome(encounter,
                  0,
                  {ActorId::A, Application::Cancelled, FIRST_EXECUTION, FIRST_TICK, REQUEST_TOKEN, FIRST_TICK});
}

void VerifyRetirement(Provider provider) noexcept
{
    Encounter encounter;
    encounter.Initialize(provider, {1, 0}, false);
    LUDUS_REQUIRE(encounter.StageTick(ONLY_A) == behavior::Status::Completed);
    const UnlockRequest retired = encounter.GetCapturedRequest();
    encounter.Replace({1, 0});
    LUDUS_REQUIRE(encounter.GetOccupancy() == 0);

    encounter.Enqueue(retired);
    LUDUS_REQUIRE(encounter.StageTick(NO_ACTORS) == behavior::Status::Completed);
    encounter.CommitTick();
    ExpectState(encounter, FIRST_TICK, {1, 0}, false);
    LUDUS_REQUIRE(encounter.GetOutcomes().GetSize() == 1);
    ExpectOutcome(encounter,
                  0,
                  {ActorId::A, Application::RetiredExecution, FIRST_EXECUTION, FIRST_TICK, REQUEST_TOKEN, FIRST_TICK});

    LUDUS_REQUIRE(encounter.StageTick(ONLY_A) == behavior::Status::Completed);
    const UnlockRequest replacement = encounter.GetCapturedRequest();
    LUDUS_REQUIRE(replacement.Door == retired.Door && replacement.Token == retired.Token &&
                  replacement.Scope.Slot == retired.Scope.Slot && replacement.Scope != retired.Scope);
    encounter.CommitTick();
    ExpectState(encounter, SECOND_TICK, {0, 0}, true);
    LUDUS_REQUIRE(encounter.GetOutcomes().GetSize() == 1);
    ExpectOutcome(encounter,
                  0,
                  {ActorId::A, Application::Applied, REPLACEMENT_EXECUTION, SECOND_TICK, REQUEST_TOKEN, SECOND_TICK});
}

} // namespace

int main()
{
    constexpr usize PROVIDER_COUNT = 2;
    constexpr usize INSERTION_ORDER_COUNT = 2;
    constexpr StaticArray<Provider, PROVIDER_COUNT> PROVIDERS{{Provider::Native, Provider::Luau}};
    constexpr StaticArray<bool, INSERTION_ORDER_COUNT> SHOULD_REVERSE_INSERTION{{false, true}};
    for (const Provider provider : PROVIDERS)
    {
        for (const bool shouldReverseInsertion : SHOULD_REVERSE_INSERTION)
        {
            VerifyKeyOwnership(provider, shouldReverseInsertion);
            VerifyForcedProposal(provider, shouldReverseInsertion);
            VerifyContestedDoor(provider, shouldReverseInsertion);
            VerifyChangingWaitCost(provider, shouldReverseInsertion);
        }
        VerifyFault(provider);
        VerifyCancellation(provider);
        VerifyRetirement(provider);
    }
    return 0;
}
