#pragma once

/// @file
/// @brief Rigid world: bodies over one owned collision world, a fixed tick with substeps, commands and state export.
///
/// See docs/architecture/physics-rigid.md for usage and "World phases, commands and failure contracts" in
/// docs/architecture/physics-systems.md for the failure table this world implements.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/identity/handle.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/rigid/body.h>
#include <ludus/physics/rigid/commands.h>
#include <ludus/physics/rigid/contacts.h>
#include <ludus/physics/rigid/continuous.h>
#include <ludus/physics/rigid/joints.h>
#include <ludus/physics/rigid/mass_properties.h>
#include <ludus/physics/rigid/sensors.h>
#include <ludus/physics/rigid/sleep.h>
#include <ludus/physics/rigid/solver.h>
#include <ludus/physics/rigid/status.h>

namespace ludus::physics::rigid
{
namespace internal
{
struct SolverTrace;
} // namespace internal

/// Default tick duration, seconds: a starting point for tuning, not a recommendation.
inline constexpr float64 DEFAULT_TICK_SECONDS = 1.0 / 60.0;

/// Shortest admitted tick, seconds.
inline constexpr float64 MIN_TICK_SECONDS = 1.0e-6;

/// Longest admitted tick, seconds.
inline constexpr float64 MAX_TICK_SECONDS = 1.0;

/// Default number of substeps per tick.
inline constexpr uint32 DEFAULT_SUBSTEP_COUNT = 4;

/// Most substeps per tick.
inline constexpr uint32 MAX_SUBSTEP_COUNT = 64;

/// Standard gravity, meters per second squared.
inline constexpr float64 STANDARD_GRAVITY_METERS_PER_SECOND_SQUARED = 9.80665;

/// Largest admitted magnitude of a gravity component, meters per second squared.
inline constexpr float64 MAX_GRAVITY_COMPONENT_METERS_PER_SECOND_SQUARED = 1.0e3;

/// @brief Minimum table sizes for RigidWorld::TryGrowContactCapacity. Omitted fields keep their current sizes.
struct ContactCapacity final
{
    usize Pairs = 0;   ///< Touching collider pairs, up to MAX_RIGID_WORLD_CONTACT_PAIRS.
    usize Points = 0;  ///< Reduced contact points, up to MAX_RIGID_WORLD_CONTACT_POINTS.
    usize Rows = 0;    ///< Scalar solver rows, up to MAX_RIGID_WORLD_SOLVER_ROWS.
    usize Islands = 0; ///< Dynamic body islands, up to MAX_RIGID_WORLD_BODIES.
};

/// @brief Initial capacities and fixed clock of a RigidWorld.
///
/// Changing TickSeconds or SubstepCount changes integration results; both belong to replay configuration.
struct RigidWorldSettings final
{
    uint32 MaxBodies = 0;                        ///< Body slots, in [1, MAX_RIGID_WORLD_BODIES].
    uint32 MaxColliders = 0;                     ///< Collider slots of the owned collision world.
    uint32 MaxPendingCommands = 0;               ///< Pending command slots, in [1, MAX_PENDING_COMMANDS].
    float64 TickSeconds = DEFAULT_TICK_SECONDS;  ///< Tick duration in [MIN_TICK_SECONDS, MAX_TICK_SECONDS].
    uint32 SubstepCount = DEFAULT_SUBSTEP_COUNT; ///< Substeps per tick, in [1, MAX_SUBSTEP_COUNT].
    /// Gravity acceleration, components within MAX_GRAVITY_COMPONENT_METERS_PER_SECOND_SQUARED.
    foundation::math::Vector3d GravityWorld{0.0, -STANDARD_GRAVITY_METERS_PER_SECOND_SQUARED, 0.0};
    /// Collider pairs that may hold contacts in one tick, in [0, MAX_RIGID_WORLD_CONTACT_PAIRS]. Zero disables
    /// contact generation: Step then runs no detection and bodies do not notice each other.
    uint32 MaxContactPairs = 0;
    /// Contact points in one tick, in [0, MAX_RIGID_WORLD_CONTACT_POINTS]; zero exactly when MaxContactPairs is
    /// zero. A pair holds at most collision::MAX_CONTACT_PAIR_POINTS points.
    uint32 MaxContactPoints = 0;
    /// Largest gap between two surfaces that still makes a contact, in [0, collision::MAX_CONTACT_OFFSET_METERS].
    float64 ContactOffsetMeters = collision::DEFAULT_CONTACT_OFFSET_METERS;
    /// Scalar solver rows in one tick, CONTACT_POINT_ROW_COUNT per contact point, in [1, MAX_RIGID_WORLD_SOLVER_ROWS]
    /// when the world solves contacts (MaxContactPairs nonzero and Solver.Response is ContactResponse::Solve), and
    /// zero otherwise.
    uint32 MaxSolverRows = 0;
    /// Islands in one tick, in [1, MAX_RIGID_WORLD_BODIES] when the world solves contacts and zero otherwise. Every
    /// dynamic body is in exactly one island, so a scene of separate dynamic bodies needs one island each.
    uint32 MaxIslands = 0;
    /// Surface material entries that TrySetSurfaceMaterial can hold, in [0, MAX_SURFACE_MATERIALS].
    uint32 MaxSurfaceMaterials = 0;
    /// Material pair overrides that TrySetMaterialPairOverride can hold, in [0, MAX_MATERIAL_PAIR_OVERRIDES].
    uint32 MaxMaterialPairOverrides = 0;
    ContactSolverSettings Solver{}; ///< Contact response and soft-constraint tuning; see ContactSolverSettings.
    /// Live bodies with a continuous mode at once, in [0, MAX_RIGID_WORLD_BODIES]. Zero refuses every continuous
    /// body with CapacityExceeded.
    uint32 MaxContinuousBodies = 0;
    ContinuousSettings Continuous{}; ///< Pass budget and target gap of continuous collision.
    /// Required directed sensor pairs accepted per tick. Zero disables occupancy. When enabled, sensor shapes
    /// must be convex. The world reserves two event slots per pair to report disjoint exits and entries.
    uint32 MaxSensorPairs = 0;
    /// Include Stay in addition to the required Begin and End records.
    bool ShouldEmitSensorStay = false;
    /// Joint slots reserved at initialization; slots hold pending and active joints. Zero disables joint admission.
    uint32 MaxJoints = 0;
    /// Sleep eligibility, wake causes and diagnostics are opt-in.
    SleepSettings Sleep{};
};

/// @brief Phase of a RigidWorld. Callers observe Uninitialized, Idle or Faulted; the others exist during Step.
enum class WorldPhase : uint8
{
    Uninitialized, ///< TryInitialize has not succeeded.
    Idle,          ///< Between ticks: mutations, commands and read views are admitted.
    Detect,        ///< Step is generating contacts into scratch; no body or command has changed yet.
    Commit,        ///< Step is applying the tick's commands.
    Simulate,      ///< Step is integrating substeps.
    Publish,       ///< Step is publishing poses, colliders and command results.
    Faulted,       ///< A tick failed after advancement began; only diagnostics, reads, destruction and a
                   ///< RigidWorldCheckpoint restore remain.
};

/// @brief Why a world entered WorldPhase::Faulted.
enum class FaultReason : uint8
{
    None,                   ///< The world has not faulted.
    NonFiniteState,         ///< A body's position, orientation or velocity became NaN or infinite.
    LeftCoordinateEnvelope, ///< A body's COM left collision::MAX_COORDINATE_METERS.
    ColliderUpdateFailed,   ///< The collision world refused an attached collider's new pose.
    /// A continuous-collision query failed, so the sweep could not prove where the body may stop.
    ContinuousQueryFailed,
    /// Required sensor pairs exceeded MaxSensorPairs at tick end. The incomplete tick was not published.
    SensorCapacityExceeded,
    /// A sensor overlap query failed. The incomplete tick was not published.
    SensorQueryFailed,
};

/// @brief Return the unqualified FaultReason enumerator spelling for diagnostics.
/// @return A string literal with static lifetime, or "Unknown" for an unrecognized value.
[[nodiscard]] constexpr const char* GetFaultReasonName(FaultReason value) noexcept
{
    switch (value)
    {
        case FaultReason::None:
            return "None";
        case FaultReason::NonFiniteState:
            return "NonFiniteState";
        case FaultReason::LeftCoordinateEnvelope:
            return "LeftCoordinateEnvelope";
        case FaultReason::ColliderUpdateFailed:
            return "ColliderUpdateFailed";
        case FaultReason::ContinuousQueryFailed:
            return "ContinuousQueryFailed";
        case FaultReason::SensorCapacityExceeded:
            return "SensorCapacityExceeded";
        case FaultReason::SensorQueryFailed:
            return "SensorQueryFailed";
    }
    return "Unknown";
}

/// @brief Outcome of one RigidWorld::Step call.
///
/// Result is Success when the tick advanced exactly once. A preflight failure (Phase Idle) leaves the tick, the
/// pending commands and every published value unchanged. So does contact or solver capacity exhaustion (Result
/// CapacityExceeded, Phase Idle), which names the exhausted table and the count it would have needed: contacts,
/// solver rows and islands are counted before any command is applied or any body moves, so no pose, velocity,
/// command or cached contact has changed. A fault (Result Faulted, Phase Faulted) leaves state partially advanced and
/// publishes no tick.
struct StepResult final
{
    Status Result = Status::Success;       ///< Success, InvalidPhase, CapacityExceeded, or Faulted.
    WorldPhase Phase = WorldPhase::Idle;   ///< Idle after success or preflight failure; Faulted after a fault.
    uint64 Tick = 0;                       ///< The tick that was simulated, on success.
    uint32 AppliedCommandCount = 0;        ///< Commands with CommandOutcome::Applied.
    uint32 UnappliedCommandCount = 0;      ///< Commands whose body was destroyed or whose target was superseded.
    FaultReason Fault = FaultReason::None; ///< Why the world faulted.
    BodyHandle FaultBody{};                ///< The first body found in the fault state.
    /// The contact table this tick's contacts did not fit, for Result CapacityExceeded.
    ContactTable ExhaustedTable = ContactTable::None;
    /// Entries needed in the first exhausted contact or solver table. See RigidWorld::TryGrowContactCapacity.
    /// On a sensor capacity fault, the number of directed sensor pairs found. Sensor capacity is fixed.
    usize RequiredCount = 0;
};

/// @brief Plain-value diagnostics of a RigidWorld.
struct RigidWorldDiagnostics final
{
    WorldPhase Phase = WorldPhase::Uninitialized; ///< Current phase.
    uint64 NextTick = 0;                          ///< Tick the next Step simulates; also the number of completed ticks.
    uint64 Epoch = 0;                             ///< Advanced by every successful mutation and tick.
    usize BodyCount = 0;                          ///< Live bodies.
    usize PendingCommandCount = 0;                ///< Admitted commands not yet applied.
    usize PendingCommandHighWater = 0;            ///< Largest PendingCommandCount since initialization.
    usize LastCommandResultCount = 0;             ///< Results published by the last successful tick.
    FaultReason Fault = FaultReason::None;        ///< Why the world faulted.
    BodyHandle FaultBody{};                       ///< The first body found in the fault state.
};

/// @brief Completion of a body-state export.
///
/// Records are written in body slot order until the buffer is full; IsComplete is true exactly when every live
/// body was written, and BodyCount tells a caller how many records a complete export needs.
struct BodyExportResult final
{
    usize BodyCount = 0;    ///< Live bodies.
    usize WrittenCount = 0; ///< Records written, a prefix of the buffer.
    bool IsComplete = true; ///< Whether WrittenCount equals BodyCount.
    uint64 NextTick = 0;    ///< The world's next tick when the export was taken.
};

/// @brief Static, kinematic and dynamic bodies over one owned CollisionWorld, advanced by a fixed tick.
///
/// The world reserves every body, collider, command, result, contact, solver row, island and material slot when it
/// is initialized, so creating bodies, admitting commands and stepping never allocate. Contacts are generated,
/// matched to the previous tick's, solved by a warm-started soft-constraint solver with friction and restitution,
/// and exported with the impulses they applied. Each body's attached colliders follow it in the collision world.
///
/// One Step advances one tick: preflight, then Detect (generate this tick's contacts from the published poses, build
/// islands and check contacts, rows and islands against the reserved capacities), Commit (apply that tick's commands
/// in key order), Simulate (SubstepCount substeps of velocity integration, warm start, solve, pose integration and
/// relaxation, then restitution) and Publish (poses, colliders, results, contacts). Dynamic bodies integrate their
/// COM pose with semi-implicit Euler and an implicit gyroscopic term; body poses are recovered through
/// BodyFromCenterOfMass.
///
/// Thread affinity: initialization, mutation, command admission and Step happen on one owner thread. Collision read
/// views may run queries on other threads; while one is active, Step and body mutations fail with
/// Status::InvalidPhase. The world is neither copyable nor movable, because its collision world keeps its address.
class RigidWorld final
{
public:
    /// Construct an uninitialized world. Does not allocate.
    RigidWorld() noexcept = default;
    /// Not copyable: bodies have one owner.
    RigidWorld(const RigidWorld&) = delete;
    /// Not copyable: bodies have one owner.
    RigidWorld& operator=(const RigidWorld&) = delete;
    /// Not movable: the collision world and its read views keep their addresses.
    RigidWorld(RigidWorld&&) = delete;
    /// Not movable: the collision world and its read views keep their addresses.
    RigidWorld& operator=(RigidWorld&&) = delete;
    /// Destroy every body and its colliders. Permitted in any phase, including Faulted.
    /// @pre No collision read view of this world is active, and the store is still alive; checked by assertion.
    ~RigidWorld() noexcept;

