#include <ludus/runtime/render_variables/schedule.hpp>

namespace ludus::runtime::variables
{
namespace
{
constexpr uint64 FIRST_VERSION = 1;

struct Guard final
{
    bool& IsBusy;
    ~Guard() noexcept
    {
        IsBusy = false;
    }
};

bool IsDerived(Trigger trigger) noexcept
{
    return trigger == Trigger::Activated || trigger == Trigger::InputsChanged;
}

/// Order request results by urgency: a repair outranks waiting, which outranks success.
Progress GetWorse(Progress left, Progress right) noexcept
{
    if (left == Progress::Blocked || right == Progress::Blocked)
    {
        return Progress::Blocked;
    }
    return left == Progress::Pending || right == Progress::Pending ? Progress::Pending : Progress::Ready;
}

BorrowedView<const uint32> GetRange(BorrowedView<const uint32> references, uint32 first, uint32 count) noexcept
{
    return {references.GetDataOrNull() + first, count};
}

bool Contains(BorrowedView<const uint32> channels, uint32 channel) noexcept
{
    for (const uint32 candidate : channels)
    {
        if (candidate == channel)
        {
            return true;
        }
    }
    return false;
}
} // namespace

bool Schedule::checkPlan(const Plan& plan) noexcept
{
    const usize operationCount = plan.Operations.GetSize();
    const usize referenceCount = plan.References.GetSize();
    if (plan.Operations.IsValid() == false || plan.References.IsValid() == false ||
        plan.DependentStart.IsValid() == false || plan.Dependents.IsValid() == false || operationCount == 0 ||
        operationCount > MAX_OPERATIONS || referenceCount > MAX_REFERENCES || plan.ChannelCount == 0 ||
        plan.ChannelCount > MAX_CHANNELS || plan.DependentStart.GetSize() != plan.ChannelCount + usize{1} ||
        plan.DependentStart[0] != 0 || plan.DependentStart[plan.ChannelCount] != plan.Dependents.GetSize())
    {
        return false;
    }
    for (uint32 position = 0; position < operationCount; ++position)
    {
        const Operation& operation = plan.Operations[position];
        const uint64 end = uint64{operation.FirstOutput} + operation.OutputCount;
        if (static_cast<usize>(operation.When) >= TRIGGER_COUNT || operation.OutputCount > MAX_OUTPUTS ||
            uint64{operation.FirstInput} + operation.InputCount > referenceCount ||
            uint64{operation.FirstPrevious} + operation.PreviousCount > referenceCount || end > referenceCount)
        {
            return false;
        }
        for (uint32 i = operation.FirstOutput; i < end; ++i)
        {
            const uint32 channel = plan.References[i];
            if (channel >= plan.ChannelCount || mChannels[channel].HasWriter == true)
            {
                return false;
            }
            mChannels[channel].HasWriter = true;
            mChannels[channel].Writer = position;
        }
    }
    // A consumer follows its producer, reads each input once, and the reverse edges
    // list exactly the readers of each channel in plan order.
    for (uint32 position = 0; position < operationCount; ++position)
    {
        const Operation& operation = plan.Operations[position];
        for (uint32 i = 0; i < operation.InputCount + operation.PreviousCount; ++i)
        {
            const uint32 index = i < operation.InputCount ? operation.FirstInput + i
                                                          : operation.FirstPrevious + (i - operation.InputCount);
            const uint32 channel = plan.References[index];
            if (channel >= plan.ChannelCount)
            {
                return false;
            }
            if (i < operation.InputCount &&
                ((mChannels[channel].HasWriter == true && mChannels[channel].Writer >= position) ||
                 Contains(GetRange(plan.References, operation.FirstInput, i), channel) == true))
            {
                return false;
            }
        }
    }
    for (uint32 channel = 0; channel < plan.ChannelCount; ++channel)
    {
        uint32 cursor = plan.DependentStart[channel];
        const uint32 end = plan.DependentStart[channel + 1];
        if (end < cursor)
        {
            return false;
        }
        for (uint32 position = 0; position < operationCount; ++position)
        {
            const Operation& operation = plan.Operations[position];
            if (Contains(GetRange(plan.References, operation.FirstInput, operation.InputCount), channel) == true)
            {
                if (cursor == end || plan.Dependents[cursor] != position)
                {
                    return false;
                }
                ++cursor;
            }
        }
        if (cursor != end)
        {
            return false;
        }
    }
    return true;
}

Progress Schedule::Activate(const Plan& plan, Evaluator& inoutEvaluator) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    Retire();
    mChannels = {};
    if (checkPlan(plan) == false)
    {
        mChannels = {};
        return Progress::InvalidPlan;
    }
    for (uint32 channel = 0; channel < plan.ChannelCount; ++channel)
    {
        Channel& state = mChannels[channel];
        state.Version = state.HasWriter == true ? 0 : FIRST_VERSION;
        state.Status = state.HasWriter == true ? State::Unset : State::Ready;
    }
    mPlan = plan;
    mEvaluatorOrNull = &inoutEvaluator;
    mSeen = {};
    mStarted = {};
    mCounters = {};
    for (uint32 position = 0; position < plan.Operations.GetSize(); ++position)
    {
        const Trigger trigger = plan.Operations[position].When;
        mTriggers[static_cast<usize>(trigger)].Set(position);
        if (IsDerived(trigger) == true)
        {
            mDirty.Set(position);
        }
    }
    return Progress::Ready;
}

