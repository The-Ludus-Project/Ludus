#pragma once

// RV2 dependency scheduling for project render variables. The design is in
// docs/architecture/render-graph-authoring.md#dependency-tracking and the host contract in
// docs/development/render-graph-authoring.md#schedule-operations-from-changes-and-render-events.

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/containers/static_bit_set.hpp>

#include <ludus/runtime/render_variables/storage.hpp>

namespace ludus::runtime::variables
{
using foundation::BorrowedView;
using foundation::uint8;

/// Operations in one compiled plan, matching the sidecar's 64 attachments.
inline constexpr usize MAX_OPERATIONS = 64;
/// Watched sources and variable slots in one compiled plan.
inline constexpr usize MAX_CHANNELS = 128;
/// Channel references across all operations: inputs, previous reads and outputs.
inline constexpr usize MAX_REFERENCES = 1024;
/// Outputs of one operation. Publish reports changes as one bit per output.
inline constexpr usize MAX_OUTPUTS = 64;
/// Concurrently running worker jobs in one schedule.
inline constexpr usize MAX_JOBS = 4;
/// Views with a prepared render in one schedule.
inline constexpr usize MAX_VIEWS = 8;

/// When an operation runs. Matches the sidecar cadence of a compiled operation.
enum class Trigger : uint8
{
    /// Once after activation, before the first presentation.
    Activated,
    /// First use, then once per committed change of a watched input.
    InputsChanged,
    /// Every presentation, after derived values are current.
    HostFrame,
    /// Once per scheduled view and logical render, before encoding.
    BeforeRender,
    /// Once per completed render of a prepared view.
    Completion,
    /// Only on an explicit Run request.
    RunOnce,
};

/// Selects every operation of a phase. Bit i names the operation at plan position i.
inline constexpr uint64 ALL_OPERATIONS = ~uint64{0};
static_assert(ALL_OPERATIONS >> (MAX_OPERATIONS - 1) != 0);

/// Number of Trigger values.
inline constexpr usize TRIGGER_COUNT = 6;

/// Why the schedule asked an operation to evaluate.
enum class Reason : uint8
{
    /// The operation had no accepted result in this activation.
    FirstUse,
    /// The host requested Run or Refresh.
    ExplicitRun,
    /// A watched input published a new version.
    Changed,
    /// A HostFrame operation for one presentation.
    Presentation,
    /// A BeforeRender operation for one view and render.
    Render,
    /// A Completion operation for one finished render.
    Completion,
};

/// Number of Reason values.
inline constexpr usize REASON_COUNT = 6;

/// One compiled operation. Ranges index Plan::References.
struct Operation final
{
    /// Phase or event that runs the operation.
    Trigger When = Trigger::InputsChanged;
    /// First current-version input. Any new version marks the operation dirty.
    uint32 FirstInput = 0;
    /// Number of current-version inputs.
    uint32 InputCount = 0;
    /// First prior-version feedback read. These never mark the operation dirty.
    uint32 FirstPrevious = 0;
    /// Number of prior-version feedback reads.
    uint32 PreviousCount = 0;
    /// First output channel. Each channel has at most one writer in the plan.
    uint32 FirstOutput = 0;
    /// Number of output channels, at most MAX_OUTPUTS.
    uint32 OutputCount = 0;
};

/// Compiled dependency plan. Borrowed: keep the tables alive while a schedule uses them.
/// The generated variable header supplies MakePlan(); Activate checks every table.
struct Plan final
{
    /// Operations in stable topological order. A producer precedes its consumers.
    BorrowedView<const Operation> Operations;
    /// Channel indices referenced by the operation ranges.
    BorrowedView<const uint32> References;
    /// ChannelCount + 1 offsets into Dependents.
    BorrowedView<const uint32> DependentStart;
    /// Reverse edges: for each channel, the ascending positions of operations reading its current version.
    BorrowedView<const uint32> Dependents;
    /// Number of watched sources and variable slots.
    uint32 ChannelCount = 0;
};

/// Identity of one evaluation, kept by a worker job until it reports completion.
struct Ticket final
{
    /// Plan position of the operation.
    uint32 Operation = 0;
    /// Schedule-issued nonzero identity, increasing across activations.
    uint64 Run = 0;
};

/// One evaluation request with its frozen read set.
struct Invocation final
{
    /// Plan position of the operation.
    uint32 Operation = 0;
    /// Why the operation runs.
    Reason Why = Reason::FirstUse;
    /// Schedule-issued nonzero identity, increasing across activations.
    uint64 Run = 0;
    /// View for Render and Completion, otherwise zero.
    uint64 View = 0;
    /// Render serial for Render and Completion, otherwise zero.
    uint64 Render = 0;
    /// Versions of the current inputs followed by the previous reads, in plan order.
    /// A previous read names the newest version published before this run. Valid during Evaluate only.
    BorrowedView<const uint64> Versions;
    /// Whether the evaluator may start a worker job instead of finishing now.
    bool CanDefer = false;
};

/// Evaluator answer for one invocation.
enum class Outcome : uint8
{
    /// Outputs are staged. The schedule calls Publish or Discard before returning.
    Staged,
    /// One bounded worker job started. Report it with Schedule::Complete on the owner thread.
    Deferred,
    /// The evaluator would start a job but CanDefer is false. Nothing staged; try at a later boundary.
    Busy,
    /// Evaluation failed. Nothing staged.
    Failed,
};

/// Project provider adapter: built-in operations, project C++ or Luau. Called on the owner thread only.
/// Evaluate reads exactly the frozen versions and stages outputs without publishing them.
class Evaluator
{
public:
    /// Evaluate or start a job for one operation. Never block on a worker.
    [[nodiscard]] virtual Outcome Evaluate(const Invocation& invocation) noexcept = 0;
    /// Publish all staged outputs of one evaluation together. Set bit i of outChanged when output i
    /// holds a different typed value. Returning false rejects the whole result and publishes nothing.
    [[nodiscard]] virtual bool Publish(Ticket ticket, uint64& outChanged) noexcept = 0;
    /// Drop staged outputs, or ask a running job to stop. Never block on the job.
    virtual void Discard(Ticket ticket) noexcept = 0;

protected:
    /// Owned and destroyed by the host, never through this interface.
    ~Evaluator() = default;
};

/// Result of a schedule request.
enum class Progress : uint8
{
    /// The boundary's operations published or were already current.
    Ready,
    /// A required producer is running. Keep the last complete view and its identity.
    Pending,
    /// A required input was removed or its producer failed. Rebind, Retry or edit the input.
    Blocked,
    /// A repeated render of the current execution. Reuse its frozen inputs without evaluating.
    Reused,
    /// Late, out-of-order or cancelled identity. Nothing changed.
    Stale,
    /// Unknown operation or channel, or a host write to a produced channel.
    Denied,
    /// Views or jobs are exhausted. Retry after work completes.
    Capacity,
    /// The plan tables are inconsistent. Regenerate the variable header.
    InvalidPlan,
    /// No active plan.
    Inactive,
    /// Called from an evaluator callback. Return from the callback first.
    Busy,
};

/// Evaluation and propagation counters since Activate.
struct Counters final
{
    /// Evaluate calls per Reason.
    foundation::StaticArray<uint64, REASON_COUNT> Evaluations{};
    /// Accepted results, including unchanged ones.
    uint64 Published = 0;
    /// Accepted results that changed no output.
    uint64 Unchanged = 0;
    /// Dirty operations whose read versions matched their last result.
    uint64 Skipped = 0;
    /// Operations held back by an unavailable or pending input.
    uint64 Blocked = 0;
    /// Results discarded because an input changed or the run was cancelled.
    uint64 Stale = 0;
    /// Failed evaluations, rejected publications and cancellations.
    uint64 Failed = 0;
    /// Jobs started.
    uint64 Deferred = 0;
    /// Repeated renders served from frozen inputs.
    uint64 Reused = 0;
    /// Operations examined during propagation. Zero on a clean boundary.
    uint64 Visited = 0;
};

/// Single-owner dependency scheduler for one activation (one session, target and graph instance).
/// Fixed storage, no allocation. Versions are per channel. A value is per scope instance in
/// Column storage owned by the evaluator. The schedule never waits for a worker: the owner
/// thread reports job completion between frames.
class Schedule final
{
public:
    /// Validate and adopt a plan. Retires the previous activation first. Evaluates nothing.
    [[nodiscard]] Progress Activate(const Plan& plan, Evaluator& inoutEvaluator) noexcept;
    /// Commit one batch of source changes. Evaluation waits for the next boundary, so
    /// repeated changes before it coalesce. Produced channels are Denied, with no effect.
    [[nodiscard]] Progress Change(BorrowedView<const uint32> channels) noexcept;
    /// A required source was deleted. Consumers block until Restore.
    [[nodiscard]] Progress Remove(uint32 channel) noexcept;
    /// Rebind a removed source with a new version.
    [[nodiscard]] Progress Restore(uint32 channel) noexcept;
    /// Presentation boundary: first use, coalesced changes, then HostFrame operations.
    /// Frame serials increase. A repeated or older frame is Stale.
    [[nodiscard]] Progress Present(uint64 frame) noexcept;
    /// Prepare one view's logical render. Never waits. Pending and Blocked do not admit the
    /// render, so the host may repeat the serial. A repeated admitted serial is Reused.
    [[nodiscard]] Progress Prepare(uint64 view, uint64 render) noexcept;
    /// Forget a destroyed view so its slot can serve another view. Unknown views are Stale.
    [[nodiscard]] Progress CloseView(uint64 view) noexcept;
    /// Run Completion operations once for the view's last admitted render.
    /// @param view View whose render finished.
    /// @param render Serial that Prepare admitted for that view.
    /// @param operations Bit i runs the Completion operation at plan position i. A host leaves out an
    /// operation whose result is not due. Its outputs keep their last state and version.
    [[nodiscard]] Progress Finish(uint64 view, uint64 render, uint64 operations = ALL_OPERATIONS) noexcept;
    /// Let the view's last admitted render finish once more, for a further sample of one accumulation.
    /// Runs nothing. Another render is Stale.
    [[nodiscard]] Progress Reopen(uint64 view, uint64 render) noexcept;
    /// Explicitly evaluate an Activated, InputsChanged or RunOnce operation now, even when current.
    /// A running operation answers Pending, so duplicate requests start nothing.
    [[nodiscard]] Progress Run(uint32 operation) noexcept;
    /// Evaluate a derived operation at the next boundary even if its inputs are unchanged.
    [[nodiscard]] Progress Refresh(uint32 operation) noexcept;
    /// Report a finished job on the owner thread. Publishes only if run is current and every
    /// input version still matches; otherwise discards it and keeps the newest revision dirty.
    [[nodiscard]] Progress Complete(Ticket ticket, bool isSuccess) noexcept;
    /// Cancel a running job. The outputs fail until Retry, Run or a new input version.
    [[nodiscard]] Progress Cancel(uint32 operation) noexcept;
    /// Evaluate a failed or cancelled operation again at the next boundary.
    [[nodiscard]] Progress Retry(uint32 operation) noexcept;
    /// Discard running jobs and end the activation. Later completions are Stale.
    void Retire() noexcept;

