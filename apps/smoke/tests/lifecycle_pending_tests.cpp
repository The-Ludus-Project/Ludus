#include "../internal/lifecycle_completion.h"
#include <ludus/runtime/lifecycle/runner.h>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <compare>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

using namespace ludus::foundation;
using namespace ludus::runtime::lifecycle;
using ludus::smoke::CompletionRecord;

namespace
{
constexpr usize PROVIDER = 0;
constexpr usize CONSUMER = 1;
constexpr usize DEPENDENT = 2;
constexpr usize NODE_COUNT = 3;
constexpr uint32 RESOURCE = 1;

enum class PumpPlacement : uint8
{
    BeforeObservation,
    AfterObservation
};

struct PendingFixture
{
    static constexpr usize PROVIDER_COUNT = 1;
    StaticArray<usize, PROVIDER_COUNT> ProviderEdge{{PROVIDER}};
    StaticArray<usize, PROVIDER_COUNT> ConsumerEdge{{CONSUMER}};
    StaticArray<Node, NODE_COUNT> Nodes{{
        Node
        {
            .Id = PROVIDER,
            .Name = "Provider",
            .ContextOrNull = this,
            .Providers = {},
            .BeginStart = StartProvider,
            .PollStart = StartProvider,
            .BeginStop = StopProvider,
            .PollStop = StopProvider,
        },
        Node
        {
            .Id = CONSUMER,
            .Name = "Consumer",
            .ContextOrNull = this,
            .Providers = ProviderEdge,
            .BeginStart = StartConsumer,
            .PollStart = PollConsumerStart,
            .BeginStop = StopConsumer,
            .PollStop = PollConsumerStop,
        },
        Node
        {
            .Id = DEPENDENT,
            .Name = "Dependent",
            .ContextOrNull = this,
            .Providers = ConsumerEdge,
            .BeginStart = StartDependent,
            .PollStart = StartDependent,
            .BeginStop = StopDependent,
            .PollStop = StopDependent,
        },
    }};
    StaticArray<NodeRecord, NODE_COUNT> Records{};
    StaticArray<usize, NODE_COUNT> Journal{};
    Runner Lifecycle{Nodes, Records, Journal};
    CompletionRecord<uint32> StartCompletion;
    CompletionRecord<StopResult> StopCompletion;
    PumpPlacement Placement;
    uint64 QueuedGeneration = 0;
    usize ProviderStops = 0;
    usize ConsumerStops = 0;
    usize DependentStarts = 0;
    usize DependentStops = 0;
    usize Disposals = 0;
    usize StaleDisposals = 0;
    usize Acknowledgments = 0;
    usize Notifications = 0;
    usize PumpsSeeingStop = 0;
    bool IsProviderUsable = false;
    bool HasStartResult = false;
    bool HasPublishedReady = false;
    bool HasWrittenAcknowledgment = false;
    bool ShouldDispatch = false;
    bool ShouldStopDuringStartPoll = false;
    bool IsContractSatisfied = true;

    explicit PendingFixture(PumpPlacement placement) noexcept : Placement(placement) {}

    static PendingFixture& GetFixture(void* contextOrNull) noexcept
    {
        LUDUS_REQUIRE(contextOrNull != nullptr);
        return *static_cast<PendingFixture*>(contextOrNull);
    }

    static StartResult StartProvider(void* contextOrNull, uint64) noexcept
    {
        GetFixture(contextOrNull).IsProviderUsable = true;
        return {};
    }

    static StopResult StopProvider(void* contextOrNull, uint64) noexcept
    {
        PendingFixture& fixture = GetFixture(contextOrNull);
        fixture.IsContractSatisfied &=
            fixture.IsProviderUsable == true && fixture.Acknowledgments == 1 && fixture.Disposals == 1;
        fixture.IsProviderUsable = false;
        ++fixture.ProviderStops;
        return {};
    }

    static StartResult StartConsumer(void* contextOrNull, uint64 generation) noexcept
    {
        PendingFixture& fixture = GetFixture(contextOrNull);
        fixture.CheckProvider();
        fixture.IsContractSatisfied &= fixture.StartCompletion.Arm(generation);
        return { .Status = StartStatus::Pending };
    }

