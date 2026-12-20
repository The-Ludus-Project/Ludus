#pragma once

#include "internal/world.h"

namespace ludus::world_demo::internal
{
/// Private World state the ludus_world_demo_tests cases set up. One definition for every case in the executable.
struct WorldTestAccess final
{
    static void SetTick(GameWorld& inoutWorld, uint64 tick) noexcept
    {
        inoutWorld.mTick = tick;
    }
    /// Prepare the room's water again with another policy, before the world runs a tick.
    [[nodiscard]] static Status PrepareWater(GameWorld& inoutWorld, const WaterPolicy& policy) noexcept
    {
        return inoutWorld.mWater.Prepare(inoutWorld.mLevel, policy);
    }
};
} // namespace ludus::world_demo::internal