void Schedule::Retire() noexcept
{
    if (mEvaluatorOrNull != nullptr)
    {
        for (usize position = mIsRunning.FindNextSet(0); position < MAX_OPERATIONS;
             position = mIsRunning.FindNextSet(position + 1))
        {
            mEvaluatorOrNull->Discard({static_cast<uint32>(position), mJobs[position].Run});
        }
    }
    mPlan = {};
    mEvaluatorOrNull = nullptr;
    mJobs = {};
    mViews = {};
    mTriggers = {};
    mDirty = {};
    mForced = {};
    mHasResult = {};
    mHasFailed = {};
    mIsRunning = {};
    mLastFrame = 0;
    mJobCount = 0;
}

bool Schedule::isKnown(uint32 operation) const noexcept
{
    return mEvaluatorOrNull != nullptr && operation < mPlan.Operations.GetSize();
}

void Schedule::touch(uint32 channel) noexcept
{
    for (uint32 i = mPlan.DependentStart[channel]; i < mPlan.DependentStart[channel + 1]; ++i)
    {
        mDirty.Set(mPlan.Dependents[i]);
    }
}

void Schedule::setOutputs(uint32 operation, State status) noexcept
{
    const Operation& plan = mPlan.Operations[operation];
    for (uint32 i = plan.FirstOutput; i < plan.FirstOutput + plan.OutputCount; ++i)
    {
        const uint32 channel = mPlan.References[i];
        if (mChannels[channel].Status != status)
        {
            mChannels[channel].Status = status;
            touch(channel);
        }
    }
}

Progress Schedule::getInputs(uint32 operation) const noexcept
{
    const Operation& plan = mPlan.Operations[operation];
    Progress result = Progress::Ready;
    for (uint32 i = plan.FirstInput; i < plan.FirstInput + plan.InputCount; ++i)
    {
        const State status = mChannels[mPlan.References[i]].Status;
        if (status == State::Denied || status == State::Failed)
        {
            return Progress::Blocked;
        }
        if (status != State::Ready)
        {
            result = Progress::Pending;
        }
    }
    return result;
}

bool Schedule::isCurrent(uint32 operation) const noexcept
{
    if (mHasResult.IsSet(operation) == false && mHasFailed.IsSet(operation) == false)
    {
        return false;
    }
    const Operation& plan = mPlan.Operations[operation];
    for (uint32 i = plan.FirstInput; i < plan.FirstInput + plan.InputCount; ++i)
    {
        if (mSeen[i] != mChannels[mPlan.References[i]].Version)
        {
            return false;
        }
    }
    return true;
}

void Schedule::fail(uint32 operation, State status) noexcept
{
    const Operation& plan = mPlan.Operations[operation];
    for (uint32 i = plan.FirstInput; i < plan.FirstInput + plan.InputCount; ++i)
    {
        mSeen[i] = mStarted[i];
    }
    ++mCounters.Failed;
    mHasFailed.Set(operation);
    setOutputs(operation, status);
}

