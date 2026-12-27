#pragma once

/// @file
/// @brief Selective continuous collision of a RigidWorld: the opt-in mode, the pass budget, and the bounded sweep
/// export and diagnostics.
///
/// See "Continuous collision" in docs/architecture/physics-rigid.md and "Sleeping and continuous collision" in
/// docs/architecture/physics-systems.md for the capability matrix.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/status.h>

namespace ludus::physics::rigid
{
/// Default sweep passes one continuous body may spend in one tick.
inline constexpr uint32 DEFAULT_CONTINUOUS_PASS_BUDGET = 32;

/// Most sweep passes one continuous body may spend in one tick.
inline constexpr uint32 MAX_CONTINUOUS_PASS_BUDGET = 1024;

/// Default gap, meters, at which a sweep stops a body before a static surface.
inline constexpr float64 DEFAULT_CONTINUOUS_TARGET_SEPARATION_METERS = 0.005;

/// Largest admitted target gap of a sweep, meters.
inline constexpr float64 MAX_CONTINUOUS_TARGET_SEPARATION_METERS = 0.1;

/// @brief The sweep algorithm that checked a body.
enum class ContinuousRoute : uint8
{
    /// Conservative advancement along the body's integrated substep motion against static convex and mesh
    /// colliders.
    ConservativeAdvancementStatic,
};

/// @brief How a body's sweep ended.
enum class SweepOutcome : uint8
{
    Miss,       ///< No static collider was reached: the body keeps its integrated pose.
    Hit,        ///< The body was stopped at the first time it came within the target gap of a static collider.
    BudgetStop, ///< The pass budget ran out: the body was stopped at the last time proven clear.
};

/// @brief Return the unqualified SweepOutcome enumerator spelling for diagnostics.
/// @return A string literal with static lifetime, or "Unknown" for an unrecognized value.
[[nodiscard]] constexpr const char* GetSweepOutcomeName(SweepOutcome value) noexcept
{
    switch (value)
    {
        case SweepOutcome::Miss:
            return "Miss";
        case SweepOutcome::Hit:
            return "Hit";
        case SweepOutcome::BudgetStop:
            return "BudgetStop";
    }
    return "Unknown";
}

/// @brief Tuning of continuous collision; part of replay configuration.
struct ContinuousSettings final
{
    /// Sweep passes per body per tick, in [1, MAX_CONTINUOUS_PASS_BUDGET]. Each pass measures every candidate once.
    uint32 PassBudget = DEFAULT_CONTINUOUS_PASS_BUDGET;
    /// Gap, meters, in (0, MAX_CONTINUOUS_TARGET_SEPARATION_METERS], at which a sweep stops a body. Keep it below
    /// the world's contact offset, so the next tick's contacts find the surface the body stopped at.
    float64 TargetSeparationMeters = DEFAULT_CONTINUOUS_TARGET_SEPARATION_METERS;
};

/// @brief Plain-value record of one continuous body's sweep in the last completed tick.
///
/// Times are measured from the start of the tick. A sweep follows the body's integrated motion substep by substep:
/// within a substep its center of mass moves at a constant velocity and its orientation turns at a constant angular
/// velocity, exactly as the integrator moved it.
struct SweepState final
{
    BodyHandle Body{};                                                      ///< The swept body.
    ContinuousRoute Route = ContinuousRoute::ConservativeAdvancementStatic; ///< The algorithm that checked it.
    SweepOutcome Outcome = SweepOutcome::Miss;                              ///< How the sweep ended.
    float64 StopSeconds = 0.0;  ///< Time the body was admitted to: the tick duration for a miss.
    float64 TickFraction = 1.0; ///< StopSeconds as a fraction of the tick.
    uint32 PassCount = 0;       ///< Passes spent.
    uint32 CandidateCount = 0;  ///< Static colliders measured in the first pass.
    /// Static colliders the body already touched within the target gap at the start of the tick; the discrete
    /// contacts resolve those, and the sweep ignores them while they stay that close.
    uint32 InitialOverlapCount = 0;
    /// Kinematic and dynamic colliders in reach, which this route does not sweep against.
    uint32 SkippedMovingCount = 0;
    float64 ReachMeters = 0.0;                     ///< Bound on how far any point of the body moved during the tick.
    collision::ColliderHandle MovingCollider{};    ///< The body's collider that reached the obstacle, for a hit.
    collision::ColliderHandle HitCollider{};       ///< The static collider reached, for a hit.
    foundation::math::Vector3d HitNormalWorld{};   ///< Unit normal from the obstacle toward the body, for a hit.
    foundation::math::Vector3d HitPositionWorld{}; ///< Midpoint between the closest surface points, for a hit.
    /// Smallest gap to an active obstacle at StopSeconds, meters; the separation reach when nothing was near.
    float64 SeparationMeters = 0.0;
    collision::RigidPose StartPose{}; ///< Body frame at the start of the tick.
    collision::RigidPose StopPose{};  ///< Body frame the body was admitted to.
};

/// @brief Completion of a sweep export.
struct SweepExportResult final
{
    usize SweepCount = 0;   ///< Sweeps of the last completed tick: one per live continuous body.
    usize WrittenCount = 0; ///< Records written, a prefix of the buffer, in body slot order.
    bool IsComplete = true; ///< Whether WrittenCount equals SweepCount.
    uint64 Tick = 0;        ///< The tick the sweeps belong to.
};

/// @brief Bounded diagnostics of the last completed tick's sweeps.
struct ContinuousDiagnostics final
{
    bool HasSwept = false;         ///< Whether any tick has swept a continuous body.
    uint64 Tick = 0;               ///< The tick of the last sweeps.
    usize BodyCount = 0;           ///< Continuous bodies swept.
    usize MissCount = 0;           ///< Sweeps that reached nothing.
    usize HitCount = 0;            ///< Sweeps stopped at an obstacle.
    usize BudgetStopCount = 0;     ///< Sweeps stopped conservatively by the pass budget.
    usize PassCount = 0;           ///< Passes over all bodies.
    usize MeasurementCount = 0;    ///< Separation measurements over all passes.
    usize InitialOverlapCount = 0; ///< Static colliders ignored because they started within the target gap.
    usize SkippedMovingCount = 0;  ///< Kinematic and dynamic colliders in reach, not swept by this route.
};
} // namespace ludus::physics::rigid
