#pragma once

#include "world.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::world_demo
{
inline constexpr usize SPAWN_DUST_PARTICLES_PER_BURST = 6;
inline constexpr usize MAX_SPAWN_DUST_BURSTS = 8;
inline constexpr usize MAX_SPAWN_DUST_PARTICLES = MAX_SPAWN_DUST_BURSTS * SPAWN_DUST_PARTICLES_PER_BURST;
inline constexpr uint64 SPAWN_DUST_LIFETIME_TICKS = 25;
using SpawnDustDraws = foundation::StaticArray<Draw, MAX_SPAWN_DUST_PARTICLES>;

struct SpawnDustStatistics final
{
    usize HighWaterParticles = 0;
    uint64 DroppedBursts = 0;
};

/// Presentation-only, fixed-capacity dust for this demo. All ages are completed World ticks.
class SpawnDust final
{
public:
    /// Read committed events in delivery order. The caller still owns draining and logging the outbox.
    /// Repeated updates at the same tick do not emit again. A different World retires all old puffs.
    void Update(const GameWorld& world) noexcept;
    /// Sample live particles for the last completed tick. Returns the populated prefix of outDraws.
    [[nodiscard]] usize WriteDraws(SpawnDustDraws& outDraws) const noexcept;
    void Reset() noexcept;
    [[nodiscard]] LUDUS_INLINE SpawnDustStatistics GetStatistics() const noexcept
    {
        return mStatistics;
    }

private:
    struct Particle final
    {
        Vec2 PositionWorld;
        Vec2 TravelWorld;
        float32 Rotation = 0;
    };
    struct Burst final
    {
        uint64 Tick = 0;
        foundation::StaticArray<Particle, SPAWN_DUST_PARTICLES_PER_BURST> Particles;
    };

    void expireAt(uint64 tick) noexcept;
    void emit(const GameWorld& world, const PresentationEvent& event) noexcept;

    foundation::StaticArray<Burst, MAX_SPAWN_DUST_BURSTS> mBursts;
    usize mCount = 0;
    uint64 mWorld = 0;
    uint64 mCompletedTick = 0;
    SpawnDustStatistics mStatistics;
};

/// Opt-in replay of the first room's runtime Spawn. Queue the guard before tick 120, then run normal gameplay.
[[nodiscard]] Status RunSpawnDustFixtureTick(GameWorld& inoutWorld, TickInput input) noexcept;
} // namespace ludus::world_demo