    /// @brief Reserve every table, obtain the world's owner token and initialize the owned collision world.
    /// @param inoutStore Initialized store that must outlive this world.
    /// @param settings Capacities and clock; see RigidWorldSettings for admitted values.
    /// @return Success; InvalidPhase when already initialized or the store is uninitialized; InvalidArgument for a
    /// zero capacity; CapacityExceeded above a capacity limit; NonFiniteInput or OutOfRange for the clock or gravity;
    /// AllocationFailure; or IdentityExhausted. The world is unchanged on failure.
    [[nodiscard]] Status TryInitialize(collision::GeometryStore& inoutStore,
                                       const RigidWorldSettings& settings) noexcept;

    /// @brief Grow the enabled contact and solver tables between ticks on the owner thread.
    ///
    /// Use after Step returns CapacityExceeded, then retry the same tick without resubmitting commands.
    /// Preserves handles, published contacts, cached impulses and pending commands. Existing checkpoints
    /// still restore into this world and retain their original capture limits. Step itself never allocates.
    /// @param minimum Absolute counts. Smaller requests never shrink a table. Rows and islands require Solve.
    /// @return Success, InvalidPhase if uninitialized or a collision read view is active, Faulted for a
    /// faulted world, InvalidArgument for a disabled table, CapacityExceeded above a limit, or AllocationFailure.
    /// On failure settings and simulation state are unchanged. Private storage already reserved may be retained.
    [[nodiscard]] Status TryGrowContactCapacity(const ContactCapacity& minimum) noexcept;

