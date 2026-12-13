#include "internal/render_items.h"
#include "internal/spawn_dust.h"
#include "internal/world.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::world_demo;
namespace
{
namespace foundation = ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
constexpr uint64 FINE_HZ = 144;
constexpr uint64 COARSE_HZ = 30;
constexpr uint64 SAMPLE_TICKS[] = {118, 120, 126, 132, 144, 145, 146};
constexpr usize SAMPLE_COUNT = sizeof(SAMPLE_TICKS) / sizeof(SAMPLE_TICKS[0]);

GameWorld BuildWorld()
{
    Level level;
    REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
    GameWorld world;
    REQUIRE(world.Prepare(level, MAX_WORLD_ENTITIES) == Status::Success);
    while (world.IsBuilt() == false)
    {
        REQUIRE(world.BuildNext() == Status::Success);
    }
    return world;
}

struct Sample final
{
    SpawnDustDraws Draws;
    usize Count = 0;
    uint64 Hash = 0;
};
struct Replay final
{
    foundation::StaticArray<Sample, SAMPLE_COUNT> Samples;
    Vec2 AnchorWorld;
    usize SpawnEvents = 0;
};

Status RunFixture(void* contextOrNull, TickInput input) noexcept
{
    LUDUS_ASSERT(contextOrNull != nullptr);
    return RunSpawnDustFixtureTick(*static_cast<GameWorld*>(contextOrNull), input);
}

void CheckSameDraw(const Draw& left, const Draw& right)
{
    CHECK(left.Position.X == right.Position.X);
    CHECK(left.Position.Y == right.Position.Y);
    CHECK(left.HalfExtent.X == right.HalfExtent.X);
    CHECK(left.HalfExtent.Y == right.HalfExtent.Y);
    CHECK(left.Rotation == right.Rotation);
    for (usize channel = 0; channel < RGBA_CHANNELS; ++channel)
    {
        CHECK(left.Color[channel] == right.Color[channel]);
    }
}

Replay RunReplay(uint64 rate)
{
    GameWorld world = BuildWorld();
    TickDriver driver;
    SpawnDust dust;
    Replay replay;
    usize sample = 0;
    for (uint64 frame = 0; sample < SAMPLE_COUNT && frame <= rate * 3; ++frame)
    {
        // Round each frame boundary up to the first nanosecond that can represent its due ticks.
        const uint64 elapsed = (frame * foundation::time::NANOSECONDS_PER_SECOND + rate - 1) / rate;
        REQUIRE(driver.Advance({ .Run = RunFixture, .ContextOrNull = &world }, {elapsed}, {}) == Status::Success);
        for (const PresentationEvent& event : world.GetOutbox())
        {
            if (event.Kind == EventKind::Spawn)
            {
                CHECK(event.Tick == 120);
                CHECK(event.Anchor.X == 2.5F);
                CHECK(event.Anchor.Y == 2.2F);
                replay.AnchorWorld = event.Anchor;
                ++replay.SpawnEvents;
            }
        }
        const uint64 hash = world.GetReplayHash();
        REQUIRE(hash != 0);
        dust.Update(world);
        // Repeating a presentation before or after draining the same outbox cannot restart the puff.
        dust.Update(world);
        world.ConsumeOutbox();
        dust.Update(world);
        CHECK(world.GetReplayHash() == hash);
        if (world.GetTick() == SAMPLE_TICKS[sample])
        {
            Sample& output = replay.Samples[sample++];
            output.Count = dust.WriteDraws(output.Draws);
            output.Hash = hash;
        }
        // 30 Hz cannot display tick 145. Tick 146 supplies its first post-expiry image.
        if (rate == COARSE_HZ && world.GetTick() == 144)
        {
            ++sample;
        }
    }
    REQUIRE(sample == SAMPLE_COUNT);
    CHECK(dust.GetStatistics().HighWaterParticles == SPAWN_DUST_PARTICLES_PER_BURST);
    CHECK(dust.GetStatistics().DroppedBursts == 0);
    return replay;
}

void QueueGuard(GameWorld& inoutWorld, Vec2 anchorWorld)
{
    const Recipe guard
    {
        .Id = { .Text = "overflow-guard" },
        .Type = Kind::Enemy,
        .Position = anchorWorld,
        .Speed = 1,
        .Health = 2,
        .Sprite = { .Text = "guard" },
        .Target = { .Text = "player-start" },
    };
    uint64 request = 0;
    REQUIRE(inoutWorld.QueueSpawn(guard, request) == Status::Success);
}
} // namespace

