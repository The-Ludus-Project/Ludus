#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/animation/clip_player.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/pointer.hpp>

namespace ludus::animation
{
/// Admission ceilings for the scalar, single-region executor.
inline constexpr foundation::usize MAX_PLAN_STATES = 64;
inline constexpr foundation::usize MAX_PLAN_TRANSITIONS = 256; ///< Maximum authored edges.
inline constexpr foundation::usize MAX_PLAN_LAYERS = 128;      ///< Total operations across leaves.
inline constexpr foundation::usize MAX_PLAN_PLAYERS = 32;      ///< Distinct clip bindings.
inline constexpr foundation::usize MAX_PLAN_EVENTS = 4096;     ///< Event slots per frame.
inline constexpr foundation::usize DEFAULT_PLAN_EVENTS = 64;   ///< Default event budget per frame.

/// Rest, committed output, candidate and one interrupted fade snapshot.
inline constexpr foundation::usize PLAN_FIXED_POSES = 4;
/// Worst case with every layer binding an explicit additive reference.
inline constexpr foundation::usize MAX_PLAN_POSES = PLAN_FIXED_POSES + MAX_PLAN_PLAYERS + MAX_PLAN_LAYERS;

/// A stable player slot. Repeated references share one clock and one sample.
struct PosePlayer final
{
    foundation::uint64 Id = 0;            ///< Nonzero clip instance identity, unique within the plan.
    foundation::float64 StartSeconds = 0; ///< Clip-local position on activation.
    foundation::float64 Rate = 1;         ///< Finite signed playback rate.
};

/// One explicit joint or subtree write in an ordered mask.
struct PoseMaskEntry final
{
    foundation::uint64 JointId = 0;        ///< Stable skeleton joint identity.
    foundation::float32 Weight = 1;        ///< Multiplier in [0,1].
    bool ShouldIncludeDescendants = false; ///< Also assign all descendants when true.
};

/// State-local operations in evaluation order.
enum class PoseOperation : foundation::uint8
{
    Base,     ///< Normalized per-joint blend of the leading base layers, falling back to rest.
    Override, ///< Interpolate the current local pose toward this sample.
    AddLocal, ///< Apply the sample relative to rest or a chosen clip frame.
};

/// A named instruction in a leaf's local-pose stack.
struct PoseLayer final
{
    foundation::uint64 Id = 0;                     ///< Unique nonzero author node ID.
    foundation::uint64 PlayerId = 0;               ///< Shared sample operand.
    PoseOperation Operation = PoseOperation::Base; ///< All base layers must precede other operations.
    foundation::float32 Weight = 1;                ///< Finite value in [0,1].
    /// Empty selects all. Otherwise start at zero, last write wins.
    foundation::BorrowedView<const PoseMaskEntry> Mask{nullptr, 0};
    /// For AddLocal, use a fixed frame of this player's clip. Zero selects rest.
    foundation::uint64 ReferencePlayerId = 0;
    foundation::float64 ReferenceSeconds = 0; ///< Reference time within the clip when enabled.
};

/// An authored state. Parents precede children. Only leaves own layers.
struct PoseState final
{
    foundation::uint64 Id = 0;       ///< Unique nonzero authored state ID.
    foundation::uint64 ParentId = 0; ///< Zero for a top-level state.
    /// Empty for branches, nonempty for leaves.
    foundation::BorrowedView<const PoseLayer> Layers{nullptr, 0};
    foundation::uint64 RootPlayerId = 0; ///< Participating base player owning motion, or zero for motor control.
};

/// One boolean game input and a minimum time in the source state gate a transition.
struct PoseTransition final
{
    foundation::uint64 Id = 0;               ///< Stable nonzero identity. Smaller wins equal priority.
    foundation::uint64 FromId = 0;           ///< Active ancestor or leaf. Shallower overrides win.
    foundation::uint64 ToId = 0;             ///< Destination leaf outside the source subtree.
    foundation::usize InputIndex = 0;        ///< Required true flag in the tick snapshot.
    foundation::uint32 Priority = 0;         ///< Smaller wins within a source.
    foundation::float64 ExitSeconds = 0;     ///< Nonnegative minimum elapsed simulation time at tick start.
    foundation::float64 DurationSeconds = 0; ///< Nonnegative linear crossfade duration. Zero switches immediately.
};

/// Borrowed authoring data, consumed synchronously at compilation.
struct PoseProgram final
{
    /// Same order as the clip bindings.
    foundation::BorrowedView<const PosePlayer> Players{nullptr, 0};
    /// Parent-first forest under an implicit root.
    foundation::BorrowedView<const PoseState> States{nullptr, 0};
    /// One winning transition per tick.
    foundation::BorrowedView<const PoseTransition> Transitions{nullptr, 0};
    foundation::uint64 InitialId = 0;                      ///< Initial leaf.
    foundation::usize InputCount = 0;                      ///< Exact flag count required per tick.
    foundation::usize EventCapacity = DEFAULT_PLAN_EVENTS; ///< Total destination events and per-source traversal bound.
    foundation::usize MaxPoseBuffers = MAX_PLAN_POSES;     ///< Reject excess dense buffers before allocation.
};

/// First invalid authored field, for repair before retrying compilation.
enum class PoseField : foundation::uint8
{
    None,            ///< No authored error.
    Limits,          ///< Check table sizes, view validity and event capacity.
    Player,          ///< Check ID, clip order, compatibility and activation settings.
    State,           ///< Check unique ID, parent order, leaf layers, root owner and reachability.
    Layer,           ///< Check node ID, sample, weight, operation order and reference time.
    Mask,            ///< Check joint ID and weight.
    Transition,      ///< Check ID, endpoints, input slot and zero-time cycles.
    ExitSeconds,     ///< Supply a finite nonnegative exit time.
    DurationSeconds, ///< Supply a finite nonnegative fade duration.
};

/// Identifies an offending author record, including an invalid transition.
struct PoseDiagnostic final
{
    PoseField Field = PoseField::None; ///< Field to repair.
    foundation::uint64 Id = 0;         ///< Authored record ID, or zero for a table error.
};

/// Published instruction mapping and sample buffer operand.
struct PoseInstruction final
{
    foundation::uint64 StateId = 0;                ///< Owning leaf.
    foundation::uint64 LayerId = 0;                ///< Authored operation.
    foundation::usize PlayerIndex = 0;             ///< Index into the player and clip tables.
    PoseOperation Operation = PoseOperation::Base; ///< Local-pose operation.
};

/// Reserved resources for the compiled plan, independent of the current tick.
struct PosePlanCapacity final
{
    foundation::usize PoseBuffers = 0; ///< Dense poses, including sample and fixed reference storage.
    foundation::usize ScratchBytes =
        0; ///< Payload bytes of all dense transforms and event buffers, excluding metadata.
    foundation::usize ActivePlayers = 0; ///< Upper bound on simultaneous players, including an overlapping fade.
};

/// Snapshot of a tick. Views borrow the frame and must not outlive it.
struct PoseTrace final
{
    /// Active ancestors through leaf.
    foundation::BorrowedView<const foundation::uint64> Path{nullptr, 0};
    /// Leaf upward, excluding the common ancestor.
    foundation::BorrowedView<const foundation::uint64> Exited{nullptr, 0};
    /// Downward from the first new state.
    foundation::BorrowedView<const foundation::uint64> Entered{nullptr, 0};
    /// All slots in program order, including inactive ones.
    foundation::BorrowedView<const ClipPlayer> Players{nullptr, 0};
    /// Destination crossings in player order.
    foundation::BorrowedView<const ClipEvent> Events{nullptr, 0};
    foundation::uint64 RootPlayerId = 0;       ///< Destination motion owner. Zero denotes motor control.
    RootTransform RootDelta{};                 ///< Destination owner's request, independent of fade.
    foundation::uint64 TransitionId = 0;       ///< Winner on this tick, zero otherwise.
    foundation::float32 DestinationWeight = 1; ///< End-of-tick fade fraction.
    foundation::usize RotationFallbacks = 0;   ///< Degenerate base rotations replaced by rest.
};

namespace detail
{
struct PosePlanStorage;
}

/// Single-owner, move-only compiled plan, player state and reusable scratch. No thread affinity.
/// Stage on one thread, inspect the candidate, then commit after the enclosing simulation accepts it.
class PosePlan final
{
public:
    PosePlan() noexcept;                            ///< Empty until compilation succeeds.
    ~PosePlan() noexcept;                           ///< Release all compiled and runtime storage.
    PosePlan(PosePlan&& other) noexcept;            ///< Transfer ownership and empty the source.
    PosePlan& operator=(PosePlan&& other) noexcept; ///< Replace with the source's storage.
    PosePlan(const PosePlan&) = delete;             ///< Instances have independent playback.
    PosePlan& operator=(const PosePlan&) = delete;  ///< No implicit duplication of scratch.