    static StartResult PollConsumerStart(void* contextOrNull, uint64 generation) noexcept
    {
        PendingFixture& fixture = GetFixture(contextOrNull);
        fixture.CheckProvider();
        if (fixture.TakeStart(generation) == false)
        {
            return { .Status = StartStatus::Pending };
        }
        if (fixture.ShouldStopDuringStartPoll == true)
        {
            fixture.Lifecycle.RequestStop();
        }
        return {};
    }

    static StopResult StopConsumer(void* contextOrNull, uint64 generation) noexcept
    {
        PendingFixture& fixture = GetFixture(contextOrNull);
        fixture.CheckProvider();
        ++fixture.ConsumerStops;
        fixture.IsContractSatisfied &= fixture.StopCompletion.Arm(generation);
        if (fixture.HasStartResult == true)
        {
            ++fixture.Disposals;
        }
        return { .Status = StopStatus::Pending };
    }

    static StopResult PollConsumerStop(void* contextOrNull, uint64 generation) noexcept
    {
        PendingFixture& fixture = GetFixture(contextOrNull);
        fixture.CheckProvider();
        if (fixture.TakeStart(generation) == true)
        {
            ++fixture.Disposals;
        }
        StopResult result{ .Status = StopStatus::Pending };
        if (fixture.HasStartResult == true && fixture.StopCompletion.TryTake(generation, result) == true)
        {
            ++fixture.Acknowledgments;
        }
        return result;
    }

    static StartResult StartDependent(void* contextOrNull, uint64) noexcept
    {
        PendingFixture& fixture = GetFixture(contextOrNull);
        fixture.IsContractSatisfied &= fixture.Records[CONSUMER].State == NodeState::Ready;
        ++fixture.DependentStarts;
        return {};
    }

    static StopResult StopDependent(void* contextOrNull, uint64) noexcept
    {
        PendingFixture& fixture = GetFixture(contextOrNull);
        fixture.IsContractSatisfied &= fixture.Records[CONSUMER].State == NodeState::Ready;
        ++fixture.DependentStops;
        return {};
    }

    void CheckProvider() noexcept
    {
        IsContractSatisfied &= IsProviderUsable == true && Records[PROVIDER].State == NodeState::Ready;
    }

    bool TakeStart(uint64 generation) noexcept
    {
        uint32 resource = 0;
        if (StartCompletion.TryTake(generation, resource) == false)
        {
            return false;
        }
        IsContractSatisfied &= resource == RESOURCE && HasStartResult == false;
        HasStartResult = true;
        return true;
    }

    static void Pump(void* contextOrNull) noexcept
    {
        PendingFixture& fixture = GetFixture(contextOrNull);
        fixture.CheckProvider();
        if (fixture.Lifecycle.GetState() == State::Stopping)
        {
            ++fixture.PumpsSeeingStop;
        }
        if (fixture.ShouldDispatch == true)
        {
            fixture.ShouldDispatch = false;
            if (fixture.StartCompletion.TryPublish(fixture.QueuedGeneration, RESOURCE) == false)
            {
                ++fixture.StaleDisposals;
            }
            fixture.QueuedGeneration = 0;
        }
    }

    State Advance(usize budget = 1) noexcept
    {
        State state;
        if (Placement == PumpPlacement::BeforeObservation)
        {
            Pump(this);
            state = Lifecycle.Advance(budget);
        }
        else
        {
            state = Lifecycle.Advance(budget, { .RunOrNull = Pump, .ContextOrNull = this });
        }
        HasPublishedReady |= Records[CONSUMER].State == NodeState::Ready;
        return state;
    }

    void Begin()
    {
        ProviderStops = 0;
        ConsumerStops = 0;
        DependentStarts = 0;
        DependentStops = 0;
        Disposals = 0;
        StaleDisposals = 0;
        Acknowledgments = 0;
        Notifications = 0;
        PumpsSeeingStop = 0;
        HasStartResult = false;
        HasPublishedReady = false;
        HasWrittenAcknowledgment = false;
        REQUIRE(Lifecycle.Begin() == BeginStatus::Started);
        REQUIRE(Lifecycle.Advance(NODE_COUNT) == State::Starting);
        REQUIRE(Records[PROVIDER].State == NodeState::Ready);
        REQUIRE(Records[CONSUMER].State == NodeState::Starting);
    }

