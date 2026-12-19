#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

// An original third-person jump course. Each lane runs along +X at its own Z, so one cook holds every case and a
// replay never leaves its lane. The game owns these tuning values; the controller owns the fixed-tick simulation.
namespace ludus::gameplay::traversal::jump
{
using namespace foundation;
using math::Vector3;
using math::Vector3d;

inline constexpr float64 TICKS_PER_SECOND = 120;
inline constexpr float64 TICK_SECONDS = 1 / TICKS_PER_SECOND;
inline constexpr float64 RUN_SPEED_METRES_PER_SECOND = 3;
inline constexpr float64 EYE_HEIGHT_METRES = WalkingDimensions{}.Standing.EyeHeightMetres;
inline constexpr float64 BODY_HEIGHT_METRES = WalkingDimensions{}.Standing.HeightMetres;
inline constexpr float64 HALF_WIDTH_METRES = WalkingDimensions{}.Standing.HalfWidthMetres;
/// Collision skin and float32 geometry rounding allowed when comparing a resting pose with authored geometry.
inline constexpr float64 CONTACT_MARGIN_METRES = 0.01;

/// The character's tuning: a stronger takeoff than the built-in default and six ticks of ledge grace.
inline constexpr uint32 LEDGE_GRACE_TICKS = 6;
inline constexpr WalkingJumpSettings CHARACTER_JUMP
{
    .TakeoffSpeedMetresPerSecond = 5,
    .LedgeGraceSeconds = LEDGE_GRACE_TICKS / TICKS_PER_SECOND,
};

inline constexpr float64 LANE_HALF_WIDTH = 1.5;
inline constexpr float64 LEVEL_Z = 0;
inline constexpr float64 LEDGE_Z = 4;
inline constexpr float64 CEILING_Z = 8;
inline constexpr float64 SHELF_Z = 12;
inline constexpr float64 BLOCKED_Z = 16;

/// A raised start platform whose +X edge is the ledge the player runs off.
inline constexpr float64 LEDGE_TOP_Y = 1;
inline constexpr float64 LEDGE_EDGE_X = 0;
/// A low ceiling over the start of its lane, 0.25 m above a standing body.
inline constexpr float64 CEILING_Y = 2;
inline constexpr float64 CEILING_HALF_LENGTH = 2;
/// A shelf only 0.12 m deeper than the body, backed by a wall.
inline constexpr float64 SHELF_RISER_X = 2;
inline constexpr float64 SHELF_TOP_Y = 0.6;
inline constexpr float64 SHELF_WALL_X = 2.6;
inline constexpr float64 WALL_TOP_Y = 3;
/// A platform within jump height whose overhang leaves 1.2 m, less than the 1.75 m body.
inline constexpr float64 BLOCKED_RISER_X = 2;
inline constexpr float64 BLOCKED_TOP_Y = 0.6;
inline constexpr float64 OVERHANG_Y = 1.8;
inline constexpr float64 BLOCKED_END_X = 4;

[[nodiscard]] inline constexpr Vector3d MakeEye(float64 feetX, float64 feetY, float64 laneZ) noexcept
{
    return {feetX, feetY + EYE_HEIGHT_METRES, laneZ};
}

/// Run-up distances before the level lane's jump and the ledge, in metres.
inline constexpr float64 LEVEL_START_X = -2;
inline constexpr float64 LEDGE_RUN_UP_METRES = 1;
inline constexpr Vector3d LEVEL_START_EYE_WORLD = MakeEye(LEVEL_START_X, 0, LEVEL_Z);
inline constexpr Vector3d LEDGE_START_EYE_WORLD = MakeEye(LEDGE_EDGE_X - LEDGE_RUN_UP_METRES, LEDGE_TOP_Y, LEDGE_Z);
inline constexpr Vector3d CEILING_START_EYE_WORLD = MakeEye(0, 0, CEILING_Z);
inline constexpr Vector3d SHELF_START_EYE_WORLD = MakeEye(0, 0, SHELF_Z);
inline constexpr Vector3d BLOCKED_START_EYE_WORLD = MakeEye(0, 0, BLOCKED_Z);

/// The rise above the takeoff point of the controller's semi-implicit fixed-tick integration, computed from the
/// documented gravity and tick rate rather than from the controller.
[[nodiscard]] inline float64 ComputeExpectedRiseMetres(float64 takeoffSpeedMetresPerSecond) noexcept
{
    constexpr float64 GRAVITY = WalkingJumpSettings::GRAVITY_METRES_PER_SECOND_SQUARED;
    float64 speed = takeoffSpeedMetresPerSecond;
    float64 rise = 0;
    float64 highest = 0;
    while (speed > 0)
    {
        speed -= GRAVITY * TICK_SECONDS;
        rise += speed * TICK_SECONDS;
        highest = math::Max(highest, rise);
    }
    return highest;
}

/// The tick, counted from takeoff, on which a jump from level ground meets the floor again.
[[nodiscard]] inline uint32 ComputeExpectedFlightTicks(float64 takeoffSpeedMetresPerSecond) noexcept
{
    constexpr float64 GRAVITY = WalkingJumpSettings::GRAVITY_METRES_PER_SECOND_SQUARED;
    float64 speed = takeoffSpeedMetresPerSecond;
    float64 rise = 0;
    uint32 ticks = 0;
    do
    {
        speed -= GRAVITY * TICK_SECONDS;
        rise += speed * TICK_SECONDS;
        ++ticks;
    } while (rise > 0);
    return ticks;
}

inline constexpr usize QUAD_VERTEX_COUNT = 4;
inline constexpr usize QUAD_INDEX_COUNT = 6;
inline constexpr StaticArray<uint32, QUAD_INDEX_COUNT> QUAD_INDICES{0, 1, 2, 2, 1, 3};
using Surface = StaticArray<Vector3, QUAD_VERTEX_COUNT>;

/// A horizontal quad from startX to endX at height y, narrowed to cooked float32 positions.
[[nodiscard]] inline Surface
MakeFloorSurface(float64 startX, float64 endX, float64 y, float64 nearZ, float64 farZ) noexcept
{
    const auto narrow = [](float64 value) noexcept { return static_cast<float32>(value); };
    return {{{narrow(startX), narrow(y), narrow(nearZ)},
             {narrow(startX), narrow(y), narrow(farZ)},
             {narrow(endX), narrow(y), narrow(nearZ)},
             {narrow(endX), narrow(y), narrow(farZ)}}};
}

[[nodiscard]] inline Surface MakeLaneFloor(float64 startX, float64 endX, float64 y, float64 laneZ) noexcept
{
    return MakeFloorSurface(startX, endX, y, laneZ - LANE_HALF_WIDTH, laneZ + LANE_HALF_WIDTH);
}

/// A vertical quad facing along X at x, from lowY to highY across one lane.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): named lane coordinates, like MakeLaneFloor.
[[nodiscard]] inline Surface MakeLaneWall(float64 x, float64 lowY, float64 highY, float64 laneZ) noexcept
{
    const auto narrow = [](float64 value) noexcept { return static_cast<float32>(value); };
    const float32 nearZ = narrow(laneZ - LANE_HALF_WIDTH);
    const float32 farZ = narrow(laneZ + LANE_HALF_WIDTH);
    return {{{narrow(x), narrow(lowY), nearZ},
             {narrow(x), narrow(lowY), farZ},
             {narrow(x), narrow(highY), nearZ},
             {narrow(x), narrow(highY), farZ}}};
}

class Course final
{
public:
    Course() noexcept
    {
        constexpr float64 COURSE_MIN_X = -6;
        constexpr float64 COURSE_MAX_X = 6;
        add(MakeFloorSurface(COURSE_MIN_X, COURSE_MAX_X, 0, LEVEL_Z - LANE_HALF_WIDTH, BLOCKED_Z + LANE_HALF_WIDTH));
        add(MakeLaneFloor(COURSE_MIN_X, LEDGE_EDGE_X, LEDGE_TOP_Y, LEDGE_Z));
        add(MakeLaneWall(LEDGE_EDGE_X, 0, LEDGE_TOP_Y, LEDGE_Z));
        add(MakeLaneFloor(-CEILING_HALF_LENGTH, CEILING_HALF_LENGTH, CEILING_Y, CEILING_Z));
        add(MakeLaneWall(SHELF_RISER_X, 0, SHELF_TOP_Y, SHELF_Z));
        add(MakeLaneFloor(SHELF_RISER_X, SHELF_WALL_X, SHELF_TOP_Y, SHELF_Z));
        add(MakeLaneWall(SHELF_WALL_X, 0, WALL_TOP_Y, SHELF_Z));
        add(MakeLaneWall(BLOCKED_RISER_X, 0, BLOCKED_TOP_Y, BLOCKED_Z));
        add(MakeLaneFloor(BLOCKED_RISER_X, BLOCKED_END_X, BLOCKED_TOP_Y, BLOCKED_Z));
        add(MakeLaneFloor(BLOCKED_RISER_X, BLOCKED_END_X, OVERHANG_Y, BLOCKED_Z));
    }

