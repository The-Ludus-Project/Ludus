#include <ludus/gameplay/ambience/ambience_route.h>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::ambience
{
namespace zone_format = content::ambience;

namespace
{
[[nodiscard]] float64 GetDistance(const math::Vector3d& from, const math::Vector3d& to) noexcept
{
    const float64 x = to.X - from.X;
    const float64 y = to.Y - from.Y;
    const float64 z = to.Z - from.Z;
    return math::Sqrt((x * x) + (y * y) + (z * z));
}

[[nodiscard]] float64 ComputeRouteLength(BorrowedView<const math::Vector3d> pointsWorld) noexcept
{
    float64 length = 0;
    for (usize i = 1; i < pointsWorld.GetSize(); ++i)
    {
        length += GetDistance(pointsWorld[i - 1], pointsWorld[i]);
    }
    return length;
}

[[nodiscard]] math::Vector3d GetRoutePosition(BorrowedView<const math::Vector3d> pointsWorld, float64 distance) noexcept
{
    float64 remaining = distance;
    for (usize i = 1; i < pointsWorld.GetSize(); ++i)
    {
        const math::Vector3d& from = pointsWorld[i - 1];
        const math::Vector3d& to = pointsWorld[i];
        const float64 segment = GetDistance(from, to);
        if (segment > 0 && remaining <= segment)
        {
            const float64 share = remaining / segment;
            return
            {
                .X = math::Lerp(from.X, to.X, share),
                .Y = math::Lerp(from.Y, to.Y, share),
                .Z = math::Lerp(from.Z, to.Z, share),
            };
        }
        remaining -= segment;
    }
    return pointsWorld[pointsWorld.GetSize() - 1];
}

/// One tick: advance the mix and answer its requests as a device with every cue ready would.
void AdvanceListener(AmbienceMixer& inoutMixer, const AmbienceListener& listener) noexcept
{
    inoutMixer.Advance(listener);
    for (usize i = 0; i < inoutMixer.GetCues().GetSize(); ++i)
    {
        inoutMixer.ReportStarted(i);
    }
}

[[nodiscard]] bool TryTakeEvents(AmbienceMixer& inoutMixer, Array<AmbienceEvent>& outEvents) noexcept
{
    const bool isTaken = outEvents.TryAddRange(inoutMixer.GetEvents());
    inoutMixer.ClearEvents();
    return isTaken;
}

[[nodiscard]] bool TryAddSample(const AmbienceMixer& mixer,
                                float64 distance,
                                const math::Vector3d& positionWorld,
                                AmbienceRouteLeg& inoutLeg) noexcept
{
    AmbienceRouteSample sample
    {
        .DistanceMetres = distance,
        .PositionWorld = positionWorld,
        .VoiceCount = mixer.GetVoiceCount(),
    };
    float64 loudest = AMBIENCE_AUDIBLE_GAIN;
    const BorrowedView<const AmbienceCueMix> cues = mixer.GetCues();
    for (usize i = 0; i < cues.GetSize(); ++i)
    {
        if (inoutLeg.Gains.TryAdd(cues[i].Gain) == false)
        {
            return false;
        }
        if (cues[i].Gain > loudest)
        {
            loudest = cues[i].Gain;
            sample.DominantCue = static_cast<uint32>(i);
        }
    }
    return inoutLeg.Samples.TryAdd(sample);
}

/// Gain of a cue in a sample; zero for silence.
[[nodiscard]] float64 GetGain(const AmbienceRouteLeg& leg, usize cueCount, usize sample, uint32 cue) noexcept
{
    return cue == AMBIENCE_NO_CUE ? 0 : leg.Gains[(sample * cueCount) + cue];
}

/// Finds the changes of the loudest cue and how far each one reaches along the route.
class TransitionFinder final
{
public:
    TransitionFinder(const AmbienceRouteLeg& leg, usize cueCount) noexcept : mLeg(leg), mCueCount(cueCount) {}

    [[nodiscard]] bool TryFind(Array<AmbienceTransition>& outTransitions) noexcept
    {
        usize segmentStart = 0;
        for (usize i = 1; i < mLeg.Samples.GetSize(); ++i)
        {
            if (mLeg.Samples[i].DominantCue == mLeg.Samples[i - 1].DominantCue)
            {
                continue;
            }
            usize segmentEnd = i;
            while (segmentEnd + 1 < mLeg.Samples.GetSize() &&
                   mLeg.Samples[segmentEnd + 1].DominantCue == mLeg.Samples[i].DominantCue)
            {
                ++segmentEnd;
            }
            if (outTransitions.TryAdd(measure(segmentStart, i, segmentEnd)) == false)
            {
                return false;
            }
            segmentStart = i;
        }
        return true;
    }

private:
    /// Largest power of a cue over a range of samples.
    [[nodiscard]] float64 getPeakPower(uint32 cue, usize first, usize last) const noexcept
    {
        float64 peak = 0;
        for (usize i = first; i <= last; ++i)
        {
            const float64 gain = GetGain(mLeg, mCueCount, i, cue);
            peak = math::Max(peak, gain * gain);
        }
        return peak;
    }

    /// How much of the change has happened at a sample, in [0, 1]. A change from or to silence is measured against
    /// the loudest the audible cue gets on its side of the change.
    [[nodiscard]] float64
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): from, then to.
    getProgress(usize sample, const AmbienceTransition& transition, float64 fromPeak, float64 toPeak) const noexcept
    {
        const float64 fromGain = GetGain(mLeg, mCueCount, sample, transition.FromCue);
        const float64 toGain = GetGain(mLeg, mCueCount, sample, transition.ToCue);
        const float64 fromPower = fromGain * fromGain;
        const float64 toPower = toGain * toGain;
        if (transition.FromCue == AMBIENCE_NO_CUE)
        {
            return toPeak > 0 ? toPower / toPeak : 1;
        }
        if (transition.ToCue == AMBIENCE_NO_CUE)
        {
            return fromPeak > 0 ? 1 - (fromPower / fromPeak) : 0;
        }
        return fromPower + toPower > 0 ? toPower / (fromPower + toPower) : 0;
    }

    [[nodiscard]] AmbienceTransition measure(usize first, usize crossover, usize last) const noexcept
    {
        AmbienceTransition transition
        {
            .FromCue = mLeg.Samples[crossover - 1].DominantCue,
            .ToCue = mLeg.Samples[crossover].DominantCue,
            .CrossoverMetres = mLeg.Samples[crossover].DistanceMetres,
        };
        const float64 fromPeak = getPeakPower(transition.FromCue, first, crossover);
        const float64 toPeak = getPeakPower(transition.ToCue, crossover, last);
        usize start = crossover;
        while (start > first && getProgress(start, transition, fromPeak, toPeak) > AMBIENCE_TRANSITION_EDGE)
        {
            --start;
        }
        usize end = crossover;
        while (end < last && getProgress(end, transition, fromPeak, toPeak) < 1 - AMBIENCE_TRANSITION_EDGE)
        {
            ++end;
        }
        transition.StartMetres = mLeg.Samples[start].DistanceMetres;
        transition.EndMetres = mLeg.Samples[end].DistanceMetres;
        return transition;
    }

    const AmbienceRouteLeg& mLeg;
    usize mCueCount;
};

/// Walks both directions with one mixer.
class RouteWalk final
{
public:
    RouteWalk(BorrowedView<const math::Vector3d> pointsWorld,
              const AmbienceRouteOptions& options,
              uint64 ticks,
              AmbienceRouteTrace& inoutTrace) noexcept
        : mPointsWorld(pointsWorld), mOptions(options), mTicks(ticks), mTrace(inoutTrace)
    {
    }

    [[nodiscard]] AmbienceRouteStatus Run(const zone_format::AmbienceZones& zones) noexcept
    {
        if (mMixer.TryConfigure(zones, mOptions.VoiceLimit, mOptions.TicksPerSecond) == false)
        {
            return AmbienceRouteStatus::AllocationFailed;
        }
        for (const AmbienceCueMix& cue : mMixer.GetCues())
        {
            if (mTrace.Cues.TryAdd(cue.Cue) == false)
            {
                return AmbienceRouteStatus::AllocationFailed;
            }
        }
        if (walk(mTrace.Forward, false) == false || walk(mTrace.Reverse, true) == false)
        {
            return AmbienceRouteStatus::AllocationFailed;
        }
        compareDirections();
        return AmbienceRouteStatus::Success;
    }

private:
    [[nodiscard]] AmbienceListener getListener(uint64 tick) const noexcept
    {
        const float64 distance = mTrace.LengthMetres * static_cast<float64>(tick) / static_cast<float64>(mTicks);
        return { .PositionWorld = GetRoutePosition(mPointsWorld, distance), .Conditions = mOptions.Conditions };
    }

    [[nodiscard]] bool walk(AmbienceRouteLeg& outLeg, bool isReverse) noexcept
    {
        const AmbienceListener standing = getListener(isReverse == true ? mTicks : 0);
        for (uint32 i = 0; i < AMBIENCE_ROUTE_SETTLE_SECONDS * mOptions.TicksPerSecond; ++i)
        {
            AdvanceListener(mMixer, standing);
            if (TryTakeEvents(mMixer, outLeg.Events) == false)
            {
                return false;
            }
        }
        for (uint64 i = 0; i <= mTicks; ++i)
        {
            const uint64 tick = isReverse == true ? mTicks - i : i;
            const AmbienceListener listener = getListener(tick);
            AdvanceListener(mMixer, listener);
            const float64 distance = mTrace.LengthMetres * static_cast<float64>(tick) / static_cast<float64>(mTicks);
            if (TryTakeEvents(mMixer, outLeg.Events) == false ||
                TryAddSample(mMixer, distance, listener.PositionWorld, outLeg) == false)
            {
                return false;
            }
            mTrace.MaximumVoices = math::Max(mTrace.MaximumVoices, mMixer.GetVoiceCount());
        }
        return TransitionFinder(outLeg, mTrace.Cues.GetSize()).TryFind(outLeg.Transitions);
    }

    void compareDirections() noexcept
    {
        const usize sampleCount = mTrace.Forward.Samples.GetSize();
        for (usize sample = 0; sample < sampleCount; ++sample)
        {
            const BorrowedView<const float64> forward = GetAmbienceRouteGains(mTrace, mTrace.Forward, sample);
            const BorrowedView<const float64> reverse =
                GetAmbienceRouteGains(mTrace, mTrace.Reverse, sampleCount - 1 - sample);
            for (usize cue = 0; cue < forward.GetSize(); ++cue)
            {
                mTrace.MaximumDirectionDifference =
                    math::Max(mTrace.MaximumDirectionDifference, math::Abs(forward[cue] - reverse[cue]));
            }
        }
    }

    BorrowedView<const math::Vector3d> mPointsWorld;
    const AmbienceRouteOptions& mOptions;
    uint64 mTicks;
    AmbienceRouteTrace& mTrace;
    AmbienceMixer mMixer;
};
} // namespace

