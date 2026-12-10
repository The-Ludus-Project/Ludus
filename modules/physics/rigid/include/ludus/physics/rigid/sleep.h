#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/physics/rigid/body.h>

namespace ludus::physics::rigid
{
/// Default uninterrupted time below the sleep thresholds, in seconds.
inline constexpr float64 DEFAULT_SLEEP_DWELL_SECONDS = 0.5;

/// Default linear speed threshold, in meters per second.
inline constexpr float64 DEFAULT_SLEEP_LINEAR_SPEED = 0.025;

/// Default angular speed threshold, in radians per second.
inline constexpr float64 DEFAULT_SLEEP_ANGULAR_SPEED = 0.05;

/// Opt-in deterministic velocity-threshold sleeping over connected dynamic bodies.
struct SleepSettings final
{
    /// Enable sleeping and reserve snapshots and component scratch at world initialization.
    bool IsEnabled = false;
    /// Positive duration for which every member must remain eligible, in seconds.
    float64 DwellSeconds = DEFAULT_SLEEP_DWELL_SECONDS;
    /// Nonnegative maximum COM speed, in meters per second.
    float64 LinearSpeedMetersPerSecond = DEFAULT_SLEEP_LINEAR_SPEED;
    /// Nonnegative maximum angular speed, in radians per second.
    float64 AngularSpeedRadiansPerSecond = DEFAULT_SLEEP_ANGULAR_SPEED;
};

/// Why a sleeping body or one of its connected peers resumed solving this tick.
enum class SleepWakeReason : uint8
{
    None,               ///< The body did not wake in the sampled tick.
    Force,              ///< An applied force, torque, impulse or explicit velocity.
    Teleport,           ///< The body or its anchored joint endpoint was teleported.
    ContactChanged,     ///< A solved contact was added, lost, or changed geometry or material.
    JointChanged,       ///< A joint was created, removed, broken, or lost an endpoint.
    MovingKinematic,    ///< An infinite-mass kinematic endpoint moved.
    Motor,              ///< An active joint motor drove the component.
    ConnectedBodyAwake, ///< A contact or joint connected the body to an awake dynamic body.
    UnsupportedGravity, ///< A gravity-bearing component no longer had a fixed support.
};

/// Sleep state of one dynamic body after a completed tick.
struct SleepState final
{
    /// Current incarnation of the sampled body.
    BodyHandle Body{};
    /// Lowest-slot dynamic body in the solve-contact and active-joint component for the tick.
    BodyHandle Component{};
    /// Uninterrupted eligible time, in seconds, capped at the dwell threshold.
    float64 QuietSeconds = 0;
    /// Whether the body is sleeping.
    bool IsSleeping = false;
    /// Whether this tick transitioned to sleep.
    bool HasFallenAsleep = false;
    /// Why the body woke in this tick, or None.
    SleepWakeReason WakeReason = SleepWakeReason::None;
};

/// Completion of a bounded sleep snapshot read.
struct SleepExportResult final
{
    /// Last completed tick, meaningful after the first Step.
    uint64 Tick = 0;
    /// Dynamic body records available in the published snapshot.
    usize BodyCount = 0;
    /// Records written in body-slot order.
    usize WrittenCount = 0;
    /// True when the destination admitted every record.
    bool IsComplete = true;
};
} // namespace ludus::physics::rigid