    void WriteAcknowledgment(bool shouldNotify)
    {
        REQUIRE(StopCompletion.TryPublish(Lifecycle.GetGeneration(), {}));
        HasWrittenAcknowledgment = true;
        Notifications += shouldNotify == true ? 1 : 0;
    }
};

enum class Event : uint8
{
    Queue,
    Dispatch,
    Stop,
    PollWithoutAcknowledgment,
    WriteAcknowledgment,
    Retire
};

enum class Completion : uint8
{
    Waiting,
    Queued,
    Published,
    Disposed
};

enum class Acknowledgment : uint8
{
    NotOwed,
    Owed,
    Written,
    Retired
};

struct Snapshot
{
    bool HasObservedStop = false;
    Completion Start = Completion::Waiting;
    bool IsCurrentGeneration = false;
    Acknowledgment Stop = Acknowledgment::NotOwed;
    bool IsProviderRetained = true;

    std::strong_ordering operator<=>(const Snapshot&) const = default;
};

struct Transition
{
    Snapshot Before;
    Event Input;
    Snapshot After;

    std::strong_ordering operator<=>(const Transition&) const = default;
};

constexpr usize EVENT_COUNT = 6;
constexpr usize MAXIMUM_DIVERGENCES = 2;
using Schedule = std::array<Event, EVENT_COUNT>;

constexpr uint32 GetEventBit(Event event) noexcept
{
    return uint32{1} << static_cast<uint8>(event);
}

struct EventRule
{
    Event Input;
    uint32 RequiredEvents;
    std::string_view Name;
};

// Thanks to Manuvir Das, Sorin Lerner and Mark Seigle, "ESP: Path-Sensitive
// Program Verification in Polynomial Time", PLDI 2002, pp. 57–68, for tracking
// only the state that affects the property (https://cseweb.ucsd.edu/~lerner/PLDI02-esp.pdf).
// Thanks to Madan Musuvathi and Shaz Qadeer, "Iterative Context Bounding for
// Systematic Testing of Multithreaded Programs", PLDI 2007, §2, for exploring
// departures from the in-order schedule by increasing bound. The fixture models
// deterministic handoffs between the owner and completion producers.
// https://www.microsoft.com/en-us/research/wp-content/uploads/2016/02/pldi07-icb.pdf
constexpr std::array<EventRule, EVENT_COUNT> RULES{
    EventRule{Event::Queue, 0, "queue"},
    EventRule{Event::Dispatch, GetEventBit(Event::Queue), "dispatch"},
    EventRule{Event::Stop, 0, "stop"},
    EventRule{Event::PollWithoutAcknowledgment, GetEventBit(Event::Stop), "poll without record"},
    EventRule{
        Event::WriteAcknowledgment,
        GetEventBit(Event::Dispatch) | GetEventBit(Event::PollWithoutAcknowledgment),
        "write acknowledgment",
    },
    EventRule{Event::Retire, GetEventBit(Event::WriteAcknowledgment), "retire"},
};

// Thanks to Gerard J. Holzmann, "Test Fatigue", IEEE Software 37(4), "Graph
// Algorithms", for counting unique states and transitions independently of runs.
// https://spinroot.com/gerard/pdf/TestFatigue.pdf
// Thanks to Yannick Moy et al., "Testing or Formal Verification: DO-333
// Alternatives and Industrial Experience", IEEE Software 30(3), pp. 50–57,
// and David Harel, "Statecharts: A Visual Formalism for Complex Systems",
// Science of Computer Programming 8, §2.
// The expected effects below depend on the input and state, independently of
// the runner's callbacks and optional notification.
// https://www.adacore.com/uploads/papers/IEEE_Software_Formal_Or_Testing.pdf
// https://doi.org/10.1016/0167-6423(87)90035-9
Snapshot ApplyExpectedEvent(Snapshot state, Event event) noexcept
{
    switch (event)
    {
        case Event::Queue:
            state.Start = Completion::Queued;
            state.IsCurrentGeneration = true;
            break;
        case Event::Dispatch:
            state.Start = state.HasObservedStop == true ? Completion::Disposed : Completion::Published;
            break;
        case Event::Stop:
            state.HasObservedStop = true;
            state.Stop = Acknowledgment::Owed;
            break;
        case Event::PollWithoutAcknowledgment:
            break;
        case Event::WriteAcknowledgment:
            state.Stop = Acknowledgment::Written;
            break;
        case Event::Retire:
            state.Stop = Acknowledgment::Retired;
            state.IsProviderRetained = false;
            break;
    }
    return state;
}

Snapshot Inspect(const PendingFixture& fixture) noexcept
{
    Snapshot state;
    state.HasObservedStop =
        fixture.Lifecycle.GetState() == State::Stopping || fixture.Lifecycle.GetState() == State::Stopped;
    if (fixture.QueuedGeneration != 0)
    {
        state.Start = Completion::Queued;
        state.IsCurrentGeneration = fixture.QueuedGeneration == fixture.Lifecycle.GetGeneration();
    }
    else if (fixture.HasStartResult == true)
    {
        state.Start = fixture.HasPublishedReady == true ? Completion::Published : Completion::Disposed;
        state.IsCurrentGeneration = true;
    }
    if (fixture.ConsumerStops > 0)
    {
        state.Stop = Acknowledgment::Owed;
    }
    if (fixture.HasWrittenAcknowledgment == true)
    {
        state.Stop = Acknowledgment::Written;
    }
    if (fixture.Acknowledgments > 0)
    {
        state.Stop = Acknowledgment::Retired;
    }
    state.IsProviderRetained = fixture.IsProviderUsable;
    return state;
}

void ApplyFixtureEvent(PendingFixture& inoutFixture, Event event, bool shouldNotify)
{
    switch (event)
    {
        case Event::Queue:
            inoutFixture.QueuedGeneration = inoutFixture.Lifecycle.GetGeneration();
            break;
        case Event::Dispatch:
            inoutFixture.ShouldDispatch = true;
            (void)inoutFixture.Advance();
            break;
        case Event::Stop:
            inoutFixture.Lifecycle.RequestStop();
            REQUIRE(inoutFixture.Advance() == State::Stopping);
            if (inoutFixture.Placement == PumpPlacement::BeforeObservation)
            {
                CHECK(inoutFixture.PumpsSeeingStop == 0);
            }
            else
            {
                CHECK(inoutFixture.PumpsSeeingStop == 1);
            }
            break;
        case Event::PollWithoutAcknowledgment:
            inoutFixture.Lifecycle.RequestStop(); // Repeated stop is an idempotent request.
            ++inoutFixture.Notifications;         // A wake hint with no durable record.
            CHECK(inoutFixture.Advance() == State::Stopping);
            break;
        case Event::WriteAcknowledgment:
            inoutFixture.WriteAcknowledgment(shouldNotify);
            break;
        case Event::Retire:
            REQUIRE(inoutFixture.Advance(NODE_COUNT) == State::Stopped);
            break;
    }
}

struct Coverage
{
    std::set<Snapshot> States;
    std::map<Transition, Schedule> Transitions;
    usize ScheduleCount = 0;