Progress Schedule::start(uint32 operation, Reason why, uint64 view, uint64 render, bool canDefer) noexcept
{
    const Operation& plan = mPlan.Operations[operation];
    usize count = 0;
    for (uint32 i = plan.FirstInput; i < plan.FirstInput + plan.InputCount; ++i)
    {
        mStarted[i] = mChannels[mPlan.References[i]].Version;
        mScratch[count++] = mStarted[i];
    }
    for (uint32 i = plan.FirstPrevious; i < plan.FirstPrevious + plan.PreviousCount; ++i)
    {
        mScratch[count++] = mChannels[mPlan.References[i]].Version;
    }
    const uint64 run = ++mLastRun;
    ++mCounters.Evaluations[static_cast<usize>(why)];
    const Invocation invocation
    {
        .Operation = operation,
        .Why = why,
        .Run = run,
        .View = view,
        .Render = render,
        .Versions = {mScratch.GetData(), count},
        .CanDefer = canDefer == true && mJobCount < MAX_JOBS,
    };
    const Outcome outcome = mEvaluatorOrNull->Evaluate(invocation);
    if (outcome == Outcome::Busy)
    {
        mDirty.Set(operation);
        return Progress::Pending;
    }
    mDirty.Reset(operation);
    mForced.Reset(operation);
    if (outcome == Outcome::Staged)
    {
        return publish(operation, run);
    }
    if (outcome == Outcome::Deferred && invocation.CanDefer == true)
    {
        mJobs[operation] = { .Run = run, .Why = why };
        mIsRunning.Set(operation);
        ++mJobCount;
        ++mCounters.Deferred;
        setOutputs(operation, State::Pending);
        return Progress::Pending;
    }
    if (outcome == Outcome::Deferred)
    {
        // A job the schedule did not allow cannot publish.
        mEvaluatorOrNull->Discard({operation, run});
    }
    fail(operation, State::Failed);
    return Progress::Blocked;
}

Progress Schedule::publish(uint32 operation, uint64 run) noexcept
{
    uint64 changed = 0;
    if (mEvaluatorOrNull->Publish({operation, run}, changed) == false)
    {
        fail(operation, State::Failed);
        return Progress::Blocked;
    }
    const Operation& plan = mPlan.Operations[operation];
    for (uint32 i = 0; i < plan.OutputCount; ++i)
    {
        const uint32 channel = mPlan.References[plan.FirstOutput + i];
        Channel& state = mChannels[channel];
        const bool isNew = state.Version == 0 || (changed & (uint64{1} << i)) != 0;
        const bool wasReady = state.Status == State::Ready;
        state.Version += isNew == true ? 1 : 0;
        state.Status = State::Ready;
        if (isNew == true || wasReady == false)
        {
            touch(channel);
        }
    }
    for (uint32 i = plan.FirstInput; i < plan.FirstInput + plan.InputCount; ++i)
    {
        mSeen[i] = mStarted[i];
    }
    mHasResult.Set(operation);
    mHasFailed.Reset(operation);
    ++mCounters.Published;
    mCounters.Unchanged += changed == 0 ? 1 : 0;
    return Progress::Ready;
}

void Schedule::propagate() noexcept
{
    for (usize position = mDirty.FindNextSet(0); position < MAX_OPERATIONS; position = mDirty.FindNextSet(position + 1))
    {
        const uint32 operation = static_cast<uint32>(position);
        const Trigger trigger = mPlan.Operations[operation].When;
        // Phase operations run with their own events, and running jobs recheck their inputs
        // on completion, so neither needs a revisit.
        if (IsDerived(trigger) == false || mIsRunning.IsSet(operation) == true)
        {
            mDirty.Reset(operation);
            continue;
        }
        ++mCounters.Visited;
        const bool isForced = mForced.IsSet(operation);
        if (trigger == Trigger::Activated && mHasResult.IsSet(operation) == true && isForced == false)
        {
            mDirty.Reset(operation);
            continue;
        }
        const Progress inputs = getInputs(operation);
        if (inputs != Progress::Ready)
        {
            // An unavailable input reaches consumers through the outputs' state, and its
            // return marks this operation dirty again.
            ++mCounters.Blocked;
            mDirty.Reset(operation);
            setOutputs(operation, inputs == Progress::Pending ? State::Pending : State::Failed);
            continue;
        }
        if (isForced == false && isCurrent(operation) == true)
        {
            ++mCounters.Skipped;
            mDirty.Reset(operation);
            setOutputs(operation, mHasFailed.IsSet(operation) == true ? State::Failed : State::Ready);
            continue;
        }
        const Reason why = isForced == true                      ? Reason::ExplicitRun
                           : mHasResult.IsSet(operation) == true ? Reason::Changed
                                                                 : Reason::FirstUse;
        (void)start(operation, why, 0, 0, true);
    }
}

