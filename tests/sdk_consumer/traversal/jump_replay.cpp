#include "jump_fixture.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

using namespace ludus::gameplay::traversal;
using namespace ludus::gameplay::traversal::jump;
using namespace ludus::foundation;

namespace
{
using StartStatus = WalkingController::StartStatus;

/// Highest-point agreement with the independent integration; both sum the same float64 steps.
constexpr float64 TRAJECTORY_TOLERANCE_METRES = 1e-9;
constexpr uint32 SETTLE_TICKS = 240;
constexpr WalkingInput RUN{ .VelocityWorld = {RUN_SPEED_METRES_PER_SECOND, 0, 0} };
constexpr WalkingInput RUN_AND_HOLD_JUMP{ .VelocityWorld = RUN.VelocityWorld, .IsJumpHeld = true };
constexpr WalkingInput HOLD_JUMP{ .IsJumpHeld = true };

void Settle(Recorder& inoutRecorder, const WalkingInput& input) noexcept
{
    for (uint32 tick = 0; tick < SETTLE_TICKS; ++tick)
    {
        inoutRecorder.Tick(input);
    }
}

[[nodiscard]] bool IsNear(float64 value, float64 expected, float64 tolerance) noexcept
{
    return math::Abs(value - expected) <= tolerance;
}

/// A held jump on level ground takes off once, follows the documented integration and never retriggers.
void ReplayLevelJump(const Course& course, const WalkingJumpSettings& jump, bool isRunning) noexcept
{
    WalkingController walk;
    LUDUS_REQUIRE(course.Start(walk, LEVEL_START_EYE_WORLD, jump) == StartStatus::Ready);
    Recorder recorder(walk);
    const float64 startFeetY = recorder.GetFlight().Last.FeetWorld.Y;
    LUDUS_REQUIRE(recorder.GetFlight().Last.IsGrounded == true);
    const WalkingInput held = isRunning == true ? RUN_AND_HOLD_JUMP : HOLD_JUMP;
    LUDUS_REQUIRE(recorder.Tick(held).Jump == JumpResult::TookOff);
    // Count the takeoff tick through the tick that lands.
    uint32 flightTicks = 1;
    do
    {
        recorder.Tick(held);
        LUDUS_REQUIRE(recorder.GetFlight().Last.Jump == JumpResult::None);
        ++flightTicks;
    } while (recorder.GetFlight().Last.IsGrounded == false);
    const float64 expectedRise = ComputeExpectedRiseMetres(jump.TakeoffSpeedMetresPerSecond);
    LUDUS_REQUIRE(IsNear(recorder.GetFlight().HighestFeetY - startFeetY, expectedRise, TRAJECTORY_TOLERANCE_METRES));
    LUDUS_REQUIRE(flightTicks == ComputeExpectedFlightTicks(jump.TakeoffSpeedMetresPerSecond));
    LUDUS_REQUIRE(IsNear(recorder.GetFlight().Last.FeetWorld.Y, 0, CONTACT_MARGIN_METRES));

    Settle(recorder, HOLD_JUMP);
    LUDUS_REQUIRE(recorder.GetFlight().TakeoffCount == 1 && recorder.GetFlight().Last.IsGrounded == true);
    LUDUS_REQUIRE(recorder.Tick({}).Jump == JumpResult::None);
    LUDUS_REQUIRE(recorder.Tick(HOLD_JUMP).Jump == JumpResult::TookOff);
    LUDUS_REQUIRE(recorder.GetFlight().TakeoffCount == 2 && recorder.GetFlight().UnavailableCount == 0);
}

/// Run off the ledge and press on a chosen tick after the body last ended a tick on the platform.
[[nodiscard]] Flight ReplayLedgePress(const Course& course, const WalkingJumpSettings& jump, uint32 pressTick) noexcept
{
    WalkingController walk;
    LUDUS_REQUIRE(course.Start(walk, LEDGE_START_EYE_WORLD, jump) == StartStatus::Ready);
    Recorder recorder(walk);
    while (recorder.Tick(RUN).IsGrounded == true)
    {
    }
    LUDUS_REQUIRE(IsNear(recorder.GetFlight().Last.FeetWorld.Y, LEDGE_TOP_Y, CONTACT_MARGIN_METRES));
    LUDUS_REQUIRE(recorder.GetFlight().Last.FeetWorld.X - HALF_WIDTH_METRES >= LEDGE_EDGE_X - CONTACT_MARGIN_METRES);
    for (uint32 tick = 1; tick < pressTick; ++tick)
    {
        LUDUS_REQUIRE(recorder.Tick(RUN).IsGrounded == false);
    }
    recorder.Tick(RUN_AND_HOLD_JUMP);
    const JumpResult result = recorder.GetFlight().Last.Jump;
    LUDUS_REQUIRE(result != JumpResult::None);
    if (result == JumpResult::TookOff)
    {
        // A second press in the air never jumps again.
        constexpr uint32 APEX_TICKS = 30;
        for (uint32 tick = 0; tick < APEX_TICKS; ++tick)
        {
            recorder.Tick(RUN);
        }
        LUDUS_REQUIRE(recorder.Tick(RUN_AND_HOLD_JUMP).Jump == JumpResult::Unavailable);
    }
    else
    {
        LUDUS_REQUIRE(recorder.GetFlight().HighestFeetY <= LEDGE_TOP_Y + CONTACT_MARGIN_METRES);
    }
    Settle(recorder, {});
    LUDUS_REQUIRE(recorder.GetFlight().Last.IsGrounded == true);
    LUDUS_REQUIRE(IsNear(recorder.GetFlight().Last.FeetWorld.Y, 0, CONTACT_MARGIN_METRES));
    return recorder.GetFlight();
}

void ReplayLedgeGrace(const Course& course) noexcept
{
    const Flight inside = ReplayLedgePress(course, CHARACTER_JUMP, LEDGE_GRACE_TICKS);
    LUDUS_REQUIRE(inside.TakeoffCount == 1 && inside.UnavailableCount == 1);
    constexpr float64 MINIMUM_GRACE_RISE_METRES = 1;
    LUDUS_REQUIRE(inside.HighestFeetY >= LEDGE_TOP_Y + MINIMUM_GRACE_RISE_METRES);

    const Flight outside = ReplayLedgePress(course, CHARACTER_JUMP, LEDGE_GRACE_TICKS + 1);
    LUDUS_REQUIRE(outside.TakeoffCount == 0 && outside.UnavailableCount == 1);

    // The default grounded jump keeps requiring current support.
    const Flight grounded = ReplayLedgePress(course, {}, 1);
    LUDUS_REQUIRE(grounded.TakeoffCount == 0 && grounded.UnavailableCount == 1);
}

/// Jump under the low ceiling at the character's and the largest takeoff speed. The body stops below the ceiling.
void ReplayLowCeiling(const Course& course, float64 takeoffSpeedMetresPerSecond) noexcept
{
    WalkingJumpSettings jump = CHARACTER_JUMP;
    jump.TakeoffSpeedMetresPerSecond = takeoffSpeedMetresPerSecond;
    WalkingController walk;
    LUDUS_REQUIRE(course.Start(walk, CEILING_START_EYE_WORLD, jump) == StartStatus::Ready);
    Recorder recorder(walk);
    LUDUS_REQUIRE(recorder.Tick(HOLD_JUMP).Jump == JumpResult::TookOff);
    constexpr float64 CLEARANCE_METRES = CEILING_Y - BODY_HEIGHT_METRES;
    // Rise to the ceiling and start to fall, then press again in the air.
    while (recorder.Tick(HOLD_JUMP).FeetWorld.Y >= recorder.GetFlight().HighestFeetY)
    {
    }
    LUDUS_REQUIRE(recorder.Tick({}).IsGrounded == false);
    LUDUS_REQUIRE(recorder.Tick(HOLD_JUMP).Jump == JumpResult::Unavailable);
    Settle(recorder, {});
    LUDUS_REQUIRE(recorder.GetFlight().HighestFeetY <= CLEARANCE_METRES);
    LUDUS_REQUIRE(recorder.GetFlight().HighestFeetY >= CLEARANCE_METRES - CONTACT_MARGIN_METRES);
    LUDUS_REQUIRE(recorder.GetFlight().TakeoffCount == 1 && recorder.GetFlight().Last.IsGrounded == true);
    LUDUS_REQUIRE(IsNear(recorder.GetFlight().Last.FeetWorld.Y, 0, CONTACT_MARGIN_METRES));
}

/// Tick-indexed script: run to the riser, jump while still running, then stop. Changes fall on multiples of six
/// ticks, which both presentation rates below reach exactly.
constexpr uint32 SAMPLE_INTERVAL_TICKS = 6;
constexpr uint32 JUMP_TICK = 120;
constexpr uint32 RELEASE_JUMP_TICK = 180;
constexpr uint32 STOP_TICK = 240;
constexpr uint32 SCRIPT_TICKS = 360;
constexpr usize SAMPLE_COUNT = SCRIPT_TICKS / SAMPLE_INTERVAL_TICKS;
using Samples = StaticArray<WalkingUpdate, SAMPLE_COUNT>;

[[nodiscard]] WalkingInput GetScriptInput(uint32 tick) noexcept
{
    WalkingInput input;
    input.VelocityWorld = tick < STOP_TICK ? RUN.VelocityWorld : math::Vector3d{};
    input.IsJumpHeld = tick >= JUMP_TICK && tick < RELEASE_JUMP_TICK;
    return input;
}

/// Replay the script at a presentation rate of 120 / ticksPerFrame Hz and record the pose every six ticks.
[[nodiscard]] Flight
ReplayScript(const Course& course, math::Vector3d startEyeWorld, uint32 ticksPerFrame, Samples& outSamples) noexcept
{
    WalkingController walk;
    LUDUS_REQUIRE(course.Start(walk, startEyeWorld, CHARACTER_JUMP) == StartStatus::Ready);
    Recorder recorder(walk);
    const float64 frameSeconds = static_cast<float64>(ticksPerFrame) * TICK_SECONDS;
    usize sample = 0;
    for (uint32 tick = 0; tick < SCRIPT_TICKS; tick += ticksPerFrame)
    {
        recorder.Advance(GetScriptInput(tick), frameSeconds);
        if ((tick + ticksPerFrame) % SAMPLE_INTERVAL_TICKS == 0)
        {
            outSamples[sample] = recorder.GetFlight().Last;
            ++sample;
        }
    }
    LUDUS_REQUIRE(sample == SAMPLE_COUNT);
    return recorder.GetFlight();
}

/// The narrow shelf lands and stays at the same pose at matched tick counts under 60 Hz and 40 Hz presentation.
void ReplayNarrowLanding(const Course& course) noexcept
{
    constexpr uint32 TICKS_PER_60_HZ_FRAME = 2;
    constexpr uint32 TICKS_PER_40_HZ_FRAME = 3;
    Samples fast;
    Samples slow;
    const Flight flight = ReplayScript(course, SHELF_START_EYE_WORLD, TICKS_PER_60_HZ_FRAME, fast);
    LUDUS_REQUIRE(ReplayScript(course, SHELF_START_EYE_WORLD, TICKS_PER_40_HZ_FRAME, slow).TakeoffCount == 1);
    LUDUS_REQUIRE(flight.TakeoffCount == 1 && flight.UnavailableCount == 0);
    for (usize sample = 0; sample < SAMPLE_COUNT; ++sample)
    {
        LUDUS_REQUIRE(fast[sample].FeetWorld == slow[sample].FeetWorld);
        LUDUS_REQUIRE(fast[sample].IsGrounded == slow[sample].IsGrounded);
    }
    const WalkingUpdate& landed = fast[SAMPLE_COUNT - 1];
    LUDUS_REQUIRE(landed.IsGrounded == true);
    LUDUS_REQUIRE(IsNear(landed.FeetWorld.Y, SHELF_TOP_Y, CONTACT_MARGIN_METRES));
    LUDUS_REQUIRE(landed.FeetWorld.X > SHELF_RISER_X);
    LUDUS_REQUIRE(landed.FeetWorld.X + HALF_WIDTH_METRES <= SHELF_WALL_X);
    // Stable: once the run stops, the landed pose holds without drift.
    constexpr usize STOP_SAMPLE = STOP_TICK / SAMPLE_INTERVAL_TICKS;
    for (usize sample = STOP_SAMPLE; sample < SAMPLE_COUNT; ++sample)
    {
        LUDUS_REQUIRE(fast[sample].FeetWorld == landed.FeetWorld && fast[sample].IsGrounded == true);
    }
}

/// The overhang leaves too little room to stand on the platform, so the same script falls back to the floor.
void ReplayBlockedLanding(const Course& course) noexcept
{
    constexpr uint32 TICKS_PER_FRAME = 1;
    Samples samples;
    const Flight flight = ReplayScript(course, BLOCKED_START_EYE_WORLD, TICKS_PER_FRAME, samples);
    LUDUS_REQUIRE(flight.TakeoffCount == 1);
    LUDUS_REQUIRE(flight.HighestFeetY > BLOCKED_TOP_Y);
    LUDUS_REQUIRE(flight.HighestFeetX + HALF_WIDTH_METRES <= BLOCKED_RISER_X);
    LUDUS_REQUIRE(flight.Last.IsGrounded == true);
    LUDUS_REQUIRE(IsNear(flight.Last.FeetWorld.Y, 0, CONTACT_MARGIN_METRES));
}

/// Ordinary walking with the character's tuning stays on the floor and moves at the requested speed.
void ReplayWalk(const Course& course) noexcept
{
    WalkingController walk;
    LUDUS_REQUIRE(course.Start(walk, LEVEL_START_EYE_WORLD, CHARACTER_JUMP) == StartStatus::Ready);
    Recorder recorder(walk);
    constexpr uint32 WALK_TICKS = 120;
    for (uint32 tick = 0; tick < WALK_TICKS; ++tick)
    {
        LUDUS_REQUIRE(recorder.Tick(RUN).IsGrounded == true);
    }
    const float64 expectedX = LEVEL_START_X + RUN_SPEED_METRES_PER_SECOND * WALK_TICKS * TICK_SECONDS;
    LUDUS_REQUIRE(IsNear(recorder.GetFlight().Last.FeetWorld.X, expectedX, CONTACT_MARGIN_METRES));
    LUDUS_REQUIRE(recorder.GetFlight().HighestFeetY <= CONTACT_MARGIN_METRES);
    LUDUS_REQUIRE(recorder.GetFlight().TakeoffCount == 0 && recorder.GetFlight().UnavailableCount == 0);
}
} // namespace

int main()
{
    const Course course;
    ReplayWalk(course);
    ReplayLevelJump(course, {}, false);
    ReplayLevelJump(course, CHARACTER_JUMP, true);
    ReplayLedgeGrace(course);
    ReplayLowCeiling(course, CHARACTER_JUMP.TakeoffSpeedMetresPerSecond);
    ReplayLowCeiling(course, WalkingJumpSettings::MAX_TAKEOFF_SPEED_METRES_PER_SECOND);
    ReplayNarrowLanding(course);
    ReplayBlockedLanding(course);
    return 0;
}
