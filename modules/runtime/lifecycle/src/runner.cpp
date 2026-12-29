#include <ludus/runtime/lifecycle/runner.h>

#include <ludus/foundation/base/checked_integer.hpp>

// Thanks to Jason Gregory, Game Engine Architecture, 3rd ed., section 6.1,
// "Subsystem Start-Up and Shut-Down", pp. 417-425, for explicit subsystem order;
// and Scott Bilas, "An Automatic Singleton Utility", Game Programming Gems,
// section 1.3, pp. 36-40, for separating controlled lifetime from access.
// This independently written coordinator uses caller-owned storage and a partial
// attempt journal; it does not adopt singleton registration or their sample code.
// Thanks to Julien Hamaide, "Multithread Job and Dependency System", Game
// Programming Gems 7, section 1.9, pp. 87-96, for explicit dependency completion;
// and Graham Wihlidal, "Responsive UI During Intensive Processing", Game Engine
// Toolset Development, chapter 37, pp. 423-430, for cooperative cancellation.
// We adapt completion into serial, nonblocking polls: a stop request cannot prove
// retirement, and a late start success must still be stopped.
// Sources consulted and departures: docs/architecture/module-lifecycle-reference-review.md.
namespace ludus::runtime::lifecycle
{
using namespace foundation;

Runner::Runner(BorrowedView<const Node> plan, BorrowedView<NodeRecord> records, BorrowedView<usize> journal) noexcept
    : mPlan(plan), mRecords(records), mJournal(journal)
{
}

bool Runner::validate() noexcept
{
    mPlanDiagnostic = {};
    if (mPlan.IsValid() == false || mRecords.IsValid() == false || mJournal.IsValid() == false ||
        mRecords.GetSize() < mPlan.GetSize() || mJournal.GetSize() < mPlan.GetSize())
    {
        mPlanDiagnostic.Error = PlanError::Capacity;
        return false;
    }
    for (usize id = 0; id < mPlan.GetSize(); ++id)
    {
        mRecords[id] = {};
    }
    for (usize position = 0; position < mPlan.GetSize(); ++position)
    {
        const Node& node = mPlan[position];
        PlanError error = PlanError::None;
        if (node.Id >= mPlan.GetSize())
        {
            error = PlanError::InvalidId;
        }
        else if (mRecords[node.Id].Position != INVALID_NODE)
        {
            error = PlanError::DuplicateId;
        }
        else if (node.Providers.IsValid() == false)
        {
            error = PlanError::InvalidProvider;
        }
        else if (node.Name.empty() == true)
        {
            error = PlanError::MissingName;
        }
        else if (node.BeginStart == nullptr || node.PollStart == nullptr || node.BeginStop == nullptr ||
                 node.PollStop == nullptr)
        {
            error = PlanError::MissingCallback;
        }
        if (error != PlanError::None)
        {
            mPlanDiagnostic = { .Error = error, .NodeId = node.Id };
            return false;
        }
        mRecords[node.Id].Position = position;
    }
    return validateProviders();
}

bool Runner::validateProviders() noexcept
{
    // Before the attempt begins, the journal is scratch storage: entry i holds the
    // position of the last consumer that listed provider i, which finds repeated
    // edges in O(V + E) without allocation.
    for (usize id = 0; id < mPlan.GetSize(); ++id)
    {
        mJournal[id] = INVALID_NODE;
    }
    for (usize position = 0; position < mPlan.GetSize(); ++position)
    {
        const Node& node = mPlan[position];
        for (const usize provider : node.Providers)
        {
            PlanError error = PlanError::None;
            if (provider >= mPlan.GetSize())
            {
                error = PlanError::InvalidProvider;
            }
            else if (provider == node.Id)
            {
                error = PlanError::SelfProvider;
            }
            else if (mJournal[provider] == position)
            {
                error = PlanError::DuplicateProvider;
            }
            else if (mRecords[provider].Position > position)
            {
                error = isProviderCycle(node, provider) == true ? PlanError::ProviderCycle : PlanError::ProviderOrder;
            }
            if (error != PlanError::None)
            {
                mPlanDiagnostic = { .Error = error, .NodeId = node.Id, .ProviderId = provider };
                return false;
            }
            mJournal[provider] = position;
        }
    }
    return true;
}

bool Runner::isProviderCycle(const Node& consumer, usize providerId) noexcept
{
    // Bounded diagnostic DFS: does the forward provider transitively depend on its
    // consumer? Each node is marked when pushed, so the journal-backed stack never
    // exceeds the plan size and the search is O(V + E). It distinguishes a cycle
    // from a merely misordered plan; it never repairs the plan.
    usize depth = 0;
    mJournal[depth++] = providerId;
    mRecords[providerId].State = NodeState::Starting;
    bool isCycle = false;
    while (depth > 0 && isCycle == false)
    {
        const usize id = mJournal[--depth];
        for (const usize provider : mPlan[mRecords[id].Position].Providers)
        {
            if (provider == consumer.Id)
            {
                isCycle = true;
                break;
            }
            // Later nodes are not validated yet; their invalid edges cannot close a cycle.
            if (provider < mPlan.GetSize() && mRecords[provider].State == NodeState::Dormant)
            {
                mRecords[provider].State = NodeState::Starting;
                mJournal[depth++] = provider;
            }
        }
    }
    for (usize id = 0; id < mPlan.GetSize(); ++id)
    {
        mRecords[id].State = NodeState::Dormant;
    }
    return isCycle;
}

BeginStatus Runner::Begin() noexcept
{
    if (mIsAdvancing == true || (mState != State::Idle && mState != State::Stopped))
    {
        return BeginStatus::Busy;
    }
    if (validate() == false)
    {
        return BeginStatus::InvalidPlan;
    }
    if (core::TryAdd(mGeneration, uint64{1}, mGeneration) == false)
    {
        return BeginStatus::GenerationExhausted;
    }
    if (mState == State::Stopped)
    {
        mStopLatch.store(StopLatch::Open);
    }
    mNext = 0;
    mJournalSize = 0;
    mAttemptedCount = 0;
    mOutcome = Outcome::None;
    mFailure = {};
    mCleanupFailure = {};
    mState = State::Starting;
    return BeginStatus::Started;
}

void Runner::RequestStop() noexcept
{
    StopLatch expected = StopLatch::Open;
    (void)mStopLatch.compare_exchange_strong(expected, StopLatch::Requested);
}

void Runner::enterCleanup() noexcept
{
    mStopLatch.store(StopLatch::Closed);
    mState = mJournalSize == 0 ? State::Stopped : State::Stopping;
}

void Runner::observeStopRequest() noexcept
{
    if (mStopLatch.load() == StopLatch::Requested)
    {
        mOutcome = mState == State::Starting ? Outcome::Cancelled : Outcome::Completed;
        enterCleanup();
    }
}

bool Runner::ReportFailure(usize nodeId, ErrorCode error) noexcept
{
    if (mIsAdvancing == true || nodeId >= mPlan.GetSize() || (mState != State::Starting && mState != State::Ready))
    {
        return false;
    }
    mFailure = { .NodeId = nodeId, .Source = FailureSource::Runtime, .Error = error };
    mOutcome = Outcome::RuntimeFailed;
    enterCleanup();
    return true;
}

void Runner::blockCleanup(FailureSource source, ErrorCode error) noexcept
{
    const usize id = mPlan[mJournal[mJournalSize - 1]].Id;
    NodeRecord& record = mRecords[id];
    record.State = NodeState::CleanupBlocked;
    record.Error = error;
    mCleanupFailure = { .NodeId = id, .Source = source, .Error = error };
    mState = State::CleanupBlocked;
}

bool Runner::BlockCleanup(ErrorCode error) noexcept
{
    if (mIsAdvancing == true || mState != State::Stopping || mJournalSize == 0)
    {
        return false;
    }
    // A deadline can quarantine an already-issued stop, never skip BeginStop.
    if (mRecords[mPlan[mJournal[mJournalSize - 1]].Id].State != NodeState::Stopping)
    {
        return false;
    }
    blockCleanup(FailureSource::Deadline, error);
    return true;
}

bool Runner::ResumeCleanup() noexcept
{
    if (mIsAdvancing == true || mState != State::CleanupBlocked)
    {
        return false;
    }
    mRecords[mPlan[mJournal[mJournalSize - 1]].Id].State = NodeState::Stopping;
    mState = State::Stopping;
    return true;
}

void Runner::startOne() noexcept
{
    const Node& node = mPlan[mNext];
    NodeRecord& record = mRecords[node.Id];
    const bool isBegin = record.State == NodeState::Dormant;
    if (isBegin == true)
    {
        // Journal BEFORE the callback: a failed BeginStart may own resources.
        mJournal[mJournalSize++] = mNext;
        ++mAttemptedCount;
        record.State = NodeState::Starting;
    }
    const StartResult result = isBegin == true ? node.BeginStart(node.ContextOrNull, mGeneration)
                                               : node.PollStart(node.ContextOrNull, mGeneration);
    record.Error = result.Error;
    record.WaitReason = result.WaitReason;
    if (result.Status == StartStatus::Failed)
    {
        record.State = NodeState::Failed;
        mFailure =
        {
            .NodeId = node.Id,
            .Source = isBegin == true ? FailureSource::BeginStart : FailureSource::PollStart,
            .Error = result.Error,
        };
        mOutcome = Outcome::StartFailed;
        enterCleanup();
        return;
    }

    // Stop takes precedence over publishing a success. The adapter still owns
    // any resources acquired by the callback and will be stopped via the journal.
    observeStopRequest();
    if (mState == State::Starting && result.Status == StartStatus::Ready)
    {
        record.State = NodeState::Ready;
        ++mNext;
    }
}

void Runner::stopOne() noexcept
{
    const Node& node = mPlan[mJournal[mJournalSize - 1]];
    NodeRecord& record = mRecords[node.Id];
    const bool isBegin = record.State != NodeState::Stopping;
    record.State = NodeState::Stopping;
    const StopResult result = isBegin == true ? node.BeginStop(node.ContextOrNull, mGeneration)
                                              : node.PollStop(node.ContextOrNull, mGeneration);
    record.Error = result.Error;
    record.WaitReason = result.WaitReason;
    if (result.Status == StopStatus::Stopped)
    {
        record.State = NodeState::Stopped;
        --mJournalSize;
        enterCleanup();
    }
    else if (result.Status == StopStatus::Unsafe)
    {
        blockCleanup(isBegin == true ? FailureSource::BeginStop : FailureSource::PollStop, result.Error);
    }
}

State Runner::Advance(usize callbackBudget, ProgressPump pump) noexcept
{
    if (mIsAdvancing == true)
    {
        return mState;
    }
    mIsAdvancing = true;
    observeStopRequest();
    if (pump.RunOrNull != nullptr && (mState == State::Starting || mState == State::Ready || mState == State::Stopping))
    {
        pump.RunOrNull(pump.ContextOrNull);
        observeStopRequest();
    }
    while (callbackBudget > 0)
    {
        observeStopRequest();
        if (mState == State::Starting)
        {
            if (mNext == mPlan.GetSize())
            {
                break;
            }
            const usize id = mPlan[mNext].Id;
            startOne();
            --callbackBudget;
            if (mState != State::Starting || mRecords[id].State == NodeState::Starting)
            {
                break;
            }
        }
        else if (mState == State::Stopping)
        {
            const usize before = mJournalSize;
            stopOne();
            --callbackBudget;
            if (mJournalSize == before)
            {
                break;
            }
        }
        else
        {
            break;
        }
    }
    // Publishing Ready requires no extra callback or owner-loop iteration.
    observeStopRequest();
    if (mState == State::Starting && mNext == mPlan.GetSize())
    {
        mState = State::Ready;
    }
    mIsAdvancing = false;
    return mState;
}

BorrowedView<const usize> Runner::GetRemainingCleanup() const noexcept
{
    return {mJournal.GetDataOrNull(), mJournalSize};
}

BorrowedView<const NodeRecord> Runner::GetRecords() const noexcept
{
    if (mRecords.IsValid() == false || mPlan.IsValid() == false)
    {
        return {};
    }
    return {mRecords.GetDataOrNull(), mRecords.GetSize() > mPlan.GetSize() ? mPlan.GetSize() : mRecords.GetSize()};
}

Report Runner::GetReport() const noexcept
{
    CleanupOutcome cleanup = CleanupOutcome::None;
    if (mState == State::CleanupBlocked)
    {
        cleanup = CleanupOutcome::Blocked;
    }
    else if (mState == State::Stopping)
    {
        cleanup = CleanupOutcome::Pending;
    }
    else if (mState == State::Stopped)
    {
        cleanup = CleanupOutcome::Complete;
    }
    return
    {
        .Generation = mGeneration,
        .RunnerState = mState,
        .Primary = mOutcome,
        .PrimaryFailure = mFailure,
        .Cleanup = cleanup,
        .CleanupFailure = mCleanupFailure,
        .AttemptedCount = mAttemptedCount,
        .StoppedCount = mAttemptedCount - mJournalSize,
        .RemainingCount = mJournalSize,
    };
}
} // namespace ludus::runtime::lifecycle
