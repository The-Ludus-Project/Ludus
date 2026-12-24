#include "internal/world.h"
#include "world_test_access.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <initializer_list>
#include <span>

using namespace ludus::world_demo;
using ludus::foundation::StaticArray;
using ludus::foundation::time::NANOSECONDS_PER_SECOND;
using ludus::foundation::time::Timestamp;
using ludus::world_demo::internal::WorldTestAccess;

namespace
{
/// Completed ticks each cadence case runs.
constexpr usize CADENCE_TICKS = 150;
/// Fixed tick duration the World advances its water by.
constexpr float64 TICK_SECONDS = 1.0 / static_cast<float64>(TICKS_PER_SECOND);
/// Long-uptime epoch so integer frame intervals stay exact far from zero.
constexpr uint64 EPOCH = uint64{1} << 62U;
/// Resting depth that needs two solver substeps per 60 Hz tick at the default 0.5 m cells.
constexpr float64 DEEP_WATER = 4;
/// Ticks the work-bound cases run with an active field.
constexpr usize WORK_LIMIT_TICKS = 30;
/// Ticks within which an undisturbed wake must settle.
constexpr usize MAX_SETTLE_TICKS = 40 * TICKS_PER_SECOND;
/// Input that walks the example room's player east, dragging a wake.
constexpr TickInput WALK_EAST{ .Axis = {1, 0} };

GameWorld BuildLevel(const Level& level)
{
    GameWorld world;
    REQUIRE(world.Prepare(level) == Status::Success);
    while (world.IsBuilt() == false)
    {
        REQUIRE(world.BuildNext() == Status::Success);
    }
    return world;
}

GameWorld Build()
{
    Level level;
    REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
    return BuildLevel(level);
}

/// The example room without its enemies, which would otherwise walk to an idle player and defeat it.
GameWorld BuildPeaceful()
{
    Level level;
    REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
    usize kept = 0;
    for (usize index = 0; index < level.EntityCount; ++index)
    {
        if (level.Entities[index].Type != Kind::Enemy)
        {
            level.Entities[kept] = level.Entities[index];
            ++kept;
        }
    }
    REQUIRE(kept < level.EntityCount);
    level.EntityCount = kept;
    return BuildLevel(level);
}

/// FNV-1a over every cell's elevation, foam and displacement bits, in row-major order.
uint64 GetWaterDigest(const GameWorld& world)
{
    constexpr uint64 OFFSET_BASIS = 14695981039346656037ULL;
    constexpr uint64 PRIME = 1099511628211ULL;
    uint64 hash = OFFSET_BASIS;
    const auto mix = [&](float64 value) {
        hash ^= std::bit_cast<uint64>(value);
        hash *= PRIME;
    };
    const RoomWater& water = world.GetWater();
    for (usize y = 0; y < water.GetHeight(); ++y)
    {
        for (usize x = 0; x < water.GetWidth(); ++x)
        {
            const ludus::physics::fluid::CellState cell = water.GetField().GetCell(x, y);
            mix(cell.Height);
            mix(cell.Foam);
            mix(cell.DisplacementX);
            mix(cell.DisplacementY);
        }
    }
    return hash;
}

const TickTrace& GetLastTrace(const GameWorld& world)
{
    const std::span<const TickTrace> ring = world.GetTraceRing();
    REQUIRE(ring.empty() == false);
    const TickTrace* latest = &ring[0];
    for (const TickTrace& trace : ring)
    {
        if (trace.Tick > latest->Tick)
        {
            latest = &trace;
        }
    }
    return *latest;
}

/// Per-tick water and World digests recorded from inside the tick callback, so catch-up ticks are observed too.
struct TickRecord final
{
    GameWorld* WorldOrNull = nullptr;
    StaticArray<uint64, CADENCE_TICKS + 1> Water{};
    StaticArray<uint64, CADENCE_TICKS + 1> Replay{};
    StaticArray<usize, CADENCE_TICKS + 1> Substeps{};
};

Status RecordTick(void* contextOrNull, TickInput input) noexcept
{
    TickRecord& record = *static_cast<TickRecord*>(contextOrNull);
    GameWorld& world = *record.WorldOrNull;
    const Status status = world.RunTick(input);
    const uint64 tick = world.GetTick();
    if (status == Status::Success && tick <= CADENCE_TICKS)
    {
        record.Water[tick] = GetWaterDigest(world);
        record.Replay[tick] = world.GetReplayHash();
        record.Substeps[tick] = GetLastTrace(world).Water.Substeps;
    }
    return status;
}

/// Drive a fresh World through the TickDriver with a repeating frame-interval pattern until CADENCE_TICKS complete.
void RunCadence(TickRecord& outRecord, GameWorld& inoutWorld, std::initializer_list<uint64> frameNanoseconds)
{
    outRecord.WorldOrNull = &inoutWorld;
    TickDriver driver;
    const TickCallback callback{ .Run = RecordTick, .ContextOrNull = &outRecord };
    uint64 now = EPOCH;
    REQUIRE(driver.Advance(callback, Timestamp{now}, WALK_EAST) == Status::Success);
    while (inoutWorld.GetTick() < CADENCE_TICKS)
    {
        for (const uint64 interval : frameNanoseconds)
        {
            now += interval;
            REQUIRE(driver.Advance(callback, Timestamp{now}, WALK_EAST) == Status::Success);
        }
    }
    REQUIRE(driver.GetDiscardedTicks() == 0);
}
} // namespace