TEST_CASE("Spawn dust motion follows completed ticks at 30 and 144 Hz", "[world-demo][spawn-dust]")
{
    const Replay slow = RunReplay(COARSE_HZ);
    const Replay fast = RunReplay(FINE_HZ);
    REQUIRE(slow.SpawnEvents == 1);
    REQUIRE(fast.SpawnEvents == 1);
    for (usize index = 0; index < SAMPLE_COUNT; ++index)
    {
        if (SAMPLE_TICKS[index] == 145)
        {
            CHECK(fast.Samples[index].Count == 0);
            continue;
        }
        const Sample& first = slow.Samples[index];
        const Sample& second = fast.Samples[index];
        INFO("completed tick " << SAMPLE_TICKS[index]);
        REQUIRE(first.Hash == second.Hash);
        REQUIRE(first.Count == second.Count);
        for (usize particle = 0; particle < first.Count; ++particle)
        {
            CheckSameDraw(first.Draws[particle], second.Draws[particle]);
        }
    }

    CHECK(fast.Samples[0].Count == 0);
    CHECK(fast.Samples[SAMPLE_COUNT - 1].Count == 0);
    const Sample& start = fast.Samples[1];
    const Sample& early = fast.Samples[2];
    const Sample& middle = fast.Samples[3];
    const Sample& last = fast.Samples[4];
    REQUIRE(start.Count == SPAWN_DUST_PARTICLES_PER_BURST);
    REQUIRE(early.Count == start.Count);
    REQUIRE(middle.Count == start.Count);
    REQUIRE(last.Count == start.Count);
    for (usize particle = 0; particle < start.Count; ++particle)
    {
        const Draw& initial = start.Draws[particle];
        const float32 side = particle < start.Count / 2 ? -1.0F : 1.0F;
        const float32 initialDistance = side * (initial.Position.X - fast.AnchorWorld.X);
        CHECK(initialDistance >= 0.09F);
        CHECK(initialDistance <= 0.34F);
        CHECK(initial.Position.Y - fast.AnchorWorld.Y >= -0.55F);
        CHECK(initial.Position.Y - fast.AnchorWorld.Y <= -0.37F);

        const Draw& earlyDraw = early.Draws[particle];
        const Draw& middleDraw = middle.Draws[particle];
        const Draw& finalDraw = last.Draws[particle];
        CHECK(side * (earlyDraw.Position.X - initial.Position.X) > 0.07F);
        CHECK(side * (middleDraw.Position.X - earlyDraw.Position.X) > 0.07F);
        CHECK(side * (finalDraw.Position.X - initial.Position.X) > 0.30F);
        CHECK(earlyDraw.Position.Y - initial.Position.Y >= 0.06F);
        CHECK(middleDraw.Position.Y - initial.Position.Y >= 0.13F);
        CHECK(finalDraw.Position.Y - initial.Position.Y >= 0.26F);
        CHECK(finalDraw.Position.Y - initial.Position.Y <= 0.49F);
        CHECK(finalDraw.HalfExtent.X > initial.HalfExtent.X);
        CHECK(finalDraw.Color[RGBA_ALPHA] > 0);
        CHECK(finalDraw.Color[RGBA_ALPHA] < middleDraw.Color[RGBA_ALPHA]);
    }
}

TEST_CASE("A Spawn between presentations keeps its original birth tick", "[world-demo][spawn-dust]")
{
    GameWorld world = BuildWorld();
    SpawnDust perTick;
    SpawnDust skipped;
    QueueGuard(world, {2, 2});
    REQUIRE(world.RunTick({}) == Status::Success);
    perTick.Update(world);
    SpawnDustDraws first;
    REQUIRE(perTick.WriteDraws(first) == SPAWN_DUST_PARTICLES_PER_BURST);

    REQUIRE(world.RunTick({}) == Status::Success);
    REQUIRE(world.RunTick({}) == Status::Success);
    perTick.Update(world);
    skipped.Update(world);
    SpawnDustDraws reference;
    SpawnDustDraws actual;
    REQUIRE(perTick.WriteDraws(reference) == SPAWN_DUST_PARTICLES_PER_BURST);
    REQUIRE(skipped.WriteDraws(actual) == SPAWN_DUST_PARTICLES_PER_BURST);
    for (usize index = 0; index < SPAWN_DUST_PARTICLES_PER_BURST; ++index)
    {
        CheckSameDraw(reference[index], actual[index]);
        CHECK(actual[index].Position.Y > first[index].Position.Y);
        CHECK(actual[index].Color[RGBA_ALPHA] < first[index].Color[RGBA_ALPHA]);
    }
}