Progress Schedule::runPhase(Trigger trigger, uint64 selection, Reason why, uint64 view, uint64 render) noexcept
{
    Progress result = Progress::Ready;
    const Mask& operations = mTriggers[static_cast<usize>(trigger)];
    for (usize position = operations.FindNextSet(0); position < MAX_OPERATIONS;
         position = operations.FindNextSet(position + 1))
    {
        const uint32 operation = static_cast<uint32>(position);
        if ((selection & (uint64{1} << operation)) == 0)
        {
            continue;
        }
        const Progress inputs = getInputs(operation);
        if (inputs != Progress::Ready)
        {
            ++mCounters.Blocked;
            setOutputs(operation, inputs == Progress::Pending ? State::Pending : State::Failed);
            result = GetWorse(result, inputs);
            continue;
        }
        result = GetWorse(result, start(operation, why, view, render, false));
    }
    return result;
}

Progress Schedule::Change(BorrowedView<const uint32> channels) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (mEvaluatorOrNull == nullptr)
    {
        return Progress::Inactive;
    }
    if (channels.IsValid() == false)
    {
        return Progress::Denied;
    }
    for (const uint32 channel : channels)
    {
        if (channel >= mPlan.ChannelCount || mChannels[channel].HasWriter == true ||
            mChannels[channel].Status == State::Denied)
        {
            return Progress::Denied;
        }
    }
    for (const uint32 channel : channels)
    {
        ++mChannels[channel].Version;
        touch(channel);
    }
    return Progress::Ready;
}

Progress Schedule::Remove(uint32 channel) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (mEvaluatorOrNull == nullptr)
    {
        return Progress::Inactive;
    }
    if (channel >= mPlan.ChannelCount || mChannels[channel].HasWriter == true ||
        mChannels[channel].Status == State::Denied)
    {
        return Progress::Denied;
    }
    mChannels[channel].Status = State::Denied;
    touch(channel);
    return Progress::Ready;
}

Progress Schedule::Restore(uint32 channel) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (mEvaluatorOrNull == nullptr)
    {
        return Progress::Inactive;
    }
    if (channel >= mPlan.ChannelCount || mChannels[channel].Status != State::Denied)
    {
        return Progress::Denied;
    }
    mChannels[channel].Status = State::Ready;
    ++mChannels[channel].Version;
    touch(channel);
    return Progress::Ready;
}

Progress Schedule::Present(uint64 frame) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (mEvaluatorOrNull == nullptr)
    {
        return Progress::Inactive;
    }
    if (frame <= mLastFrame)
    {
        return Progress::Stale;
    }
    mIsBusy = true;
    const Guard guard{mIsBusy};
    mLastFrame = frame;
    propagate();
    return runPhase(Trigger::HostFrame, ALL_OPERATIONS, Reason::Presentation, 0, 0);
}

Progress Schedule::Prepare(uint64 view, uint64 render) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (mEvaluatorOrNull == nullptr)
    {
        return Progress::Inactive;
    }
    if (view == 0 || render == 0)
    {
        return Progress::Denied;
    }
    ViewState* slotOrNull = nullptr;
    for (ViewState& slot : mViews)
    {
        if (slot.View == view)
        {
            if (render == slot.Render)
            {
                ++mCounters.Reused;
                return Progress::Reused;
            }
            if (render < slot.Render)
            {
                return Progress::Stale;
            }
            slotOrNull = &slot;
            break;
        }
        if (slotOrNull == nullptr && slot.View == 0)
        {
            slotOrNull = &slot;
        }
    }
    if (slotOrNull == nullptr)
    {
        return Progress::Capacity;
    }
    mIsBusy = true;
    const Guard guard{mIsBusy};
    propagate();
    const Progress result = runPhase(Trigger::BeforeRender, ALL_OPERATIONS, Reason::Render, view, render);
    if (result == Progress::Ready)
    {
        slotOrNull->View = view;
        slotOrNull->Render = render;
    }
    return result;
}

Progress Schedule::CloseView(uint64 view) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    for (ViewState& slot : mViews)
    {
        if (view != 0 && slot.View == view)
        {
            slot = {};
            return Progress::Ready;
        }
    }
    return Progress::Stale;
}

