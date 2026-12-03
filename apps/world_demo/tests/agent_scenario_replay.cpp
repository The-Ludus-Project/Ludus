#include "internal/agent_scenario.h"
#include "internal/world.h"

#include <ludus/foundation/time/time.hpp>

#include <array>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

namespace
{
using namespace ludus::world_demo;
using ludus::foundation::time::NANOSECONDS_PER_SECOND;
using ludus::gameplay::world::ActionWakeReason;

constexpr uint64 LAST_TICK = 8;
constexpr uint64 SLOW_PRESENTATION = 30;
constexpr uint64 MATCHED_PRESENTATION = 60;
constexpr uint64 FAST_PRESENTATION = 144;
constexpr uint64 MAX_FRAMES = FAST_PRESENTATION;
constexpr uint32 ORIGINAL_HEALTH = 2;

struct Expectation final
{
    AgentScenarioCase Scenario;
    std::string_view Name;
    std::string_view Trace;
    AgentAction Owner;
    AgentActionState GuardA;
    AgentActionState GuardB;
    uint64 CommandTick;
};

// The reference columns are tick, observation, action, reason, wait, contested revision and control revision.
// Fixed before executing the replay; guard-a wins equal priority because its authored action key is first.
constexpr std::string_view CONTEST_START = "0 requested A deadline 1 0 0\n"
                                           "0 requested B deadline 1 0 0\n"
                                           "1 captured A deadline 1 0 0\n"
                                           "1 captured B deadline 1 0 0\n"
                                           "1 dispatched A deadline 1 1 1\n"
                                           "1 requested A deadline 2 0 0\n"
                                           "1 dispatched B deadline 1 1 1\n"
                                           "1 requested B deadline 2 0 0\n"
                                           "4 captured A deadline 2 0 0\n"
                                           "4 captured B deadline 2 0 0\n";

constexpr usize SCENARIO_COUNT = 7;
constexpr std::array<Expectation, SCENARIO_COUNT> EXPECTATIONS{{
    {
        AgentScenarioCase::Contest,
        "equal priority",
        "4 dispatched A deadline 2 3 1\n"
        "4 dispatched B deadline 2 3 1\n"
        "4 stale-proposal A deadline 0 1 1\n"
        "4 proposal A deadline 0 3 1\n"
        "4 reserved A deadline 0 3 1\n"
        "4 proposal B deadline 0 3 1\n"
        "4 denied B deadline 0 3 1\n",
        AgentAction::GuardA,
        AgentActionState::Succeeded,
        AgentActionState::Failed,
        0,
    },
    {
        AgentScenarioCase::CancelContest,
        "winner cancelled after capture",
        "4 cancelled A deadline 2 0 0\n"
        "4 stale-wake A deadline 2 0 0\n"
        "4 dispatched B deadline 2 3 1\n"
        "4 stale-proposal A deadline 0 1 1\n"
        "4 proposal B deadline 0 3 1\n"
        "4 reserved B deadline 0 3 1\n",
        AgentAction::GuardB,
        AgentActionState::Cancelled,
        AgentActionState::Succeeded,
        0,
    },
    {
        AgentScenarioCase::HigherPriority,
        "guard-b higher priority",
        "4 dispatched A deadline 2 3 1\n"
        "4 dispatched B deadline 2 3 1\n"
        "4 stale-proposal A deadline 0 1 1\n"
        "4 proposal B deadline 0 3 1\n"
        "4 reserved B deadline 0 3 1\n"
        "4 proposal A deadline 0 3 1\n"
        "4 denied A deadline 0 3 1\n",
        AgentAction::GuardB,
        AgentActionState::Failed,
        AgentActionState::Succeeded,
        0,
    },
    {
        AgentScenarioCase::EarlyEvent,
        "event one tick early and rearm",
        "0 requested A deadline 1 0 0\n"
        "3 event A event 1 0 0\n"
        "3 captured A event 1 0 0\n"
        "3 dispatched A event 1 0 0\n"
        "3 requested A deadline 2 0 0\n"
        "6 captured A deadline 2 0 0\n"
        "6 dispatched A deadline 2 0 0\n"
        "6 command A deadline 2 0 0\n",
        AgentAction::None,
        AgentActionState::Succeeded,
        AgentActionState::Dormant,
        6,
    },
    {
        AgentScenarioCase::TiedEvent,
        "event ties and wins",
        "0 requested A deadline 1 0 0\n"
        "4 event A event 1 0 0\n"
        "4 captured A event 1 0 0\n"
        "4 dispatched A event 1 0 0\n"
        "4 command A event 1 0 0\n",
        AgentAction::None,
        AgentActionState::Succeeded,
        AgentActionState::Dormant,
        4,
    },
    {
        AgentScenarioCase::LateEvent,
        "event one tick late",
        "0 requested A deadline 1 0 0\n"
        "4 captured A deadline 1 0 0\n"
        "4 dispatched A deadline 1 0 0\n"
        "4 command A deadline 1 0 0\n"
        "5 stale-event A event 1 0 0\n",
        AgentAction::None,
        AgentActionState::Succeeded,
        AgentActionState::Dormant,
        4,
    },
    {
        AgentScenarioCase::TimeoutOnly,
        "timeout only",
        "0 requested A deadline 1 0 0\n"
        "4 captured A deadline 1 0 0\n"
        "4 dispatched A deadline 1 0 0\n"
        "4 command A deadline 1 0 0\n",
        AgentAction::None,
        AgentActionState::Succeeded,
        AgentActionState::Dormant,
        4,
    },
}};

bool BuildRoom(GameWorld& outWorld, bool isReversed)
{
    Level room;
    if (ReadLevel(ExampleLevel(), room).Error != LevelError::None || room.EntityCount >= MAX_WORLD_ENTITIES)
    {
        return false;
    }
    for (usize index = 0; index < room.EntityCount; ++index)
    {
        if (room.Entities[index].Id.View() != "guard-a")
        {
            continue;
        }
        Recipe guardB = room.Entities[index];
        guardB.Id = { .Text = "guard-b" };
        guardB.Position.Y += 2;
        room.Entities[room.EntityCount++] = isReversed == true ? room.Entities[index] : guardB;
        if (isReversed == true)
        {
            room.Entities[index] = guardB;
        }
        if (outWorld.Prepare(room, MAX_WORLD_ENTITIES) != Status::Success)
        {
            return false;
        }
        while (outWorld.IsBuilt() == false)
        {
            if (outWorld.BuildNext() != Status::Success)
            {
                return false;
            }
        }
        return true;
    }
    return false;
}

struct ScenarioTickContext final
{
    GameWorld& World;
    AgentScenario& Scenario;
};

Status RunScenarioTick(void* contextOrNull, TickInput input) noexcept
{
    LUDUS_ASSERT(contextOrNull != nullptr);
    const ScenarioTickContext& context = *static_cast<ScenarioTickContext*>(contextOrNull);
    return context.World.RunTick(input, &context.Scenario);
}

bool AdvanceWorld(GameWorld& inoutWorld, AgentScenario& inoutScenario, uint64 presentationRate)
{
    if (presentationRate == 0)
    {
        for (uint64 tick = 0; tick < LAST_TICK; ++tick)
        {
            if (inoutWorld.RunTick({}, &inoutScenario) != Status::Success)
            {
                return false;
            }
        }
        return true;
    }
    ScenarioTickContext context{ .World = inoutWorld, .Scenario = inoutScenario };
    const TickCallback callback{ .Run = RunScenarioTick, .ContextOrNull = &context };
    TickDriver driver;
    driver.SetMode(TickMode::Playing);
    for (uint64 frame = 0; frame < MAX_FRAMES && inoutWorld.GetTick() < LAST_TICK; ++frame)
    {
        // Round each presentation boundary up so a nominal 30 Hz frame can provide two complete 60 Hz ticks.
        const uint64 nanoseconds = (frame * NANOSECONDS_PER_SECOND + presentationRate - 1) / presentationRate;
        if (driver.Advance(callback, {nanoseconds}, {}) != Status::Success)
        {
            return false;
        }
    }
    return inoutWorld.GetTick() == LAST_TICK;
}

std::string SerializeTrace(ludus::foundation::BorrowedView<const AgentTrace> trace)
{
    constexpr usize KIND_COUNT = 13;
    constexpr std::array<std::string_view, KIND_COUNT> KIND_NAMES{
        "requested",
        "event",
        "stale-event",
        "captured",
        "cancelled",
        "stale-wake",
        "dispatched",
        "proposal",
        "stale-proposal",
        "reserved",
        "denied",
        "command",
        "released",
    };
    std::ostringstream result;
    for (const AgentTrace& row : trace)
    {
        result << row.Tick << ' ' << KIND_NAMES.at(static_cast<usize>(row.Kind)) << ' '
               << (row.Action == AgentAction::GuardA ? 'A' : 'B') << ' '
               << (row.Reason == ActionWakeReason::Event ? "event" : "deadline") << ' ' << row.Wait << ' '
               << row.FactRevision << ' ' << row.ControlRevision << '\n';
    }
    return result.str();
}

bool MatchesFinalWorld(const GameWorld& world, const AgentScenario& scenario, const Expectation& expected)
{
    const EntityId guardA = world.FindAuthored("guard-a");
    const Health* healthOrNull = world.HealthValues().Find(guardA);
    const uint32 damage = expected.CommandTick == 0 ? 0 : 1;
    if (scenario.GetOwner() != expected.Owner || scenario.GetState(AgentAction::GuardA) != expected.GuardA ||
        scenario.GetState(AgentAction::GuardB) != expected.GuardB || scenario.GetScheduledCount() != 0 ||
        world.GetUnresolvedCommandCount() != 0 || healthOrNull == nullptr ||
        healthOrNull->Current != ORIGINAL_HEALTH - damage)
    {
        return false;
    }
    const ludus::foundation::BorrowedView<const CommandOutcome> outcomes = world.GetCommandOutcomes();
    return outcomes.GetSize() == damage &&
           (damage == 0 || (outcomes[0].Tick == expected.CommandTick && outcomes[0].Target == guardA &&
                            outcomes[0].Result == CommandResult::Applied));
}

bool CheckReplay(const Expectation& expected, uint64 presentationRate, bool isReversed)
{
    GameWorld world;
    AgentScenario scenario;
    if (BuildRoom(world, isReversed) == false ||
        scenario.Prepare(world, expected.Scenario, isReversed) != Status::Success ||
        AdvanceWorld(world, scenario, presentationRate) == false)
    {
        std::cerr << expected.Name << " could not run at presentation rate " << presentationRate
                  << ", reversed=" << isReversed << '\n';
        return false;
    }
    const std::string actual = SerializeTrace(scenario.GetTrace());
    std::string reference;
    if (expected.Owner != AgentAction::None)
    {
        reference.append(CONTEST_START);
    }
    reference.append(expected.Trace);
    if (actual != reference || MatchesFinalWorld(world, scenario, expected) == false)
    {
        std::cerr << expected.Name << " mismatched at presentation rate " << presentationRate
                  << ", reversed=" << isReversed << "\nExpected:\n"
                  << reference << "Actual:\n"
                  << actual;
        return false;
    }
    if (expected.Owner != AgentAction::None)
    {
        if (world.RunTick({}, &scenario) != Status::Success || scenario.GetOwner() != AgentAction::None)
        {
            std::cerr << expected.Name << " did not release the slot at lease expiry\n";
            return false;
        }
        reference.append(expected.Owner == AgentAction::GuardA ? "9 released A deadline 0 0 0\n"
                                                               : "9 released B deadline 0 0 0\n");
        if (SerializeTrace(scenario.GetTrace()) != reference)
        {
            std::cerr << expected.Name << " emitted an unexpected expiry trace\n";
            return false;
        }
    }
    if (presentationRate == 0 && isReversed == false)
    {
        std::cout << expected.Name << '\n' << SerializeTrace(scenario.GetTrace());
    }
    return true;
}
} // namespace

int main()
{
    constexpr usize PRESENTATION_CASE_COUNT = 4;
    constexpr std::array<uint64, PRESENTATION_CASE_COUNT> PRESENTATION_RATES{
        0,
        SLOW_PRESENTATION,
        MATCHED_PRESENTATION,
        FAST_PRESENTATION,
    };
    for (const Expectation& expected : EXPECTATIONS)
    {
        for (uint64 presentationRate : PRESENTATION_RATES)
        {
            if (CheckReplay(expected, presentationRate, false) == false ||
                CheckReplay(expected, presentationRate, true) == false)
            {
                return 1;
            }
        }
    }
    return 0;
}
