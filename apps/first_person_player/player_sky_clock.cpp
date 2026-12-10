#include "player_sky_clock.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/world/celestial_transform.hpp>

namespace ludus::first_person
{
using namespace foundation;
using gameplay::world::MAX_EARTH_CELESTIAL_DAYS;

void PlayerSkyClock::Start(float64 utcDays, float64 dayLengthSeconds) noexcept
{
    mStartingUtcDays = utcDays;
    mDayLengthSeconds = dayLengthSeconds;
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

bool PlayerSkyClock::TryScrub(float64 simulationSeconds, float64 utcDays) noexcept
{
    if (math::IsFinite(utcDays) == false || math::Abs(utcDays) > MAX_EARTH_CELESTIAL_DAYS)
    {
        return false;
    }
    mAnchorSimulationSeconds = simulationSeconds;
    mAnchorUtcDays = utcDays;
    return true;
}

bool PlayerSkyClock::TrySetSpeed(float64 simulationSeconds, float64 speed) noexcept
{
    if (math::IsFinite(speed) == false || speed < 0 || speed > MAX_SKY_SPEED)
    {
        return false;
    }
    mAnchorUtcDays = GetUtcDays(simulationSeconds);
    mAnchorSimulationSeconds = simulationSeconds;
    mSpeed = speed;
    return true;
}

void PlayerSkyClock::ResetToWorld() noexcept
{
    mAnchorSimulationSeconds = 0;
    mAnchorUtcDays = mStartingUtcDays;
    mSpeed = 1;
}
} // namespace ludus::first_person
