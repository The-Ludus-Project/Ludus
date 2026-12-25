#pragma once

// Host-side values and scheduling for one accepted plan. The Editor drives a preview worker through
// it and a player drives its statically registered callbacks through the same code, so both paths
// share evaluation order, publication and validation.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>

#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/containers/static_bit_set.hpp>

#include <ludus/runtime/render_callbacks/callback.hpp>
#include <ludus/runtime/render_callbacks/protocol.hpp>
#include <ludus/runtime/render_callbacks/registry.hpp>
#include <ludus/runtime/render_callbacks/value_codec.hpp>
#include <ludus/runtime/render_variables/schedule.hpp>

namespace ludus::runtime::render_callbacks
{
/// Variables in one plan, matching the sidecar limit.
inline constexpr usize MAX_SLOTS = 64;
/// Channel table entry of a watched source, which has no stored value.
inline constexpr uint32 NO_SLOT = ~uint32{0};

/// One variable's packed storage. Ranges index the other plan tables.
struct SlotPlan final
{
    /// Identity of ID, type, unit and scope. Equal contracts keep a produced value across a reload.
    uint64 Contract = 0;
    /// First byte in the packed value table.
    uint32 Offset = 0;
    /// Packed size.
    uint32 Bytes = 0;
    /// First layout node.
    uint32 FirstNode = 0;
    /// Number of layout nodes.
    uint32 NodeCount = 0;
    /// Whether Defaults holds an authored value.
    bool HasDefault = false;
    /// Whether Bounds holds an inclusive minimum and maximum, each of Bytes size.
    bool HasBounds = false;
    /// First byte in the bounds table.
    uint32 BoundsOffset = 0;
    /// Slot whose finished result this one takes over after each completed render, otherwise NO_SLOT.
    uint32 CarryFrom = NO_SLOT;
    /// Whether a missing result restores the default. Otherwise the last value stays.
    bool ShouldResetOnMissingCarry = false;
};

/// Slots of one operation: current reads, previous reads, then outputs, each in slot order.
struct OperationPlan final
{
    /// First index in SlotReferences.
    uint32 FirstSlot = 0;
    /// Current-version reads.
    uint32 InputCount = 0;
    /// Prior-version reads.
    uint32 PreviousCount = 0;
    /// Outputs, in the order of the schedule's output channels.
    uint32 OutputCount = 0;
};

/// Borrowed plan tables. Keep them alive while a session uses them.
struct SessionPlan final
{
    /// RV2 schedule tables.
    variables::Plan Schedule;
    /// Variables in slot order.
    BorrowedView<const SlotPlan> Slots;
    /// Operations in schedule order.
    BorrowedView<const OperationPlan> Operations;
    /// Slot indices referenced by the operations.
    BorrowedView<const uint32> SlotReferences;
    /// Schedule channel to slot, NO_SLOT for a watched source.
    BorrowedView<const uint32> ChannelSlots;
    /// Layout nodes referenced by the slots.
    BorrowedView<const LayoutNode> Nodes;
    /// Packed authored defaults for the whole value table.
    BorrowedView<const uint8> Defaults;
    /// Packed inclusive bounds referenced by the slots.
    BorrowedView<const uint8> Bounds;
};

/// One evaluation handed to an executor.
struct Request final
{
    /// Schedule position.
    uint32 Operation = 0;
    /// Event with the run identity to return with the result.
    Event Context;
    /// Packed inputs, borrowed for the call.
    BorrowedView<const uint8> Inputs;
    /// Packed output size of a Ready result.
    uint32 OutputBytes = 0;
};

/// Runs one evaluation at a time for a session.
class Executor
{
public:
    /// Start an evaluation.
    /// @param request Borrowed for the call.
    /// @param outOutputs Storage for a result finished during the call.
    /// @param outStatus Status of a result finished during the call.
    /// @return True when the result is complete. False when Session::Complete will report it later.
    [[nodiscard]] virtual bool
    Start(const Request& request, BorrowedView<uint8> outOutputs, Status& outStatus) noexcept = 0;
    /// The session no longer accepts this run. Stop it without waiting.
    virtual void Stop(uint64 run) noexcept = 0;

protected:
    /// Destroyed by its owner, never through this interface.
    ~Executor() = default;
};

/// Player path: calls statically registered callbacks on the owner thread.
class StaticExecutor final : public Executor
{
public:
    /// Both references outlive the executor.
    StaticExecutor(const Registry& registry, TraceSink& inoutSink) noexcept;
    /// Evaluate with traces disabled. The registry outlives the executor.
    explicit StaticExecutor(const Registry& registry) noexcept;
    /// Evaluate during the call.
    [[nodiscard]] bool
    Start(const Request& request, BorrowedView<uint8> outOutputs, Status& outStatus) noexcept override;
    /// Nothing runs between calls.
    void Stop(uint64 run) noexcept override;

private:
    const Registry& mRegistry;
    TraceSink* mSinkOrNull = nullptr;
};

/// Display state of one operation.
enum class OperationState : uint8
{
    /// No evaluation in this session.
    NotRun,
    /// An evaluation is with the executor.
    Running,
    /// The last evaluation published.
    Ready,
    /// The last evaluation failed, was cancelled or returned an invalid value.
    Failed,
    /// An input is unavailable. Repair its producer.
    Blocked,
};

/// Whether a session can continue.
enum class SessionStatus : uint8
{
    /// Every requested step finished.
    Idle,
    /// An evaluation is with the executor. Report it with Complete.
    Waiting,
    /// The plan tables are inconsistent or absent.
    InvalidPlan,
};

/// Writer reported for a value that no operation produced: a default, a kept value or a host input.
inline constexpr uint32 NO_WRITER = ~uint32{0};

/// Where the current value of one slot came from, for inspection.
struct SlotRecord final
{
    /// Changes of the value since Activate. An evaluation with an equal result leaves it unchanged.
    uint64 Version = 0;
    /// Schedule position of the operation that produced the value last, otherwise NO_WRITER.
    uint32 Writer = NO_WRITER;
    /// Why the writer ran.
    variables::Reason Why = variables::Reason::FirstUse;
    /// Presentation serial of the session when the value was produced or confirmed last.
    uint64 Frame = 0;
    /// Render serial of the session when the value was produced or confirmed last.
    uint64 Render = 0;
};

/// Values, schedule and requested steps of one plan. Single owner thread, fixed storage, no waiting.
/// It serves one session, target, graph and view, so each scope holds one instance.
class Session final : private variables::Evaluator
{
public:
    /// Starts without a plan.
    Session() noexcept = default;
    /// A session owns its schedule and executor runs.
    Session(const Session&) = delete;
    /// A session cannot be rebound.
    Session& operator=(const Session&) = delete;
    /// Stops an outstanding run.
    ~Session();

