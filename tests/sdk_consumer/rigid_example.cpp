// The runnable rigid-body example of docs/wiki/guides/rigid-bodies.md ("Check a prediction with the runnable
// example"), stepped through the installed SDK by the native consumer and the Wasm consumer alike (physics gate P2.7).
//
// Two spheres fall from rest at the heights of the frozen fixture, tests/sdk_consumer/rigid_example.json. Every
// tick's center height and velocity is checked against rigid_example_expected.h, which
// scripts/python/generate_rigid_example.py computes from the same fixture in closed form, independently of the engine.
// Two controls show what a reader sees when the check fails: samples labelled with another fixture version, and a
// sphere released one tick late. Output lines:
//
//   rigid-replay sample tick=<t> body=example-<name> px= py= pz= vx= vy= vz=   (compared across runs by
//                                                                             rigid_replay_compare.py)
//   rigid-example first-reach body=<name> tick=<t> expected=<t>
//   rigid-example check [control=<name>] fixture-version=<v> result=match|mismatch ...
//   rigid-example summary result=pass|FAIL
//
// Thanks to the SIGGRAPH Asia 2026 Educator's Forum talk "From PDF to Playable" for runnable Wasm reference solutions
// that let learners check behavior beyond static figures:
// https://sa2026.conference-schedule.org/presentation/?id=edu_103

#include "../../examples/falling-sphere/rigid_example_expected.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/status.h>

#include <iomanip>
#include <iostream>

namespace
{
namespace collision = ludus::physics::collision;
namespace rigid = ludus::physics::rigid;
namespace math = ludus::foundation::math;
using ludus::foundation::BorrowedView;
using ludus::foundation::float64;
using ludus::foundation::int64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint32;
using math::Vector3d;
using rigid_example::SAMPLE_COUNT;
using rigid_example::SPHERE_COUNT;

/// Engine samples agree with the closed form to float64 rounding accumulated over the substeps.
constexpr float64 SAMPLE_TOLERANCE = 1.0e-9;
constexpr uint32 PRINT_PRECISION = 17;
constexpr uint32 CAPACITY = 8;

/// One run's samples: the state read after each tick, tick 0 being the start.
struct Run final
{
    StaticArray<StaticArray<Vector3d, SAMPLE_COUNT>, SPHERE_COUNT> Position{};
    StaticArray<StaticArray<Vector3d, SAMPLE_COUNT>, SPHERE_COUNT> Velocity{};
};

/// Step the fixture, adding the spheres after `releaseDelayTicks` empty ticks. A delay of zero is the example; a
/// delay of one is the late-release control, whose samples lag the expected ones by exactly one tick.
bool RunFixture(uint32 releaseDelayTicks, Run& outRun) noexcept
{
    collision::GeometryStore store;
    collision::ShapeHandle floorShape;
    collision::ShapeHandle sphereShape;
    if (store.TryInitialize({ .MaxShapes = CAPACITY }) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeBoxShape({10.0, 0.5, 10.0}), floorShape) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeSphereShape(rigid_example::SPHERE_RADIUS_METERS), sphereShape) !=
            collision::Status::Success)
    {
        return false;
    }
    rigid::RigidWorld world;
    constexpr uint32 POINTS = 16;
    if (world.TryInitialize(store,
                            {
                                .MaxBodies = CAPACITY,
                                .MaxColliders = CAPACITY,
                                .MaxPendingCommands = CAPACITY,
                                .TickSeconds = 1.0 / rigid_example::TICKS_PER_SECOND,
                                .SubstepCount = rigid_example::SUBSTEP_COUNT,
                                .GravityWorld = {0.0, -rigid_example::GRAVITY_METERS_PER_SECOND_SQUARED, 0.0},
                                .MaxContactPairs = CAPACITY,
                                .MaxContactPoints = POINTS,
                                .MaxSolverRows = POINTS * rigid::CONTACT_POINT_ROW_COUNT,
                                .MaxIslands = CAPACITY,
                            }) != rigid::Status::Success)
    {
        return false;
    }
    const rigid::BodyColliderDescription floorCollider{ .Shape = floorShape };
    rigid::BodyHandle floor;
    if (world.TryCreateBody(
            {
                .Motion = rigid::MotionType::Static,
                .Pose = { .PositionWorld = {0.0, -0.5, 0.0} },
                .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&floorCollider, 1),
            },
            floor) != rigid::Status::Success)
    {
        return false;
    }
    StaticArray<rigid::BodyHandle, SPHERE_COUNT> spheres{};
    const rigid::BodyColliderDescription sphereCollider{ .Shape = sphereShape };
    for (uint32 tick = 0; tick < SAMPLE_COUNT; ++tick)
    {
        // Step into this tick, then release: a sphere released at tick t is at rest in the state read at tick t.
        if (tick > 0 && world.Step().Result != rigid::Status::Success)
        {
            return false;
        }
        if (tick == releaseDelayTicks)
        {
            for (uint32 sphere = 0; sphere < SPHERE_COUNT; ++sphere)
            {
                const float64 x = 2.0 * static_cast<float64>(sphere);
                if (world.TryCreateBody(
                        {
                            .Pose = { .PositionWorld = {x, rigid_example::SPHERES[sphere].CenterHeightMeters, 0.0} },
                            .Colliders = BorrowedView<const rigid::BodyColliderDescription>(&sphereCollider, 1),
                        },
                        spheres[sphere]) != rigid::Status::Success)
                {
                    return false;
                }
            }
        }
        for (uint32 sphere = 0; sphere < SPHERE_COUNT; ++sphere)
        {
            rigid::BodyState state;
            const bool isReleased = tick >= releaseDelayTicks;
            if (isReleased == true && world.TryGetBodyState(spheres[sphere], state) != rigid::Status::Success)
            {
                return false;
            }
            const Vector3d start{2.0 * static_cast<float64>(sphere),
                                 rigid_example::SPHERES[sphere].CenterHeightMeters,
                                 0.0};
            outRun.Position[sphere][tick] = isReleased == true ? state.Pose.PositionWorld : start;
            outRun.Velocity[sphere][tick] = isReleased == true ? state.LinearVelocityWorld : Vector3d{};
        }
    }
    return true;
}