BorrowedView<const float64>
GetAmbienceRouteGains(const AmbienceRouteTrace& trace, const AmbienceRouteLeg& leg, usize sample) noexcept
{
    const usize cueCount = trace.Cues.GetSize();
    if (sample >= leg.Samples.GetSize() || cueCount == 0)
    {
        return {};
    }
    return {leg.Gains.GetData() + (sample * cueCount), cueCount};
}

AmbienceRouteStatus TryTraceAmbienceRoute(const zone_format::AmbienceZones& zones,
                                          BorrowedView<const math::Vector3d> pointsWorld,
                                          const AmbienceRouteOptions& options,
                                          AmbienceRouteTrace& outTrace) noexcept
{
    if (pointsWorld.GetSize() < 2 || pointsWorld.GetSize() > MAX_AMBIENCE_ROUTE_POINTS)
    {
        return AmbienceRouteStatus::InvalidRoute;
    }
    const float64 length = ComputeRouteLength(pointsWorld);
    if (math::IsFinite(length) == false || length <= 0)
    {
        return AmbienceRouteStatus::InvalidRoute;
    }
    if (math::IsFinite(options.SpeedMetresPerSecond) == false || options.SpeedMetresPerSecond <= 0 ||
        options.TicksPerSecond == 0 || options.VoiceLimit == 0 || options.VoiceLimit > MAX_AMBIENCE_ZONE_VOICES)
    {
        return AmbienceRouteStatus::InvalidOptions;
    }
    zone_format::AmbienceDiagnostic diagnostic{};
    if (zone_format::ValidateAmbienceZones(zones, diagnostic) != zone_format::AmbienceStatus::Success)
    {
        return AmbienceRouteStatus::InvalidZones;
    }
    const float64 ticks = math::Floor(length / options.SpeedMetresPerSecond * options.TicksPerSecond) + 1;
    if (ticks > static_cast<float64>(MAX_AMBIENCE_ROUTE_TICKS))
    {
        return AmbienceRouteStatus::TooLong;
    }
    AmbienceRouteTrace trace;
    trace.LengthMetres = length;
    const AmbienceRouteStatus status = RouteWalk(pointsWorld, options, static_cast<uint64>(ticks), trace).Run(zones);
    if (status == AmbienceRouteStatus::Success)
    {
        outTrace = Move(trace);
    }
    return status;
}
} // namespace ludus::gameplay::ambience
