#include <ludus/network/replication/latency.hpp>

namespace ludus::network
{
InputPrediction::InputPrediction(PredictionStep step) noexcept : mStep(step) {}

void InputPrediction::Reset(uint32 tick, const ReplicationState& state) noexcept
{
    mState = state;
    mAcknowledgedTick = tick;
    mSubmittedTick = tick;
    mStateTick = tick;
    mHasBaseline = true;
}

bool InputPrediction::Predict(uint32 tick, PredictionInput input) noexcept
{
    if (mHasBaseline == false || mStep.SimulateOrNull == nullptr || mStateTick != mSubmittedTick ||
        tick <= mStateTick || tick - mStateTick != 1)
    {
        return false;
    }

    mInputs[tick % MAX_PREDICTION_HISTORY_TICKS] = input;
    mState = mStep.SimulateOrNull(mStep.ContextOrNull, tick, mState, input);
    mStateTick = tick;
    mSubmittedTick = tick;
    return true;
}

ReconciliationResult InputPrediction::Reconcile(uint32 tick, const ReplicationState& state) noexcept
{
    if (mHasBaseline == false || mStep.SimulateOrNull == nullptr || tick <= mAcknowledgedTick)
    {
        return {};
    }

    mAcknowledgedTick = tick;
    mState = state;
    if (tick >= mSubmittedTick)
    {
        mStateTick = tick;
        mSubmittedTick = tick;
        return {ReconciliationStatus::Applied, 0};
    }

    const bool isRecovering = mStateTick != mSubmittedTick;
    mStateTick = tick;
    if (isRecovering == true)
    {
        return {ReconciliationStatus::AwaitingAuthority, 0};
    }

    const uint32 replayCount = mSubmittedTick - tick;
    if (replayCount > MAX_PREDICTION_HISTORY_TICKS)
    {
        return {ReconciliationStatus::HistoryExpired, 0};
    }

    for (uint32 index = 0; index < replayCount; ++index)
    {
        ++mStateTick;
        mState = mStep.SimulateOrNull(mStep.ContextOrNull,
                                      mStateTick,
                                      mState,
                                      mInputs[mStateTick % MAX_PREDICTION_HISTORY_TICKS]);
    }
    return {ReconciliationStatus::Applied, replayCount};
}

void ReplicationHistory::Reset() noexcept
{
    mNext = 0;
    mCount = 0;
}

const ReplicationSample& ReplicationHistory::readNewest(usize offset) const noexcept
{
    return mSamples[(mNext + mSamples.GetSize() - 1 - offset) % mSamples.GetSize()];
}

bool ReplicationHistory::Record(const ReplicationSample& sample) noexcept
{
    if (sample.Id.Generation == 0 || sample.Id.Slot >= MAX_CONFIGURED_REPLICATION_OBJECTS || sample.Type == 0 ||
        sample.View == 0 || sample.View > sample.Tick)
    {
        return false;
    }
    if (mCount != 0)
    {
        const ReplicationSample& latest = readNewest(0);
        if (sample.Id.Slot != latest.Id.Slot || sample.Tick <= latest.Tick ||
            sample.Id.Generation < latest.Id.Generation ||
            (sample.Id == latest.Id && (sample.View < latest.View || sample.Type != latest.Type)))
        {
            return false;
        }
        if (sample.Id != latest.Id || sample.View != latest.View)
        {
            Reset();
        }
    }
    mSamples[mNext] = sample;
    mNext = (mNext + 1) % mSamples.GetSize();
    if (mCount < mSamples.GetSize())
    {
        ++mCount;
    }
    return true;
}

PresentationStatus ReplicationHistory::ReadPresentation(foundation::float64 requestedTick,
                                                        ReplicationPresentation& outPresentation) const noexcept
{
    constexpr uint32 MAXIMUM_TICK = ~uint32{0};
    if (mCount == 0 || (requestedTick >= 0 && requestedTick <= MAXIMUM_TICK) == false)
    {
        return PresentationStatus::Unavailable;
    }
    const ReplicationSample& latest = readNewest(0);
    if (requestedTick > latest.Tick)
    {
        outPresentation = {latest, latest, 0};
        return PresentationStatus::Underflow;
    }

    for (usize offset = 0; offset < mCount; ++offset)
    {
        const ReplicationSample& earlier = readNewest(offset);
        if (requestedTick == earlier.Tick)
        {
            outPresentation = {earlier, earlier, 0};
            return PresentationStatus::Exact;
        }
        if (requestedTick > earlier.Tick)
        {
            const ReplicationSample& later = readNewest(offset - 1);
            const foundation::float64 fraction = (requestedTick - earlier.Tick) / (later.Tick - earlier.Tick);
            outPresentation = {earlier, later, fraction};
            return PresentationStatus::Interpolated;
        }
    }
    const ReplicationSample& oldest = readNewest(mCount - 1);
    outPresentation = {oldest, oldest, 0};
    return PresentationStatus::BeforeHistory;
}

bool ReplicationHistory::ReadRewind(ReplicationId id,
                                    uint32 serverTick,
                                    uint32 requestedTick,
                                    uint32 maxAgeTicks,
                                    bool isEligible,
                                    ReplicationSample& outSample) const noexcept
{
    if (isEligible == false || mCount == 0 || requestedTick == 0 || requestedTick > serverTick ||
        serverTick - requestedTick > maxAgeTicks || serverTick - requestedTick > MAX_REWIND_AGE_TICKS)
    {
        return false;
    }
    const ReplicationSample& latest = readNewest(0);
    if (latest.Id != id || latest.Tick > serverTick)
    {
        return false;
    }
    for (usize offset = 0; offset < mCount; ++offset)
    {
        const ReplicationSample& sample = readNewest(offset);
        if (sample.Tick == requestedTick)
        {
            outSample = sample;
            return true;
        }
        if (sample.Tick < requestedTick)
        {
            break;
        }
    }
    return false;
}
} // namespace ludus::network