bool IsExpected(const Run& run, uint32 sphere, uint32 tick, uint32 expectedTick) noexcept
{
    const rigid_example::Sample& expected = rigid_example::EXPECTED[sphere][expectedTick];
    return math::Abs(run.Position[sphere][tick].Y - expected.CenterHeightMeters) <= SAMPLE_TOLERANCE &&
           math::Abs(run.Velocity[sphere][tick].Y - expected.VelocityMetersPerSecond) <= SAMPLE_TOLERANCE;
}

/// Whether every sample of a sphere matches the expected sample `offset` ticks away (where one exists).
bool IsOffsetBy(const Run& run, uint32 sphere, int64 offset) noexcept
{
    for (uint32 tick = 0; tick < SAMPLE_COUNT; ++tick)
    {
        const int64 other = static_cast<int64>(tick) + offset;
        if (other >= 0 && other < static_cast<int64>(SAMPLE_COUNT) &&
            IsExpected(run, sphere, tick, static_cast<uint32>(other)) == false)
        {
            return false;
        }
    }
    return true;
}

enum class Outcome : uint32
{
    Match,
    FixtureVersion,
    Value,
};

/// Check a run labelled with `fixtureVersion` against the expected samples, printing one line, and return why it
/// failed. The first mismatching tick and sphere are named with both values, and a whole-run one-tick lag or lead is
/// recognized, so a reader can localize the discrepancy from this line alone.
Outcome CheckRun(const char* controlOrNull, uint32 fixtureVersion, const Run& run) noexcept
{
    std::cout << "rigid-example check";
    if (controlOrNull != nullptr)
    {
        std::cout << " control=" << controlOrNull;
    }
    std::cout << " fixture-version=" << fixtureVersion;
    if (fixtureVersion != rigid_example::FIXTURE_VERSION)
    {
        std::cout << " result=mismatch reason=fixture-version expected-version=" << rigid_example::FIXTURE_VERSION
                  << '\n';
        return Outcome::FixtureVersion;
    }
    for (uint32 tick = 0; tick < SAMPLE_COUNT; ++tick)
    {
        for (uint32 sphere = 0; sphere < SPHERE_COUNT; ++sphere)
        {
            if (IsExpected(run, sphere, tick, tick) == true)
            {
                continue;
            }
            const rigid_example::Sample& expected = rigid_example::EXPECTED[sphere][tick];
            const char* offset =
                IsOffsetBy(run, sphere, -1) == true ? "late" : (IsOffsetBy(run, sphere, 1) == true ? "early" : "none");
            std::cout << " result=mismatch tick=" << tick << " body=" << rigid_example::SPHERES[sphere].Name
                      << " measured-y=" << run.Position[sphere][tick].Y << " expected-y=" << expected.CenterHeightMeters
                      << " measured-vy=" << run.Velocity[sphere][tick].Y
                      << " expected-vy=" << expected.VelocityMetersPerSecond << " one-tick-offset=" << offset << '\n';
            return Outcome::Value;
        }
    }
    std::cout << " result=match\n";
    return Outcome::Match;
}
} // namespace