    /// @brief Create a body and its colliders.
    ///
    /// Creation is synchronous: the body and its colliders are live when this returns, with interpolation reset.
    /// @param description Motion, pose, velocities, colliders, mass source, gravity scale and binding.
    /// @param outBody Receives the handle on success; unchanged on failure.
    /// @return Success; InvalidPhase when uninitialized or a collision read view is active; Faulted; InvalidArgument,
    /// NonFiniteInput or OutOfRange for the description; InvalidHandle for a collider shape that is not live in the
    /// store; InvalidMassProperties when a dynamic body's mass source is missing, a triangle mesh or invalid;
    /// DegenerateShape for a hull that encloses no volume; or CapacityExceeded when a body, collider or shape-lease
    /// slot is full. No body or collider is created on failure.
    [[nodiscard]] Status TryCreateBody(const BodyDescription& description, BodyHandle& outBody) noexcept;

    /// @brief Destroy a body and its colliders. Pending commands for it report CommandOutcome::BodyDestroyed.
    /// @return Success; InvalidPhase; Faulted; or InvalidHandle.
    [[nodiscard]] Status TryDestroyBody(BodyHandle body) noexcept;

    /// @brief Place a body discontinuously; resets its interpolation and keeps its velocities.
    ///
    /// A teleport is not a fast kinematic move or a sweep, and it does not test initial overlap in this gate.
    /// @return Success; InvalidPhase; Faulted; InvalidHandle; or the pose validation failure. Unchanged on failure.
    [[nodiscard]] Status TryTeleportBody(BodyHandle body, const collision::RigidPose& pose) noexcept;

    /// @brief Replace a kinematic or dynamic body's COM velocity and angular velocity.
    ///
    /// A kinematic body then keeps this velocity until another velocity or target is set.
    /// @return Success; InvalidPhase; Faulted; InvalidHandle; InvalidArgument for a static body; or NonFiniteInput or
    /// OutOfRange for a velocity. Unchanged on failure.
    [[nodiscard]] Status TrySetBodyVelocity(BodyHandle body,
                                            foundation::math::Vector3d linearVelocityWorld,
                                            foundation::math::Vector3d angularVelocityWorld) noexcept;

    /// @brief Change the material identifier of a collider attached to a body of this world.
    ///
    /// The collider's cached contacts retire with ContactRetirement::MaterialChanged at the next Step.
    /// @return Success; InvalidPhase; Faulted; or InvalidHandle for a collider that is not live in this world.
    [[nodiscard]] Status TrySetColliderMaterial(collision::ColliderHandle collider, uint32 material) noexcept;

    /// @brief Admit a force command.
    /// @return Success; InvalidPhase when uninitialized; Faulted; PastTick for a tick already simulated;
    /// InvalidHandle; InvalidArgument for a body that is not dynamic or an unknown frame; NonFiniteInput or
    /// OutOfRange for a vector or point; DuplicateCommand; or CapacityExceeded. Nothing is admitted on failure.
    [[nodiscard]] Status TryEnqueueForce(const ForceCommand& command) noexcept;

    /// @brief Admit an impulse command. @return As for TryEnqueueForce.
    [[nodiscard]] Status TryEnqueueImpulse(const ImpulseCommand& command) noexcept;

    /// @brief Admit a kinematic target.
    /// @return As for TryEnqueueForce, with InvalidArgument for a body that is not kinematic, and the pose validation
    /// failures for the target.
    [[nodiscard]] Status TrySetKinematicTarget(const KinematicTargetCommand& command) noexcept;

    /// Reserve an incarnation and schedule activation. A joint participates only after this command commits.
    /// The shared queue checks tick and key, and the world checks both endpoints, frames, tuning and capacity.
    /// A failure leaves the queue, joint slots and outJoint unchanged. Owner thread between read phases.
    [[nodiscard]] Status TryEnqueueCreateJoint(const JointCreateCommand& command, JointHandle& outJoint) noexcept;

    /// Schedule retirement of a reserved or active joint. The key must order after its pending creation.
    /// Invalid phase, stale identity, invalid order, or queue admission failure changes nothing.
    [[nodiscard]] Status TryEnqueueDestroyJoint(const JointDestroyCommand& command) noexcept;

    /// Copy the last successful tick's joint snapshots, including each break in the tick in which it occurred.
    /// A small destination receives a prefix and IsComplete is false. Invalid phase or view changes no output.
    [[nodiscard]] Status TryExportJoints(foundation::BorrowedView<JointState> jointBuffer,
                                         JointExportResult& outResult) const noexcept;