    /// State and version of one channel. Denied for a removed source or an unknown channel.
    [[nodiscard]] State GetState(uint32 channel, uint64& outVersion) const noexcept;
    /// Counters since Activate.
    [[nodiscard]] LUDUS_INLINE const Counters& GetCounters() const noexcept
    {
        return mCounters;
    }

private:
    /// @cond INTERNAL
    using Mask = foundation::StaticBitSet<MAX_OPERATIONS>;

    struct Channel final
    {
        uint64 Version = 0;
        State Status = State::Unset;
        uint32 Writer = 0;
        bool HasWriter = false;
    };

    struct Job final
    {
        uint64 Run = 0;
        Reason Why = Reason::FirstUse;
    };

    struct ViewState final
    {
        uint64 View = 0;
        uint64 Render = 0;
        uint64 Finished = 0;
    };

    [[nodiscard]] bool checkPlan(const Plan& plan) noexcept;
    [[nodiscard]] bool isKnown(uint32 operation) const noexcept;
    [[nodiscard]] Progress getInputs(uint32 operation) const noexcept;
    [[nodiscard]] bool isCurrent(uint32 operation) const noexcept;
    [[nodiscard]] Progress start(uint32 operation, Reason why, uint64 view, uint64 render, bool canDefer) noexcept;
    [[nodiscard]] Progress publish(uint32 operation, uint64 run) noexcept;
    void fail(uint32 operation, State status) noexcept;
    void touch(uint32 channel) noexcept;
    void setOutputs(uint32 operation, State status) noexcept;
    void propagate() noexcept;
    [[nodiscard]] Progress runPhase(Trigger trigger, uint64 selection, Reason why, uint64 view, uint64 render) noexcept;

    Plan mPlan;
    Evaluator* mEvaluatorOrNull = nullptr;
    foundation::StaticArray<Channel, MAX_CHANNELS> mChannels{};
    /// Versions read by the last accepted or failed evaluation, per reference.
    foundation::StaticArray<uint64, MAX_REFERENCES> mSeen{};
    /// Versions frozen at the start of the newest evaluation, per reference.
    foundation::StaticArray<uint64, MAX_REFERENCES> mStarted{};
    /// Contiguous read set passed to Evaluate.
    foundation::StaticArray<uint64, MAX_REFERENCES> mScratch{};
    foundation::StaticArray<Job, MAX_OPERATIONS> mJobs{};
    foundation::StaticArray<ViewState, MAX_VIEWS> mViews{};
    foundation::StaticArray<Mask, TRIGGER_COUNT> mTriggers{};
    Mask mDirty;
    Mask mForced;
    Mask mHasResult;
    Mask mHasFailed;
    Mask mIsRunning;
    Counters mCounters;
    uint64 mLastRun = 0;
    uint64 mLastFrame = 0;
    usize mJobCount = 0;
    bool mIsBusy = false;
    /// @endcond
};
} // namespace ludus::runtime::variables
