#include "player_switch.h"

#include <ludus/input/keyboard.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::first_person::tests
{
using namespace foundation;
using gameplay::traversal::StaticColliderInstance;
using gameplay::traversal::WalkingController;

TEST_CASE("Fresh switch edges stage exactly one addressed command and rejection keeps the accepted light",
          "[world-switch]")
{
    constexpr math::Vector3 FLOOR[]{{-10, 0, -10}, {-10, 0, 10}, {10, 0, -10}, {10, 0, 10}};
    constexpr math::Vector3 WALL[]{{-1, 0, -2}, {1, 0, -2}, {-1, 4, -2}, {1, 4, -2}};
    constexpr uint32 QUAD[]{0, 1, 2, 2, 1, 3};
    const StaticColliderInstance colliders[]{{FLOOR, QUAD, {}}, {WALL, QUAD, {}}};
    constexpr math::Vector3d OUT_OF_RANGE_WORLD{0, 1.6, 0};
    constexpr math::Vector3d BLOCKED_WORLD{0, 1.6, -1.25};
    constexpr math::Vector3d VISIBLE_WORLD{1.5, 1.6, -1.5};
    WalkingController walk;
    REQUIRE(walk.Start(colliders, OUT_OF_RANGE_WORLD) == WalkingController::StartStatus::Ready);
    PlayableSnapshot snapshot;
    REQUIRE(snapshot.Switches.TryAdd({20, 4, {1.4F, 1.6F, -2.5F}, 2, true}));
    REQUIRE(snapshot.Switches.TryAdd({21, 5, {2.8F, 1.6F, -1.5F}, 1.5F, false}));
    PlayerScene scene;
    REQUIRE(scene.Lights.TryAdd({ .SourceId = 4, .Intensity = 20 }));
    REQUIRE(scene.Lights.TryAdd({ .SourceId = 5, .Intensity = 40 }));
    PlayerSwitches switches;
    REQUIRE(switches.Open(snapshot, scene));
    CHECK(scene.Lights[0].Intensity == 0);
    CHECK(scene.Lights[1].Intensity == 40);

    input::InputSystem keyboard;
    constexpr input::Binding BINDINGS[]{{ .Action = 0, .PhysicalKey = input::Key::KeyE }};
    REQUIRE(keyboard.ReplaceBindings({ .Bindings = BINDINGS }) == input::BindingStatus::Ok);
    keyboard.RequestReset(input::ResetReason::FocusEntered, { .Focused = true });
    uint64 tick = 0;
    const auto sample = [&keyboard, &tick]() {
        REQUIRE(keyboard.ConsumeStep(++tick) == input::StepStatus::Ok);
        input::ActionState state;
        REQUIRE(keyboard.GetAction(0, state) == input::ActionStatus::Ok);
        return state;
    };
    constexpr input::KeyboardRecord PRESS{ .PhysicalKey = input::Key::KeyE };
    constexpr input::KeyboardRecord HOLD{ .PhysicalKey = input::Key::KeyE, .Repeat = true };
    constexpr input::KeyboardRecord RELEASE{ .Transition = input::KeyTransition::Up, .PhysicalKey = input::Key::KeyE };
    static_cast<void>(sample());
    static_cast<void>(keyboard.Ingest(PRESS));
    REQUIRE(sample().Pressed == true);
    const SwitchProbe far = switches.Probe(OUT_OF_RANGE_WORLD, walk);
    CHECK(far.Decision == SwitchDecision::OutOfReach);
    CHECK(switches.Stage(far, tick, scene) == false);

    REQUIRE(walk.Place(VISIBLE_WORLD) == WalkingController::StartStatus::Ready);
    static_cast<void>(keyboard.Ingest(HOLD));
    const input::ActionState held = sample();
    CHECK(held.Value == 1);
    CHECK(held.Pressed == false);
    REQUIRE(switches.Probe(VISIBLE_WORLD, walk).Decision == SwitchDecision::Ready);
    CHECK(scene.Lights[0].Intensity == 0);
    REQUIRE(walk.Place(BLOCKED_WORLD) == WalkingController::StartStatus::Ready);
    const SwitchProbe blocked = switches.Probe(BLOCKED_WORLD, walk);
    CHECK(blocked.Decision == SwitchDecision::Blocked);
    CHECK(blocked.BindingIndex == 0);
    static_cast<void>(keyboard.Ingest(RELEASE));
    CHECK(sample().Released == true);
    static_cast<void>(keyboard.Ingest(PRESS));
    REQUIRE(sample().Pressed == true);
    CHECK(switches.Stage(blocked, tick, scene) == false);
    CHECK(scene.Lights[0].Intensity == 0);

    REQUIRE(walk.Place(VISIBLE_WORLD) == WalkingController::StartStatus::Ready);
    const SwitchProbe visible = switches.Probe(VISIBLE_WORLD, walk);
    REQUIRE(visible.Decision == SwitchDecision::Ready);
    REQUIRE(visible.BindingIndex == 0);
    static_cast<void>(keyboard.Ingest(RELEASE));
    static_cast<void>(sample());
    static_cast<void>(keyboard.Ingest(PRESS));
    REQUIRE(sample().Pressed == true);
    REQUIRE(switches.Stage(visible, tick, scene));
    switches.Finish(false, scene);
    CHECK(scene.Lights[0].Intensity == 0);
    CHECK(switches.Stage(visible, tick, scene) == false);
    static_cast<void>(keyboard.Ingest(RELEASE));
    static_cast<void>(sample());
    static_cast<void>(keyboard.Ingest(PRESS));
    REQUIRE(sample().Pressed == true);
    REQUIRE(switches.Stage(visible, tick, scene));
    switches.Finish(true, scene);
    CHECK(scene.Lights[0].Intensity == 20);
    CHECK(scene.Lights[1].Intensity == 40);

    keyboard.RequestReset(input::ResetReason::FocusLost, {});
    const input::ActionState cancelled = sample();
    CHECK(cancelled.Cancelled == true);
    CHECK(cancelled.Value == 0);
    input::FocusBaseline focus{ .Focused = true };
    focus.Keys[static_cast<usize>(input::Key::KeyE)] = true;
    keyboard.RequestReset(input::ResetReason::FocusEntered, focus);
    static_cast<void>(keyboard.Ingest(HOLD));
    CHECK(sample().Pressed == false);
    CHECK(scene.Lights[0].Intensity == 20);
    static_cast<void>(keyboard.Ingest(RELEASE));
    static_cast<void>(sample());
    static_cast<void>(keyboard.Ingest(PRESS));
    REQUIRE(sample().Pressed == true);
    REQUIRE(switches.Stage(visible, tick, scene));
    switches.Finish(true, scene);
    CHECK(scene.Lights[0].Intensity == 0);
    CHECK(scene.Lights[1].Intensity == 40);

    scene.Lights[0].SourceId = 22;
    static_cast<void>(keyboard.Ingest(RELEASE));
    static_cast<void>(sample());
    static_cast<void>(keyboard.Ingest(PRESS));
    REQUIRE(sample().Pressed == true);
    CHECK(switches.Stage(visible, tick, scene) == false);
    CHECK(scene.Lights[0].Intensity == 0);
    CHECK(scene.Lights[1].Intensity == 40);
}
} // namespace ludus::first_person::tests
