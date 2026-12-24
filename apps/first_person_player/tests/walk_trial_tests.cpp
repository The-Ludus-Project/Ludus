#include "test_files.hpp"
#include "walk_trial.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace
{
using namespace ludus::foundation;
using ludus::first_person::WalkControls;
using ludus::first_person::WalkOutcome;
using ludus::first_person::WalkTrial;
using ludus::gameplay::traversal::StaticColliderInstance;
using ludus::gameplay::traversal::WalkingController;
namespace camera = ludus::gameplay::camera;

constexpr float64 TICK_SECONDS = 1.0 / ludus::content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
constexpr float32 WALK_SPEED = 4;
constexpr usize MAX_PATH_BYTES = 1024;
constexpr uint32 DOOR_GROUP = 1;

constexpr math::Vector3 CUBE_POSITIONS_MESH[]{
    {-0.5F, -0.5F, -0.5F},
    {0.5F, -0.5F, -0.5F},
    {0.5F, 0.5F, -0.5F},
    {-0.5F, 0.5F, -0.5F},
    {-0.5F, -0.5F, 0.5F},
    {0.5F, -0.5F, 0.5F},
    {0.5F, 0.5F, 0.5F},
    {-0.5F, 0.5F, 0.5F},
};
constexpr uint32 CUBE_INDICES[]{4, 5, 6, 4, 6, 7, 1, 0, 3, 1, 3, 2, 5, 1, 2, 5, 2, 6,
                                0, 4, 7, 0, 7, 3, 7, 6, 2, 7, 2, 3, 0, 1, 5, 0, 5, 4};

struct Box final
{
    math::Vector3 CenterWorld;
    math::Vector3 Size;
    uint32 Group = 0;
};

StaticColliderInstance MakeBox(const Box& box)
{
    math::Affine3 meshToWorld;
    meshToWorld.Columns[0] = {box.Size.X, 0, 0};
    meshToWorld.Columns[1] = {0, box.Size.Y, 0};
    meshToWorld.Columns[2] = {0, 0, box.Size.Z};
    meshToWorld.Translation = box.CenterWorld;
    return
    {
        .PositionsMesh = CUBE_POSITIONS_MESH,
        .TriangleIndices = CUBE_INDICES,
        .MeshToWorld = meshToWorld,
        .Group = box.Group,
    };
}

/// The First Person starter: a floor, an optional block beside the route and a barrier across it.
Array<StaticColliderInstance> MakeStarterRoom(math::Vector3 practiceBlockWorld = {-2.2F, 0.25F, -3})
{
    Array<StaticColliderInstance> room;
    room.Add(MakeBox({{0, -0.5F, -6}, {8, 1, 16}}));
    room.Add(MakeBox({practiceBlockWorld, {1.4F, 0.5F, 1}}));
    room.Add(MakeBox({{0, 0.3F, -7}, {8, 0.6F, 0.3F}}));
    return room;
}

struct WalkResult final
{
    WalkOutcome Outcome = WalkOutcome::Walking;
    usize Step = 0;
    usize Ticks = 0;
    usize InteractPresses = 0;
    math::Vector3d EyeWorld;
};

struct WalkSetup final
{
    float32 Yaw = 0;
    usize PressesToOpen = 0;
};

/// Drive the controller from the trial's controls, as the player does. A door group opens on the given press.
WalkResult Walk(BorrowedView<const StaticColliderInstance> room, std::string_view plan, const WalkSetup& setup = {})
{
    constexpr usize MAX_TICKS = usize{60} * 120;
    WalkTrial trial;
    WalkingController controller;
    WalkResult result{ .EyeWorld = {0, 1.6, 0} };
    REQUIRE(trial.ReadPlan(plan) == true);
    REQUIRE(controller.Start(room, result.EyeWorld) == WalkingController::StartStatus::Ready);
    camera::CameraControlView aim{ .Yaw = setup.Yaw };
    bool wasInteractDown = false;
    bool wasJumpDown = false;
    while (trial.GetOutcome() == WalkOutcome::Walking && result.Ticks < MAX_TICKS)
    {
        const WalkControls controls =
            trial.Sample({ .EyeWorld = result.EyeWorld, .Yaw = aim.Yaw, .SpeedMetresPerSecond = WALK_SPEED });
        if (controls.IsInteractDown == true && wasInteractDown == false)
        {
            ++result.InteractPresses;
            if (result.InteractPresses == setup.PressesToOpen)
            {
                REQUIRE(controller.SetGroupEnabled(DOOR_GROUP, false) == true);
            }
        }
        REQUIRE(camera::TryAdvanceControlView(aim,
                                              {{controls.Look.Horizontal, controls.Look.Vertical}, {}},
                                              {},
                                              TICK_SECONDS,
                                              aim) == camera::CameraStatus::Success);
        math::Vector3 forwardWorld;
        REQUIRE(camera::TryComputeMovementForward(aim, forwardWorld) == camera::CameraStatus::Success);
        const float32 speed = controls.IsForwardDown == true ? WALK_SPEED : 0;
        result.EyeWorld = controller.Advance(
            {static_cast<float64>(forwardWorld.X * speed), 0, static_cast<float64>(forwardWorld.Z * speed)},
            TICK_SECONDS,
            controls.IsJumpDown == true && wasJumpDown == false);
        wasInteractDown = controls.IsInteractDown;
        wasJumpDown = controls.IsJumpDown;
        ++result.Ticks;
    }
    result.Outcome = trial.GetOutcome();
    result.Step = trial.GetStep();
    return result;
}

constexpr std::string_view STARTER_PLAN = R"({"version":1,"steps":[{"walkTo":[0,-11],"within":0.5}]})";
// Hold forward for a fixed time and jump just before the barrier.
constexpr std::string_view STARTER_TIMELINE =
    R"({"version":1,"steps":[{"walkTo":[0,-11],"within":0.5,"holdForwardTicks":168,"jumpAtTicks":[90]}]})";
constexpr std::string_view DOOR_PLAN =
    R"({"version":1,"steps":[{"walkTo":[0,-2],"within":0.3},{"interact":2},{"walkTo":[0,-5],"within":0.3}]})";
} // namespace