    /// Compile and bind one clip per player. All views and assets may be released after the call.
    /// Returns Success or an admission/allocation failure. Failure preserves this plan and reports
    /// the invalid field in outDiagnostic when the author can fix it. Success starts at rest.
    [[nodiscard]] AnimationStatus TryCompile(const Skeleton& skeleton,
                                             foundation::BorrowedView<const Clip> clips,
                                             const PoseProgram& program,
                                             PoseDiagnostic& outDiagnostic) noexcept;

    /// Stage one finite nonnegative simulation interval using the same clip generations and one
    /// immutable flag snapshot. Replaces any prior candidate, never the committed tick. No allocation.
    /// Returns Success, InvalidArgument, IncompatibleClip, EventCapacityExceeded or a numeric failure.
    [[nodiscard]] AnimationStatus TryStage(foundation::BorrowedView<const Clip> clips,
                                           foundation::BorrowedView<const bool> inputs,
                                           foundation::float64 deltaSeconds) noexcept;
    /// Publish one successful stage. Returns false without a candidate. No allocation.
    [[nodiscard]] bool Commit() noexcept;
    /// Borrow the staged pose until the next stage, commit, successful compile, move or destruction.
    /// Null if no candidate is available.
    [[nodiscard]] const LocalPose* GetCandidateOrNull() const noexcept;
    /// Borrow the committed pose until commit, successful compile, move or destruction. Null before compilation.
    [[nodiscard]] const LocalPose* GetPoseOrNull() const noexcept;
    /// Last committed trace. Empty before compilation. Same lifetime as the committed pose.
    [[nodiscard]] PoseTrace GetTrace() const noexcept;
    /// Linear operations in authored order, borrowed until successful compile, move or destruction.
    [[nodiscard]] foundation::BorrowedView<const PoseInstruction> GetInstructions() const noexcept;
    /// Resource bounds for this instance, zero before compilation.
    [[nodiscard]] PosePlanCapacity GetCapacity() const noexcept;

private:
    foundation::UniquePtr<detail::PosePlanStorage> mStorage;
};
} // namespace ludus::animation
