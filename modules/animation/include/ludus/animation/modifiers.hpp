#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/animation/clip.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

namespace ludus::animation
{
/// Native scalar pipeline limits, per instance.
inline constexpr foundation::usize MAX_MODIFIERS = 32;
inline constexpr foundation::usize MAX_MODIFIER_SLOTS = 8;   ///< Joint or curve slots per operation.
inline constexpr foundation::usize MAX_MODIFIER_BYTES = 128; ///< Per operation, separately for state and scratch.
inline constexpr foundation::usize MAX_POSE_CURVES = 64;     ///< Scalar channels per frame.

/// Execution order within one accepted game update.
enum class ModifierStage : foundation::uint8
{
    BeforeConstraints, ///< For example, one accepted pelvis adjustment.
    Constraints,       ///< Ordered contact, aim and reach operations.
    AfterConstraints,  ///< Corrections consuming solved joints.
    Extract,           ///< Read-only pose inspection.
};

/// How an operation consumes a prior write to the same slot.
enum class SharedWrite : foundation::uint8
{
    Reject,  ///< Reject undeclared overlaps at preparation.
    Ordered, ///< Apply on top of earlier results.
    Yield,   ///< Measure the lower-priority aim or reach without changing the shared chain.
};

/// Single-pass solutions are successful evaluations even when the goal is infeasible.
enum class SolveResult : foundation::uint8
{
    Reached,          ///< Within the scalar solver tolerance or a successful game operation.
    Limited,          ///< Weight or an angular, priority or soft limit restricted the solve.
    Unreachable,      ///< Target outside the rigid limb's reach.
    Degenerate,       ///< Coincident aim or zero-length bone. Keep the input.
    UnsupportedScale, ///< Non-unit scale on the chain or an ancestor. Keep the input.
    Inactive,         ///< No active contact or target.
};

/// Fixed-step contact history, independent of presentation frequency.
enum class ContactPhase : foundation::uint8
{
    Free,      ///< No retained support.
    Planting,  ///< Blending toward a captured anchor.
    Planted,   ///< Full support until release.
    Releasing, ///< Blending back to the authored pose.
};

/// Result after blending, in package length units and radians.
struct ModifierReport final
{
    foundation::uint64 Id = 0;                 ///< Descriptor identity.
    SolveResult Result = SolveResult::Reached; ///< Outcome of this operation.
    foundation::float32 PositionError = 0;     ///< End point or sole distance.
    foundation::float32 AngleError = 0;        ///< Forward, end rotation or sole normal error.
    foundation::float32 RollError = 0;         ///< Aim up-vector residual about the aligned ray in radians.
    foundation::float32 Swivel = 0;            ///< Selected bend plane angle from the projected reference.
    foundation::uint32 Iterations = 0;         ///< Zero for pass-through, one for an analytic solve.
    ContactPhase Phase = ContactPhase::Free;   ///< Contact state at tick end.
    foundation::float32 Support = 0;           ///< Ramp fraction before constraint weight.
    foundation::math::Vector3 AnchorWorld{};   ///< Captured point while supported.
};

/// A copied game query. Static ground uses identity PlatformToWorld and platform ID zero.
struct ContactQuery final
{
    bool HasHit = false;                            ///< Missing hits release the prior anchor.
    foundation::uint64 Tick = 0;                    ///< Must equal the simulation tick.
    foundation::uint64 PlatformId = 0;              ///< Stable surface owner.
    foundation::uint64 Generation = 0;              ///< Changes on replacement.
    RootTransform PlatformToWorld{};                ///< Current accepted rigid transform.
    foundation::math::Vector3 PointWorld{};         ///< Surface point for initial capture.
    foundation::math::Vector3 NormalWorld{0, 1, 0}; ///< Unit outward normal at capture.
    foundation::float32 Window = 0;                 ///< Authored support weight in [0,1].
    foundation::float32 RelativeSpeed = 0;          ///< Absolute slip speed in package units per second.
};

/// Copied input for one descriptor. World coordinates use the tick's accepted origin.
struct ModifierInput final
{
    foundation::uint64 Schema = 0;                               ///< Must match the prepared descriptor.
    foundation::float32 Weight = 1;                              ///< Local correction fraction in [0,1].
    RootTransform TargetWorld{};                                 ///< Aim point or wrist/ankle frame.
    foundation::math::Vector3 PoleWorld{0, 0, 1};                ///< Preferred bend direction, or desired up for aim.
    foundation::float32 MinimumSwivel = -foundation::math::kPiF; ///< Direction-specific lower limit in radians.
    foundation::float32 MaximumSwivel = foundation::math::kPiF;  ///< Upper limit in radians.
    ContactQuery Query{};                                        ///< Owned support sample.
};

/// Game-supplied simulation clock and accepted actor motion.
struct ModifierTick final
{
    foundation::uint64 Tick = 0;      ///< Strictly increasing between resets.
    foundation::float32 Seconds = 0;  ///< Positive fixed-step duration.
    RootTransform ComponentToWorld{}; ///< Rigid character frame after movement.
    bool ShouldReset = false;         ///< Clear history before teleport, seek, correction or LOD change.
};

/// A joint or curve binding. Every listed slot is readable.
struct ModifierSlot final
{
    foundation::uint32 Index = 0; ///< Dense skeleton or curve index.
    bool CanWrite = false;        ///< Permit local TRS or scalar replacement.
};

/// Snapshot of one declared joint at operation entry.
struct ModifierJoint final
{
    foundation::math::TransformTRS Local{}; ///< Candidate local value, checked on return.
    foundation::math::Affine3 Component{};  ///< Input FK when requested. Edits here have no effect.
};

/// Callback-local views in descriptor order. Never retain a view beyond the callback.
struct GameModifierContext final
{
    ModifierTick Tick{};                                              ///< Copied clock and frame.
    ModifierInput Input{};                                            ///< Copied typed game parameters.
    foundation::BorrowedView<ModifierJoint> Joints{nullptr, 0};       ///< Local candidate slots.
    foundation::BorrowedView<foundation::float32> Curves{nullptr, 0}; ///< Candidate scalar slots.
    foundation::BorrowedView<foundation::uint8> State{nullptr,
                                                      0}; ///< Zero on first use or reset, committed transactionally.
    foundation::BorrowedView<foundation::uint8> Scratch{nullptr, 0}; ///< Zeroed transient workspace.
};

/// Pure worker entry. No allocation, external mutation, I/O or queries. Failure rejects the staged tick.
using GameModifier = AnimationStatus (*)(GameModifierContext) noexcept;

/// Built-in solvers and the native extension share one ordered program.
enum class ModifierKind : foundation::uint8
{
    Game,    ///< Invoke the supplied function.
    Aim,     ///< One writable joint.
    TwoBone, ///< Writable root, middle and tip in direct hierarchy order.
    Contact, ///< Same three slots, plus a moving support query.
};

/// Immutable rig parameters. Directions are unit vectors. Angles are radians, distances use package units.
struct SolverSettings final
{
    foundation::math::Vector3 ForwardLocal{1, 0, 0};         ///< Aim axis.
    foundation::math::Vector3 UpLocal{0, 1, 0};              ///< Perpendicular aim up or sole normal.
    foundation::math::Vector3 OffsetLocal{};                 ///< Aim pivot offset or sole point from ankle.
    foundation::math::Vector3 ReferenceParent{0, 0, 1};      ///< Zero swivel in the chain root's parent frame.
    foundation::float32 SwingLimit = foundation::math::kPiF; ///< Maximum aim swing or sole tilt from input FK.
    foundation::float32 TwistLimit = foundation::math::kPiF; ///< Maximum roll after aim swing.
    foundation::float32 SoftDistance = 0;                    ///< Extension easing band inside maximum reach.
    foundation::float32 RampSeconds = 0;                     ///< Time for a full contact ramp. Zero snaps.
    foundation::float32 CaptureSpeed = 1;                    ///< Maximum slip speed to plant.
    foundation::float32 ReachSlack = 0;                      ///< Extra distance allowed before releasing.
    bool ShouldOrientTip = false; ///< Match target rotation for TwoBone. Contacts always orient.
};

/// Program record copied by TryPrepare. Stage and list order declare dependencies.
struct PoseModifier final
{
    foundation::uint64 Id = 0;                                       ///< Unique nonzero instance ID.
    ModifierStage Stage = ModifierStage::Constraints;                ///< Must be nondecreasing.
    ModifierKind Kind = ModifierKind::Game;                          ///< Determines required slots.
    SharedWrite Overlap = SharedWrite::Reject;                       ///< Explicit shared-write policy.
    foundation::BorrowedView<const ModifierSlot> Joints{nullptr, 0}; ///< Ordered joint reads and writes.
    foundation::BorrowedView<const ModifierSlot> Curves{nullptr, 0}; ///< Ordered curve reads and writes.
    SolverSettings Settings{};                                       ///< Built-in constraint parameters.
    foundation::uint64 Schema = 0;                                   ///< Expected input schema identifier.
    GameModifier FunctionOrNull = nullptr; ///< Required only for game callbacks. Code must outlive the pipeline.
    foundation::usize StateBytes = 0;      ///< Persistent game bytes.
    foundation::usize ScratchBytes = 0;    ///< Per-call game workspace.
    bool ShouldReadComponent = false;      ///< Request current affine FK for game slots.
};

namespace detail
{
struct ModifierStorage;
}

/// Single-owner simulation pipeline. One instance per evaluation domain, no thread affinity.
class ModifierPipeline final
{
public:
    ModifierPipeline() noexcept;                                    ///< Empty, no allocation.
    ~ModifierPipeline() noexcept;                                   ///< Release pose and scratch storage.
    ModifierPipeline(ModifierPipeline&& other) noexcept;            ///< Transfer the instance.
    ModifierPipeline& operator=(ModifierPipeline&& other) noexcept; ///< Replace this instance.
    ModifierPipeline(const ModifierPipeline&) = delete;             ///< History is exclusive.
    ModifierPipeline& operator=(const ModifierPipeline&) = delete;  ///< No shared scratch.