    /// Copy the last successful tick's sleep diagnostics in body-slot order. When disabled, the snapshot is empty.
    /// A small destination receives a prefix and IsComplete is false. Invalid phase or view changes no output.
    [[nodiscard]] Status TryExportSleep(foundation::BorrowedView<SleepState> sleepBuffer,
                                        SleepExportResult& outResult) const noexcept;

    /// @brief Set the friction and restitution of a surface material identifier, replacing an earlier entry.
    ///
    /// Colliders name materials by BodyColliderDescription::Material; an identifier without an entry uses
    /// ContactSolverSettings::DefaultMaterial. A change applies from the next Step. It does not retire cached
    /// contacts: their cached friction impulses are clamped to the new friction bound before warm starting.
    /// @return Success; InvalidPhase; Faulted; NonFiniteInput or OutOfRange for a coefficient; or CapacityExceeded
    /// when a new identifier does not fit MaxSurfaceMaterials. Unchanged on failure.
    [[nodiscard]] Status TrySetSurfaceMaterial(uint32 material, const SurfaceMaterial& surface) noexcept;

    /// @brief Set the mixed friction and restitution used between two material identifiers, in either order.
    ///
    /// An override replaces the default mixing for that pair: the geometric mean of the two frictions and the
    /// larger restitution. A pair may name one identifier twice. Applies from the next Step, as for
    /// TrySetSurfaceMaterial.
    /// @return As for TrySetSurfaceMaterial, with CapacityExceeded for MaxMaterialPairOverrides.
    [[nodiscard]] Status
    TrySetMaterialPairOverride(uint32 firstMaterial, uint32 secondMaterial, const SurfaceMaterial& mixed) noexcept;

    /// @brief Resolve the friction and restitution the solver uses between two material identifiers.
    /// @param firstMaterial One material identifier.
    /// @param secondMaterial The other; the order does not matter.
    /// @param outMixed Receives the pair override, or the mixed surface materials; unchanged on failure.
    /// @return Success, or InvalidPhase when uninitialized.
    [[nodiscard]] Status
    TryGetMixedMaterial(uint32 firstMaterial, uint32 secondMaterial, SurfaceMaterial& outMixed) const noexcept;

    /// @brief Advance exactly one tick, or report why not.
    /// @return See StepResult. Preflight fails with InvalidPhase when uninitialized or a collision read view is
    /// active, and with Faulted for a faulted world. Contact detection fails with CapacityExceeded when the tick's
    /// contacts exceed MaxContactPairs or MaxContactPoints, or when solving them needs more than MaxSolverRows rows
    /// or MaxIslands islands. TryGrowContactCapacity can raise these limits before retrying.
    [[nodiscard]] StepResult Step() noexcept;

    /// @brief Read one body's plain-value state. Permitted while Faulted, for diagnostics.
    /// @param body Body to resolve.
    /// @param outState Receives the state on success; unchanged on failure.
    /// @return Success, or InvalidHandle.
    [[nodiscard]] Status TryGetBodyState(BodyHandle body, BodyState& outState) const noexcept;

    /// @brief Read one body's mass frame.
    /// @param body Body to resolve.
    /// @param outInfo Receives the mass frame on success; unchanged on failure.
    /// @return Success, or InvalidHandle.
    [[nodiscard]] Status TryGetBodyMass(BodyHandle body, BodyMassInfo& outInfo) const noexcept;

    /// @brief List a body's attached colliders in creation order.
    /// @param body Body to resolve.
    /// @param colliderBuffer Caller storage, borrowed for this call; at most MAX_BODY_COLLIDERS records are written.
    /// @param outColliderCount Receives the body's collider count on success, which may exceed the buffer size;
    /// unchanged on failure.
    /// @return Success; InvalidHandle; or InvalidArgument for an invalid buffer view.
    [[nodiscard]] Status TryGetBodyColliders(BodyHandle body,
                                             foundation::BorrowedView<collision::ColliderHandle> colliderBuffer,
                                             usize& outColliderCount) const noexcept;

    /// @brief Interpolate between a body's previous and current pose for presentation.
    /// @param body Body to resolve.
    /// @param alpha Fraction in [0, 1] of the last tick: zero is PreviousPose, one is Pose.
    /// @param outPose Receives the linear position and shortest-arc normalized orientation blend; unchanged on failure.
    /// @return Success; InvalidHandle; NonFiniteInput or OutOfRange for alpha.
    [[nodiscard]] Status
    TryGetInterpolatedPose(BodyHandle body, float64 alpha, collision::RigidPose& outPose) const noexcept;

    /// @brief Export every live body's state as plain values, in slot order.
    /// @param stateBuffer Caller storage, borrowed for this call; may be empty.
    /// @param outResult Receives counts and completion on success; unchanged on failure.
    /// @return Success; InvalidPhase when uninitialized; or InvalidArgument for an invalid buffer view.
    [[nodiscard]] Status TryExportBodyStates(foundation::BorrowedView<BodyState> stateBuffer,
                                             BodyExportResult& outResult) const noexcept;

    /// @brief Export the contact points of the last completed tick as plain values.
    ///
    /// The contacts are those detected at the start of that tick. They stay available, unchanged, until the next
    /// successful Step, including after bodies were destroyed: the handles in a record may then be stale.
    /// @param pointBuffer Caller storage, borrowed for this call; may be empty.
    /// @param outResult Receives counts and completion on success; unchanged on failure.
    /// @return Success; InvalidPhase when uninitialized; or InvalidArgument for an invalid buffer view.
    [[nodiscard]] Status TryExportContacts(foundation::BorrowedView<ContactPointState> pointBuffer,
                                           ContactExportResult& outResult) const noexcept;

    /// Diagnostics of the last contact detection: counts, cache reuse, retirement reasons and exhaustion.
    /// Permitted in every phase.
    [[nodiscard]] LUDUS_INLINE const ContactDiagnostics& GetContactDiagnostics() const noexcept
    {
        return mContactDiagnostics;
    }

    /// @brief Export the sweeps of the last completed tick's continuous bodies as plain values, in body slot order.
    /// @param sweepBuffer Caller storage, borrowed for this call; may be empty.
    /// @param outResult Receives counts and completion on success; unchanged on failure.
    /// @return Success; InvalidPhase when uninitialized; or InvalidArgument for an invalid buffer view.
    [[nodiscard]] Status TryExportSweeps(foundation::BorrowedView<SweepState> sweepBuffer,
                                         SweepExportResult& outResult) const noexcept;

    /// Diagnostics of the last completed tick's continuous collision. Permitted in every phase.
    [[nodiscard]] LUDUS_INLINE const ContinuousDiagnostics& GetContinuousDiagnostics() const noexcept
    {
        return mContinuousDiagnostics;
    }

