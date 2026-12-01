#include "internal/agent_scenario.h"
#include "internal/world.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/sort.hpp>

namespace ludus::world_demo
{
using gameplay::world::ActionWaitTicket;
using gameplay::world::ActionWake;
using gameplay::world::ActionWakeReason;
namespace
{
constexpr uint64 FIRST_DECISION = 1;
constexpr uint64 DECISION_PERIOD = 3;
constexpr uint64 CONTEST_TICK = FIRST_DECISION + DECISION_PERIOD;
constexpr uint64 FIRST_TIMEOUT = 4;
constexpr uint64 SECOND_TIMEOUT = 6;
constexpr uint64 RESERVATION_DURATION = 5;
constexpr uint32 DEFAULT_PRIORITY = 1;
constexpr uint32 HIGHER_PRIORITY = 2;

usize GetSlot(AgentAction action) noexcept
{
    return static_cast<usize>(action) - 1;
}

AgentAction GetActionIdentity(usize slot) noexcept
{
    return static_cast<AgentAction>(slot + 1);
}

uint64 GetEventTick(AgentScenarioCase scenario) noexcept
{
    switch (scenario)
    {
        case AgentScenarioCase::EarlyEvent:
            return FIRST_TIMEOUT - 1;
        case AgentScenarioCase::TiedEvent:
            return FIRST_TIMEOUT;
        case AgentScenarioCase::LateEvent:
            return FIRST_TIMEOUT + 1;
        default:
            return 0;
    }
}
} // namespace

// Thanks to Aamod Sane and Roy Campbell, Object-Oriented State Machines: Subclassing, Composition,
// Delegation, and Genericity (OOPSLA '95, pp. 17–32), https://doi.org/10.1145/217839.217841.
// The action and the slot owner keep their own transitions and meet through a proposal/commit boundary.
void AgentScenario::Reservation::Release(AgentAction action) noexcept
{
    if (Owner == action)
    {
        Owner = AgentAction::None;
        OwnerEntity = {};
        ExpiryTick = 0;
    }
}

AgentAction AgentScenario::Reservation::Advance(const GameWorld& world, uint64 tick) noexcept
{
    if (Owner == AgentAction::None || (tick < ExpiryTick && world.Registry().IsActive(OwnerEntity) == true &&
                                       world.Registry().IsActive(Slot) == true))
    {
        return AgentAction::None;
    }
    const AgentAction released = Owner;
    Release(released);
    return released;
}

bool AgentScenario::Reservation::TryClaim(const GameWorld& world, const Action& action, uint64 tick) noexcept
{
    if (Owner != AgentAction::None || world.Registry().IsActive(Slot) == false ||
        world.Registry().IsActive(action.Target) == false ||
        foundation::TryAdd(tick, RESERVATION_DURATION, ExpiryTick) == false)
    {
        return false;
    }
    Owner = action.Identity;
    OwnerEntity = action.Target;
    return true;
}

Status AgentScenario::Prepare(const GameWorld& world, AgentScenarioCase scenario, bool isReversed) noexcept
{
    if (world.IsBuilt() == false || world.GetTick() != 0)
    {
        return Status::InvalidPhase;
    }
    const EntityId guardA = world.FindAuthored("guard-a");
    const EntityId guardB = world.FindAuthored("guard-b");
    const EntityId exit = world.FindAuthored("exit-a");
    if (world.Registry().IsActive(guardA) == false || world.Registry().IsActive(guardB) == false ||
        world.Registry().IsActive(exit) == false)
    {
        return Status::InvalidEntity;
    }
    const Status status = mWakeIndex.TryInitialize({ .SlotCount = AGENT_COUNT });
    if (status != Status::Success)
    {
        return status;
    }
    mCase = scenario;
    mIsReversed = isReversed;
    mReservation.Slot = exit;
    for (usize position = 0; position < AGENT_COUNT; ++position)
    {
        const usize slot = isReversed == true ? AGENT_COUNT - 1 - position : position;
        const AgentAction identity = GetActionIdentity(slot);
        const bool isGuardA = identity == AgentAction::GuardA;
        const bool hasHigherPriority = isGuardA == false && scenario == AgentScenarioCase::HigherPriority;
        Action& action = mActions[position];
        action.Identity = identity;
        action.Target = isGuardA == true ? guardA : guardB;
        action.Priority = hasHigherPriority == true ? HIGHER_PRIORITY : DEFAULT_PRIORITY;
        mPositions[slot] = position;
        if (isContest() == true || isGuardA == true)
        {
            const bool canReceiveEvent = isContest() == false;
            const Status scheduled =
                schedule(action, canReceiveEvent == true ? FIRST_TIMEOUT : FIRST_DECISION, canReceiveEvent);
            if (scheduled != Status::Success)
            {
                return scheduled;
            }
        }
    }
    mFirstWait = getAction(AgentAction::GuardA).Ticket;
    // Admission order differs deliberately. The trace begins with authored action order.
    for (usize slot = 0; slot < AGENT_COUNT; ++slot)
    {
        const Action& action = getAction(GetActionIdentity(slot));
        if (action.Wait != 0)
        {
            record(AgentTraceKind::WakeRequested, action.Identity, {}, 0, action.Wait);
        }
    }
    return Status::Success;
}

Status AgentScenario::RunTick(GameWorld& inoutWorld) noexcept
{
    if (inoutWorld.GetTick() != mTick || inoutWorld.Registry().GetWorld() != mReservation.Slot.World)
    {
        return Status::InvalidPhase;
    }
    ++mTick;
    const AgentAction released = mReservation.Advance(inoutWorld, mTick);
    if (released != AgentAction::None)
    {
        record(AgentTraceKind::Released, released);
    }
    commitFacts();
    Status status = deliverEvents(GetEventTick(mCase));
    if (status != Status::Success)
    {
        return status;
    }
    foundation::BorrowedView<const ActionWake> wakes;
    status = mWakeIndex.Capture(mTick, wakes);
    if (status != Status::Success)
    {
        return status;
    }
    for (const ActionWake& wake : wakes)
    {
        const Action& action = getAction(GetActionIdentity(wake.Ticket.Slot));
        record(AgentTraceKind::Captured, action.Identity, wake.Reason, 0, action.Wait);
    }
    if (mTick == CONTEST_TICK && mCase == AgentScenarioCase::CancelContest)
    {
        Action& action = getAction(AgentAction::GuardA);
        if (mWakeIndex.Cancel(action.Ticket) == false)
        {
            return Status::InvalidPhase;
        }
        action.State = AgentActionState::Cancelled;
        mReservation.Release(action.Identity);
        record(AgentTraceKind::Cancelled, action.Identity, {}, 0, action.Wait);
    }
    for (const ActionWake& wake : wakes)
    {
        status = dispatch(inoutWorld, wake);
        if (status != Status::Success)
        {
            return status;
        }
    }
    commitProposals(inoutWorld);
    return mHasTraceOverflow == true ? Status::CapacityExceeded : Status::Success;
}

Status AgentScenario::schedule(Action& inoutAction, uint64 deadline, bool canReceiveEvent) noexcept
{
    const Status status =
        mWakeIndex.Schedule(GetSlot(inoutAction.Identity), deadline, canReceiveEvent, inoutAction.Ticket);
    if (status == Status::Success)
    {
        ++inoutAction.Wait;
        inoutAction.State = AgentActionState::Dormant;
        if (mTick != 0)
        {
            record(AgentTraceKind::WakeRequested, inoutAction.Identity, {}, 0, inoutAction.Wait);
        }
    }
    return status;
}

// Thanks to Dieter Schmalstieg, Unified Patterns for Realtime Interactive Simulation in Games and Digital
// Storytelling (pp. 100–106), https://arbook.icg.tugraz.at/schmalstieg/Schmalstieg_368.pdf, for the distinction
// between suspended state and its notification. The mailbox delivers an addressed ticket before due capture.
Status AgentScenario::deliverEvents(uint64 eventTick) noexcept
{
    if (mTick != eventTick)
    {
        return Status::Success;
    }
    const Action& action = getAction(AgentAction::GuardA);
    uint64 message = 0;
    const Status admitted = mEvents.Admit(action.Target, {}, MessageProducer::Gameplay, mTick - 1, mFirstWait, message);
    if (admitted != Status::Success)
    {
        return admitted;
    }
    const Status captured = mEvents.Capture();
    if (captured != Status::Success)
    {
        return captured;
    }
    for (const AddressedMailbox<ActionWaitTicket, AGENT_COUNT>::Message& event : mEvents.GetCaptured())
    {
        const bool isAccepted = event.Target == action.Target && mWakeIndex.Signal(event.Value) == true;
        const AgentTraceKind kind = isAccepted == true ? AgentTraceKind::EventAccepted : AgentTraceKind::EventStale;
        record(kind, action.Identity, ActionWakeReason::Event, 0, 1);
    }
    mEvents.ReleaseCaptured();
    return Status::Success;
}

Status AgentScenario::dispatch(GameWorld& inoutWorld, const ActionWake& wake) noexcept
{
    Action& action = getAction(GetActionIdentity(wake.Ticket.Slot));
    if (mWakeIndex.Consume(wake.Ticket) == false)
    {
        record(AgentTraceKind::StaleWake, action.Identity, wake.Reason, 0, action.Wait);
        return Status::Success;
    }
    if (inoutWorld.Registry().IsActive(action.Target) == false)
    {
        action.State = AgentActionState::Cancelled;
        mReservation.Release(action.Identity);
        record(AgentTraceKind::Cancelled, action.Identity, wake.Reason, 0, action.Wait);
        return Status::Success;
    }
    record(AgentTraceKind::Dispatched,
           action.Identity,
           wake.Reason,
           isContest() == true ? mFact.Revision : 0,
           action.Wait);
    return isContest() == true ? stepContest(action) : stepWait(inoutWorld, action, wake.Reason);
}

Status AgentScenario::stepContest(Action& inoutAction) noexcept
{
    const Proposal proposal{inoutAction.Identity, inoutAction.Priority, mFact.Revision};
    if (mTick == FIRST_DECISION)
    {
        // Carry a speculative proposal across the cadence boundary without letting it claim the slot.
        if (inoutAction.Identity == AgentAction::GuardA)
        {
            mRememberedProposal = proposal;
        }
        return schedule(inoutAction, mTick + DECISION_PERIOD, false);
    }
    if (mProposalCount == mProposals.GetSize())
    {
        return Status::CapacityExceeded;
    }
    mProposals[mProposalCount++] = proposal;
    return Status::Success;
}

Status AgentScenario::stepWait(GameWorld& inoutWorld, Action& inoutAction, ActionWakeReason reason) noexcept
{
    if (mCase == AgentScenarioCase::EarlyEvent && inoutAction.Wait == 1 && reason == ActionWakeReason::Event)
    {
        return schedule(inoutAction, SECOND_TIMEOUT, true);
    }
    uint64 command = 0;
    const Status status = inoutWorld.PostDamage(inoutAction.Target, { .Amount = 1 }, {}, command);
    if (status == Status::Success)
    {
        inoutAction.State = AgentActionState::Succeeded;
        record(AgentTraceKind::Command, inoutAction.Identity, reason, 0, inoutAction.Wait);
    }
    return status;
}

// Thanks to the Square Enix AI Academy and Youichiro Miyake, AI Workshop for Blackboard Architecture
// (SIGGRAPH Asia 2015, Symposium on Education), https://doi.org/10.1145/2818498.2823472. The drill uses a
// single shared committed observation, sampled only after the tick's producer batch is reduced by authored revision.
void AgentScenario::commitFacts() noexcept
{
    if (isContest() == false || mTick != FIRST_DECISION + 1)
    {
        return;
    }
    constexpr Observation CLOSED{ .Revision = 2, .IsAvailable = false };
    constexpr Observation OPEN{ .Revision = CLOSED.Revision + 1, .IsAvailable = true };
    const foundation::StaticArray<Observation, AGENT_COUNT> observations =
        mIsReversed == true ? foundation::StaticArray<Observation, AGENT_COUNT>{{OPEN, CLOSED}}
                            : foundation::StaticArray<Observation, AGENT_COUNT>{{CLOSED, OPEN}};
    for (const Observation& observation : observations)
    {
        if (observation.Revision > mFact.Revision)
        {
            mFact = observation;
        }
    }
}

void AgentScenario::commitProposals(const GameWorld& world) noexcept
{
    if (mTick != CONTEST_TICK || isContest() == false)
    {
        return;
    }
    if (mRememberedProposal.Identity != AgentAction::None)
    {
        commitProposal(world, mRememberedProposal);
    }
    foundation::Sort(mProposals.GetData(), mProposalCount, [](const Proposal& first, const Proposal& second) {
        return first.Priority == second.Priority ? first.Identity < second.Identity : first.Priority > second.Priority;
    });
    for (usize position = 0; position < mProposalCount; ++position)
    {
        commitProposal(world, mProposals[position]);
    }
    mProposalCount = 0;
}

void AgentScenario::commitProposal(const GameWorld& world, const Proposal& proposal) noexcept
{
    Action& action = getAction(proposal.Identity);
    if (proposal.FactRevision != mFact.Revision || action.State != AgentActionState::Dormant ||
        world.Registry().IsActive(action.Target) == false)
    {
        record(AgentTraceKind::StaleProposal, proposal.Identity, {}, proposal.FactRevision);
        return;
    }
    record(AgentTraceKind::Proposal, proposal.Identity, {}, proposal.FactRevision);
    const bool isAccepted = mFact.IsAvailable == true && mControlFact.IsAvailable == true &&
                            mReservation.TryClaim(world, action, mTick) == true;
    action.State = isAccepted == true ? AgentActionState::Succeeded : AgentActionState::Failed;
    record(isAccepted == true ? AgentTraceKind::Reserved : AgentTraceKind::Denied,
           action.Identity,
           {},
           proposal.FactRevision);
}

void AgentScenario::record(AgentTraceKind kind,
                           AgentAction action,
                           ActionWakeReason reason,
                           uint32 revision,
                           uint32 wait) noexcept
{
    if (mTraceCount == mTrace.GetSize())
    {
        mHasTraceOverflow = true;
        return;
    }
    const uint32 controlRevision = revision == 0 ? 0 : mControlFact.Revision;
    mTrace[mTraceCount++] = {mTick, kind, action, reason, revision, controlRevision, wait};
}

bool AgentScenario::isContest() const noexcept
{
    return mCase == AgentScenarioCase::Contest || mCase == AgentScenarioCase::CancelContest ||
           mCase == AgentScenarioCase::HigherPriority;
}

AgentScenario::Action& AgentScenario::getAction(AgentAction action) noexcept
{
    return mActions[mPositions[GetSlot(action)]];
}

const AgentScenario::Action& AgentScenario::getAction(AgentAction action) const noexcept
{
    return mActions[mPositions[GetSlot(action)]];
}

foundation::BorrowedView<const AgentTrace> AgentScenario::GetTrace() const noexcept
{
    return {mTrace.GetData(), mTraceCount};
}

AgentAction AgentScenario::GetOwner() const noexcept
{
    return mReservation.Owner;
}

AgentActionState AgentScenario::GetState(AgentAction action) const noexcept
{
    return getAction(action).State;
}

usize AgentScenario::GetScheduledCount() const noexcept
{
    return mWakeIndex.GetScheduledCount();
}
} // namespace ludus::world_demo
