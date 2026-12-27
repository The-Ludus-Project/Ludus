#include "internal/gameplay_audio.h"

#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::world_demo;
namespace audio = ludus::audio;
namespace timing = ludus::foundation::time;

void LoadRoom(Session& inoutSession)
{
    REQUIRE(inoutSession.RequestLoad(ExampleLevel()).Error == LevelError::None);
    constexpr usize MAX_POLLS = 64;
    for (usize i = 0; i < MAX_POLLS && inoutSession.GetLoadStage() != LoadStage::Ready; ++i)
    {
        REQUIRE(inoutSession.PollLoad() == Status::Success);
    }
    REQUIRE(inoutSession.Activate() == true);
}

bool HasSignal(audio::AudioSystem& inoutAudio)
{
    constexpr usize FRAMES = 1024;
    constexpr usize STEREO_CHANNELS = 2;
    StaticArray<float32, FRAMES * STEREO_CHANNELS> samples;
    REQUIRE(inoutAudio.RenderOffline(MakeSpan(samples),
                                     audio::ChannelLayout::Stereo,
                                     audio::BufferLayout::Interleaved,
                                     FRAMES) == audio::Status::Ok);
    for (float32 sample : samples)
    {
        if (sample != 0)
        {
            return true;
        }
    }
    return false;
}

Status RunHit(void* contextOrNull, TickInput input) noexcept
{
    LUDUS_ASSERT(contextOrNull != nullptr);
    GameWorld& world = *static_cast<GameWorld*>(contextOrNull);
    uint64 token = 0;
    const Status posted = world.PostDamage(world.FindAuthored("player-start"), {}, {}, token);
    return posted == Status::Success ? world.RunTick(input) : posted;
}

void Deliver(GameplayAudio& inoutAudio, const GameWorld& world, bool isPaused = false)
{
    inoutAudio.Deliver(world, MakeBorrowedView(world.GetOutbox()), isPaused);
}
} // namespace

TEST_CASE("Three catch-up ticks deliver copied impacts once, including the lethal hit", "[world-demo][audio]")
{
    Session session;
    LoadRoom(session);
    GameWorld& world = session.World();
    audio::AudioSystem mixer;
    GameplayAudio audioOwner(mixer);
    REQUIRE(audioOwner.Prepare("impact", audio::Mode::Offline) == true);
    const EntityId target = world.FindAuthored("player-start");
    const TickCallback tick{ .Run = RunHit, .ContextOrNull = &world };
    REQUIRE(session.Driver.Advance(tick, {}, {}) == Status::Success);
    REQUIRE(session.Driver.Advance(tick, {timing::NANOSECONDS_PER_SECOND / 20}, {}) == Status::Success);
    REQUIRE(world.GetTick() == 3);
    REQUIRE(world.Registry().IsAlive(target) == false);
    REQUIRE(world.GetOutbox().size() == 4);
    const uint64 hash = world.GetReplayHash();
    // Replay the first copied record in the full batch. Each tick starts at sequence zero.
    audioOwner.Deliver(world, {world.GetOutbox().data(), 1}, false);
    CHECK(audioOwner.GetStatistics().Admitted == 1);
    Deliver(audioOwner, world);
    Deliver(audioOwner, world);
    world.ConsumeOutbox();
    Deliver(audioOwner, world);
    audioOwner.Service();
    CHECK(world.GetReplayHash() == hash);
    CHECK(audioOwner.GetStatistics().Admitted == 3);
    CHECK(audioOwner.GetStatistics().Services == 1);
    REQUIRE(HasSignal(mixer) == true);
    audio::SystemSnapshot snapshot;
    mixer.GetSystemSnapshot(snapshot);
    CHECK(snapshot.LogicalHighWater == 3);
}

TEST_CASE("Two impacts in one tick do not share a delivery cursor", "[world-demo][audio]")
{
    Session session;
    LoadRoom(session);
    GameWorld& world = session.World();
    audio::AudioSystem mixer;
    GameplayAudio audioOwner(mixer);
    REQUIRE(audioOwner.Prepare("impact", audio::Mode::Offline) == true);
    uint64 token = 0;
    REQUIRE(world.PostDamage(world.FindAuthored("player-start"), { .Amount = 2 }, {}, token) == Status::Success);
    REQUIRE(world.RunTick({}) == Status::Success);
    Deliver(audioOwner, world);
    Deliver(audioOwner, world);
    CHECK(audioOwner.GetStatistics().Admitted == 2);
    REQUIRE(HasSignal(mixer) == true);
}