    /// Diagnostics of the contact solver's last completed tick: counts, residuals, saturation and high-water marks.
    /// Permitted in every phase.
    [[nodiscard]] LUDUS_INLINE const SolverDiagnostics& GetSolverDiagnostics() const noexcept
    {
        return mSolverDiagnostics;
    }

    /// Results of the last successful tick's commands, in application order; valid until the next mutation or Step.
    [[nodiscard]] foundation::BorrowedView<const CommandResult> GetCommandResults() const noexcept;

    /// Change an attached collider's enabled state between ticks. Sensor transitions become visible on the next
    /// successful Step. A faulted or protected world or stale handle preserves the previous enabled state.
    [[nodiscard]] Status TrySetColliderEnabled(collision::ColliderHandle collider, bool isEnabled) noexcept;

    /// Change an attached collider's symmetric simulation category and mask between ticks. Sensor transitions
    /// become visible on the next successful Step. A zero category or failed mutation preserves the old filter.
    [[nodiscard]] Status TrySetColliderFilter(collision::ColliderHandle collider,
                                              collision::CollisionFilter filter) noexcept;

    /// Copy one live sensor's occupancy from the last successful tick, in collider handle order.
    /// A small buffer returns CapacityExceeded with the required count and writes no pair records.
    /// Invalid phase, handle, role or buffer preserves both outputs. Owner-thread read, including after a fault.
    [[nodiscard]] Status GetSensorOverlaps(collision::ColliderHandle sensor,
                                           foundation::BorrowedView<SensorOverlap> overlaps,
                                           SensorReadResult& outResult) const noexcept;

    /// Copy the complete event batch from the last successful tick, in directed pair order.
    /// An undersized buffer returns CapacityExceeded with the required count and writes no event records.
    /// Invalid phase or buffer preserves both outputs. Owner-thread read, including after a fault.
    [[nodiscard]] Status GetSensorEvents(foundation::BorrowedView<SensorEvent> events,
                                         SensorReadResult& outResult) const noexcept;

    /// @brief Begin a collision read phase on the owned collision world. See collision::CollisionReadView.
    /// @return Success; InvalidPhase when uninitialized; or InvalidArgument when outView is already active.
    [[nodiscard]] Status TryAcquireCollisionReadView(collision::CollisionReadView& outView) noexcept;

    /// The owned collision world, for inspection. Its colliders change only through this world.
    [[nodiscard]] LUDUS_INLINE const collision::CollisionWorld& GetCollisionWorld() const noexcept
    {
        return mCollision;
    }

    /// @brief Hash of every value a later tick reads, for same-build replay.
    ///
    /// Covers the next tick, every live body's slot, generation, motion, center-of-mass state, poses and target
    /// state, the pending commands, the published contacts with their cached impulses, and the materials. Handles
    /// enter as slots and generations, never as the process-local owner token, so two worlds built and driven the
    /// same way hash alike. Equal hashes are evidence of equal state, not proof: compare named fields to locate a
    /// difference. Permitted in every phase.
    [[nodiscard]] uint64 ComputeStateHash() const noexcept;

    /// Plain-value diagnostics, including the fault reason. Permitted in every phase.
    [[nodiscard]] RigidWorldDiagnostics GetDiagnostics() const noexcept;

    /// Whether `body` names a live body of this world.
    [[nodiscard]] bool IsAlive(BodyHandle body) const noexcept;

    /// Whether the world has been initialized.
    [[nodiscard]] LUDUS_INLINE bool IsInitialized() const noexcept
    {
        return mOwner != 0;
    }
    /// Current phase: Uninitialized, Idle or Faulted between calls.
    [[nodiscard]] LUDUS_INLINE WorldPhase GetPhase() const noexcept
    {
        return mPhase;
    }
    /// Tick the next Step simulates; commands must target it or a later tick.
    [[nodiscard]] LUDUS_INLINE uint64 GetNextTick() const noexcept
    {
        return mNextTick;
    }
    /// Number of live bodies.
    [[nodiscard]] LUDUS_INLINE usize GetBodyCount() const noexcept
    {
        return mLiveCount;
    }
    /// Current settings, including any increases from TryGrowContactCapacity.
    [[nodiscard]] LUDUS_INLINE const RigidWorldSettings& GetSettings() const noexcept
    {
        return mSettings;
    }

private:
    /// Unit quaternion in float64; motion state keeps float64 between substeps.
    struct RotationValue final
    {
        float64 X = 0.0; ///< Vector part, X.
        float64 Y = 0.0; ///< Vector part, Y.
        float64 Z = 0.0; ///< Vector part, Z.
        float64 W = 1.0; ///< Scalar part.
    };

    /// One body slot. Mass fields are zero for static and kinematic bodies.
    struct BodySlot final
    {
        uint64 Binding = 0;                                         ///< The body's binding.
        MotionType Motion = MotionType::Static;                     ///< The body's motion type.
        float64 GravityScale = 1.0;                                 ///< Multiplier of the world's gravity.
        float64 MassKilograms = 0.0;                                ///< Mass of a dynamic body.
        float64 InverseMass = 0.0;                                  ///< Reciprocal mass; zero for infinite mass.
        foundation::math::Vector3d PrincipalMoments{};              ///< Diagonal inertia in the COM frame.
        foundation::math::Vector3d CenterOfMassBody{};              ///< BodyFromCenterOfMass translation.
        RotationValue BodyFromCenterOfMass{};                       ///< BodyFromCenterOfMass rotation.
        foundation::math::Vector3d CenterOfMassWorld{};             ///< Integrated COM position.
        RotationValue CenterOfMassOrientationWorld{};               ///< Integrated COM-frame orientation.
        foundation::math::Vector3d LinearVelocityWorld{};           ///< COM velocity.
        foundation::math::Vector3d AngularVelocityWorld{};          ///< Angular velocity in world axes.
        foundation::math::Vector3d ForceWorld{};                    ///< Force held through the current tick.
        foundation::math::Vector3d TorqueWorld{};                   ///< Torque held through the current tick.
        foundation::math::Vector3d TargetCenterOfMassWorld{};       ///< Kinematic target of the current tick.
        RotationValue TargetOrientationWorld{};                     ///< COM-frame orientation of the kinematic target.
        collision::RigidPose Pose{};                                ///< Published body frame.
        collision::RigidPose PreviousPose{};                        ///< Published body frame one tick earlier.
        uint32 FirstCollider = 0;                                   ///< Collision slot of the first attached collider.
        uint32 ColliderCount = 0;                                   ///< Attached colliders.
        uint32 Generation = foundation::identity::FIRST_GENERATION; ///< Current incarnation of the slot.
        uint32 TeleportRevision = 0; ///< Advanced by every teleport; cached contacts record it.
        uint32 TargetResult = 0;     ///< Result index of the target applied this tick, while HasTarget.
        ContinuousMode Continuous = ContinuousMode::Discrete; ///< The body's continuous collision.
        /// Largest distance from the COM to any point of the body's solid colliders, meters; continuous bodies only.
        float64 ContinuousRadius = 0.0;
        uint32 ContinuousIndex = 0;     ///< Index among the tick's continuous bodies, in slot order.
        bool HasTarget = false;         ///< A kinematic target applies to the tick being simulated.
        bool IsFollowingTarget = false; ///< The last tick followed a target; the body stops next tick.
        bool IsLive = false;            ///< Whether the slot holds a body.
        float64 QuietSeconds = 0;       ///< Uninterrupted sleep-eligible time.
        SleepWakeReason PendingWakeReason = SleepWakeReason::None; ///< Wake request consumed by the next commit.
        SleepWakeReason TickWakeReason = SleepWakeReason::None;    ///< Published if the body wakes this tick.
        bool IsSleeping = false; ///< Whether solver passes and integration skip this body.
    };