    [[nodiscard]] WalkingController::StartStatus
    Start(WalkingController& inoutWalk, Vector3d eyeWorld, const WalkingJumpSettings& jump) const noexcept
    {
        StaticArray<StaticColliderInstance, SURFACE_COUNT> instances;
        for (usize index = 0; index < SURFACE_COUNT; ++index)
        {
            instances[index] =
            {
                .PositionsMesh = mSurfaces[index].AsView(),
                .TriangleIndices = QUAD_INDICES.AsView(),
            };
        }
        return inoutWalk.Start({instances.GetData(), SURFACE_COUNT}, eyeWorld, {}, jump);
    }

private:
    void add(const Surface& surface) noexcept
    {
        mSurfaces[mCount] = surface;
        ++mCount;
    }

    static constexpr usize SURFACE_COUNT = 10;
    StaticArray<Surface, SURFACE_COUNT> mSurfaces;
    usize mCount = 0;
};

/// What a replay observed over its elapsed ticks.
struct Flight final
{
    WalkingUpdate Last{};
    float64 HighestFeetY = 0;
    float64 HighestFeetX = 0;
    uint32 TakeoffCount = 0;
    uint32 UnavailableCount = 0;
    uint32 TickCount = 0;
};

/// Advance one fixed tick at a time and record jump outcomes and the highest point reached.
class Recorder final
{
public:
    explicit Recorder(WalkingController& inoutWalk) noexcept : mWalk(inoutWalk)
    {
        mFlight.Last = mWalk.Advance({}, 0);
        mFlight.HighestFeetY = mFlight.Last.FeetWorld.Y;
        mFlight.HighestFeetX = mFlight.Last.FeetWorld.X;
    }

    const WalkingUpdate& Tick(const WalkingInput& input) noexcept
    {
        return Advance(input, TICK_SECONDS);
    }

    const WalkingUpdate& Advance(const WalkingInput& input, float64 deltaSeconds) noexcept
    {
        const WalkingUpdate update = mWalk.Advance(input, deltaSeconds);
        mFlight.TakeoffCount += update.Jump == JumpResult::TookOff ? 1 : 0;
        mFlight.UnavailableCount += update.Jump == JumpResult::Unavailable ? 1 : 0;
        mFlight.HighestFeetY = math::Max(mFlight.HighestFeetY, update.FeetWorld.Y);
        mFlight.HighestFeetX = math::Max(mFlight.HighestFeetX, update.FeetWorld.X);
        mFlight.Last = update;
        ++mFlight.TickCount;
        return mFlight.Last;
    }

    [[nodiscard]] LUDUS_INLINE const Flight& GetFlight() const noexcept
    {
        return mFlight;
    }

private:
    WalkingController& mWalk;
    Flight mFlight;
};
} // namespace ludus::gameplay::traversal::jump
