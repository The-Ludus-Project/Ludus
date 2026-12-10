#include "player_sky_clock.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/world/celestial_transform.hpp>

namespace ludus::first_person
{
using namespace foundation;
using gameplay::world::MAX_EARTH_CELESTIAL_DAYS;

void PlayerSkyClock::Start(StartSettings settings) noexcept
{
    mStartingUtcDays = settings.UtcDays;
    mDayLengthSeconds = settings.DayLengthSeconds;
    ResetToWorld();
}

float64 PlayerSkyClock::GetUtcDays(float64 simulationSeconds) const noexcept
{
    return math::Clamp(mAnchorUtcDays + (simulationSeconds - mAnchorSimulationSeconds) * mSpeed / mDayLengthSeconds,
                       -MAX_EARTH_CELESTIAL_DAYS,
                       MAX_EARTH_CELESTIAL_DAYS);
}

float64 PlayerSkyClock::GetSpeed() const noexcept
{
    return mSpeed;
}

bool PlayerSkyClock::TryScrub(ScrubRequest request) noexcept
{
    if (math::IsFinite(request.UtcDays) == false || math::Abs(request.UtcDays) > MAX_EARTH_CELESTIAL_DAYS)
    {
        return false;
    }
    mAnchorSimulationSeconds = request.SimulationSeconds;
    mAnchorUtcDays = request.UtcDays;
    return true;
}

bool PlayerSkyClock::TrySetSpeed(SpeedChange change) noexcept
{
    if (math::IsFinite(change.Multiplier) == false || change.Multiplier < 0 || change.Multiplier > MAX_SKY_SPEED)
    {
        return false;
    }
    mAnchorUtcDays = GetUtcDays(change.SimulationSeconds);
    mAnchorSimulationSeconds = change.SimulationSeconds;
    mSpeed = change.Multiplier;
    return true;
}

void PlayerSkyClock::ResetToWorld() noexcept
{
    mAnchorSimulationSeconds = 0;
    mAnchorUtcDays = mStartingUtcDays;
    mSpeed = 1;
}
} // namespace ludus::first_person