TEST_CASE("World water matches at equal completed ticks across frame cadences", "[world-demo][water]")
{
    constexpr uint64 MILLISECOND = NANOSECONDS_PER_SECOND / 1000;
    constexpr uint64 FRAME_60_HZ = NANOSECONDS_PER_SECOND / 60 + 1;
    constexpr uint64 FRAME_144_HZ = NANOSECONDS_PER_SECOND / 144;
    GameWorld steady = Build();
    GameWorld fast = Build();
    GameWorld uneven = Build();
    TickRecord steadyRecord;
    TickRecord fastRecord;
    TickRecord unevenRecord;
    RunCadence(steadyRecord, steady, {FRAME_60_HZ});
    RunCadence(fastRecord, fast, {FRAME_144_HZ});
    RunCadence(unevenRecord, uneven, {3 * MILLISECOND, 41 * MILLISECOND, 9 * MILLISECOND, 27 * MILLISECOND});

    for (usize tick = 1; tick <= CADENCE_TICKS; ++tick)
    {
        INFO("tick " << tick);
        REQUIRE(steadyRecord.Water[tick] != 0);
        REQUIRE(fastRecord.Water[tick] == steadyRecord.Water[tick]);
        REQUIRE(unevenRecord.Water[tick] == steadyRecord.Water[tick]);
        REQUIRE(fastRecord.Replay[tick] == steadyRecord.Replay[tick]);
        REQUIRE(unevenRecord.Replay[tick] == steadyRecord.Replay[tick]);
        REQUIRE(fastRecord.Substeps[tick] == steadyRecord.Substeps[tick]);
        REQUIRE(unevenRecord.Substeps[tick] == steadyRecord.Substeps[tick]);
    }
    // The wake moved the water and every tick took at least one solver substep once forced.
    REQUIRE(steadyRecord.Water[CADENCE_TICKS] != steadyRecord.Water[1]);
    for (usize tick = 1; tick <= CADENCE_TICKS; ++tick)
    {
        REQUIRE(steadyRecord.Substeps[tick] >= 1);
    }
}

TEST_CASE("World water advances only in completed ticks", "[world-demo][water]")
{
    GameWorld world = Build();
    const uint64 rest = GetWaterDigest(world);
    TickDriver driver;
    const TickCallback callback = MakeWorldTickCallback(world);
    uint64 now = EPOCH;
    REQUIRE(driver.Advance(callback, Timestamp{now}, WALK_EAST) == Status::Success);

    SECTION("A frame shorter than a tick leaves the water at rest")
    {
        now += NANOSECONDS_PER_SECOND / (TICKS_PER_SECOND * 2);
        REQUIRE(driver.Advance(callback, Timestamp{now}, WALK_EAST) == Status::Success);
        REQUIRE(world.GetTick() == 0);
        REQUIRE(world.GetTraceRing().empty() == true);
        REQUIRE(GetWaterDigest(world) == rest);
    }

    // Wake the field, so an extra advance would change it even without forcing.
    for (usize tick = 0; tick < 10; ++tick)
    {
        REQUIRE(world.RunTick(WALK_EAST) == Status::Success);
    }
    const uint64 tick = world.GetTick();
    const uint64 moving = GetWaterDigest(world);
    REQUIRE(moving != rest);

    SECTION("Paused frames do not advance the water")
    {
        driver.SetMode(TickMode::Paused);
        for (usize frame = 0; frame < 8; ++frame)
        {
            now += NANOSECONDS_PER_SECOND / 20;
            REQUIRE(driver.Advance(callback, Timestamp{now}, WALK_EAST) == Status::Success);
        }
        REQUIRE(world.GetTick() == tick);
        REQUIRE(GetWaterDigest(world) == moving);

        // Step runs exactly one fixed tick of water, with one advance.
        REQUIRE(driver.Step(callback) == Status::Success);
        REQUIRE(world.GetTick() == tick + 1);
        REQUIRE(GetLastTrace(world).Water.Advances == 1);
        REQUIRE(GetLastTrace(world).Water.AdvancedSeconds == TICK_SECONDS);
        REQUIRE(GetWaterDigest(world) != moving);
    }
    SECTION("Hidden frames do not advance the water")
    {
        for (usize frame = 0; frame < 8; ++frame)
        {
            now += NANOSECONDS_PER_SECOND / 20;
            REQUIRE(driver.Advance(callback, Timestamp{now}, WALK_EAST, false) == Status::Success);
        }
        REQUIRE(world.GetTick() == tick);
        REQUIRE(GetWaterDigest(world) == moving);
    }
}

