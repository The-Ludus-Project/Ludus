#include "trial.hpp"

#include <ludus/foundation/time/time.hpp>

namespace trials
{
namespace timing = ludus::foundation::time;

bool Trial::Start(Condition condition, usize task) noexcept
{
    if (task >= TASK_COUNT)
    {
        return false;
    }
    if (mList.GetRowCount() == 0)
    {
        MenuRows rows;
        MenuSections sections;
        FillRepresentativeMenu(rows, sections, true);
        if (mList.TryInitialize({TOTAL_ROWS, MAX_SLOTS, SECTION_COUNT, CACHE_ENTRIES}) != Status::Ok ||
            mList.TrySetItems(rows, sections) != Status::Ok)
        {
            return false;
        }
    }
    VirtualListOptions options;
    options.ViewportWidth = VIEWPORT_WIDTH;
    options.ViewportHeight = VIEWPORT_HEIGHT;
    options.RowGap = ROW_GAP;
    if (condition == Condition::Slowdown)
    {
        options.Slowdown = BoundarySlowdownMode::OptInSectionSlowdown;
    }
    if (condition == Condition::Overview)
    {
        options.Overview = OverviewMode::OptInFastTraversal;
    }
    if (mList.TrySetOptions(options) != Status::Ok)
    {
        return false;
    }
    mIsDirect = condition == Condition::Trace;
    mList.SetKineticVelocity(0);
    mTarget = mList.GetSections()[TASKS[task].Target].OffsetY;
    mList.SetScrollOffset(mList.GetSections()[TASKS[task].Start].OffsetY);
    mInitialSteps = mList.GetStats().SectionSlowdownSteps;
    mFrame = 0;
    mStart = timing::Now().Nanoseconds;
    mLast = mStart;
    return mList.Update(0) == Status::Ok;
}

void Trial::advance(uint64 now) noexcept
{
    if (mIsDirect == false)
    {
        mList.StepKineticScroll(static_cast<float64>(now - mLast) / timing::NANOSECONDS_PER_SECOND);
    }
    mLast = now;
}

Sample Trial::Scroll(const WheelInput& input) noexcept
{
    const uint64 now = timing::Now().Nanoseconds;
    advance(now);
    WheelTraceEntry trace;
    if (mIsDirect == true)
    {
        // Platform already converted the units. Never multiply a line or page delta twice.
        mList.ApplyWheelScroll(static_cast<int64>(now - mStart),
                               input.Pixels,
                               WheelDeltaMode::Pixels,
                               mFrame + 1,
                               &trace);
    }
    else
    {
        // A damped impulse integrates to the input distance in the continuous baseline.
        // Reverse immediately instead of making the player fight residual coasting.
        const float64 velocity = mList.GetKineticVelocity();
        const float64 residual = velocity * input.Pixels < 0 ? 0 : velocity;
        mList.SetKineticVelocity(residual + input.Pixels * DEFAULT_KINETIC_FRICTION);
        trace.PreviousOffset = mList.GetScrollOffset();
        trace.NextOffset = trace.PreviousOffset;
        trace.CssPixels = input.Pixels;
    }
    trace.RawDelta = input.RawDelta;
    Sample sample = measure(false, now, trace, input.Unit, 0);
    constexpr usize INPUT_TIME_COLUMN = 3;
    sample[INPUT_TIME_COLUMN] = input.Milliseconds;
    return sample;
}

bool Trial::PrepareFrame(Sample& outFrame) noexcept
{
    const uint64 now = timing::Now().Nanoseconds;
    WheelTraceEntry trace;
    trace.PreviousOffset = mList.GetScrollOffset();
    advance(now);
    if (mList.Update(static_cast<int64>(now - mStart)) != Status::Ok)
    {
        return false;
    }
    const uint64 elapsed = timing::Now().Nanoseconds - now;
    trace.NextOffset = mList.GetScrollOffset();
    ++mFrame;
    outFrame = measure(true, now, trace, 0, static_cast<float64>(elapsed) / timing::NANOSECONDS_PER_MICROSECOND);
    return true;
}

Sample
Trial::measure(bool isFrame, uint64 now, const WheelTraceEntry& trace, int unit, float64 updateTime) const noexcept
{
    return {isFrame == true ? 1.0 : 0.0,
            static_cast<float64>(isFrame == true ? mFrame : mFrame + 1),
            static_cast<float64>(now - mStart) / timing::NANOSECONDS_PER_MILLISECOND,
            0,
            trace.RawDelta,
            static_cast<float64>(unit),
            trace.CssPixels,
            static_cast<float64>(trace.PreviousOffset),
            static_cast<float64>(trace.NextOffset),
            trace.WasClamped == true ? 1.0 : 0.0,
            mList.GetKineticVelocity(),
            static_cast<float64>(mList.GetStats().SectionSlowdownSteps - mInitialSteps),
            mList.GetOverviewState().IsActive == true ? 1.0 : 0.0,
            static_cast<float64>(mList.GetAnchoredSection()),
            static_cast<float64>(mTarget),
            static_cast<float64>(mList.GetMemoryReport().TotalRetainedBytes),
            updateTime};
}
} // namespace trials