    /// Adopt a plan with default values and queue the first evaluation of its derived operations.
    /// Retires the previous plan. The plan tables and executor outlive the session.
    [[nodiscard]] SessionStatus Activate(const SessionPlan& plan, Executor& inoutExecutor) noexcept;
    /// Copy compatible produced values from an accepted session before the first Advance.
    /// A value is kept when its contract matches and it satisfies the current bounds.
    /// @param previous Session whose values are read, borrowed for the call and left unchanged.
    /// @param slots One bit per slot of this plan that may keep a value. A World switch passes the
    /// Project scope, so every other value restarts from its default.
    /// @return One bit per slot that kept its value.
    uint64 Retain(const Session& previous, uint64 slots = ~uint64{0}) noexcept;

    /// Continue queued steps until they finish or an evaluation is with the executor.
    [[nodiscard]] SessionStatus Advance() noexcept;
    /// Queue one explicit run. A derived or on-demand operation runs alone, then its consumers. A phase
    /// operation runs one simulated presentation, render and completion as far as it needs.
    /// @return False without a plan, for an unknown operation or while steps are queued.
    [[nodiscard]] bool RequestRun(uint32 operation) noexcept;
    /// Queue a new attempt for a failed operation. Other operations run as RequestRun.
    [[nodiscard]] bool RequestRetry(uint32 operation) noexcept;
    /// Queue the acceptance sequence: every on-demand operation, then two presentations with one render
    /// each. Two programs with equal callbacks finish it with equal values.
    [[nodiscard]] bool RequestReplay() noexcept;
    /// Report committed changes of watched channels. Their consumers run with the next queued step.
    /// @return False without a plan or for a channel that an operation writes, which changes nothing.
    [[nodiscard]] bool Change(BorrowedView<const uint32> channels) noexcept;
    /// Set an input value that the host owns, such as an editable World field. Its consumers run with the
    /// next queued step. An equal value changes nothing.
    /// @param slot Slot that no operation writes and no result is carried into.
    /// @param value Packed value of the slot's size, borrowed for the call.
    /// @return False for a produced slot, a wrong size, a malformed or nonfinite value or one outside the
    /// slot's bounds. The last value then stays.
    [[nodiscard]] bool SetValue(uint32 slot, BorrowedView<const uint8> value) noexcept;
    /// Queue changed derived values only, for a committed input change without a new presentation.
    /// @return False without a plan or while steps are queued.
    [[nodiscard]] bool RequestUpdate() noexcept;
    /// Queue one live presentation: changed derived values, then HostFrame operations.
    /// @return False without a plan or while steps are queued.
    [[nodiscard]] bool RequestFrame() noexcept;
    /// Queue the BeforeRender operations of the view's next render. A failed one leaves the render
    /// unadmitted, so its completion publishes nothing. Published values stay usable.
    [[nodiscard]] bool RequestRender() noexcept;
    /// Queue the completion of the last render, then carry its results into the next one.
    /// @param operations Bit i selects the Completion operation at schedule position i. Leave out one
    /// that is not due.
    [[nodiscard]] bool RequestFinish(uint64 operations = variables::ALL_OPERATIONS) noexcept;
    /// Let the last render complete once more, for a further sample of the same accumulation. Its
    /// HostFrame and BeforeRender operations do not run again.
    /// @return False without an admitted render or while steps are queued.
    [[nodiscard]] bool Reopen() noexcept;
    /// Report an outstanding evaluation. A failed status, a wrong size or an invalid value publishes nothing.
    /// @return False for a late, repeated or foreign run, which changes nothing.
    [[nodiscard]] bool Complete(uint64 run, const Status& status, BorrowedView<const uint8> outputs) noexcept;
    /// Stop the outstanding evaluation and drop the queued steps. Published values stay.
    /// @return False when nothing runs.
    bool Cancel() noexcept;
    /// Stop everything and forget the plan and values.
    void Retire() noexcept;