Progress Schedule::Finish(uint64 view, uint64 render, uint64 operations) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (mEvaluatorOrNull == nullptr)
    {
        return Progress::Inactive;
    }
    for (ViewState& slot : mViews)
    {
        if (view != 0 && slot.View == view)
        {
            if (render != slot.Render || render == slot.Finished)
            {
                return Progress::Stale;
            }
            mIsBusy = true;
            const Guard guard{mIsBusy};
            slot.Finished = render;
            return runPhase(Trigger::Completion, operations, Reason::Completion, view, render);
        }
    }
    return Progress::Stale;
}

Progress Schedule::Reopen(uint64 view, uint64 render) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (mEvaluatorOrNull == nullptr)
    {
        return Progress::Inactive;
    }
    for (ViewState& slot : mViews)
    {
        if (view != 0 && slot.View == view && slot.Render == render)
        {
            slot.Finished = 0;
            return Progress::Ready;
        }
    }
    return Progress::Stale;
}

Progress Schedule::Run(uint32 operation) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (mEvaluatorOrNull == nullptr)
    {
        return Progress::Inactive;
    }
    const Trigger trigger = isKnown(operation) == true ? mPlan.Operations[operation].When : Trigger::HostFrame;
    if (IsDerived(trigger) == false && trigger != Trigger::RunOnce)
    {
        return Progress::Denied;
    }
    if (mIsRunning.IsSet(operation) == true)
    {
        return Progress::Pending;
    }
    const Progress inputs = getInputs(operation);
    if (inputs != Progress::Ready)
    {
        ++mCounters.Blocked;
        return inputs;
    }
    mIsBusy = true;
    const Guard guard{mIsBusy};
    return start(operation, Reason::ExplicitRun, 0, 0, true);
}

Progress Schedule::Refresh(uint32 operation) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (isKnown(operation) == false || IsDerived(mPlan.Operations[operation].When) == false)
    {
        return mEvaluatorOrNull == nullptr ? Progress::Inactive : Progress::Denied;
    }
    mForced.Set(operation);
    mDirty.Set(operation);
    return Progress::Ready;
}

Progress Schedule::Retry(uint32 operation) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (isKnown(operation) == false || IsDerived(mPlan.Operations[operation].When) == false)
    {
        return mEvaluatorOrNull == nullptr ? Progress::Inactive : Progress::Denied;
    }
    if (mHasFailed.IsSet(operation) == false)
    {
        return Progress::Ready;
    }
    return Refresh(operation);
}

Progress Schedule::Complete(Ticket ticket, bool isSuccess) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    const uint32 operation = ticket.Operation;
    const uint64 run = ticket.Run;
    if (isKnown(operation) == false || mIsRunning.IsSet(operation) == false || mJobs[operation].Run != run)
    {
        return Progress::Stale;
    }
    mIsBusy = true;
    const Guard guard{mIsBusy};
    mIsRunning.Reset(operation);
    --mJobCount;
    if (isSuccess == false)
    {
        mEvaluatorOrNull->Discard(ticket);
        fail(operation, State::Failed);
        return Progress::Blocked;
    }
    const Operation& plan = mPlan.Operations[operation];
    for (uint32 i = plan.FirstInput; i < plan.FirstInput + plan.InputCount; ++i)
    {
        const Channel& input = mChannels[mPlan.References[i]];
        if (input.Version != mStarted[i] || input.Status != State::Ready)
        {
            // Keep only the newest revision: evaluate it at the next boundary.
            mEvaluatorOrNull->Discard(ticket);
            ++mCounters.Stale;
            mDirty.Set(operation);
            return Progress::Stale;
        }
    }
    return publish(operation, run);
}

Progress Schedule::Cancel(uint32 operation) noexcept
{
    if (mIsBusy == true)
    {
        return Progress::Busy;
    }
    if (isKnown(operation) == false || mIsRunning.IsSet(operation) == false)
    {
        return Progress::Stale;
    }
    mIsRunning.Reset(operation);
    --mJobCount;
    mEvaluatorOrNull->Discard({operation, mJobs[operation].Run});
    fail(operation, State::Failed);
    return Progress::Ready;
}

State Schedule::GetState(uint32 channel, uint64& outVersion) const noexcept
{
    if (mEvaluatorOrNull == nullptr || channel >= mPlan.ChannelCount)
    {
        return State::Denied;
    }
    outVersion = mChannels[channel].Version;
    return mChannels[channel].Status;
}
} // namespace ludus::runtime::variables