    void Add(Transition transition, const Schedule& schedule)
    {
        States.insert(transition.Before);
        States.insert(transition.After);
        Transitions.try_emplace(transition, schedule);
    }

    void MergeSchedule(const Coverage& schedule)
    {
        ++ScheduleCount;
        States.insert(schedule.States.begin(), schedule.States.end());
        Transitions.insert(schedule.Transitions.begin(), schedule.Transitions.end());
    }

    [[nodiscard]] std::map<Transition, Schedule> GetMissingTransitions(const Coverage& observed) const
    {
        std::map<Transition, Schedule> missing;
        for (const std::pair<const Transition, Schedule>& example : Transitions)
        {
            if (observed.Transitions.contains(example.first) == false)
            {
                missing.insert(example);
            }
        }
        return missing;
    }
};

std::string Describe(const Schedule& schedule)
{
    std::string steps;
    for (Event event : schedule)
    {
        if (steps.empty() == false)
        {
            steps += " -> ";
        }
        steps += RULES[static_cast<usize>(event)].Name;
    }
    return steps;
}

Coverage RunSchedule(const Schedule& schedule, PumpPlacement placement, bool shouldNotify)
{
    INFO(Describe(schedule));
    CAPTURE(static_cast<usize>(placement), shouldNotify);
    PendingFixture fixture(placement);
    fixture.Begin();
    Snapshot expected;
    CHECK(Inspect(fixture) == expected);
    Coverage observed;
    for (Event event : schedule)
    {
        CAPTURE(RULES[static_cast<usize>(event)].Name);
        const Snapshot before = Inspect(fixture);
        ApplyFixtureEvent(fixture, event, shouldNotify);
        const Snapshot after = Inspect(fixture);
        expected = ApplyExpectedEvent(expected, event);
        CHECK(after == expected);
        observed.Add({before, event, after}, schedule);
        CHECK(fixture.IsContractSatisfied);
        CHECK(fixture.Records[DEPENDENT].State == NodeState::Dormant);
        CHECK(fixture.DependentStarts == 0);
        CHECK(fixture.ConsumerStops == (expected.HasObservedStop == true ? 1 : 0));
        const bool hasDisposed = expected.Start == Completion::Disposed ||
                                 (expected.Start == Completion::Published && expected.HasObservedStop == true);
        CHECK(fixture.Disposals == (hasDisposed == true ? 1 : 0));
        CHECK(fixture.StaleDisposals == 0);
        CHECK(fixture.Acknowledgments == (expected.IsProviderRetained == true ? 0 : 1));
        CHECK(fixture.ProviderStops == (expected.IsProviderRetained == true ? 0 : 1));
        if (expected.Stop == Acknowledgment::Owed || expected.Stop == Acknowledgment::Written)
        {
            CHECK(fixture.Lifecycle.Begin() == BeginStatus::Busy);
            CHECK(fixture.Lifecycle.GetReport().RemainingCount == 2);
            CHECK(fixture.Lifecycle.GetReport().Cleanup == CleanupOutcome::Pending);
            CHECK(fixture.Records[PROVIDER].State == NodeState::Ready);
        }
    }
    CHECK(fixture.Lifecycle.GetOutcome() == Outcome::Cancelled);
    CHECK(fixture.Lifecycle.GetReport().Cleanup == CleanupOutcome::Complete);
    CHECK(fixture.Lifecycle.GetRemainingCleanup().IsEmpty());
    CHECK(fixture.Notifications == (shouldNotify == true ? 2 : 1));
    fixture.Lifecycle.RequestStop();
    CHECK(fixture.Lifecycle.Advance() == State::Stopped);
    CHECK(fixture.ConsumerStops == 1);
    CHECK(fixture.ProviderStops == 1);
    return observed;
}

template <typename Visit>
void EnumerateSchedules(Schedule& inoutSchedule,
                        usize depth,
                        uint32 ran,
                        usize remainingDivergences,
                        const Visit& visit)
{
    if (depth == inoutSchedule.size())
    {
        if (remainingDivergences == 0)
        {
            visit(inoutSchedule);
        }
        return;
    }
    usize cost = 0;
    for (const EventRule& rule : RULES)
    {
        const uint32 event = GetEventBit(rule.Input);
        if ((ran & event) == 0 && (ran & rule.RequiredEvents) == rule.RequiredEvents && cost <= remainingDivergences)
        {
            inoutSchedule[depth] = rule.Input;
            EnumerateSchedules(inoutSchedule, depth + 1, ran | event, remainingDivergences - cost, visit);
            cost = 1; // Any other enabled actor departs from the first enabled action.
        }
    }
}

void CheckCoverage(const Coverage& expected, const Coverage& observed)
{
    CHECK(observed.States == expected.States);
    const std::map<Transition, Schedule> missing = expected.GetMissingTransitions(observed);
    for (const std::pair<const Transition, Schedule>& example : missing)
    {
        INFO(Describe(example.second));
        FAIL_CHECK("Missing modeled transition at " << RULES[static_cast<usize>(example.first.Input)].Name);
    }
    CHECK(observed.Transitions.size() == expected.Transitions.size());
}
} // namespace

