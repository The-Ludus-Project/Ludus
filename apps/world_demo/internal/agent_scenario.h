#pragma once

#include "addressed_mailbox.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/world/action_wake_index.h>
#include <ludus/gameplay/world/entity_id.h>

namespace ludus::world_demo
{
class GameWorld;

enum class AgentScenarioCase : uint8
{
    Contest,
    CancelContest,
    HigherPriority,
    EarlyEvent,
    TiedEvent,
    LateEvent,
    TimeoutOnly,
};

enum class AgentAction : uint8
{
    None,
    GuardA,
    GuardB,
};

enum class AgentActionState : uint8
{
    Dormant,
    Succeeded,
    Failed,
    Cancelled,
};

enum class AgentTraceKind : uint8
{
    WakeRequested,
    EventAccepted,
    EventStale,
    Captured,
    Cancelled,
    StaleWake,
    Dispatched,
    Proposal,
    StaleProposal,
    Reserved,
    Denied,
    Command,
    Released,
};

struct AgentTrace final
{
    uint64 Tick = 0;
    AgentTraceKind Kind{};
    AgentAction Action{};
    gameplay::world::ActionWakeReason Reason{};
    uint32 FactRevision = 0;
    uint32 ControlRevision = 0;
    uint32 Wait = 0;
};

/// A game-owned drill in the native reference World. The fixed-tick driver supplies the same phase boundary
/// for direct replay and presentation-driven replay. One World and action lifetime per instance.
class AgentScenario final
{
public:
    [[nodiscard]] Status Prepare(const GameWorld& world, AgentScenarioCase scenario, bool isReversed) noexcept;
    [[nodiscard]] Status RunTick(GameWorld& inoutWorld) noexcept;
    [[nodiscard]] foundation::BorrowedView<const AgentTrace> GetTrace() const noexcept;
    [[nodiscard]] AgentAction GetOwner() const noexcept;
    [[nodiscard]] AgentActionState GetState(AgentAction action) const noexcept;
    [[nodiscard]] usize GetScheduledCount() const noexcept;

private:
    static constexpr usize AGENT_COUNT = 2;
    static constexpr usize TRACE_CAPACITY = 32;

    struct Action final
    {
        AgentAction Identity{};
        EntityId Target{};
        AgentActionState State = AgentActionState::Dormant;
        gameplay::world::ActionWaitTicket Ticket{};
        uint32 Wait = 0;
        uint32 Priority = 0;
    };
    struct Observation final
    {
        uint32 Revision = 0;
        bool IsAvailable = false;
    };
    struct Proposal final
    {
        AgentAction Identity{};
        uint32 Priority = 0;
        uint32 FactRevision = 0;
    };
    struct Reservation final
    {
        EntityId Slot{};
        AgentAction Owner{};
        EntityId OwnerEntity{};
        uint64 ExpiryTick = 0;
        void Release(AgentAction action) noexcept;
        [[nodiscard]] AgentAction Advance(const GameWorld& world, uint64 tick) noexcept;
        [[nodiscard]] bool TryClaim(const GameWorld& world, const Action& action, uint64 tick) noexcept;
    };

    [[nodiscard]] Status schedule(Action& inoutAction, uint64 deadline, bool canReceiveEvent) noexcept;
    [[nodiscard]] Status deliverEvents(uint64 eventTick) noexcept;
    [[nodiscard]] Status dispatch(GameWorld& inoutWorld, const gameplay::world::ActionWake& wake) noexcept;
    [[nodiscard]] Status stepContest(Action& inoutAction) noexcept;
    [[nodiscard]] Status
    stepWait(GameWorld& inoutWorld, Action& inoutAction, gameplay::world::ActionWakeReason reason) noexcept;
    void commitFacts() noexcept;
    void commitProposals(const GameWorld& world) noexcept;
    void commitProposal(const GameWorld& world, const Proposal& proposal) noexcept;
    void record(AgentTraceKind kind,
                AgentAction action,
                gameplay::world::ActionWakeReason reason = {},
                uint32 revision = 0,
                uint32 wait = 0) noexcept;
    [[nodiscard]] bool isContest() const noexcept;
    [[nodiscard]] Action& getAction(AgentAction action) noexcept;
    [[nodiscard]] const Action& getAction(AgentAction action) const noexcept;

    gameplay::world::ActionWakeIndex mWakeIndex;
    AddressedMailbox<gameplay::world::ActionWaitTicket, AGENT_COUNT> mEvents;
    foundation::StaticArray<Action, AGENT_COUNT> mActions{};
    foundation::StaticArray<usize, AGENT_COUNT> mPositions{};
    foundation::StaticArray<Proposal, AGENT_COUNT> mProposals{};
    foundation::StaticArray<AgentTrace, TRACE_CAPACITY> mTrace{};
    Reservation mReservation{};
    Observation mFact{ .Revision = 1, .IsAvailable = true };
    const Observation mControlFact{ .Revision = 1, .IsAvailable = true };
    gameplay::world::ActionWaitTicket mFirstWait{};
    Proposal mRememberedProposal{};
    AgentScenarioCase mCase{};
    usize mTraceCount = 0;
    usize mProposalCount = 0;
    uint64 mTick = 0;
    bool mIsReversed = false;
    bool mHasTraceOverflow = false;
};
} // namespace ludus::world_demo