    /// One attached collider, indexed by its collision-world slot.
    struct Attachment final
    {
        collision::ColliderHandle Collider{}; ///< The collider in the owned collision world.
        BodyLocalPose Pose{};                 ///< Placement in the body frame.
        collision::ShapeHandle Shape{};       ///< The collider's shape: its geometry revision.
        uint32 Next = 0;                      ///< Collision slot of the body's next collider.
        uint32 Body = 0;                      ///< Slot of the body the collider is attached to.
        uint32 Material = 0;                  ///< The collider's material identifier.
    };

    /// One side of a contact pair: everything a cached contact must still agree with.
    struct ContactSide final
    {
        collision::ColliderHandle Collider{}; ///< The collider incarnation.
        collision::ShapeHandle Shape{};       ///< Its shape when the contacts were generated.
        BodyHandle Body{};                    ///< The body it was attached to.
        uint32 Material = 0;                  ///< Its material identifier then.
        uint32 TeleportRevision = 0;          ///< Its body's teleport revision then.
    };

    /// One collider pair with contacts. Pairs are sorted by the two collider slots.
    struct ContactPairRecord final
    {
        ContactSide First{};         ///< The collider with the lower slot.
        ContactSide Second{};        ///< The collider with the higher slot.
        uint32 SettingsRevision = 0; ///< The world's contact settings revision when generated.
        uint32 FirstPatch = 0;       ///< Index of the pair's first patch.
        uint32 PatchCount = 0;       ///< Patches of the pair.
    };

    /// One contact patch of a pair.
    struct ContactPatchRecord final
    {
        foundation::math::Vector3d NormalWorld{}; ///< Unit normal from the first collider toward the second.
        uint32 FirstPoint = 0;                    ///< Index of the patch's first point.
        uint32 PointCount = 0;                    ///< Points of the patch.
        bool IsApproximate = false;               ///< The penetration search stopped at a bound.
        SurfaceMaterial Mixed{};                  ///< Mixed material of the pair when it was detected.
    };

    /// One contact point with the state a solver carries from tick to tick.
    struct ContactPointRecord final
    {
        collision::ContactPoint Point{}; ///< Position, separation, features and triangle.
        uint32 PersistedTickCount = 0;   ///< Consecutive earlier ticks the point was matched.
        float64 NormalImpulse = 0.0;     ///< Cached normal impulse, newton seconds; zero until a solver writes it.
        /// Cached friction impulse in world axes, perpendicular to the normal it was solved with; zero until solved.
        /// A world vector rather than components, because the friction basis follows the sliding direction.
        foundation::math::Vector3d TangentImpulseWorld{};
        float64 AppliedNormalImpulse = 0.0;                      ///< Net normal impulse of the tick, newton seconds.
        foundation::math::Vector3d AppliedTangentImpulseWorld{}; ///< Net friction impulse of the tick, world axes.
        bool IsMatched = false; ///< Scratch of cache matching: a current point has claimed this cached point.
    };

    /// One generation of contacts: the published one, or the scratch the next Step fills.
    struct ContactTables final
    {
        foundation::Array<ContactPairRecord> Pairs;    ///< The first PairCount entries are live.
        foundation::Array<ContactPatchRecord> Patches; ///< The first PatchCount entries are live.
        foundation::Array<ContactPointRecord> Points;  ///< The first PointCount entries are live.
        usize PairCount = 0;                           ///< Pairs with contacts.
        usize PatchCount = 0;                          ///< Patches over all pairs.
        usize PointCount = 0;                          ///< Points over all patches.
    };

    /// One admitted command; the fields of other kinds stay zero.
    struct PendingCommand final
    {
        CommandKey Key{};                              ///< Order key.
        CommandKind Kind = CommandKind::Force;         ///< Which command this is.
        BodyHandle Body{};                             ///< Target body.
        CommandFrame Frame = CommandFrame::World;      ///< Frame of the vectors and point.
        foundation::math::Vector3d Linear{};           ///< Force or linear impulse.
        foundation::math::Vector3d Angular{};          ///< Torque or angular impulse.
        bool HasApplicationPoint = false;              ///< Whether ApplicationPoint applies.
        foundation::math::Vector3d ApplicationPoint{}; ///< Application point of a force or impulse.
        collision::RigidPose TargetPose{};             ///< Body-frame target of a kinematic target.
        JointHandle Joint{};                           ///< Joint command incarnation.
    };

    /// A slot lasts from successful reservation through retirement at a tick boundary.
    enum class JointPhase : uint8
    {
        Free,     ///< Available for reservation.
        Reserved, ///< Creation is queued.
        Active,   ///< Eligible for solving at the next substep.
        Broken,   ///< Break occurred and the event is awaiting retirement.
        Retired,  ///< Generation exhausted; the slot cannot be reused.
    };

    /// Sign restriction of a scalar impulse.
    enum class JointRowSide : uint8
    {
        Bilateral, ///< Impulse can act in either direction.
        Lower,     ///< Increase the relative coordinate at the lower bound.
        Upper,     ///< Decrease the relative coordinate at the upper bound.
    };