TEST_CASE("A walk crosses the starter's required jump and reaches the destination", "[first-person][walk]")
{
    const Array<StaticColliderInstance> room = MakeStarterRoom();
    const WalkResult straight = Walk(room.AsView(), STARTER_PLAN);
    CHECK(straight.Outcome == WalkOutcome::Reached);
    CHECK(math::Abs(straight.EyeWorld.Z + 11) <= 0.6);

    // Start facing away from the route. The walk turns before it holds forward.
    const WalkResult turned = Walk(room.AsView(), STARTER_PLAN, { .Yaw = 3, .PressesToOpen = 0 });
    CHECK(turned.Outcome == WalkOutcome::Reached);
    CHECK(turned.Ticks > straight.Ticks);
}

TEST_CASE("A walk survives a moved practice block that a fixed input timeline does not", "[first-person][walk]")
{
    const Array<StaticColliderInstance> original = MakeStarterRoom();
    CHECK(Walk(original.AsView(), STARTER_TIMELINE).Outcome == WalkOutcome::Reached);

    const Array<StaticColliderInstance> edited = MakeStarterRoom({0, 0.25F, -3});
    CHECK(Walk(edited.AsView(), STARTER_PLAN).Outcome == WalkOutcome::Reached);
    const WalkResult timeline = Walk(edited.AsView(), STARTER_TIMELINE);
    CHECK(timeline.Outcome == WalkOutcome::Missed);
    // Its only jump clears the moved block, so the barrier stops it.
    CHECK(timeline.EyeWorld.Z > -7);
}