    /// Whether steps are queued or an evaluation is outstanding.
    [[nodiscard]] bool IsBusy() const noexcept;
    /// Packed value of a slot, empty before a value exists. Valid until the session changes.
    [[nodiscard]] BorrowedView<const uint8> GetValue(uint32 slot) const noexcept;
    /// State of a slot. Ready means current; a kept value reports Unset until its producer runs.
    [[nodiscard]] variables::State GetSlotState(uint32 slot) const noexcept;
    /// Version and origin of a slot's current value. An unknown slot gives an empty record.
    [[nodiscard]] SlotRecord GetSlotRecord(uint32 slot) const noexcept;
    /// Display state of an operation.
    [[nodiscard]] OperationState GetOperationState(uint32 operation) const noexcept;
    /// Status of the operation's last finished evaluation.
    [[nodiscard]] const Status& GetOperationStatus(uint32 operation) const noexcept;
    /// Evaluations handed to the executor since Activate.
    [[nodiscard]] LUDUS_INLINE uint64 GetEvaluationCount() const noexcept
    {
        return mEvaluations;
    }
    /// RV2 propagation counters since Activate.
    [[nodiscard]] LUDUS_INLINE const variables::Counters& GetCounters() const noexcept
    {
        return mSchedule.GetCounters();
    }

private:
    /// @cond INTERNAL
    enum class StepKind : uint8
    {
        Settle,
        Run,
        Retry,
        Frame,
        Render,
        Finish,
    };