    /// One scalar impulse row built from the current substep geometry.
    struct JointRow final
    {
        foundation::math::Vector3d LinearAxisWorld{};    ///< Linear part of the Jacobian.
        foundation::math::Vector3d AngularFirstWorld{};  ///< Angular part for the first endpoint.
        foundation::math::Vector3d AngularSecondWorld{}; ///< Angular part for the second endpoint.
        foundation::math::Vector3d AxisWorld{};          ///< Positional or rotational constraint axis.
        float64 Error = 0;                               ///< Relative position or angle error.
        float64 TargetSpeed = 0;                         ///< Desired signed row velocity.
        float64 EffectiveMass = 0;                       ///< Inverse of scalar Jacobian-weighted inverse mass.
        float64 MaximumMotorImpulse = 0;                 ///< Absolute motor impulse bound.
        float64 Impulse = 0;                             ///< Accumulated and warm-started impulse.
        bool IsAngular = false;                          ///< Angular-only row.
        bool IsMotor = false;                            ///< Row drives the free axis.
        JointRowSide Side = JointRowSide::Bilateral;     ///< Current unilateral side, if any.
    };

    /// Reserved descriptor, solver cache and transient diagnostics for one joint.
    struct JointSlot final
    {
        JointDescription Description{};                               ///< Copied authoring settings.
        CommandKey CreationKey{};                                     ///< Ordering key of first activation.
        foundation::StaticArray<JointRow, MAX_ROWS_PER_JOINT> Rows{}; ///< Scalar rows of the current substep.
        JointState State{};                                           ///< Accumulated tick diagnostics.
        usize RowCount = 0;                                           ///< Number of initialized rows.
        uint32 Generation = foundation::identity::FIRST_GENERATION;   ///< Current incarnation.
        uint32 FirstTeleportRevision = 0;                             ///< First frame revision used by the cache.
        uint32 SecondTeleportRevision = 0;                            ///< Second frame revision used by the cache.
        JointPhase Phase = JointPhase::Free;                          ///< Reservation and retirement state.
        float64 BiasRate = 0;                                         ///< Convert positional error to velocity bias.
        float64 MassScale = 1;                                        ///< Scale the biased impulse correction.
        float64 ImpulseScale = 0;                                     ///< Softness coefficient of the current impulse.
    };

    /// One deterministic connected-component scratch entry per body slot when sleep is enabled.
    struct SleepComponent final
    {
        /// Disjoint set parent. The root is the lowest live body slot.
        uint32 Parent = 0;
        /// First wake request in body-slot order.
        SleepWakeReason WakeReason = SleepWakeReason::None;
        /// Whether any body entered the tick awake.
        bool HasAwake = false;
        /// Whether any body entered the tick asleep.
        bool HasSleeping = false;
        /// Whether a contact or joint connects the component to an infinite-mass endpoint.
        bool HasSupport = false;
        /// Whether the component cannot fall asleep in this tick.
        bool IsIneligible = false;
        /// Whether a member has yet to reach the dwell threshold.
        bool DoesNeedMoreTime = false;
    };

    /// Axes of a spatial vector.
    static constexpr usize SPATIAL_AXIS_COUNT = 3;

    /// Solver state of one body slot for the tick being solved.
    struct SolverBody final
    {
        foundation::math::Vector3d StartCenterOfMassWorld{}; ///< COM at the start of the tick.
        RotationValue StartOrientationWorld{};               ///< COM-frame orientation at the start of the tick.
        foundation::math::Vector3d DeltaPositionWorld{};     ///< COM displacement since the start of the tick.
        RotationValue DeltaRotationWorld{};                  ///< Rotation since the start of the tick.
        /// Columns of the world inverse inertia at the start of the tick; zero without mass.
        foundation::StaticArray<foundation::math::Vector3d, SPATIAL_AXIS_COUNT> InverseInertiaWorld{};
        float64 InverseMass = 0.0; ///< Reciprocal mass; zero without mass.
        uint32 Parent = 0;         ///< Union-find parent slot while islands are built.
        uint32 Island = 0;         ///< Island of a dynamic body.
        bool IsDynamic = false;    ///< Whether impulses change the body's velocity.
    };

    /// One contact patch prepared for the solver, in serial traversal order.
    struct SolverManifold final
    {
        uint32 Pair = 0;                          ///< Index of the pair in the scratch contact generation.
        uint32 Patch = 0;                         ///< Index of the patch in the scratch contact generation.
        uint32 FirstBody = 0;                     ///< Body slot of the pair's first collider.
        uint32 SecondBody = 0;                    ///< Body slot of the pair's second collider.
        uint32 Island = 0;                        ///< Island the manifold belongs to.
        uint32 FirstPoint = 0;                    ///< Index of the manifold's first solver point.
        uint32 PointCount = 0;                    ///< Solver points of the manifold.
        SurfaceMaterial Mixed{};                  ///< Mixed friction and restitution.
        foundation::math::Vector3d NormalWorld{}; ///< Unit normal from the first body toward the second.
        foundation::StaticArray<foundation::math::Vector3d, 2> TangentsWorld{}; ///< Friction basis.
        bool IsAgainstInfiniteMass = false; ///< One side is static or kinematic: stiffer softness applies.
    };

    /// One contact point prepared for the solver: its normal row and two friction rows.
    struct SolverPoint final
    {
        uint32 ContactPoint = 0;                             ///< Index of the point in the scratch contact generation.
        uint32 Manifold = 0;                                 ///< Traversal index of the point's manifold.
        foundation::math::Vector3d AnchorFirstWorld{};       ///< Contact point relative to the first body's COM.
        foundation::math::Vector3d AnchorSecondWorld{};      ///< Contact point relative to the second body's COM.
        float64 AdjustedSeparationMeters = 0.0;              ///< Separation minus the anchors' offset along the normal.
        float64 NormalMass = 0.0;                            ///< Effective mass of the normal row.
        foundation::StaticArray<float64, 2> TangentMasses{}; ///< Effective masses of the friction rows.
        float64 RelativeNormalSpeed = 0.0;                   ///< Normal relative velocity before the first substep.
        float64 MaxNormalImpulse = 0.0;                      ///< Largest accumulated normal impulse of the tick.
        float64 NormalImpulse = 0.0;                         ///< Accumulated normal impulse.
        foundation::StaticArray<float64, 2> TangentImpulses{};   ///< Accumulated friction impulses.
        float64 AppliedNormalImpulse = 0.0;                      ///< Net normal impulse applied this tick.
        foundation::math::Vector3d AppliedTangentImpulseWorld{}; ///< Net friction impulse applied this tick.
        bool IsWarmStarted = false;      ///< The point began the tick with a nonzero cached impulse.
        bool IsWarmStartClamped = false; ///< Its cached friction impulse was clamped to the current bound.
        bool HasRestitution = false;     ///< It received a restitution impulse.
    };