TEST_CASE("Pending lifecycle replays bounded shutdown schedules and covers required handoffs", "[lifecycle]")
{
    Coverage expected;
    Schedule schedule{};
    std::array<Coverage, 2> observed;
    Coverage withoutLateSuccess;
    std::array<usize, MAXIMUM_DIVERGENCES + 1> schedulesByBound{};
    for (usize bound = 0; bound <= MAXIMUM_DIVERGENCES; ++bound)
    {
        EnumerateSchedules(schedule, 0, 0, bound, [&](const Schedule& replay) {
            ++expected.ScheduleCount;
            ++schedulesByBound[bound];
            Snapshot state;
            bool hasLateSuccess = false;
            for (Event event : replay)
            {
                const Snapshot next = ApplyExpectedEvent(state, event);
                expected.Add({state, event, next}, replay);
                hasLateSuccess |= event == Event::Dispatch && state.HasObservedStop == true;
                state = next;
            }
            for (usize placement = 0; placement < observed.size(); ++placement)
            {
                Coverage& coverage = observed[placement];
                const Coverage run = RunSchedule(replay, static_cast<PumpPlacement>(placement), false);
                coverage.MergeSchedule(run);
                if (hasLateSuccess == false && placement == 0)
                {
                    withoutLateSuccess.MergeSchedule(run);
                }
            }
        });
    }
    CAPTURE(schedulesByBound, expected.ScheduleCount, expected.States.size(), expected.Transitions.size());
    const std::array<usize, MAXIMUM_DIVERGENCES + 1> expectedCounts{1, 2, 3};
    CHECK(schedulesByBound == expectedCounts);
    CHECK(expected.States.size() == 11);
    CHECK(expected.Transitions.size() == 15);
    for (const Coverage& coverage : observed)
    {
        CHECK(coverage.ScheduleCount == expected.ScheduleCount);
        CheckCoverage(expected, coverage);
    }

    const Transition late{
        {true, Completion::Queued, true, Acknowledgment::Owed, true},
        Event::Dispatch,
        {true, Completion::Disposed, true, Acknowledgment::Owed, true},
    };
    const Transition ready{
        {false, Completion::Queued, true, Acknowledgment::NotOwed, true},
        Event::Dispatch,
        {false, Completion::Published, true, Acknowledgment::NotOwed, true},
    };
    REQUIRE(expected.Transitions.contains(late));
    REQUIRE(expected.Transitions.contains(ready));
    const std::map<Transition, Schedule> missing = expected.GetMissingTransitions(withoutLateSuccess);
    CHECK_FALSE(missing.contains(ready));
    REQUIRE(missing.contains(late));
    INFO(Describe(missing.at(late)));
    CHECK(withoutLateSuccess.ScheduleCount == 1);
}