bool ExerciseInstalledRigidExample() noexcept
{
    std::cout << std::setprecision(PRINT_PRECISION);
    Run example;
    Run late;
    if (RunFixture(0, example) == false || RunFixture(1, late) == false)
    {
        std::cout << "rigid-example summary result=FAIL FAILED:run\n";
        return false;
    }
    bool isPassing = true;
    for (uint32 tick = 0; tick < SAMPLE_COUNT; ++tick)
    {
        for (uint32 sphere = 0; sphere < SPHERE_COUNT; ++sphere)
        {
            const Vector3d position = example.Position[sphere][tick];
            const Vector3d velocity = example.Velocity[sphere][tick];
            std::cout << "rigid-replay sample tick=" << tick << " body=example-" << rigid_example::SPHERES[sphere].Name
                      << " px=" << position.X << " py=" << position.Y << " pz=" << position.Z << " vx=" << velocity.X
                      << " vy=" << velocity.Y << " vz=" << velocity.Z << '\n';
        }
    }
    for (uint32 sphere = 0; sphere < SPHERE_COUNT; ++sphere)
    {
        uint32 reach = SAMPLE_COUNT;
        for (uint32 tick = 0; tick < SAMPLE_COUNT && reach == SAMPLE_COUNT; ++tick)
        {
            reach = example.Position[sphere][tick].Y <= rigid_example::SELECTED_CENTER_HEIGHT_METERS ? tick : reach;
        }
        std::cout << "rigid-example first-reach body=" << rigid_example::SPHERES[sphere].Name << " tick=" << reach
                  << " expected=" << rigid_example::SPHERES[sphere].FirstReachTick << '\n';
        isPassing = isPassing == true && reach == rigid_example::SPHERES[sphere].FirstReachTick;
    }
    isPassing = CheckRun(nullptr, rigid_example::FIXTURE_VERSION, example) == Outcome::Match && isPassing == true;
    // Controls: each must fail, and say why.
    isPassing = CheckRun("mismatched-fixture-version", rigid_example::FIXTURE_VERSION + 1, example) ==
                    Outcome::FixtureVersion &&
                isPassing == true;
    isPassing = CheckRun("released-one-tick-late", rigid_example::FIXTURE_VERSION, late) == Outcome::Value &&
                IsOffsetBy(late, 0, -1) == true && isPassing == true;
    std::cout << "rigid-example summary result=" << (isPassing == true ? "pass" : "FAIL") << '\n';
    return isPassing;
}
