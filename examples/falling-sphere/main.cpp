// Check free fall against the guide's independent semi-implicit Euler predictions.
// Every sample precedes impact, so this world needs no floor or contact tables.
#include "rigid_example_expected.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/status.h>

namespace
{
namespace collision = ludus::physics::collision;
namespace rigid = ludus::physics::rigid;
namespace logging = ludus::foundation::logging;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using rigid_example::SPHERE_COUNT;

bool CheckFreeFall() noexcept
{
    collision::GeometryStore store;
    collision::ShapeHandle shape;
    if (store.TryInitialize({ .MaxShapes = 1 }) != collision::Status::Success ||
        store.TryAddPrimitive(collision::MakeSphereShape(rigid_example::SPHERE_RADIUS_METERS), shape) !=
            collision::Status::Success)
    {
        return false;
    }
    rigid::RigidWorld world;
    if (world.TryInitialize(store,
                            {
                                .MaxBodies = SPHERE_COUNT,
                                .MaxColliders = SPHERE_COUNT,
                                .MaxPendingCommands = 1,
                                .TickSeconds = 1.0 / rigid_example::TICKS_PER_SECOND,
                                .SubstepCount = rigid_example::SUBSTEP_COUNT,
                                .GravityWorld = {0.0, -rigid_example::GRAVITY_METERS_PER_SECOND_SQUARED, 0.0},
                            }) != rigid::Status::Success)
    {
        return false;
    }
    const rigid::BodyColliderDescription collider{ .Shape = shape };
    ludus::foundation::StaticArray<rigid::BodyHandle, SPHERE_COUNT> bodies{};
    for (uint32 i = 0; i < SPHERE_COUNT; ++i)
    {
        const rigid::BodyDescription body
        {
            .Pose =
            {
                .PositionWorld = {2.0 * static_cast<float64>(i), rigid_example::SPHERES[i].CenterHeightMeters, 0.0},
            },
            .Colliders = ludus::foundation::BorrowedView<const rigid::BodyColliderDescription>(&collider, 1),
        };
        if (world.TryCreateBody(body, bodies[i]) != rigid::Status::Success)
        {
            return false;
        }
    }

    // Tick zero is the initial state. Compare every height (m) and velocity (m/s) through the last sample.
    constexpr float64 ROUNDING_TOLERANCE = 1.0e-9;
    for (uint32 tick = 0; tick < rigid_example::SAMPLE_COUNT; ++tick)
    {
        if (tick > 0)
        {
            const rigid::StepResult step = world.Step();
            if (step.Result != rigid::Status::Success)
            {
                LUDUS_LOG_ERROR(logging::LOG_CORE, "Step {} failed with {}", tick, rigid::GetStatusName(step.Result));
                return false;
            }
        }
        for (uint32 i = 0; i < SPHERE_COUNT; ++i)
        {
            rigid::BodyState state;
            if (world.TryGetBodyState(bodies[i], state) != rigid::Status::Success)
            {
                return false;
            }
            const rigid_example::Sample& expected = rigid_example::EXPECTED[i][tick];
            const float64 height = state.Pose.PositionWorld.Y;
            const float64 verticalVelocity = state.LinearVelocityWorld.Y;
            const bool isMatch =
                ludus::foundation::math::Abs(height - expected.CenterHeightMeters) <= ROUNDING_TOLERANCE &&
                ludus::foundation::math::Abs(verticalVelocity - expected.VelocityMetersPerSecond) <= ROUNDING_TOLERANCE;
            if (isMatch == false)
            {
                LUDUS_LOG_ERROR(logging::LOG_CORE,
                                "Check {} at tick {}: y={} vy={}, expected {} and {}",
                                rigid_example::SPHERES[i].Name,
                                tick,
                                height,
                                verticalVelocity,
                                expected.CenterHeightMeters,
                                expected.VelocityMetersPerSecond);
                return false;
            }
            if (tick == rigid_example::SPHERES[i].FirstReachTick)
            {
                LUDUS_LOG_INFO(logging::LOG_CORE,
                               "{} at tick {}: y={} m",
                               rigid_example::SPHERES[i].Name,
                               tick,
                               height);
            }
        }
    }
    return true;
}
} // namespace

int main()
{
    logging::LogSystem::Initialize({ .EnableFile = false, .EnableDebugger = false, .Directory = {} });
    const bool isMatch = CheckFreeFall();
    const bool isConsoleHealthy = logging::LogSystem::Health().ConsoleHealthy;
    logging::LogSystem::Shutdown();
    return isMatch == true && isConsoleHealthy == true ? 0 : 1;
}