TEST_CASE("Spawn dust drops whole newest bursts without affecting the World", "[world-demo][spawn-dust]")
{
    GameWorld drawn = BuildWorld();
    GameWorld baseline = BuildWorld();
    SpawnDust batched;
    SpawnDust perTick;
    SpawnDustDraws draws;
    SpawnDustDraws reference;
    for (usize index = 0; index < MAX_SPAWN_DUST_BURSTS + 2; ++index)
    {
        const Vec2 anchorWorld{static_cast<float32>(index) - 4, 2};
        QueueGuard(drawn, anchorWorld);
        QueueGuard(baseline, anchorWorld);
    }
    REQUIRE(drawn.RunTick({}) == Status::Success);
    REQUIRE(baseline.RunTick({}) == Status::Success);
    REQUIRE(drawn.GetSpawnOutcomes().size() == MAX_SPAWN_DUST_BURSTS + 2);
    batched.Update(drawn);
    perTick.Update(drawn);
    drawn.ConsumeOutbox();
    baseline.ConsumeOutbox();
    CHECK(drawn.GetReplayHash() == baseline.GetReplayHash());
    REQUIRE(batched.WriteDraws(draws) == MAX_SPAWN_DUST_PARTICLES);
    CHECK(batched.GetStatistics().HighWaterParticles == MAX_SPAWN_DUST_PARTICLES);
    CHECK(batched.GetStatistics().DroppedBursts == 2);

    // Each group of six belongs to an accepted anchor. The last two events made guards but no dust.
    for (usize burst = 0; burst < MAX_SPAWN_DUST_BURSTS; ++burst)
    {
        const float32 centerX = static_cast<float32>(burst) - 4;
        for (usize particle = 0; particle < SPAWN_DUST_PARTICLES_PER_BURST; ++particle)
        {
            CHECK(foundation::math::Abs(draws[burst * SPAWN_DUST_PARTICLES_PER_BURST + particle].Position.X - centerX) <
                  0.34F);
        }
    }

    for (uint64 tick = 2; tick <= SPAWN_DUST_LIFETIME_TICKS + 1; ++tick)
    {
        if (tick >= SPAWN_DUST_LIFETIME_TICKS)
        {
            const Vec2 anchorWorld{5, static_cast<float32>(tick - SPAWN_DUST_LIFETIME_TICKS)};
            QueueGuard(drawn, anchorWorld);
            QueueGuard(baseline, anchorWorld);
        }
        REQUIRE(drawn.RunTick({}) == Status::Success);
        REQUIRE(baseline.RunTick({}) == Status::Success);
        perTick.Update(drawn);
        if (tick != SPAWN_DUST_LIFETIME_TICKS)
        {
            batched.Update(drawn);
            drawn.ConsumeOutbox();
        }
        baseline.ConsumeOutbox();
        CHECK(drawn.GetReplayHash() == baseline.GetReplayHash());
    }
    CHECK(batched.GetStatistics().DroppedBursts == 3);
    CHECK(perTick.GetStatistics().DroppedBursts == batched.GetStatistics().DroppedBursts);
    REQUIRE(batched.WriteDraws(draws) == SPAWN_DUST_PARTICLES_PER_BURST);
    REQUIRE(perTick.WriteDraws(reference) == SPAWN_DUST_PARTICLES_PER_BURST);
    for (usize index = 0; index < SPAWN_DUST_PARTICLES_PER_BURST; ++index)
    {
        CheckSameDraw(draws[index], reference[index]);
    }

    GameWorld replacement = BuildWorld();
    batched.Update(replacement);
    CHECK(batched.WriteDraws(draws) == 0);
    CHECK(batched.GetStatistics().HighWaterParticles == 0);
    QueueGuard(replacement, {5, 1});
    REQUIRE(replacement.RunTick({}) == Status::Success);
    batched.Update(replacement);
    CHECK(batched.WriteDraws(draws) == SPAWN_DUST_PARTICLES_PER_BURST);
    batched.Reset();
    CHECK(batched.WriteDraws(draws) == 0);
}

TEST_CASE("A full World extraction and dust pool fit one ordered raster snapshot", "[world-demo][spawn-dust]")
{
    RenderFrame frame;
    const Draw solid{ .HalfExtent = {1, 1}, .Color = {1, 0, 0, 1} };
    for (Draw& draw : frame.Draws)
    {
        draw = solid;
    }
    frame.Count = MAX_RENDER_DRAWS;

    const Draw particle{ .HalfExtent = {1, 1}, .Color = {1, 0, 0, 0.25F} };
    SpawnDustDraws dust;
    dust.Fill(particle);
    FrameItems items;
    usize count = 0;
    REQUIRE(TryBuildFrameItems(frame, {}, items, count, {dust.GetData(), dust.GetSize()}) == rhi::RasterStatus::Ready);
    REQUIRE(count == MAX_FRAME_ITEMS);
    CHECK(items[MAX_RENDER_DRAWS - 1].Pass == renderer::Layer::Opaque);
    for (usize index = MAX_RENDER_DRAWS; index < count; ++index)
    {
        CHECK(items[index].Pass == renderer::Layer::Overlay);
        CHECK(items[index].Material.Color.X == 1);
        CHECK(items[index].Material.Color.W == 0.25F);
        CHECK(items[index].SourceId == index + 1);
    }
    dust.GetLast().Color[RGBA_ALPHA] = 2;
    CHECK(TryBuildFrameItems(frame, {}, items, count, {dust.GetData(), dust.GetSize()}) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(count == MAX_FRAME_ITEMS);
    CHECK(items.GetLast().Material.Color.W == 0.25F);
}
