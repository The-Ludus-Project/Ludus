#include "internal/spawn_dust.h"
#include "internal/random_domains.h"

#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/profiling/profiling.hpp>

namespace ludus::world_demo
{
namespace
{
namespace math = foundation::math;

// Thanks to William T. Reeves, "Particle Systems—A Technique for Modeling a Class of
// Fuzzy Objects", SIGGRAPH '83, §2, for the generate/update/expire/draw lifecycle.
// https://users.cs.northwestern.edu/~jet/Teach/2003_1winAdvGraphics/Papers/p359-reeves.pdf
// This puff samples age directly from the completed tick and has no mutable random stream.
constexpr float32 START_DISTANCE_X = 0.10F;
constexpr float32 START_SPREAD_X = 0.23F;
constexpr float32 START_HEIGHT_Y = -0.54F;
constexpr float32 START_SPREAD_Y = 0.16F;
constexpr float32 TRAVEL_X = 0.32F;
constexpr float32 TRAVEL_SPREAD_X = 0.40F;
constexpr float32 TRAVEL_Y = 0.28F;
constexpr float32 TRAVEL_SPREAD_Y = 0.22F;
constexpr float32 ROTATION_SPAN_RADIANS = 0.85F;
constexpr float32 START_HALF_EXTENT = 0.085F;
constexpr float32 GROWTH_HALF_EXTENT = 0.085F;
constexpr float32 DUST_RED = 0.72F;
constexpr float32 DUST_GREEN = 0.51F;
constexpr float32 DUST_BLUE = 0.29F;
constexpr float32 START_OPACITY = 0.34F;

constexpr uint32 RANDOM_ROOM_STRIDE = 65'536;
constexpr uint16 RANDOM_PARTICLE_STRIDE = 4;
constexpr uint64 FIXTURE_SPAWN_TICK = 120;
constexpr Vec2 FIXTURE_ANCHOR_WORLD{2.5F, 2.2F};
} // namespace

void SpawnDust::Reset() noexcept
{
    mCount = 0;
    mWorld = 0;
    mCompletedTick = 0;
    mStatistics = {};
}

void SpawnDust::expireAt(uint64 tick) noexcept
{
    usize expired = 0;
    while (expired < mCount && tick - mBursts[expired].Tick >= SPAWN_DUST_LIFETIME_TICKS)
    {
        ++expired;
    }
    if (expired == 0)
    {
        return;
    }
    mCount -= expired;
    for (usize index = 0; index < mCount; ++index)
    {
        mBursts[index] = mBursts[index + expired];
    }
}

void SpawnDust::emit(const GameWorld& world, const PresentationEvent& event) noexcept
{
    if (mCount == MAX_SPAWN_DUST_BURSTS)
    {
        // Preserve earlier bursts and reject the whole newest burst.
        ++mStatistics.DroppedBursts;
        return;
    }
    math::RandomKey key;
    math::RandomAddress address;
    if (math::TryMakeRandomKey(world.GetWorldSeed().Value, RANDOM_DOMAIN_SPAWN_DUST, key) !=
            math::MathStatus::Success ||
        math::TryMakeRandomAddress(
            {
                .Scope = event.Tick,
                .Event = static_cast<uint64>(world.GetRoom()) * RANDOM_ROOM_STRIDE + event.Sequence,
            },
            address) != math::MathStatus::Success)
    {
        return;
    }
    Burst& burst = mBursts[mCount++];
    burst.Tick = event.Tick;
    for (usize index = 0; index < SPAWN_DUST_PARTICLES_PER_BURST; ++index)
    {
        const uint16 dimension = static_cast<uint16>(index * RANDOM_PARTICLE_STRIDE);
        address.Dimension = dimension;
        const float32 spreadX = math::SampleFloat01(key, address);
        address.Dimension = dimension + 1;
        const float32 spreadY = math::SampleFloat01(key, address);
        address.Dimension = dimension + 2;
        const float32 travelX = math::SampleFloat01(key, address);
        address.Dimension = dimension + RANDOM_PARTICLE_STRIDE - 1;
        const float32 travelY = math::SampleFloat01(key, address);
        const float32 direction = index < SPAWN_DUST_PARTICLES_PER_BURST / 2 ? -1.0F : 1.0F;
        burst.Particles[index] =
        {
            .PositionWorld = {event.Anchor.X + direction * (START_DISTANCE_X + spreadX * START_SPREAD_X),
                              event.Anchor.Y + START_HEIGHT_Y + spreadY * START_SPREAD_Y},
            .TravelWorld = {direction * (TRAVEL_X + travelX * TRAVEL_SPREAD_X), TRAVEL_Y + travelY * TRAVEL_SPREAD_Y},
            .Rotation = (spreadX - 0.5F) * ROTATION_SPAN_RADIANS,
        };
    }
    const usize live = mCount * SPAWN_DUST_PARTICLES_PER_BURST;
    if (mStatistics.HighWaterParticles < live)
    {
        mStatistics.HighWaterParticles = live;
    }
}

void SpawnDust::Update(const GameWorld& world) noexcept
{
    LUDUS_PROFILE_SCOPE(WorldSpawnDustUpdate);
    const uint64 completed = world.GetTick();
    if (mWorld != world.Registry().GetWorld() || completed < mCompletedTick)
    {
        Reset();
        mWorld = world.Registry().GetWorld();
    }
    for (const PresentationEvent& event : world.GetOutbox())
    {
        if (event.Kind == EventKind::Spawn && event.World == mWorld && event.Tick > mCompletedTick)
        {
            // Match per-tick consumption even when one presentation covers several ticks.
            expireAt(event.Tick);
            emit(world, event);
        }
    }
    expireAt(completed);
    mCompletedTick = completed;
}

usize SpawnDust::WriteDraws(SpawnDustDraws& outDraws) const noexcept
{
    LUDUS_PROFILE_SCOPE(WorldSpawnDustDraws);
    usize count = 0;
    for (usize index = 0; index < mCount; ++index)
    {
        const Burst& burst = mBursts[index];
        const float32 age =
            static_cast<float32>(mCompletedTick - burst.Tick) / static_cast<float32>(SPAWN_DUST_LIFETIME_TICKS);
        const float32 halfExtent = START_HALF_EXTENT + GROWTH_HALF_EXTENT * age;
        const float32 opacity = START_OPACITY * (1 - age);
        for (const Particle& particle : burst.Particles)
        {
            outDraws[count++] =
            {
                .Position = {particle.PositionWorld.X + age * particle.TravelWorld.X,
                             particle.PositionWorld.Y + age * particle.TravelWorld.Y},
                .HalfExtent = {halfExtent, halfExtent},
                .Rotation = particle.Rotation,
                .Color = {DUST_RED, DUST_GREEN, DUST_BLUE, opacity},
            };
        }
    }
    return count;
}

Status RunSpawnDustFixtureTick(GameWorld& inoutWorld, TickInput input) noexcept
{
    if (inoutWorld.GetTick() == FIXTURE_SPAWN_TICK - 1)
    {
        const Recipe guard
        {
            .Id = { .Text = "dust-fixture-guard" },
            .Type = Kind::Enemy,
            .Position = FIXTURE_ANCHOR_WORLD,
            .Speed = 1,
            .Health = 2,
            .Sprite = { .Text = "guard" },
            .Target = { .Text = "player-start" },
        };
        uint64 request = 0;
        const Status status = inoutWorld.QueueSpawn(guard, request);
        if (status != Status::Success)
        {
            return status;
        }
    }
    return inoutWorld.RunTick(input);
}
} // namespace ludus::world_demo