TEST_CASE("Gameplay reads the water after Motion advances it", "[world-demo][water]")
{
    GameWorld world = Build();
    REQUIRE(world.GetPlayerWater().IsWet == false);
    for (usize tick = 0; tick < 20; ++tick)
    {
        REQUIRE(world.RunTick(WALK_EAST) == Status::Success);
        const TickTrace& trace = GetLastTrace(world);
        REQUIRE(trace.Water.Advances == 1);
        REQUIRE(trace.Water.AdvancedSeconds == TICK_SECONDS);
        REQUIRE(trace.Water.RemainingSeconds == 0);
        REQUIRE(trace.Water.Strokes >= 1);
    }
    // The committed read equals a sample of the water this tick advanced, at the player's committed position.
    const EntityId player = world.FindAuthored("player-start");
    const Vec2 position = world.Transforms().Find(player)->Current;
    const WaterSample expected = world.GetWater().Sample(position);
    const WaterSample& read = world.GetPlayerWater();
    REQUIRE(read.IsWet == true);
    REQUIRE(read.Height == expected.Height);
    REQUIRE(read.VelocityX == expected.VelocityX);
    REQUIRE(read.VelocityY == expected.VelocityY);
    // The player's wake pushes the water the way it walks.
    REQUIRE(read.VelocityX > 0);
}

TEST_CASE("Undisturbed World water settles, stops costing solver work and wakes with the next step",
          "[world-demo][water]")
{
    GameWorld world = BuildPeaceful();
    for (usize tick = 0; tick < 20; ++tick)
    {
        REQUIRE(world.RunTick(WALK_EAST) == Status::Success);
    }
    REQUIRE(world.GetWater().GetField().IsActive() == true);
    usize ticks = 0;
    for (; ticks < MAX_SETTLE_TICKS && world.GetWater().GetField().IsActive() == true; ++ticks)
    {
        REQUIRE(world.RunTick({}) == Status::Success);
    }
    REQUIRE(ticks < MAX_SETTLE_TICKS);

    // Settled ticks still complete their water: the whole duration advances with no solver substep.
    const uint64 settled = GetWaterDigest(world);
    const uint64 settledTick = world.GetTick();
    for (usize tick = 0; tick < 10; ++tick)
    {
        REQUIRE(world.RunTick({}) == Status::Success);
        const WaterTickProgress& water = GetLastTrace(world).Water;
        REQUIRE(water.Substeps == 0);
        REQUIRE(water.AdvancedSeconds == TICK_SECONDS);
        REQUIRE(water.RemainingSeconds == 0);
        REQUIRE(GetWaterDigest(world) == settled);
    }
    REQUIRE(world.GetTick() == settledTick + 10);
    REQUIRE(world.GetPlayerWater().IsWet == true);
    REQUIRE(world.GetPlayerWater().VelocityX == 0);

    REQUIRE(world.RunTick(WALK_EAST) == Status::Success);
    REQUIRE(GetLastTrace(world).Water.Substeps >= 1);
    REQUIRE(world.GetPlayerWater().VelocityX > 0);
    REQUIRE(GetWaterDigest(world) != settled);
}

TEST_CASE("World water marks collision boxes solid", "[world-demo][water]")
{
    const GameWorld world = Build();
    const Level& level = world.GetLevel();
    const RoomWater& water = world.GetWater();
    REQUIRE(level.CollisionCount > 0);
    const float32 cellWidth = (level.Maximum.X - level.Minimum.X) / static_cast<float32>(water.GetWidth());
    const float32 cellHeight = (level.Maximum.Y - level.Minimum.Y) / static_cast<float32>(water.GetHeight());
    const Box& box = level.Collision[0];
    const usize x = static_cast<usize>((box.Center.X - level.Minimum.X) / cellWidth);
    const usize y = static_cast<usize>((box.Center.Y - level.Minimum.Y) / cellHeight);
    REQUIRE(water.GetField().IsFluid(x, y) == false);
    REQUIRE(water.Sample(box.Center).IsWet == false);
    REQUIRE(water.Sample(world.Transforms().Find(world.FindAuthored("player-start"))->Current).IsWet == true);
}

