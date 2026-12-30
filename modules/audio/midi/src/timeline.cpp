#include "internal/timeline.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/sort.hpp>

namespace ludus::audio::midi
{
namespace
{
constexpr uint64 MICROSECONDS_PER_SECOND = 1000000;

bool TryAccumulate(const TempoSegment& segment, uint64 tick, uint64& outWeightedTicks) noexcept
{
    uint64 interval = 0;
    return tick >= segment.Tick &&
           foundation::TryMultiply(tick - segment.Tick, uint64{segment.MicrosecondsPerQuarter}, interval) == true &&
           foundation::TryAdd(segment.WeightedTicks, interval, outWeightedTicks) == true;
}

bool TryConvert(const Score& score, uint64 weightedTicks, uint64& outFrame) noexcept
{
    if (score.TicksPerQuarter == 0)
    {
        return false;
    }
    // Split before scaling. The remainder is less than 65536 * 10^6 even for a full uint16.
    const uint64 divisor = score.TicksPerQuarter * MICROSECONDS_PER_SECOND;
    const uint64 fraction = (weightedTicks % divisor) * DEFAULT_SAMPLE_RATE;
    const uint64 partialFrames = fraction / divisor + (fraction % divisor == 0 ? 0U : 1U);
    uint64 wholeFrames = 0;
    return foundation::TryMultiply(weightedTicks / divisor, uint64{DEFAULT_SAMPLE_RATE}, wholeFrames) == true &&
           foundation::TryAdd(wholeFrames, partialFrames, outFrame) == true;
}

bool IsEarlier(const Event& left, const Event& right) noexcept
{
    if (left.Source.Tick != right.Source.Tick)
    {
        return left.Source.Tick < right.Source.Tick;
    }
    if (left.Source.Track != right.Source.Track)
    {
        return left.Source.Track < right.Source.Track;
    }
    return left.Source.Ordinal < right.Source.Ordinal;
}

usize FindFirstFrame(const Score& score, uint64 frame) noexcept
{
    usize first = 0;
    usize last = score.Events.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (score.Events[middle].Frame < frame)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    return first;
}
} // namespace

bool TryGetFrame(const Score& score, uint64 tick, uint64& outFrame) noexcept
{
    if (score.Tempos.IsEmpty() == true || tick > score.EndTick)
    {
        return false;
    }
    usize first = 0;
    usize last = score.Tempos.GetSize();
    while (first + 1 < last)
    {
        const usize middle = first + (last - first) / 2;
        if (score.Tempos[middle].Tick <= tick)
        {
            first = middle;
        }
        else
        {
            last = middle;
        }
    }
    uint64 weightedTicks = 0;
    return TryAccumulate(score.Tempos[first], tick, weightedTicks) == true &&
           TryConvert(score, weightedTicks, outFrame) == true;
}

foundation::BorrowedView<const Event> GetEvents(const Score& score, uint64 startFrame, uint64 endFrame) noexcept
{
    if (startFrame >= endFrame || score.Events.IsEmpty() == true)
    {
        return {};
    }
    const usize first = FindFirstFrame(score, startFrame);
    return {score.Events.GetData() + first, FindFirstFrame(score, endFrame) - first};
}

namespace internal
{
bool IsCancelled(Cancellation cancellation) noexcept
{
    return cancellation.IsRequestedOrNull != nullptr &&
           cancellation.IsRequestedOrNull(cancellation.ContextOrNull) == true;
}

Diagnostic BuildTimeline(Score& inoutScore, Cancellation cancellation) noexcept
{
    foundation::Sort(inoutScore.Events.GetData(), inoutScore.Events.GetSize(), IsEarlier);
    // Storage for the initial rate and each subsequent tempo was reserved by the counting pass.
    inoutScore.Tempos.Add(TempoSegment{});
    for (Event& event : inoutScore.Events)
    {
        if (IsCancelled(cancellation) == true)
        {
            return {Status::Cancelled, event.Source, "Timing cancelled. Retry to prepare this score."};
        }
        TempoSegment& segment = inoutScore.Tempos.GetLast();
        uint64 weightedTicks = 0;
        if (TryAccumulate(segment, event.Source.Tick, weightedTicks) == false ||
            TryConvert(inoutScore, weightedTicks, event.Frame) == false)
        {
            return {Status::Overflow, event.Source, "Timing overflow. Export a shorter selection with smaller rests."};
        }
        if (event.Type == Kind::Tempo)
        {
            if (event.Source.Tick == segment.Tick)
            {
                segment.MicrosecondsPerQuarter = event.Value;
            }
            else
            {
                inoutScore.Tempos.Add(TempoSegment{event.Source.Tick, weightedTicks, event.Value});
            }
        }
    }
    const Event& end = inoutScore.Events.GetLast();
    if (end.Frame > MAX_FRAMES)
    {
        return {Status::Limit,
                end.Source,
                "PCM16 WAV exceeds the import byte limit. Export a shorter selection or use external FLAC.",
                WAV_HEADER_BYTES + end.Frame * FRAME_BYTES,
                BROWSER_ENCODED_CAP_BYTES};
    }
    inoutScore.EndTick = end.Source.Tick;
    inoutScore.EndFrame = end.Frame;
    return {};
}
} // namespace internal
} // namespace ludus::audio::midi
