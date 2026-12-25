#include <ludus/gameplay/ambience/ambience_mixer.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::ambience
{
namespace zone_format = content::ambience;

namespace
{
constexpr uint32 MILLISECONDS_PER_SECOND = 1000;

/// Index of a cue, or the number of cues when it is not listed.
[[nodiscard]] usize FindCue(BorrowedView<const AmbienceCueMix> cues, std::string_view cue) noexcept
{
    usize index = 0;
    while (index < cues.GetSize() && cues[index].Cue.View() != cue)
    {
        ++index;
    }
    return index;
}

/// List each bound cue once, in ascending order. False when the zones bind more than MAX_AMBIENCE_CUES.
[[nodiscard]] bool TryListCues(const zone_format::AmbienceZones& source,
                               FixedArray<AmbienceCueMix, zone_format::MAX_AMBIENCE_CUES>& outCues) noexcept
{
    for (const zone_format::AmbienceZone& zone : source.Zones)
    {
        const bool isListed = FindCue({outCues.GetData(), outCues.GetSize()}, zone.Cue.View()) < outCues.GetSize();
        if (zone.IsSilence == true || isListed == true)
        {
            continue;
        }
        if (outCues.TryAdd({ .Cue = zone.Cue }) == false)
        {
            return false;
        }
        for (usize i = outCues.GetSize() - 1; i > 0 && outCues[i].Cue.View() < outCues[i - 1].Cue.View(); --i)
        {
            const AmbienceCueMix lower = outCues[i];
            outCues[i] = outCues[i - 1];
            outCues[i - 1] = lower;
        }
    }
    return true;
}
} // namespace

std::string_view GetAmbienceCueStateName(AmbienceCueState state) noexcept
{
    switch (state)
    {
        case AmbienceCueState::Silent:
            return "Silent";
        case AmbienceCueState::Waiting:
            return "Waiting";
        case AmbienceCueState::Starting:
            return "Starting";
        case AmbienceCueState::Playing:
            return "Playing";
        case AmbienceCueState::Releasing:
            return "Releasing";
        case AmbienceCueState::Unavailable:
            return "Unavailable";
    }
    return {};
}

std::string_view GetAmbienceEventName(AmbienceEventKind kind) noexcept
{
    switch (kind)
    {
        case AmbienceEventKind::Start:
            return "Start";
        case AmbienceEventKind::Restore:
            return "Restore";
        case AmbienceEventKind::Release:
            return "Release";
        case AmbienceEventKind::Stop:
            return "Stop";
        case AmbienceEventKind::Deny:
            return "Deny";
        case AmbienceEventKind::Unavailable:
            return "Unavailable";
    }
    return {};
}

bool AmbienceMixer::TryConfigure(const zone_format::AmbienceZones& zones,
                                 uint32 voiceLimit,
                                 uint32 ticksPerSecond) noexcept
{
    zone_format::AmbienceDiagnostic diagnostic{};
    if (voiceLimit == 0 || voiceLimit > MAX_AMBIENCE_ZONE_VOICES || ticksPerSecond == 0 ||
        zone_format::ValidateAmbienceZones(zones, diagnostic) != zone_format::AmbienceStatus::Success)
    {
        return false;
    }
    zone_format::AmbienceZones heard;
    Array<AmbienceZoneMix> mixes;
    for (usize i = 0; i < zones.Zones.GetSize(); ++i)
    {
        if (zones.Zones[i].IsHeard() == false)
        {
            continue;
        }
        zone_format::AmbienceZone copy;
        if (zone_format::TryCopyAmbienceZone(zones.Zones[i], copy) != zone_format::AmbienceStatus::Success ||
            heard.Zones.TryAdd(Move(copy)) == false || mixes.TryAdd({ .Zone = static_cast<uint32>(i) }) == false)
        {
            return false;
        }
    }
    FixedArray<AmbienceCueMix, zone_format::MAX_AMBIENCE_CUES> cues;
    if (TryListCues(heard, cues) == false)
    {
        return false;
    }
    for (usize i = 0; i < mixes.GetSize(); ++i)
    {
        const zone_format::AmbienceZone& zone = heard.Zones[i];
        mixes[i].Cue = zone.IsSilence == true
                           ? AMBIENCE_NO_CUE
                           : static_cast<uint32>(FindCue({cues.GetData(), cues.GetSize()}, zone.Cue.View()));
    }
    mZones = Move(heard);
    mZoneMixes.Swap(mixes);
    mCues = cues;
    mEvents.Clear();
    mDroppedEvents = 0;
    mTick = 0;
    mVoiceLimit = voiceLimit;
    mTicksPerSecond = ticksPerSecond;
    return true;
}

void AmbienceMixer::Reset() noexcept
{
    for (usize i = 0; i < mCues.GetSize(); ++i)
    {
        if (mCues[i].HasVoice() == true)
        {
            addEvent(AmbienceEventKind::Stop, i);
        }
        mCues[i] = { .Cue = mCues[i].Cue };
    }
    for (AmbienceZoneMix& mix : mZoneMixes)
    {
        mix = { .Zone = mix.Zone, .Cue = mix.Cue };
    }
    mTick = 0;
}

void AmbienceMixer::Advance(const AmbienceListener& listener) noexcept
{
    ++mTick;
    computeShares(listener);
    computeTargets();
    updateVoices();
    admitVoices();
    applyFades();
}

void AmbienceMixer::ReportStarted(usize cue) noexcept
{
    if (cue < mCues.GetSize() && mCues[cue].State == AmbienceCueState::Starting)
    {
        mCues[cue].State = AmbienceCueState::Playing;
    }
}

void AmbienceMixer::ReportUnavailable(usize cue) noexcept
{
    if (cue >= mCues.GetSize() || mCues[cue].State == AmbienceCueState::Unavailable)
    {
        return;
    }
    releaseVoice(cue);
    mCues[cue].State = AmbienceCueState::Unavailable;
    addEvent(AmbienceEventKind::Unavailable, cue);
}

uint32 AmbienceMixer::GetVoiceCount() const noexcept
{
    uint32 count = 0;
    for (const AmbienceCueMix& cue : mCues)
    {
        count += cue.HasVoice() == true ? 1U : 0U;
    }
    return count;
}

void AmbienceMixer::ClearEvents() noexcept
{
    mEvents.Clear();
    mDroppedEvents = 0;
}

void AmbienceMixer::addEvent(AmbienceEventKind kind, usize cue) noexcept
{
    if (mEvents.TryAdd({ .Tick = mTick, .Kind = kind, .Cue = static_cast<uint32>(cue) }) == false)
    {
        ++mDroppedEvents;
    }
}

void AmbienceMixer::computeShares(const AmbienceListener& listener) noexcept
{
    for (usize i = 0; i < mZoneMixes.GetSize(); ++i)
    {
        const zone_format::AmbienceZone& zone = mZones.Zones[i];
        AmbienceZoneMix& mix = mZoneMixes[i];
        mix.Coverage = zone_format::SampleAmbienceCoverage(zone, listener.PositionWorld);
        mix.HourLevel = zone_format::SampleAmbienceHours(zone.Hours, listener.Conditions.SolarHour);
        mix.WeatherLevel = zone_format::SampleAmbienceWeather(zone.Weather, listener.Conditions);
        mix.Share = 0;
    }
    float64 remaining = 1;
    uint32 ceiling = zone_format::MAX_AMBIENCE_PRIORITY + 1;
    while (ceiling > 0)
    {
        // The highest priority below the last one, and the coverage its zones ask for together.
        uint32 priority = 0;
        bool hasPriority = false;
        for (const zone_format::AmbienceZone& zone : mZones.Zones)
        {
            if (zone.Priority < ceiling && (hasPriority == false || zone.Priority > priority))
            {
                priority = zone.Priority;
                hasPriority = true;
            }
        }
        if (hasPriority == false)
        {
            return;
        }
        float64 total = 0;
        for (usize i = 0; i < mZoneMixes.GetSize(); ++i)
        {
            const AmbienceZoneMix& mix = mZoneMixes[i];
            total += mZones.Zones[i].Priority == priority ? mix.Coverage * mix.HourLevel * mix.WeatherLevel : 0;
        }
        const float64 scale = 1 / math::Max(1.0, total);
        float64 covered = 0;
        for (usize i = 0; i < mZoneMixes.GetSize(); ++i)
        {
            const zone_format::AmbienceZone& zone = mZones.Zones[i];
            if (zone.Priority != priority)
            {
                continue;
            }
            AmbienceZoneMix& mix = mZoneMixes[i];
            const float64 weight = mix.Coverage * mix.HourLevel * mix.WeatherLevel * scale;
            mix.Share = remaining * weight;
            covered += weight * (1 - zone.Transmission);
        }
        remaining *= math::Max(0.0, 1 - covered);
        ceiling = priority;
    }
}

void AmbienceMixer::computeTargets() noexcept
{
    for (usize cue = 0; cue < mCues.GetSize(); ++cue)
    {
        float64 power = 0;
        uint32 priority = 0;
        for (usize i = 0; i < mZoneMixes.GetSize(); ++i)
        {
            const zone_format::AmbienceZone& zone = mZones.Zones[i];
            if (mZoneMixes[i].Cue == cue && mZoneMixes[i].Share > 0)
            {
                power += mZoneMixes[i].Share * zone.Gain * zone.Gain;
                priority = math::Max(priority, zone.Priority);
            }
        }
        mCues[cue].TargetGain = math::Sqrt(math::Min(1.0, power));
        mCues[cue].Priority = priority;
    }
}

bool AmbienceMixer::isPreferred(usize cue, usize other) const noexcept
{
    const AmbienceCueMix& left = mCues[cue];
    const AmbienceCueMix& right = mCues[other];
    // A cue that sounds counts as louder than it is, so that two similar cues do not take each other's voice in turn.
    const float64 leftGain = left.TargetGain * (left.IsSounding() == true ? AMBIENCE_PREEMPTION_RATIO : 1.0);
    const float64 rightGain = right.TargetGain * (right.IsSounding() == true ? AMBIENCE_PREEMPTION_RATIO : 1.0);
    if (leftGain != rightGain)
    {
        return leftGain > rightGain;
    }
    // Cues are in ID order, so the index is a stable last choice.
    return left.Priority != right.Priority ? left.Priority > right.Priority : cue < other;
}

bool AmbienceMixer::isNeeded(usize cue) const noexcept
{
    return mCues[cue].TargetGain >= AMBIENCE_AUDIBLE_GAIN && mCues[cue].State != AmbienceCueState::Unavailable;
}

void AmbienceMixer::releaseVoice(usize cue) noexcept
{
    if (mCues[cue].HasVoice() == true)
    {
        addEvent(AmbienceEventKind::Stop, cue);
    }
    mCues[cue].State = AmbienceCueState::Silent;
    mCues[cue].Gain = 0;
    mCues[cue].IdleTicks = 0;
    for (AmbienceZoneMix& mix : mZoneMixes)
    {
        mix.Level = mix.Cue == cue ? 0 : mix.Level;
    }
}

void AmbienceMixer::updateVoices() noexcept
{
    for (usize i = 0; i < mCues.GetSize(); ++i)
    {
        AmbienceCueMix& cue = mCues[i];
        const bool isRequired = isNeeded(i);
        if (cue.State == AmbienceCueState::Releasing)
        {
            cue.IdleTicks = cue.Gain < AMBIENCE_AUDIBLE_GAIN ? cue.IdleTicks + 1 : 0;
            if (isRequired == false && cue.IdleTicks > AMBIENCE_IDLE_HOLD_SECONDS * mTicksPerSecond)
            {
                releaseVoice(i);
            }
        }
        else if (isRequired == false && cue.State == AmbienceCueState::Starting)
        {
            // Nothing was heard yet, so the start is withdrawn.
            releaseVoice(i);
        }
        else if (isRequired == false && cue.State == AmbienceCueState::Playing)
        {
            cue.State = AmbienceCueState::Releasing;
            addEvent(AmbienceEventKind::Release, i);
        }
        else if (isRequired == false && cue.State == AmbienceCueState::Waiting)
        {
            cue.State = AmbienceCueState::Silent;
        }
    }
}

void AmbienceMixer::admitVoices() noexcept
{
    // Decide from one ranking before any state changes, because the ranking depends on which cues sound.
    StaticArray<bool, zone_format::MAX_AMBIENCE_CUES> isAdmitted{};
    for (usize i = 0; i < mCues.GetSize(); ++i)
    {
        uint32 preferred = 0;
        for (usize other = 0; other < mCues.GetSize(); ++other)
        {
            preferred += other != i && isNeeded(other) == true && isPreferred(other, i) == true ? 1U : 0U;
        }
        isAdmitted[i] = isNeeded(i) == true && preferred < mVoiceLimit;
    }
    for (usize i = 0; i < mCues.GetSize(); ++i)
    {
        if (isNeeded(i) == true && isAdmitted[i] == false)
        {
            denyVoice(i);
        }
    }
    for (usize i = 0; i < mCues.GetSize(); ++i)
    {
        if (isAdmitted[i] == true)
        {
            admitVoice(i);
        }
    }
}

void AmbienceMixer::denyVoice(usize cue) noexcept
{
    AmbienceCueMix& mix = mCues[cue];
    if (mix.State == AmbienceCueState::Playing)
    {
        mix.State = AmbienceCueState::Releasing;
        addEvent(AmbienceEventKind::Release, cue);
        return;
    }
    if (mix.State == AmbienceCueState::Starting)
    {
        releaseVoice(cue);
    }
    if (mix.State == AmbienceCueState::Silent)
    {
        mix.State = AmbienceCueState::Waiting;
        addEvent(AmbienceEventKind::Deny, cue);
    }
}

void AmbienceMixer::admitVoice(usize cue) noexcept
{
    AmbienceCueMix& mix = mCues[cue];
    if (mix.IsSounding() == true)
    {
        return;
    }
    if (mix.State == AmbienceCueState::Releasing)
    {
        mix.State = AmbienceCueState::Playing;
        mix.IdleTicks = 0;
        addEvent(AmbienceEventKind::Restore, cue);
        return;
    }
    if (GetVoiceCount() >= mVoiceLimit)
    {
        // Take the voice that has been silent longest. While every voice still sounds, wait for one to fade out.
        usize idle = mCues.GetSize();
        for (usize i = 0; i < mCues.GetSize(); ++i)
        {
            if (mCues[i].State == AmbienceCueState::Releasing && mCues[i].IdleTicks > 0 &&
                (idle == mCues.GetSize() || mCues[i].IdleTicks > mCues[idle].IdleTicks))
            {
                idle = i;
            }
        }
        if (idle == mCues.GetSize())
        {
            mix.State = AmbienceCueState::Waiting;
            return;
        }
        releaseVoice(idle);
    }
    mix.State = AmbienceCueState::Starting;
    addEvent(AmbienceEventKind::Start, cue);
}

void AmbienceMixer::applyFades() noexcept
{
    StaticArray<float64, zone_format::MAX_AMBIENCE_CUES> powers{};
    for (usize i = 0; i < mZoneMixes.GetSize(); ++i)
    {
        AmbienceZoneMix& mix = mZoneMixes[i];
        const zone_format::AmbienceZone& zone = mZones.Zones[i];
        if (mix.Cue == AMBIENCE_NO_CUE)
        {
            mix.Level = mix.Share;
            continue;
        }
        const AmbienceCueState state = mCues[mix.Cue].State;
        if (state != AmbienceCueState::Playing && state != AmbienceCueState::Releasing)
        {
            mix.Level = 0;
            continue;
        }
        const float64 target = state == AmbienceCueState::Playing ? mix.Share : 0;
        const float64 step = static_cast<float64>(MILLISECONDS_PER_SECOND) /
                             (static_cast<float64>(zone.FadeMilliseconds) * mTicksPerSecond);
        mix.Level += math::Clamp(target - mix.Level, -step, step);
        powers[mix.Cue] += mix.Level * zone.Gain * zone.Gain;
    }
    for (usize i = 0; i < mCues.GetSize(); ++i)
    {
        mCues[i].Gain = math::Sqrt(math::Clamp(powers[i], 0.0, 1.0));
    }
}
} // namespace ludus::gameplay::ambience