    /// One island's span of manifolds in traversal order.
    struct IslandRecord final
    {
        uint32 FirstManifold = 0;       ///< Index of the island's first manifold.
        uint32 ManifoldCount = 0;       ///< Manifolds of the island.
        uint32 BodyCount = 0;           ///< Dynamic bodies of the island.
        uint32 ImpactManifoldCount = 0; ///< Manifolds approaching contact without cached support this tick.
    };

    /// Motion of one continuous body during one substep: constant velocity and angular velocity from a start state.
    struct SweepSegment final
    {
        foundation::math::Vector3d StartCenterOfMassWorld{}; ///< COM at the start of the substep.
        RotationValue StartOrientationWorld{};               ///< COM-frame orientation at the start of the substep.
        foundation::math::Vector3d LinearVelocityWorld{};    ///< COM velocity during the substep.
        foundation::math::Vector3d AngularVelocityWorld{};   ///< Angular velocity during the substep.
    };

    /// One surface material entry; entries are sorted by identifier.
    struct MaterialEntry final
    {
        uint32 Material = 0;       ///< Material identifier.
        SurfaceMaterial Surface{}; ///< Its friction and restitution.
    };

    /// One material pair override; entries are sorted by (Lower, Higher).
    struct MaterialPairEntry final
    {
        uint32 Lower = 0;        ///< The smaller identifier.
        uint32 Higher = 0;       ///< The larger identifier.
        SurfaceMaterial Mixed{}; ///< Friction and restitution used between them.
    };

    /// A body's attached colliders: the collision slot of the first and how many follow through Attachment::Next.
    struct ColliderChain final
    {
        uint32 FirstCollider = 0; ///< Collision slot of the first collider.
        uint32 ColliderCount = 0; ///< Colliders in the chain.
    };

    friend class RigidWorldMotion;
    friend class RigidWorldContacts;
    friend class RigidWorldSolver;
    friend class RigidWorldContinuous;
    friend class RigidWorldSensors;
    friend class RigidWorldJoints;
    friend class RigidWorldSleep;
    friend class RigidWorldCheckpoint;

    [[nodiscard]] BodySlot* findLive(BodyHandle body) noexcept;
    [[nodiscard]] const BodySlot* findLive(BodyHandle body) const noexcept;
    [[nodiscard]] Status checkMutable() const noexcept;
    [[nodiscard]] Status checkAdmission(const CommandKey& key, BodyHandle body, MotionType motion) const noexcept;
    [[nodiscard]] Status admit(const PendingCommand& command) noexcept;
    [[nodiscard]] JointSlot* findJoint(JointHandle joint) noexcept;
    [[nodiscard]] Status checkJointAdmission(const CommandKey& key) const noexcept;
    void destroyColliders(ColliderChain chain) noexcept;

    collision::CollisionWorld mCollision;
    collision::GeometryStore* mStoreOrNull = nullptr;
    RigidWorldSettings mSettings{};
    foundation::Array<BodySlot> mBodies;
    foundation::Array<uint32> mFreeBodies; ///< LIFO stack of reusable body slots; its size is the free count.
    foundation::Array<Attachment> mAttachments;
    foundation::Array<PendingCommand> mPending; ///< Sorted by key; the first mPendingCount entries are live.
    foundation::Array<CommandResult> mResults;  ///< The first mResultCount entries are the last tick's results.
    /// The published contacts and the scratch generation; mPublishedContacts indexes the published one.
    foundation::StaticArray<ContactTables, 2> mContactTables{};
    foundation::Array<collision::ColliderHandle> mContactCandidates; ///< Candidate scratch: one per collider slot.
    ContactDiagnostics mContactDiagnostics{};
    foundation::Array<SensorOverlap> mSensorPairs;
    foundation::Array<SensorOverlap> mSensorScratch;
    foundation::Array<SensorEvent> mSensorEvents;
    usize mSensorPairCount = 0;
    usize mSensorEventCount = 0;
    foundation::Array<JointSlot> mJoints;
    foundation::Array<JointState> mJointStates;
    usize mJointStateCount = 0;
    // Detection scratch rebuilt from live joints and due commands, never checkpointed.
    foundation::Array<uint64> mSuppressedBodyPairs;
    usize mSuppressedBodyPairCount = 0;
    foundation::Array<SleepComponent> mSleepComponents;
    foundation::Array<SleepState> mSleepStates;
    usize mSleepStateCount = 0;
    foundation::Array<SolverBody> mSolverBodies;         ///< One per body slot.
    foundation::Array<SolverManifold> mSolverManifolds;  ///< The first mSolverManifoldCount are in traversal order.
    foundation::Array<SolverPoint> mSolverPoints;        ///< The first mSolverPointCount entries are live.
    foundation::Array<IslandRecord> mIslands;            ///< The first mIslandCount entries are live.
    foundation::Array<MaterialEntry> mMaterials;         ///< The first mMaterialCount entries, sorted.
    foundation::Array<MaterialPairEntry> mMaterialPairs; ///< The first mMaterialPairCount entries, sorted.
    SolverDiagnostics mSolverDiagnostics{};
    internal::SolverTrace* mSolverTraceOrNull = nullptr; ///< Opt-in private trace of the serial solver.
    usize mSolverManifoldCount = 0;
    usize mSolverPointCount = 0;
    usize mIslandCount = 0;
    usize mMaterialCount = 0;
    usize mMaterialPairCount = 0;
    /// Substep motion of each continuous body: SubstepCount segments per body, in ContinuousIndex order.
    foundation::Array<SweepSegment> mSweepSegments;
    foundation::Array<SweepState> mSweeps;                         ///< The first mSweepCount are the last tick's.
    foundation::Array<collision::ColliderHandle> mSweepCandidates; ///< Candidate scratch: one per collider slot.
    ContinuousDiagnostics mContinuousDiagnostics{};
    usize mSweepCount = 0;
    usize mContinuousBodyCount = 0;      ///< Live bodies with a continuous mode.
    uint64 mContactTick = 0;             ///< The tick the published contacts were detected for.
    uint32 mPublishedContacts = 0;       ///< Index of the published generation in mContactTables.
    uint32 mContactSettingsRevision = 0; ///< Advanced by every change of the contact settings.
    usize mFreeBodyCount = 0;
    usize mPendingCount = 0;
    usize mPendingHighWater = 0;
    usize mResultCount = 0;
    usize mLiveCount = 0;
    uint64 mOwner = 0;
    uint64 mEpoch = 0;
    uint64 mNextTick = 0;
    WorldPhase mPhase = WorldPhase::Uninitialized;
    FaultReason mFault = FaultReason::None;
    BodyHandle mFaultBody{};
};
} // namespace ludus::physics::rigid