TEST_CASE("Pending cleanup polls the durable acknowledgment whether a notification arrives or drops", "[lifecycle]")
{
    const Schedule replay{
        Event::Queue,
        Event::Stop,
        Event::Dispatch,
        Event::PollWithoutAcknowledgment,
        Event::WriteAcknowledgment,
        Event::Retire,
    };
    const Coverage notified = RunSchedule(replay, PumpPlacement::AfterObservation, true);
    const Coverage dropped = RunSchedule(replay, PumpPlacement::AfterObservation, false);
    CheckCoverage(notified, dropped);
}

TEST_CASE("A live completion record discards stale success and lets the current dependent start", "[lifecycle]")
{
    PendingFixture fixture(PumpPlacement::AfterObservation);
    fixture.Begin();
    const uint64 oldGeneration = fixture.Lifecycle.GetGeneration();
    fixture.Lifecycle.RequestStop();
    REQUIRE(fixture.Advance() == State::Stopping);
    fixture.QueuedGeneration = oldGeneration;
    fixture.ShouldDispatch = true;
    REQUIRE(fixture.Advance() == State::Stopping);
    fixture.WriteAcknowledgment(false);
    REQUIRE(fixture.Advance(NODE_COUNT) == State::Stopped);
    CHECK(fixture.ProviderStops == 1);

    fixture.Begin();
    REQUIRE(fixture.Lifecycle.GetGeneration() != oldGeneration);
    fixture.QueuedGeneration = oldGeneration;
    const Snapshot queued = Inspect(fixture);
    CHECK(queued.Start == Completion::Queued);
    CHECK_FALSE(queued.IsCurrentGeneration);
    fixture.ShouldDispatch = true;
    CHECK(fixture.Advance(NODE_COUNT) == State::Starting);
    CHECK(Inspect(fixture).Start == Completion::Waiting);
    CHECK(fixture.StaleDisposals == 1);
    CHECK(fixture.Records[CONSUMER].State == NodeState::Starting);
    CHECK(fixture.DependentStarts == 0);

    fixture.QueuedGeneration = fixture.Lifecycle.GetGeneration();
    fixture.ShouldDispatch = true;
    CHECK(fixture.Advance(NODE_COUNT) == State::Ready);
    CHECK(fixture.HasPublishedReady);
    CHECK(fixture.DependentStarts == 1);
    CHECK(fixture.IsContractSatisfied);
    fixture.Lifecycle.RequestStop();
    CHECK(fixture.Advance(NODE_COUNT) == State::Stopping);
    CHECK(fixture.DependentStops == 1);
    CHECK(fixture.Disposals == 1);
    CHECK(fixture.IsProviderUsable);
    fixture.WriteAcknowledgment(false);
    REQUIRE(fixture.Advance(NODE_COUNT) == State::Stopped);
    CHECK(fixture.IsContractSatisfied);
    CHECK(fixture.ProviderStops == 1);
}