TEST_CASE("A water WorkLimit resumes only the tick's remaining duration", "[world-demo][water]")
{
    // Both worlds need two solver substeps per tick. One finishes in one call; the other gets one substep per call
    // and resumes the remainder, which must reproduce the uninterrupted field exactly.
    GameWorld uninterrupted = Build();
    GameWorld resumed = Build();
    REQUIRE(WorldTestAccess::PrepareWater(uninterrupted,
                                          { .Depth = DEEP_WATER, .SubstepsPerAdvance = 8, .AdvancesPerTick = 1 }) ==
            Status::Success);
    REQUIRE(WorldTestAccess::PrepareWater(resumed,
                                          {
                                              .Depth = DEEP_WATER,
                                              .SubstepsPerAdvance = 1,
                                          }) == Status::Success);
    for (usize tick = 0; tick < WORK_LIMIT_TICKS; ++tick)
    {
        REQUIRE(uninterrupted.RunTick(WALK_EAST) == Status::Success);
        REQUIRE(resumed.RunTick(WALK_EAST) == Status::Success);
        const WaterTickProgress& whole = GetLastTrace(uninterrupted).Water;
        const WaterTickProgress& parts = GetLastTrace(resumed).Water;
        REQUIRE(whole.Advances == 1);
        REQUIRE(whole.Substeps >= 2);
        REQUIRE(parts.Advances == parts.Substeps);
        REQUIRE(parts.Substeps == whole.Substeps);
        REQUIRE(parts.AdvancedSeconds == TICK_SECONDS);
        REQUIRE(parts.RemainingSeconds == 0);
        REQUIRE(GetWaterDigest(resumed) == GetWaterDigest(uninterrupted));
        REQUIRE(resumed.GetReplayHash() == uninterrupted.GetReplayHash());
    }
}

TEST_CASE("An exhausted water work bound faults the tick in Motion", "[world-demo][water]")
{
    GameWorld world = Build();
    REQUIRE(
        WorldTestAccess::PrepareWater(world, { .Depth = DEEP_WATER, .SubstepsPerAdvance = 1, .AdvancesPerTick = 1 }) ==
        Status::Success);
    TickDriver driver;
    const TickCallback callback = MakeWorldTickCallback(world);
    uint64 now = EPOCH;
    REQUIRE(driver.Advance(callback, Timestamp{now}, WALK_EAST) == Status::Success);
    now += NANOSECONDS_PER_SECOND / TICKS_PER_SECOND + 1;
    REQUIRE(driver.Advance(callback, Timestamp{now}, WALK_EAST) == Status::CapacityExceeded);
    REQUIRE(driver.GetMode() == TickMode::Faulted);

    // The tick did not complete: no tick number, no published read, and the trace names Motion with partial progress.
    REQUIRE(world.GetTick() == 0);
    REQUIRE(world.GetPhase() == Phase::Faulted);
    REQUIRE(world.GetPlayerWater().IsWet == false);
    const TickTrace& trace = GetLastTrace(world);
    REQUIRE(trace.LastPhase == Phase::Motion);
    REQUIRE(trace.Result == Status::CapacityExceeded);
    REQUIRE(trace.Water.Advances == 1);
    REQUIRE(trace.Water.Substeps == 1);
    REQUIRE(trace.Water.AdvancedSeconds > 0);
    REQUIRE(trace.Water.RemainingSeconds > 0);
    REQUIRE(trace.Water.RemainingSeconds == TICK_SECONDS - trace.Water.AdvancedSeconds);

    // The faulted world keeps the partial field for diagnosis and never advances it again.
    const uint64 partial = GetWaterDigest(world);
    REQUIRE(world.RunTick(WALK_EAST) == Status::InvalidPhase);
    now += NANOSECONDS_PER_SECOND;
    REQUIRE(driver.Advance(callback, Timestamp{now}, WALK_EAST) == Status::Success);
    REQUIRE(GetWaterDigest(world) == partial);
    REQUIRE(world.GetTick() == 0);
}

TEST_CASE("Room water rejects unusable policies without replacing the water", "[world-demo][water]")
{
    GameWorld world = Build();
    const uint64 rest = GetWaterDigest(world);
    const usize width = world.GetWater().GetWidth();
    REQUIRE(WorldTestAccess::PrepareWater(world, { .SubstepsPerAdvance = 0 }) == Status::InvalidConfiguration);
    REQUIRE(WorldTestAccess::PrepareWater(world, { .AdvancesPerTick = 0 }) == Status::InvalidConfiguration);
    REQUIRE(WorldTestAccess::PrepareWater(world, { .CellsPerUnit = 0 }) == Status::InvalidConfiguration);
    REQUIRE(WorldTestAccess::PrepareWater(world, { .Depth = -1 }) == Status::InvalidConfiguration);
    REQUIRE(world.GetWater().GetWidth() == width);
    REQUIRE(world.GetWater().GetPolicy().Depth == DEFAULT_WATER_DEPTH);
    REQUIRE(GetWaterDigest(world) == rest);
    REQUIRE(world.RunTick(WALK_EAST) == Status::Success);
}
