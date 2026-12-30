#include "player_simulation.h"

#include <ludus/content/scene_format/playable_world.h>

namespace ludus::first_person
{
using namespace foundation;
namespace world = gameplay::world;
namespace weather = gameplay::weather;

bool PlayerSimulation::Start(const graphics::renderer::AtmosphereDescription& atmosphere) noexcept
{
    const world::TickPolicy policy{ .TicksPerSecond = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND };
    if ((Weather.IsMounted() == true && Weather.GetClimate().GetHeader().TicksPerSecond != policy.TicksPerSecond) ||
        (WildlifeOrNull != nullptr && (WildlifeOrNull->IsStarted() == false || CanTraverseOrNull == nullptr ||
                                       WildlifeOrNull->GetTrace().Tick != Weather.GetTick())) ||
        mDriver.Configure(policy) != world::Status::Success)
    {
        return false;
    }
    mEventCount = 0;
    mDriver.Reset();
    mTick = Weather.GetTick();
    mStartTick = mTick;
    Clouds.Start(atmosphere, Weather);
    return true;
}

math::Vector3d PlayerSimulation::SamplePresentedWind(const math::Vector3d& positionWorld) const noexcept
{
    weather::WindSnapshot snapshot;
    if (Weather.TryCaptureWind(positionWorld, snapshot) != weather::WeatherSimulationStatus::Success)
    {
        return {};
    }
    const math::Vector3d offset = positionWorld - snapshot.OriginWorld;
    const math::Vector3 velocity = weather::SampleWind(
        snapshot,
        {static_cast<float32>(offset.X), static_cast<float32>(offset.Y), static_cast<float32>(offset.Z)});
    return {static_cast<float64>(velocity.X), static_cast<float64>(velocity.Y), static_cast<float64>(velocity.Z)};
}

bool PlayerSimulation::AdvanceScriptedTick() noexcept
{
    mEventCount = 0;
    return mDriver.GetMode() == world::TickMode::Playing && advanceTick() == true;
}

bool PlayerSimulation::advanceTick() noexcept
{
    if (Fluids.AdvanceTick() == false || Voxels.AdvanceTick() == false)
    {
        return false;
    }
    if (Weather.IsMounted() == true)
    {
        usize eventCount = 0;
        if (Weather.TryAdvance(1, {mEvents.GetData() + mEventCount, MAX_FRAME_EVENTS - mEventCount}, eventCount) !=
                weather::WeatherSimulationStatus::Success ||
            (Clouds.IsActive() == true && Clouds.AdvanceTick(Weather) == false))
        {
            return false;
        }
        mEventCount += eventCount;
    }
    if (WildlifeOrNull != nullptr && WildlifeOrNull->TryAdvance({ .Tick = mTick + 1, .Budget = WildlifeBudget },
                                                                CanTraverseOrNull,
                                                                WildlifeContextOrNull) == false)
    {
        return false;
    }
    ++mTick;
    return true;
}

world::Status PlayerSimulation::tick(void* contextOrNull, world::TickInput) noexcept
{
    LUDUS_ASSERT(contextOrNull != nullptr);
    return static_cast<PlayerSimulation*>(contextOrNull)->advanceTick() == true ? world::Status::Success
                                                                                : world::Status::InvalidConfiguration;
}

bool PlayerSimulation::Advance(time::Timestamp now, bool isVisible) noexcept
{
    mEventCount = 0;
    return mDriver.Advance({tick, this}, now, {}, isVisible) == world::Status::Success;
}

void PlayerSimulation::SetPaused(bool isPaused) noexcept
{
    mDriver.SetMode(isPaused == true ? world::TickMode::Paused : world::TickMode::Playing);
}

bool PlayerSimulation::Step() noexcept
{
    mEventCount = 0;
    return mDriver.Step({tick, this}) == world::Status::Success;
}
} // namespace ludus::first_person