    /// Validate and reserve both frames. Failure preserves the prior program. No input views are retained.
    [[nodiscard]] AnimationStatus TryPrepare(const Skeleton& skeleton,
                                             foundation::BorrowedView<const PoseModifier> program,
                                             foundation::usize curveCount = 0) noexcept;
    /// Stage fresh authored locals, one input per operation and all curves. No allocation.
    /// Invalid data, callback or FK failure discards the candidate and preserves all committed state.
    [[nodiscard]] AnimationStatus TryStage(const Skeleton& skeleton,
                                           const LocalPose& authored,
                                           const ModifierTick& tick,
                                           foundation::BorrowedView<const ModifierInput> inputs,
                                           foundation::BorrowedView<const foundation::float32> curves = {}) noexcept;
    /// Candidate FK for same-tick gameplay, empty without a successful stage. Borrow until the
    /// next stage, commit, successful preparation, move or destruction.
    [[nodiscard]] foundation::BorrowedView<const foundation::math::Affine3> GetCandidateJoints() const noexcept;
    /// Staged curve values with the same lifetime as GetCandidateJoints.
    [[nodiscard]] foundation::BorrowedView<const foundation::float32> GetCandidateCurves() const noexcept;
    /// Accept one successful stage, returning false without a candidate.
    [[nodiscard]] bool Commit() noexcept;
    /// Last accepted pose or null before commit. Borrow until commit, reprepare, move or destruction.
    [[nodiscard]] const LocalPose* GetPoseOrNull() const noexcept;
    /// Reports in evaluation order. Empty before commit. Same lifetime as the pose.
    [[nodiscard]] foundation::BorrowedView<const ModifierReport> GetReports() const noexcept;
    /// Committed scalar channels. Empty before commit. Same lifetime as the pose.
    [[nodiscard]] foundation::BorrowedView<const foundation::float32> GetCurves() const noexcept;

private:
    foundation::UniquePtr<detail::ModifierStorage> mStorage;
};
} // namespace ludus::animation