TEST_CASE("A walk reports a blocked doorway as a stall with its step and position", "[first-person][walk]")
{
    Array<StaticColliderInstance> room = MakeStarterRoom();
    constexpr float32 DOOR_Z = -3.5F;
    room.Add(MakeBox({{0, 1.5F, DOOR_Z}, {8, 3, 0.2F}, DOOR_GROUP}));

    const WalkResult blocked = Walk(room.AsView(), DOOR_PLAN);
    CHECK(blocked.Outcome == WalkOutcome::Stalled);
    CHECK(blocked.Step == 3);
    CHECK(blocked.InteractPresses == 2);
    CHECK(blocked.EyeWorld.Z == Catch::Approx(static_cast<float64>(DOOR_Z) + 0.1 + 0.24).margin(0.02));

    // The same plan passes once the second fresh press opens the door.
    const WalkResult opened = Walk(room.AsView(), DOOR_PLAN, { .Yaw = 0, .PressesToOpen = 2 });
    CHECK(opened.Outcome == WalkOutcome::Reached);
    CHECK(opened.InteractPresses == 2);
}

TEST_CASE("Walk plans reject malformed steps and keep the previous plan", "[first-person][walk]")
{
    WalkTrial trial;
    REQUIRE(trial.ReadPlan(DOOR_PLAN) == true);
    for (const std::string_view invalid : {
             std::string_view{R"({"version":2,"steps":[{"interact":1}]})"},
             std::string_view{R"({"version":1,"steps":[]})"},
             std::string_view{R"({"version":1,"steps":[{"interact":0}]})"},
             std::string_view{R"({"version":1,"steps":[{"interact":1,"extra":1}]})"},
             std::string_view{R"({"version":1,"steps":[{"walkTo":[0],"within":1}]})"},
             std::string_view{R"({"version":1,"steps":[{"walkTo":[0,1e9],"within":1}]})"},
             std::string_view{R"({"version":1,"steps":[{"walkTo":[0,1],"within":0}]})"},
             std::string_view{R"({"version":1,"steps":[{"walkTo":[0,1],"within":1,"jumpAtTicks":[1]}]})"},
             std::string_view{
                 R"({"version":1,"steps":[{"walkTo":[0,1],"within":1,"holdForwardTicks":5,"jumpAtTicks":[6]}]})"},
         })
    {
        INFO(invalid);
        CHECK(trial.ReadPlan(invalid) == false);
        CHECK(trial.GetStepCount() == 3);
    }
}

TEST_CASE("A finished walk saves its outcome and path once", "[first-person][walk]")
{
    String directory;
    REQUIRE(ludus::test_support::CreateScratchDirectory("ludus-walk", directory) == true);
    StaticString<MAX_PATH_BYTES> plan;
    REQUIRE(plan.TryAssign(directory.GetView()) == StringStatus::Ok);
    REQUIRE(plan.TryAppend("/plan.json") == StringStatus::Ok);
    constexpr std::string_view PLAN = R"({"version":1,"steps":[{"walkTo":[0,0],"within":1}]})";
    REQUIRE(ludus::test_support::WriteFile(plan.GetView(),
                                           {reinterpret_cast<const uint8*>(PLAN.data()), PLAN.size()}) == true);
    WalkTrial trial;
    REQUIRE(trial.Open(plan.GetView(), directory.GetView()) == true);
    CHECK(trial.IsEnabled() == true);
    CHECK(trial.Sample({ .EyeWorld = {}, .Yaw = 0, .SpeedMetresPerSecond = WALK_SPEED }).IsForwardDown == false);
    REQUIRE(trial.GetOutcome() == WalkOutcome::Reached);
    CHECK(trial.Publish({0, 1.6, 0}) == true);
    CHECK(trial.Publish({0, 1.6, 0}) == false);

    StaticString<MAX_PATH_BYTES> saved;
    REQUIRE(saved.TryAssign(directory.GetView()) == StringStatus::Ok);
    REQUIRE(saved.TryAppend("/walk.json") == StringStatus::Ok);
    String text;
    REQUIRE(ludus::test_support::ReadFile(saved.GetView(), text) == true);
    parsing::JsonDocument document;
    parsing::ParseError error;
    REQUIRE(document.Read(text.GetView(), error) == parsing::ParseStatus::Ok);
    std::string_view outcome;
    CHECK(document.Root().Get("outcome").String(outcome) == true);
    CHECK(outcome == "reached");
    CHECK(document.Root().Get("path").Count() == 1);
    CHECK(ludus::test_support::RemoveTree(directory.GetView()) == true);
}
