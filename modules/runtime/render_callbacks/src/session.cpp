#include <ludus/runtime/render_callbacks/session.hpp>

namespace ludus::runtime::render_callbacks
{
namespace
{
using variables::Progress;
using variables::Reason;
using variables::State;
using variables::Trigger;

/// The session's only view. Its renders are numbered from one.
constexpr uint64 PREVIEW_VIEW = 1;

bool IsPhase(Trigger trigger) noexcept
{
    return trigger == Trigger::HostFrame || trigger == Trigger::BeforeRender || trigger == Trigger::Completion;
}

Reason GetPhaseReason(Trigger trigger) noexcept
{
    return trigger == Trigger::HostFrame      ? Reason::Presentation
           : trigger == Trigger::BeforeRender ? Reason::Render
                                              : Reason::Completion;
}

template <typename Element>
bool IsRangeInside(uint64 first, uint64 count, BorrowedView<Element> view) noexcept
{
    return first + count <= view.GetSize();
}

template <typename Element>
BorrowedView<const Element> GetRange(BorrowedView<const Element> view, usize first, usize count) noexcept
{
    return {view.GetDataOrNull() + first, count};
}

void CopyBytes(const uint8* source, uint8* outDestination, usize size) noexcept
{
    for (usize index = 0; index < size; ++index)
    {
        outDestination[index] = source[index];
    }
}

bool AreBytesEqual(const uint8* left, const uint8* right, usize size) noexcept
{
    for (usize index = 0; index < size; ++index)
    {
        if (left[index] != right[index])
        {
            return false;
        }
    }
    return true;
}

bool IsInsideSlotBounds(const SessionPlan& plan, const SlotPlan& slot, BorrowedView<const uint8> value) noexcept
{
    return slot.HasBounds == false ||
           IsInsideBounds(plan.Nodes[slot.FirstNode].Kind,
                          value,
                          GetRange(plan.Bounds, slot.BoundsOffset, slot.Bytes),
                          GetRange(plan.Bounds, usize{slot.BoundsOffset} + slot.Bytes, slot.Bytes));
}
} // namespace

StaticExecutor::StaticExecutor(const Registry& registry, TraceSink& inoutSink) noexcept
    : mRegistry(registry), mSinkOrNull(&inoutSink)
{
}

StaticExecutor::StaticExecutor(const Registry& registry) noexcept : mRegistry(registry) {}

bool StaticExecutor::Start(const Request& request, BorrowedView<uint8> outOutputs, Status& outStatus) noexcept
{
    if (mSinkOrNull == nullptr)
    {
        Trace disabled;
        outStatus = render_callbacks::Evaluate(mRegistry,
                                               request.Operation,
                                               request.Context,
                                               request.Inputs,
                                               outOutputs,
                                               disabled);
        return true;
    }
    Trace trace(*mSinkOrNull);
    outStatus =
        render_callbacks::Evaluate(mRegistry, request.Operation, request.Context, request.Inputs, outOutputs, trace);
    return true;
}

void StaticExecutor::Stop(uint64) noexcept {}

Session::~Session()
{
    Retire();
}

bool Session::isPlanValid(const SessionPlan& plan) noexcept
{
    const usize operationCount = plan.Schedule.Operations.GetSize();
    if (plan.Slots.IsValid() == false || plan.Operations.IsValid() == false || plan.SlotReferences.IsValid() == false ||
        plan.ChannelSlots.IsValid() == false || plan.Nodes.IsValid() == false || plan.Defaults.IsValid() == false ||
        plan.Bounds.IsValid() == false || plan.Schedule.Operations.IsValid() == false ||
        plan.Schedule.References.IsValid() == false || plan.Slots.GetSize() > MAX_SLOTS ||
        plan.Operations.GetSize() != operationCount || operationCount > variables::MAX_OPERATIONS ||
        plan.ChannelSlots.GetSize() != plan.Schedule.ChannelCount || plan.Defaults.GetSize() > MAX_VALUE_BYTES)
    {
        return false;
    }
    usize offset = 0;
    for (const SlotPlan& slot : plan.Slots)
    {
        if (slot.Offset != offset || slot.Bytes == 0 || slot.NodeCount == 0 ||
            IsRangeInside(slot.Offset, slot.Bytes, plan.Defaults) == false ||
            IsRangeInside(slot.FirstNode, slot.NodeCount, plan.Nodes) == false ||
            (slot.HasBounds == true && IsRangeInside(slot.BoundsOffset, uint64{2} * slot.Bytes, plan.Bounds) == false))
        {
            return false;
        }
        const BorrowedView<const uint8> value = GetRange(plan.Defaults, slot.Offset, slot.Bytes);
        if (slot.HasDefault == true &&
            (IsValidValue(GetRange(plan.Nodes, slot.FirstNode, slot.NodeCount), value) == false ||
             IsInsideSlotBounds(plan, slot, value) == false))
        {
            return false;
        }
        if (slot.CarryFrom != NO_SLOT && (slot.CarryFrom >= plan.Slots.GetSize() || slot.HasDefault == false ||
                                          plan.Slots[slot.CarryFrom].Bytes != slot.Bytes))
        {
            return false;
        }
        offset += slot.Bytes;
    }
    if (offset != plan.Defaults.GetSize())
    {
        return false;
    }
    for (const uint32 slot : plan.ChannelSlots)
    {
        if (slot != NO_SLOT && slot >= plan.Slots.GetSize())
        {
            return false;
        }
    }
    for (usize position = 0; position < operationCount; ++position)
    {
        const OperationPlan& operation = plan.Operations[position];
        const variables::Operation& schedule = plan.Schedule.Operations[position];
        const uint64 count = uint64{operation.InputCount} + operation.PreviousCount + operation.OutputCount;
        if (operation.InputCount + uint64{operation.PreviousCount} > MAX_SLOTS || operation.OutputCount > MAX_SLOTS ||
            IsRangeInside(operation.FirstSlot, count, plan.SlotReferences) == false ||
            operation.OutputCount != schedule.OutputCount ||
            IsRangeInside(schedule.FirstOutput, schedule.OutputCount, plan.Schedule.References) == false)
        {
            return false;
        }
        for (const uint32 slot : GetRange(plan.SlotReferences, operation.FirstSlot, count))
        {
            if (slot >= plan.Slots.GetSize())
            {
                return false;
            }
        }
        for (uint32 index = 0; index < operation.OutputCount; ++index)
        {
            const uint32 channel = plan.Schedule.References[schedule.FirstOutput + index];
            const uint32 slot =
                plan.SlotReferences[operation.FirstSlot + operation.InputCount + operation.PreviousCount + index];
            if (channel >= plan.ChannelSlots.GetSize() || plan.ChannelSlots[channel] != slot)
            {
                return false;
            }
        }
    }
    return true;
}

SessionStatus Session::Activate(const SessionPlan& plan, Executor& inoutExecutor) noexcept
{
    Retire();
    if (isPlanValid(plan) == false || mSchedule.Activate(plan.Schedule, *this) != Progress::Ready)
    {
        mSchedule.Retire();
        return SessionStatus::InvalidPlan;
    }
    mPlan = plan;
    mExecutorOrNull = &inoutExecutor;
    CopyBytes(plan.Defaults.GetDataOrNull(), mValues.GetData(), plan.Defaults.GetSize());
    for (usize index = 0; index < plan.Slots.GetSize(); ++index)
    {
        mHasValue.Assign(index, plan.Slots[index].HasDefault);
    }
    addStep(StepKind::Settle);
    return SessionStatus::Idle;
}

uint64 Session::Retain(const Session& previous, uint64 slots) noexcept
{
    uint64 kept = 0;
    if (mExecutorOrNull == nullptr || previous.mExecutorOrNull == nullptr || mEvaluations != 0)
    {
        return kept;
    }
    for (const OperationPlan& operation : mPlan.Operations)
    {
        // Only produced values carry over. An edited default must replace the old one.
        const usize first = usize{operation.FirstSlot} + operation.InputCount + operation.PreviousCount;
        for (const uint32 index : GetRange(mPlan.SlotReferences, first, operation.OutputCount))
        {
            if ((slots & (uint64{1} << index)) == 0)
            {
                continue;
            }
            const SlotPlan& slot = mPlan.Slots[index];
            for (usize candidate = 0; candidate < previous.mPlan.Slots.GetSize(); ++candidate)
            {
                const SlotPlan& source = previous.mPlan.Slots[candidate];
                const uint8* bytes = previous.mValues.GetData() + source.Offset;
                if (source.Contract != slot.Contract || source.Bytes != slot.Bytes ||
                    previous.mHasValue.IsSet(candidate) == false ||
                    IsValidValue(GetRange(mPlan.Nodes, slot.FirstNode, slot.NodeCount), {bytes, slot.Bytes}) == false ||
                    IsInsideSlotBounds(mPlan, slot, {bytes, slot.Bytes}) == false)
                {
                    continue;
                }
                CopyBytes(bytes, mValues.GetData() + slot.Offset, slot.Bytes);
                mHasValue.Set(index);
                kept |= uint64{1} << index;
                break;
            }
        }
    }
    return kept;
}

void Session::Retire() noexcept
{
    (void)Cancel();
    mSchedule.Retire();
    mPlan = {};
    mExecutorOrNull = nullptr;
    mStatuses = {};
    mStates = {};
    mReasons = {};
    mRecords = {};
    mSteps.Clear();
    mNextStep = 0;
    mHasValue = {};
    mPrepared = {};
    mActive = {};
    mIsPhaseOpen = false;
    mBoundary = 0;
    mFrame = 0;
    mRender = 0;
    mEvaluations = 0;
    mFinishSelection = variables::ALL_OPERATIONS;
}

void Session::addStep(StepKind kind, uint32 operation) noexcept
{
    (void)mSteps.TryAdd({ .Kind = kind, .Operation = operation });
}

/// Consumers of a phase's outputs settle before the next phase reads them.
void Session::addPhase(StepKind kind) noexcept
{
    addStep(kind);
    addStep(StepKind::Settle);
}

bool Session::IsBusy() const noexcept
{
    return mActive.Run != 0 || mNextStep < mSteps.GetSize();
}

SessionStatus Session::Advance() noexcept
{
    if (mExecutorOrNull == nullptr)
    {
        return SessionStatus::InvalidPlan;
    }
    while (mActive.Run == 0 && mNextStep < mSteps.GetSize())
    {
        if (runStep(mSteps[mNextStep]) == true)
        {
            return SessionStatus::Waiting;
        }
        ++mNextStep;
    }
    if (mActive.Run != 0)
    {
        return SessionStatus::Waiting;
    }
    mSteps.Clear();
    mNextStep = 0;
    return SessionStatus::Idle;
}

/// Run or resume one step. True keeps the step current because an evaluation is outstanding.
bool Session::runStep(const Step& step) noexcept
{
    switch (step.Kind)
    {
        case StepKind::Settle:
            // Phase operations answer Busy here, so a boundary only starts derived work. The step repeats
            // after each result until a boundary starts nothing.
            (void)mSchedule.Present(++mBoundary);
            return mActive.Run != 0;
        case StepKind::Run:
            (void)mSchedule.Run(step.Operation);
            break;
        case StepKind::Retry:
            (void)mSchedule.Retry(step.Operation);
            break;
        case StepKind::Frame:
            return runPhase(Trigger::HostFrame);
        case StepKind::Render:
            return runPhase(Trigger::BeforeRender);
        case StepKind::Finish:
            return runPhase(Trigger::Completion);
    }
    // The step that follows a run or retry is always Settle, which waits for its result.
    return false;
}

bool Session::isInputReady(uint32 operation) const noexcept
{
    const variables::Operation& plan = mPlan.Schedule.Operations[operation];
    for (uint32 index = plan.FirstInput; index < plan.FirstInput + plan.InputCount; ++index)
    {
        const uint32 channel = mPlan.Schedule.References[index];
        bool isStaged = false;
        for (uint32 writer = 0; writer < operation; ++writer)
        {
            const variables::Operation& candidate = mPlan.Schedule.Operations[writer];
            for (uint32 output = candidate.FirstOutput;
                 candidate.When == plan.When && isCompletionSelected(writer) == true &&
                 output < candidate.FirstOutput + candidate.OutputCount;
                 ++output)
            {
                if (mPlan.Schedule.References[output] == channel)
                {
                    if (mPrepared.IsSet(writer) == false)
                    {
                        return false;
                    }
                    isStaged = true;
                }
            }
        }
        uint64 version = 0;
        if (isStaged == false && mSchedule.GetState(channel, version) != State::Ready)
        {
            return false;
        }
    }
    return true;
}

/// Evaluate every operation of one phase against staged values, then admit the phase once. The schedule
/// publishes the prepared results, so a slow worker never repeats or splits an admitted event.
bool Session::runPhase(Trigger trigger) noexcept
{
    if (mIsPhaseOpen == false)
    {
        mIsPhaseOpen = true;
        mPhasePosition = 0;
        mPrepared = {};
        mStaged = mValues;
        mFrame += trigger == Trigger::HostFrame ? 1 : 0;
        mRender += trigger == Trigger::BeforeRender ? 1 : 0;
    }
    while (mPhasePosition < mPlan.Operations.GetSize())
    {
        const uint32 operation = mPhasePosition++;
        if (mPlan.Schedule.Operations[operation].When == trigger && isCompletionSelected(operation) == true &&
            isInputReady(operation) == true && start(operation, GetPhaseReason(trigger), 0, true) == false)
        {
            return true;
        }
    }
    mIsPhaseOpen = false;
    mIsAdmitting = true;
    if (trigger == Trigger::HostFrame)
    {
        (void)mSchedule.Present(++mBoundary);
    }
    else if (trigger == Trigger::BeforeRender)
    {
        (void)mSchedule.Prepare(PREVIEW_VIEW, mRender);
    }
    else
    {
        // Stale when the render was not admitted; its completion operations then publish nothing.
        const Progress finished = mSchedule.Finish(PREVIEW_VIEW, mRender, mFinishSelection);
        carryResults(finished != Progress::Stale);
        mFinishSelection = variables::ALL_OPERATIONS;
    }
    mIsAdmitting = false;
    return false;
}

/// Only a completion can be left out. Every other phase runs whole.
bool Session::isCompletionSelected(uint32 operation) const noexcept
{
    return mPlan.Schedule.Operations[operation].When != Trigger::Completion ||
           (mFinishSelection & (uint64{1} << operation)) != 0;
}

/// Copy each finished result into its carry slot, which the next render reads. A result that was due
/// and is missing keeps or resets the slot. A result that was not due leaves it unchanged.
void Session::carryResults(bool isRenderAdmitted) noexcept
{
    for (uint32 channel = 0; channel < mPlan.ChannelSlots.GetSize(); ++channel)
    {
        const uint32 index = mPlan.ChannelSlots[channel];
        if (index == NO_SLOT || mPlan.Slots[index].CarryFrom == NO_SLOT)
        {
            continue;
        }
        const SlotPlan& slot = mPlan.Slots[index];
        const SlotPlan& source = mPlan.Slots[slot.CarryFrom];
        bool isDue = false;
        bool isPublished = false;
        for (uint32 operation = 0; operation < mPlan.Operations.GetSize(); ++operation)
        {
            const variables::Operation& plan = mPlan.Schedule.Operations[operation];
            for (uint32 output = plan.FirstOutput; output < plan.FirstOutput + plan.OutputCount; ++output)
            {
                const uint32 candidate = mPlan.Schedule.References[output];
                if (mPlan.ChannelSlots[candidate] != slot.CarryFrom)
                {
                    continue;
                }
                uint64 version = 0;
                isDue = isCompletionSelected(operation);
                isPublished = mSchedule.GetState(candidate, version) == State::Ready &&
                              (plan.When != Trigger::Completion ||
                               (isRenderAdmitted == true && mPrepared.IsSet(operation) == true));
            }
        }
        const uint8* published = mValues.GetData() + source.Offset;
        const bool canCarry = isPublished == true && IsInsideSlotBounds(mPlan, slot, {published, slot.Bytes}) == true;
        if (isDue == false || (canCarry == false && slot.ShouldResetOnMissingCarry == false))
        {
            continue;
        }
        const uint8* next = canCarry == true ? published : mPlan.Defaults.GetDataOrNull() + slot.Offset;
        uint8* value = mValues.GetData() + slot.Offset;
        if (AreBytesEqual(next, value, slot.Bytes) == false)
        {
            CopyBytes(next, value, slot.Bytes);
            recordHostValue(index);
            (void)mSchedule.Change({&channel, 1});
        }
    }
}

usize Session::getOutputBytes(uint32 operation) const noexcept
{
    const OperationPlan& plan = mPlan.Operations[operation];
    usize size = 0;
    for (const uint32 slot :
         GetRange(mPlan.SlotReferences, usize{plan.FirstSlot} + plan.InputCount + plan.PreviousCount, plan.OutputCount))
    {
        size += mPlan.Slots[slot].Bytes;
    }
    return size;
}

/// Hand one evaluation to the executor. True when its result is already recorded.
bool Session::start(uint32 operation, Reason why, uint64 scheduleRun, bool isPhase) noexcept
{
    const OperationPlan& plan = mPlan.Operations[operation];
    const Trigger trigger = mPlan.Schedule.Operations[operation].When;
    const uint8* source = isPhase == true ? mStaged.GetData() : mValues.GetData();
    usize size = 0;
    for (const uint32 index :
         GetRange(mPlan.SlotReferences, plan.FirstSlot, usize{plan.InputCount} + plan.PreviousCount))
    {
        const SlotPlan& slot = mPlan.Slots[index];
        CopyBytes(source + slot.Offset, mInputs.GetData() + size, slot.Bytes);
        size += slot.Bytes;
    }
    const bool hasRender = trigger == Trigger::BeforeRender || trigger == Trigger::Completion;
    mActive = { .Run = ++mLastRun, .Operation = operation, .ScheduleRun = scheduleRun, .IsPhase = isPhase };
    mStates[operation] = OperationState::Running;
    mReasons[operation] = why;
    ++mEvaluations;
    const Request request
    {
        .Operation = operation,
        .Context =
        {
            .Why = why,
            .Run = mActive.Run,
            .Frame = mFrame,
            .View = hasRender == true ? PREVIEW_VIEW : 0,
            .Render = hasRender == true ? mRender : 0,
        },
        .Inputs = {mInputs.GetData(), size},
        .OutputBytes = static_cast<uint32>(getOutputBytes(operation)),
    };
    Status status;
    if (mExecutorOrNull->Start(request, {mOutputs.GetData(), request.OutputBytes}, status) == false)
    {
        return false;
    }
    mActive = {};
    if (accept(operation, status, {mOutputs.GetData(), request.OutputBytes}) == true && isPhase == true)
    {
        mPrepared.Set(operation);
    }
    return true;
}

/// Record a finished evaluation. Only a complete set of valid outputs reaches the staged values.
bool Session::accept(uint32 operation, const Status& status, BorrowedView<const uint8> outputs) noexcept
{
    const OperationPlan& plan = mPlan.Operations[operation];
    const BorrowedView<const uint32> slots =
        GetRange(mPlan.SlotReferences, usize{plan.FirstSlot} + plan.InputCount + plan.PreviousCount, plan.OutputCount);
    Status result = status;
    if (status.Code == Outcome::Ready)
    {
        if (outputs.IsValid() == false || outputs.GetSize() != getOutputBytes(operation))
        {
            result = Fail(Outcome::Failed, "The result size does not match the declaration.", nullptr, 0);
        }
        usize offset = 0;
        for (usize index = 0; index < slots.GetSize() && result.Code == Outcome::Ready; ++index)
        {
            const SlotPlan& slot = mPlan.Slots[slots[index]];
            const BorrowedView<const uint8> value = GetRange(outputs, offset, slot.Bytes);
            if (IsValidValue(GetRange(mPlan.Nodes, slot.FirstNode, slot.NodeCount), value) == false ||
                IsInsideSlotBounds(mPlan, slot, value) == false)
            {
                result = Fail(Outcome::Failed, "An output is nonfinite, malformed or outside its bounds.", nullptr, 0);
            }
            offset += slot.Bytes;
        }
    }
    mStatuses[operation] = result;
    mStates[operation] = result.Code == Outcome::Ready ? OperationState::Ready : OperationState::Failed;
    if (result.Code != Outcome::Ready)
    {
        return false;
    }
    usize offset = 0;
    for (const uint32 index : slots)
    {
        const SlotPlan& slot = mPlan.Slots[index];
        CopyBytes(outputs.GetDataOrNull() + offset, mStaged.GetData() + slot.Offset, slot.Bytes);
        offset += slot.Bytes;
    }
    return true;
}

variables::Outcome Session::Evaluate(const variables::Invocation& invocation) noexcept
{
    if (IsPhase(mPlan.Schedule.Operations[invocation.Operation].When) == true)
    {
        if (mIsAdmitting == false)
        {
            return variables::Outcome::Busy;
        }
        return mPrepared.IsSet(invocation.Operation) == true ? variables::Outcome::Staged : variables::Outcome::Failed;
    }
    // One evaluation at a time keeps every deadline and trace attributable to its operation.
    if (mActive.Run != 0 || invocation.CanDefer == false)
    {
        return variables::Outcome::Busy;
    }
    if (start(invocation.Operation, invocation.Why, invocation.Run, false) == false)
    {
        return variables::Outcome::Deferred;
    }
    return mStates[invocation.Operation] == OperationState::Ready ? variables::Outcome::Staged
                                                                  : variables::Outcome::Failed;
}

bool Session::Publish(variables::Ticket ticket, uint64& outChanged) noexcept
{
    const OperationPlan& plan = mPlan.Operations[ticket.Operation];
    const usize first = usize{plan.FirstSlot} + plan.InputCount + plan.PreviousCount;
    outChanged = 0;
    for (uint32 output = 0; output < plan.OutputCount; ++output)
    {
        const uint32 index = mPlan.SlotReferences[first + output];
        const SlotPlan& slot = mPlan.Slots[index];
        const uint8* staged = mStaged.GetData() + slot.Offset;
        uint8* value = mValues.GetData() + slot.Offset;
        SlotRecord& record = mRecords[index];
        if (mHasValue.IsSet(index) == false || AreBytesEqual(staged, value, slot.Bytes) == false)
        {
            outChanged |= uint64{1} << output;
            ++record.Version;
        }
        record.Writer = ticket.Operation;
        record.Why = mReasons[ticket.Operation];
        record.Frame = mFrame;
        record.Render = mRender;
        CopyBytes(staged, value, slot.Bytes);
        mHasValue.Set(index);
    }
    return true;
}

void Session::Discard(variables::Ticket ticket) noexcept
{
    if (mActive.Run != 0 && mActive.IsPhase == false && mActive.ScheduleRun == ticket.Run)
    {
        const uint64 run = mActive.Run;
        mActive = {};
        mExecutorOrNull->Stop(run);
    }
}

bool Session::Complete(uint64 run, const Status& status, BorrowedView<const uint8> outputs) noexcept
{
    if (run == 0 || run != mActive.Run)
    {
        return false;
    }
    const Active finished = mActive;
    mActive = {};
    const bool isAccepted = accept(finished.Operation, status, outputs);
    if (finished.IsPhase == true)
    {
        mPrepared.Assign(finished.Operation, isAccepted);
        return true;
    }
    (void)mSchedule.Complete({finished.Operation, finished.ScheduleRun}, isAccepted);
    return true;
}

bool Session::Cancel() noexcept
{
    const bool isRunning = mActive.Run != 0;
    if (isRunning == true)
    {
        const Active cancelled = mActive;
        if (cancelled.IsPhase == true)
        {
            mActive = {};
            mExecutorOrNull->Stop(cancelled.Run);
        }
        else
        {
            (void)mSchedule.Cancel(cancelled.Operation);
        }
        mStates[cancelled.Operation] = OperationState::Failed;
        mStatuses[cancelled.Operation] = Fail(Outcome::Failed, "Cancelled. Run it again when ready.", nullptr, 0);
    }
    mIsPhaseOpen = false;
    mFinishSelection = variables::ALL_OPERATIONS;
    mSteps.Clear();
    mNextStep = 0;
    return isRunning;
}

bool Session::RequestRun(uint32 operation) noexcept
{
    if (mExecutorOrNull == nullptr || operation >= mPlan.Operations.GetSize() || IsBusy() == true)
    {
        return false;
    }
    const Trigger trigger = mPlan.Schedule.Operations[operation].When;
    addStep(StepKind::Settle);
    if (IsPhase(trigger) == false)
    {
        addStep(StepKind::Run, operation);
        addStep(StepKind::Settle);
        return true;
    }
    addPhase(StepKind::Frame);
    if (trigger != Trigger::HostFrame)
    {
        addPhase(StepKind::Render);
    }
    if (trigger == Trigger::Completion)
    {
        addPhase(StepKind::Finish);
    }
    return true;
}

bool Session::Change(BorrowedView<const uint32> channels) noexcept
{
    return mSchedule.Change(channels) == Progress::Ready;
}

/// Schedule channel of a slot, or the channel count when no selected operation uses it.
uint32 Session::findChannel(uint32 slot) const noexcept
{
    uint32 channel = 0;
    while (channel < mPlan.ChannelSlots.GetSize() && mPlan.ChannelSlots[channel] != slot)
    {
        ++channel;
    }
    return channel;
}

/// A host input or a carried result replaced the value of a slot.
void Session::recordHostValue(uint32 slot) noexcept
{
    SlotRecord& record = mRecords[slot];
    ++record.Version;
    record.Writer = NO_WRITER;
    record.Frame = mFrame;
    record.Render = mRender;
}

bool Session::SetValue(uint32 slot, BorrowedView<const uint8> value) noexcept
{
    if (slot >= mPlan.Slots.GetSize() || value.IsValid() == false || value.GetSize() != mPlan.Slots[slot].Bytes ||
        mPlan.Slots[slot].CarryFrom != NO_SLOT)
    {
        return false;
    }
    const SlotPlan& plan = mPlan.Slots[slot];
    if (IsValidValue(GetRange(mPlan.Nodes, plan.FirstNode, plan.NodeCount), value) == false ||
        IsInsideSlotBounds(mPlan, plan, value) == false)
    {
        return false;
    }
    if (mHasValue.IsSet(slot) == true &&
        AreBytesEqual(value.GetDataOrNull(), mValues.GetData() + plan.Offset, plan.Bytes) == true)
    {
        return true;
    }
    const uint32 channel = findChannel(slot);
    // The schedule refuses a channel that an operation writes.
    if (channel < mPlan.ChannelSlots.GetSize() && mSchedule.Change({&channel, 1}) != Progress::Ready)
    {
        return false;
    }
    CopyBytes(value.GetDataOrNull(), mValues.GetData() + plan.Offset, plan.Bytes);
    mHasValue.Set(slot);
    recordHostValue(slot);
    return true;
}

bool Session::canRequest() const noexcept
{
    return mExecutorOrNull != nullptr && IsBusy() == false;
}

bool Session::RequestUpdate() noexcept
{
    if (canRequest() == false)
    {
        return false;
    }
    addStep(StepKind::Settle);
    return true;
}

bool Session::RequestFrame() noexcept
{
    if (canRequest() == false)
    {
        return false;
    }
    addStep(StepKind::Settle);
    addPhase(StepKind::Frame);
    return true;
}

bool Session::RequestRender() noexcept
{
    if (canRequest() == false)
    {
        return false;
    }
    addPhase(StepKind::Render);
    return true;
}

bool Session::RequestFinish(uint64 operations) noexcept
{
    if (canRequest() == false)
    {
        return false;
    }
    mFinishSelection = operations;
    addPhase(StepKind::Finish);
    return true;
}

bool Session::Reopen() noexcept
{
    return canRequest() == true && mSchedule.Reopen(PREVIEW_VIEW, mRender) == Progress::Ready;
}

bool Session::RequestRetry(uint32 operation) noexcept
{
    if (mExecutorOrNull == nullptr || operation >= mPlan.Operations.GetSize() || IsBusy() == true)
    {
        return false;
    }
    const Trigger trigger = mPlan.Schedule.Operations[operation].When;
    if (mStates[operation] != OperationState::Failed || IsPhase(trigger) == true || trigger == Trigger::RunOnce)
    {
        return RequestRun(operation);
    }
    addStep(StepKind::Retry, operation);
    addStep(StepKind::Settle);
    return true;
}

bool Session::RequestReplay() noexcept
{
    // The step queued by Activate may still wait; anything more is another request.
    if (mExecutorOrNull == nullptr || mActive.Run != 0 || mNextStep != 0 || mSteps.GetSize() > 1)
    {
        return false;
    }
    addStep(StepKind::Settle);
    for (uint32 operation = 0; operation < mPlan.Operations.GetSize(); ++operation)
    {
        if (mPlan.Schedule.Operations[operation].When == Trigger::RunOnce)
        {
            addStep(StepKind::Run, operation);
            addStep(StepKind::Settle);
        }
    }
    constexpr usize REPLAY_FRAMES = 2;
    for (usize frame = 0; frame < REPLAY_FRAMES; ++frame)
    {
        addPhase(StepKind::Frame);
        addPhase(StepKind::Render);
        addPhase(StepKind::Finish);
    }
    return true;
}

BorrowedView<const uint8> Session::GetValue(uint32 slot) const noexcept
{
    if (slot >= mPlan.Slots.GetSize() || mHasValue.IsSet(slot) == false)
    {
        return {};
    }
    return {mValues.GetData() + mPlan.Slots[slot].Offset, mPlan.Slots[slot].Bytes};
}

State Session::GetSlotState(uint32 slot) const noexcept
{
    if (slot >= mPlan.Slots.GetSize())
    {
        return State::Denied;
    }
    if (const uint32 channel = findChannel(slot); channel < mPlan.ChannelSlots.GetSize())
    {
        uint64 version = 0;
        return mSchedule.GetState(channel, version);
    }
    // Declared, but unused by the selected operations.
    return mHasValue.IsSet(slot) == true ? State::Ready : State::Unset;
}

SlotRecord Session::GetSlotRecord(uint32 slot) const noexcept
{
    return slot < mPlan.Slots.GetSize() ? mRecords[slot] : SlotRecord{};
}

OperationState Session::GetOperationState(uint32 operation) const noexcept
{
    if (operation >= mPlan.Operations.GetSize())
    {
        return OperationState::NotRun;
    }
    const OperationState state = mStates[operation];
    if (state == OperationState::Running)
    {
        return state;
    }
    const variables::Operation& plan = mPlan.Schedule.Operations[operation];
    for (uint32 index = plan.FirstInput; index < plan.FirstInput + plan.InputCount; ++index)
    {
        uint64 version = 0;
        const State input = mSchedule.GetState(mPlan.Schedule.References[index], version);
        if (input == State::Failed || input == State::Denied)
        {
            return OperationState::Blocked;
        }
    }
    return state;
}

const Status& Session::GetOperationStatus(uint32 operation) const noexcept
{
    static const Status EMPTY;
    return operation < mPlan.Operations.GetSize() ? mStatuses[operation] : EMPTY;
}
} // namespace ludus::runtime::render_callbacks