    struct Step final
    {
        StepKind Kind = StepKind::Settle;
        uint32 Operation = 0;
    };

    struct Active final
    {
        uint64 Run = 0;
        uint32 Operation = 0;
        uint64 ScheduleRun = 0;
        bool IsPhase = false;
    };

    static constexpr usize MAX_STEPS = 2 * variables::MAX_OPERATIONS + 16;
    using Slots = foundation::StaticBitSet<MAX_SLOTS>;
    using Operations = foundation::StaticBitSet<variables::MAX_OPERATIONS>;

    [[nodiscard]] variables::Outcome Evaluate(const variables::Invocation& invocation) noexcept override;
    [[nodiscard]] bool Publish(variables::Ticket ticket, uint64& outChanged) noexcept override;
    void Discard(variables::Ticket ticket) noexcept override;

    [[nodiscard]] static bool isPlanValid(const SessionPlan& plan) noexcept;
    void addStep(StepKind kind, uint32 operation = 0) noexcept;
    void addPhase(StepKind kind) noexcept;
    [[nodiscard]] bool runStep(const Step& step) noexcept;
    [[nodiscard]] bool runPhase(variables::Trigger trigger) noexcept;
    [[nodiscard]] bool isInputReady(uint32 operation) const noexcept;
    [[nodiscard]] bool start(uint32 operation, variables::Reason why, uint64 scheduleRun, bool isPhase) noexcept;
    [[nodiscard]] bool accept(uint32 operation, const Status& status, BorrowedView<const uint8> outputs) noexcept;
    [[nodiscard]] usize getOutputBytes(uint32 operation) const noexcept;
    [[nodiscard]] bool isCompletionSelected(uint32 operation) const noexcept;
    [[nodiscard]] bool canRequest() const noexcept;
    [[nodiscard]] uint32 findChannel(uint32 slot) const noexcept;
    void recordHostValue(uint32 slot) noexcept;
    void carryResults(bool isRenderAdmitted) noexcept;

    SessionPlan mPlan;
    Executor* mExecutorOrNull = nullptr;
    variables::Schedule mSchedule;
    /// Published values.
    foundation::StaticArray<uint8, MAX_VALUE_BYTES> mValues{};
    /// Values with the outputs of finished but unpublished evaluations.
    foundation::StaticArray<uint8, MAX_VALUE_BYTES> mStaged{};
    foundation::StaticArray<uint8, 2 * MAX_VALUE_BYTES> mInputs{};
    foundation::StaticArray<uint8, MAX_VALUE_BYTES> mOutputs{};
    foundation::StaticArray<Status, variables::MAX_OPERATIONS> mStatuses{};
    foundation::StaticArray<OperationState, variables::MAX_OPERATIONS> mStates{};
    /// Reason of each operation's last evaluation.
    foundation::StaticArray<variables::Reason, variables::MAX_OPERATIONS> mReasons{};
    foundation::StaticArray<SlotRecord, MAX_SLOTS> mRecords{};
    foundation::FixedArray<Step, MAX_STEPS> mSteps;
    usize mNextStep = 0;
    Slots mHasValue;
    Slots mStagedSlots;
    Operations mPrepared;
    Active mActive;
    uint32 mPhasePosition = 0;
    bool mIsPhaseOpen = false;
    bool mIsAdmitting = false;
    uint64 mLastRun = 0;
    uint64 mBoundary = 0;
    uint64 mFrame = 0;
    uint64 mRender = 0;
    uint64 mEvaluations = 0;
    /// Completion operations of the queued Finish step.
    uint64 mFinishSelection = variables::ALL_OPERATIONS;
    /// @endcond
};

/// Player acceptance: evaluate the replay sequence with statically registered callbacks and print one
/// JSON line with the plan digest, evaluation count, operation outcomes and packed values to stdout.
/// @return A process exit code: zero when the sequence finished.
[[nodiscard]] int RunStaticReplay(const Registry& registry, const SessionPlan& plan) noexcept;
} // namespace ludus::runtime::render_callbacks