TEST_CASE("Authored impact cooldown uses the originating tick inside one callback", "[world-demo][audio]")
{
    Session session;
    LoadRoom(session);
    GameWorld& world = session.World();
    audio::AudioSystem mixer;
    GameplayAudio audioOwner(mixer);
    REQUIRE(audioOwner.Prepare("cooldown", audio::Mode::Offline) == true);
    for (usize i = 0; i < 3; ++i)
    {
        REQUIRE(RunHit(&world, {}) == Status::Success);
    }
    Deliver(audioOwner, world);
    CHECK(audioOwner.GetStatistics().Admitted == 2);
    CHECK(audioOwner.GetStatistics().Suppressed == 1);
}

TEST_CASE("Paused steps consume every hit without a sound or a replay on resume", "[world-demo][audio]")
{
    Session session;
    LoadRoom(session);
    GameWorld& world = session.World();
    audio::AudioSystem mixer;
    GameplayAudio audioOwner(mixer);
    REQUIRE(audioOwner.Prepare("impact", audio::Mode::Offline) == true);
    session.Driver.SetMode(TickMode::Paused);
    uint64 token = 0;
    REQUIRE(world.PostDamage(world.FindAuthored("player-start"), { .Amount = 2 }, {}, token) == Status::Success);
    REQUIRE(session.Driver.Step(MakeWorldTickCallback(world)) == Status::Success);
    Deliver(audioOwner, world, true);
    session.Driver.SetMode(TickMode::Playing);
    Deliver(audioOwner, world);
    CHECK(audioOwner.GetStatistics().Suppressed == 2);
    CHECK(audioOwner.GetStatistics().Admitted == 0);
    CHECK(HasSignal(mixer) == false);
    world.ConsumeOutbox();
    REQUIRE(RunHit(&world, {}) == Status::Success);
    Deliver(audioOwner, world);
    CHECK(HasSignal(mixer) == true);
}

TEST_CASE("World replacement rejects old events and retires the old target's loop", "[world-demo][audio]")
{
    Session session;
    LoadRoom(session);
    audio::AudioSystem mixer;
    GameplayAudio audioOwner(mixer);
    REQUIRE(audioOwner.Prepare("loop", audio::Mode::Offline) == true);
    REQUIRE(RunHit(&session.World(), {}) == Status::Success);
    const PresentationEvent stale = session.World().GetOutbox().front();
    Deliver(audioOwner, session.World());
    for (usize block = 0; block < 10; ++block)
    {
        REQUIRE(HasSignal(mixer) == true);
        audioOwner.Service();
    }
    LoadRoom(session);
    GameWorld& world = session.World();
    REQUIRE(world.Registry().GetWorld() != stale.World);
    REQUIRE(world.RunTick({}) == Status::Success);
    audioOwner.Deliver(world, {&stale, 1}, false);
    (void)HasSignal(mixer);
    audioOwner.Service();
    CHECK(HasSignal(mixer) == false);
    CHECK(audioOwner.GetStatistics().Admitted == 1);
    REQUIRE(RunHit(&world, {}) == Status::Success);
    Deliver(audioOwner, world);
    REQUIRE(HasSignal(mixer) == true);
    REQUIRE(world.QueueDestroy(world.FindAuthored("player-start")) == Status::Success);
    REQUIRE(world.RunTick({}) == Status::Success);
    Deliver(audioOwner, world);
    (void)HasSignal(mixer);
    audioOwner.Service();
    CHECK(HasSignal(mixer) == false);
}

TEST_CASE("A missing cue leaves no live output session", "[world-demo][audio]")
{
    audio::AudioSystem mixer;
    GameplayAudio audioOwner(mixer);
    REQUIRE(audioOwner.Prepare("missing", audio::Mode::Offline) == false);
    CHECK(mixer.GetState() == audio::SystemState::Disabled);
}

TEST_CASE("Pausing stops the owned impact loop and a held outbox cannot restart it", "[world-demo][audio]")
{
    Session session;
    LoadRoom(session);
    GameWorld& world = session.World();
    audio::AudioSystem mixer;
    GameplayAudio audioOwner(mixer);
    REQUIRE(audioOwner.Prepare("loop", audio::Mode::Offline) == true);
    REQUIRE(RunHit(&world, {}) == Status::Success);
    Deliver(audioOwner, world);
    REQUIRE(HasSignal(mixer) == true);
    Deliver(audioOwner, world, true);
    (void)HasSignal(mixer);
    audioOwner.Service();
    Deliver(audioOwner, world);
    CHECK(HasSignal(mixer) == false);
    CHECK(audioOwner.GetStatistics().Admitted == 1);
}