TEST_CASE("The stop latch closes publication when a poll returns a durable success", "[lifecycle]")
{
    PendingFixture fixture(PumpPlacement::AfterObservation);
    fixture.Begin();
    fixture.ShouldStopDuringStartPoll = true;
    fixture.QueuedGeneration = fixture.Lifecycle.GetGeneration();
    fixture.ShouldDispatch = true;
    CHECK(fixture.Advance(NODE_COUNT) == State::Stopping);
    CHECK(fixture.HasStartResult);
    CHECK_FALSE(fixture.HasPublishedReady);
    CHECK(fixture.Records[CONSUMER].State == NodeState::Starting);
    CHECK(fixture.DependentStarts == 0);

    REQUIRE(fixture.Advance() == State::Stopping);
    CHECK(fixture.Disposals == 1);
    CHECK(fixture.IsProviderUsable);
    fixture.WriteAcknowledgment(false);
    REQUIRE(fixture.Advance(NODE_COUNT) == State::Stopped);
    CHECK(fixture.IsContractSatisfied);
    CHECK(fixture.ProviderStops == 1);
}

TEST_CASE("A worker can publish one durable result while the owner polls", "[lifecycle]")
{
    CompletionRecord<uint32> record;
    constexpr uint64 GENERATION = 2;
    REQUIRE(record.Arm(GENERATION));
    bool hasPublished = false;
    threading::Thread worker;
    REQUIRE(worker.Start([&] { hasPublished = record.TryPublish(GENERATION, RESOURCE); }) ==
            threading::ThreadStatus::Ok);
    uint32 result = 0;
    const bool hasTaken = record.TryTake(GENERATION, result);
    REQUIRE(worker.Join() == threading::ThreadStatus::Ok);
    CHECK(hasPublished);
    if (hasTaken == false)
    {
        REQUIRE(record.TryTake(GENERATION, result));
    }
    CHECK(result == RESOURCE);
    CHECK_FALSE(record.TryTake(GENERATION, result));
    CHECK_FALSE(record.TryPublish(GENERATION, RESOURCE));
    CHECK_FALSE(record.Arm(GENERATION));
    REQUIRE(record.Arm(GENERATION + 1));
    REQUIRE(record.TryPublish(GENERATION + 1, RESOURCE));
    CHECK_FALSE(record.Arm(GENERATION + 2));
    CHECK_FALSE(record.TryPublish(GENERATION, RESOURCE));
    result = 0;
    CHECK_FALSE(record.TryTake(GENERATION, result));
    CHECK(result == 0);
    REQUIRE(record.TryTake(GENERATION + 1, result));
    CHECK(result == RESOURCE);
}
