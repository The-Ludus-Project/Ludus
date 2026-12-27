#include "internal/room_shot.h"
#include "internal/world.h"
#include "world_test_access.h"

#include <ludus/animation/status.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <ludus/foundation/math/dynamics.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/sequencer/time.hpp>
#include <string>
#include <utility>
using namespace ludus::world_demo;
namespace camera = ludus::gameplay::camera;
namespace math = ludus::foundation::math;
using ludus::foundation::time::Duration;
using ludus::foundation::time::NANOSECONDS_PER_SECOND;
using ludus::foundation::time::Timestamp;
namespace
{
constexpr uint64 MILLISECOND = NANOSECONDS_PER_SECOND / 1000;
// A long-uptime epoch: integer intervals must stay exact far from zero.
constexpr uint64 EPOCH = uint64{1} << 62U;
Timestamp At(uint64 nanoseconds)
{
    return {EPOCH + nanoseconds};
}
uint64 GetAccountedTime(const TickDriver& driver)
{
    return driver.GetAcceptedTime().Nanoseconds + driver.GetClampedTime().Nanoseconds +
           driver.GetExcludedTime().Nanoseconds;
}
GameWorld Build(uint32 capacity = 48)
{
    Level level;
    REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
    GameWorld world;
    REQUIRE(world.Prepare(level, capacity) == Status::Success);
    while (world.IsBuilt() == false)
    {
        REQUIRE(world.BuildNext() == Status::Success);
    }
    return world;
}
void Load(Session& session)
{
    REQUIRE(session.RequestLoad(ExampleLevel()).Error == LevelError::None);
    while (session.GetLoadStage() != LoadStage::Ready)
    {
        REQUIRE(session.PollLoad() == Status::Success);
    }
    REQUIRE(session.Activate());
}
Recipe ExtraGuard()
{
    Level level;
    REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
    Recipe recipe = level.Entities[1];
    recipe.Id = { .Text = "extra-guard" };
    return recipe;
}
} // namespace
TEST_CASE("Level codec round-trips canonically and owns forward references", "[world-demo]")
{
    Level level;
    REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
    ludus::foundation::core::Array<char> json;
    REQUIRE(WriteLevel(level, json));
    REQUIRE(std::string_view(json.GetData(), json.GetSize()).find("\n  \"version\": 1") != std::string_view::npos);
    Level copy;
    REQUIRE(ReadLevel({json.GetData(), json.GetSize()}, copy).Error == LevelError::None);
    ludus::foundation::core::Array<char> second;
    REQUIRE(WriteLevel(copy, second));
    REQUIRE(std::string_view(json.GetData(), json.GetSize()) == std::string_view(second.GetData(), second.GetSize()));
    auto world = Build();
    REQUIRE(world.Enemies().GetValues()[0].Target == world.FindAuthored("player-start"));
    REQUIRE(world.Registry().GetCreationSequence(world.FindAuthored("exit-a")) == 1);
}
TEST_CASE("Malformed content leaves the supplied definition unchanged", "[world-demo]")
{
    Level level;
    REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
    const auto seed = level.Seed;
    for (auto source : {"{}", "{\"version\":2}", "{\"version\":1,\"version\":1}", "{\"unknown\":0}"})
    {
        REQUIRE(ReadLevel(source, level).Error != LevelError::None);
        REQUIRE(level.Seed == seed);
    }
    std::string invalid(ExampleLevel());
    invalid.replace(invalid.find("player-start", invalid.find("target")), 12, "missing");
    REQUIRE(ReadLevel(invalid, level).Error == LevelError::InvalidReference);
    invalid = ExampleLevel();
    invalid.replace(invalid.find("\"speed\": 4"), 10, "\"speed\":1e99");
    REQUIRE(ReadLevel(invalid, level).Error != LevelError::None);
    level.Entities[0].Position.X = std::numeric_limits<float32>::quiet_NaN();
    REQUIRE(ValidateLevel(level) != LevelError::None);
}
TEST_CASE("Candidate cancellation, failure, supersession and restart preserve ownership", "[world-demo]")
{
    Session session;
    Load(session);
    const auto old = session.World().FindAuthored("player-start");
    const auto hash = session.World().GetReplayHash();
    REQUIRE(session.RequestLoad("{}").Error != LevelError::None);
    REQUIRE(session.World().Registry().IsAlive(old));
    REQUIRE(session.World().GetReplayHash() == hash);
    REQUIRE(session.RequestLoad(ExampleLevel()).Error == LevelError::None);
    REQUIRE(session.PollLoad() == Status::Success);
    const auto transition = session.GetTransition();
    session.CancelLoad();
    REQUIRE_FALSE(session.Activate());
    REQUIRE(session.World().Registry().IsAlive(old));
    Load(session);
    REQUIRE(session.GetTransition() > transition);
    REQUIRE_FALSE(session.World().Registry().IsAlive(old));
    REQUIRE(session.World().GetReplayHash() == hash);
}
TEST_CASE("Input edges survive zero ticks, catch-up consumes once, and suspension gates held controls", "[world-demo]")
{
    auto world = Build();
    TickDriver driver;
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(0), { .IsPressed = true }) == Status::Success);
    REQUIRE(world.GetTick() == 0);
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(100 * MILLISECOND), {}) == Status::Success);
    REQUIRE(world.GetTick() == 4);
    // 100 ms is six ticks of debt: four run, two whole ticks are discarded and nothing remains.
    REQUIRE(driver.GetDiscardedTicks() == 2);
    REQUIRE(driver.GetTickPhase() == 0);
    REQUIRE(driver.GetAlpha() == 0);
    driver.SetMode(TickMode::Paused);
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(8 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
    REQUIRE(world.GetTick() == 4);
    REQUIRE(driver.Step(MakeWorldTickCallback(world)) == Status::Success);
    REQUIRE(world.GetTick() == 5);
    driver.SetMode(TickMode::Playing);
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(16 * NANOSECONDS_PER_SECOND), {}, false) ==
            Status::Success);
    REQUIRE(world.GetTick() == 5);
}
TEST_CASE("World frame trace preserves a coalesced tap through bounded catch-up", "[world-demo][frame]")
{
    constexpr uint64 TAP_FRAME = 5 * MILLISECOND;
    constexpr uint64 CATCH_UP_FRAME = 105 * MILLISECOND;
    GameWorld world = Build();
    TickDriver driver;
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(0), {}) == Status::Success);
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(TAP_FRAME), { .IsHeld = true, .IsPressed = true }) ==
            Status::Success);
    REQUIRE(world.GetTick() == 0);
    REQUIRE(driver.GetTickPhase() == 300'000'000);
    REQUIRE(driver.GetDiscardedTicks() == 0);
    REQUIRE(driver.Advance(MakeWorldTickCallback(world),
                           At(CATCH_UP_FRAME),
                           {
                               .IsReleased = true,
                           }) == Status::Success);
    REQUIRE(world.GetTick() == 4);
    REQUIRE(driver.GetTickPhase() == 300'000'000);
    REQUIRE(driver.GetDiscardedTicks() == 2);
}
TEST_CASE("Frame integration: session replacement starts from a fresh baseline", "[world-demo][frame]")
{
    Session session;
    Load(session);
    REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()), At(0), {}) == Status::Success);
    REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()), At(100 * MILLISECOND), {}) ==
            Status::Success);
    REQUIRE(session.World().GetTick() == 4);
    session.Driver.SetMode(TickMode::Paused);
    // A long load: frames keep arriving, the replacement activates and resets the driver.
    REQUIRE(session.RequestLoad(ExampleLevel()).Error == LevelError::None);
    uint64 frame = 1;
    while (session.GetLoadStage() != LoadStage::Ready)
    {
        REQUIRE(session.PollLoad() == Status::Success);
        REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()),
                                       At(100 * MILLISECOND + frame * NANOSECONDS_PER_SECOND),
                                       {}) == Status::Success);
        ++frame;
    }
    REQUIRE(session.Activate());
    REQUIRE(session.Driver.GetMode() == TickMode::Playing);
    REQUIRE(session.World().GetTick() == 0);
    REQUIRE(session.Driver.Advance(MakeWorldTickCallback(session.World()),
                                   At(100 * MILLISECOND + frame * NANOSECONDS_PER_SECOND),
                                   {}) == Status::Success);
    REQUIRE(session.Driver.GetFrameSample().IsBaseline);
    REQUIRE(session.World().GetTick() == 0);
    REQUIRE(session.Driver.GetAcceptedTime() == Duration{100 * MILLISECOND});
    REQUIRE(GetAccountedTime(session.Driver) == 100 * MILLISECOND + frame * NANOSECONDS_PER_SECOND);
}
TEST_CASE("Integer driver: a failed or exhausted tick is not completed and stops the session", "[world-demo][frame]")
{
    // An invalid tick input faults the world before it publishes a tick.
    GameWorld faulted = Build();
    TickDriver driver;
    REQUIRE(driver.Advance(MakeWorldTickCallback(faulted), At(0), {}) == Status::Success);
    const TickInput invalid{ .Axis = {std::numeric_limits<float32>::quiet_NaN(), 0} };
    REQUIRE(driver.Advance(MakeWorldTickCallback(faulted), At(20 * MILLISECOND), invalid) ==
            Status::InvalidConfiguration);
    REQUIRE(faulted.GetTick() == 0);
    REQUIRE(driver.GetMode() == TickMode::Faulted);
    REQUIRE(driver.GetTickPhase() == 0);
    // The last representable tick completes; the next one exhausts the tick identity.
    GameWorld world = Build();
    ludus::world_demo::internal::WorldTestAccess::SetTick(world, std::numeric_limits<uint64>::max() - 1);
    TickDriver exhausted;
    REQUIRE(exhausted.Advance(MakeWorldTickCallback(world), At(0), {}) == Status::Success);
    REQUIRE(exhausted.Advance(MakeWorldTickCallback(world), At(40 * MILLISECOND), {}) == Status::IdentityExhausted);
    REQUIRE(world.GetTick() == std::numeric_limits<uint64>::max());
    REQUIRE(world.GetPhase() == Phase::Faulted);
    REQUIRE(exhausted.GetMode() == TickMode::Faulted);
    REQUIRE(exhausted.GetTickPhase() == 0);
    REQUIRE(exhausted.GetAlpha() == 1);
    // The stopped session runs no more ticks and cannot single-step.
    REQUIRE(exhausted.Advance(MakeWorldTickCallback(world), At(100 * MILLISECOND), {}) == Status::Success);
    REQUIRE(world.GetTick() == std::numeric_limits<uint64>::max());
    REQUIRE(exhausted.Step(MakeWorldTickCallback(world)) == Status::InvalidPhase);
}
TEST_CASE("Deferred spawn and destruction publish complete bundles and stale handles fail", "[world-demo]")
{
    auto world = Build();
    const auto old = world.FindAuthored("guard-a");
    REQUIRE(world.QueueDestroy(old) == Status::Success);
    REQUIRE(world.QueueDestroy(old) == Status::Success);
    REQUIRE(world.Registry().IsAlive(old));
    REQUIRE_FALSE(world.Registry().IsActive(old));
    uint64 request = 0;
    REQUIRE(world.QueueSpawn(ExtraGuard(), request) == Status::Success);
    REQUIRE(world.RunTick({}) == Status::Success);
    REQUIRE_FALSE(world.Registry().IsAlive(old));
    REQUIRE(world.Transforms().Find(old) == nullptr);
    REQUIRE(world.GetSpawnOutcomes().size() == 1);
    const auto spawned = world.GetSpawnOutcomes()[0].Entity;
    REQUIRE(world.Registry().IsActive(spawned));
    REQUIRE(world.HealthValues().Find(spawned)->Current == 2);
    REQUIRE(world.Transforms().Find(spawned)->Previous.X == world.Transforms().Find(spawned)->Current.X);
    REQUIRE(world.GetOutbox().size() == 1);
    REQUIRE(world.GetOutbox()[0].Kind == EventKind::Spawn);
    REQUIRE(world.RunTick({}) == Status::Success);
    REQUIRE(world.GetOutbox().size() == 1);
    world.ConsumeOutbox();
    REQUIRE(world.GetOutbox().empty());
}
TEST_CASE("Camera extraction uses draw interpolation and never changes authoritative state", "[world-demo][camera]")
{
    auto world = Build();
    const auto player = world.FindAuthored("player-start");
    REQUIRE(world.RunTick({ .Axis = {1, 0} }) == Status::Success);
    const auto hash = world.GetReplayHash();
    const auto* transform = world.Transforms().Find(player);
    for (const auto alpha : {0.0F, 0.25F, 1.0F})
    {
        RenderFrame fixed;
        RenderFrame follow;
        REQUIRE(world.Extract(alpha, fixed));
        REQUIRE(world.Extract(alpha, follow, true, 123));
        REQUIRE(fixed.Camera.Pose.Position.X == 0);
        REQUIRE(fixed.Camera.Lens.VerticalSpan == 14);
        REQUIRE(fixed.Camera.Lens.MinimumVisibleWidth == 24);
        const auto expected = transform->Previous.X + (transform->Current.X - transform->Previous.X) * alpha;
        REQUIRE(follow.Camera.Pose.Position.X == static_cast<float64>(expected));
        REQUIRE(follow.Camera.PresentationSequence == 123);
        REQUIRE(follow.Camera.CurrentTick == world.GetTick());
        REQUIRE(follow.Camera.DiscontinuityRevision == world.Registry().GetWorld());
        REQUIRE(follow.CameraTrace.Published.Pose.Position == follow.Camera.Pose.Position);
        REQUIRE(world.GetReplayHash() == hash);
    }
    // Pause/single-step extraction uses exact completed tick alpha, with no camera time debt.
    TickDriver driver;
    driver.SetMode(TickMode::Paused);
    REQUIRE(driver.Step(MakeWorldTickCallback(world)) == Status::Success);
    RenderFrame frame;
    REQUIRE(world.Extract(driver.GetAlpha(), frame, true));
    REQUIRE(frame.Camera.Pose.Position.X == static_cast<float64>(world.Transforms().Find(player)->Current.X));
    REQUIRE(world.QueueDestroy(player) == Status::Success);
    REQUIRE(world.RunTick({}) == Status::Success);
    const auto accepted = frame.Camera.Pose.Position;
    REQUIRE_FALSE(world.Extract(1, frame, true));
    REQUIRE(frame.Camera.Pose.Position == accepted);
    REQUIRE(world.Extract(1, frame)); // Explicit game fallback to authored fixed.
}

TEST_CASE("Camera follow shares fixed tick presentation cadence across rates and resume", "[world-demo][camera]")
{
    for (const uint64 rate : {30U, 60U, 120U, 240U})
    {
        auto world = Build();
        TickDriver driver;
        const auto player = world.FindAuthored("player-start");
        RenderFrame frame;
        for (uint64 sequence = 0; sequence < rate; ++sequence)
        {
            const Timestamp now = At(sequence * NANOSECONDS_PER_SECOND / rate);
            REQUIRE(driver.Advance(MakeWorldTickCallback(world), now, { .Axis = {1, 0} }) == Status::Success);
            const auto hash = world.GetReplayHash();
            const auto alpha = driver.GetAlpha();
            const auto* transform = world.Transforms().Find(player);
            REQUIRE(world.Extract(alpha, frame, true, sequence));
            const auto expected = transform->Previous.X + (transform->Current.X - transform->Previous.X) * alpha;
            REQUIRE(frame.Camera.Pose.Position.X == static_cast<float64>(expected));
            REQUIRE(world.GetReplayHash() == hash);
        }
        // Suspension clears clock debt; extraction has no independent camera debt.
        REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(20 * NANOSECONDS_PER_SECOND), {}, false) ==
                Status::Success);
        REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(20 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
        REQUIRE(driver.GetFrameSample().IsBaseline);
        REQUIRE(world.Extract(driver.GetAlpha(), frame, true));
        const auto* transform = world.Transforms().Find(player);
        const auto expected =
            transform->Previous.X + (transform->Current.X - transform->Previous.X) * driver.GetAlpha();
        REQUIRE(frame.Camera.Pose.Position.X == static_cast<float64>(expected));
    }
}

// Thanks to Huw Bowles, "jitternator", Preparation and Debugging Experiments / Tests,
// for the uneven-cadence and constant-velocity probes. Drive the clock directly
// so the hitch is repeatable and the expected trajectory is independent of GetAlpha.
// https://github.com/huwb/jitternator/blob/8830f3734d4bf8ff97b27132fbd8ef5c251b1232/README.md#debugging-experiments--tests
TEST_CASE("Presentation advances follow once toward the drawn player through uneven frames",
          "[world-demo][camera][frame]")
{
    constexpr float32 PLAYER_SPEED_METRES_PER_SECOND = 6.0F;
    constexpr float64 POSITION_TOLERANCE_METRES = 1.0e-6;
    constexpr float64 TICK_SECONDS = 1.0 / static_cast<float64>(TICKS_PER_SECOND);
    // Includes callbacks with zero ticks and a 52 ms hitch that runs three ticks without losing time.
    constexpr uint64 FRAME_TIMES_MILLISECONDS[] = {0, 5, 19, 24, 76, 79, 96, 112};
    const Recipe player
    {
        .Id = { .Text = "player" },
        .Type = Kind::Player,
        .Speed = PLAYER_SPEED_METRES_PER_SECOND,
        .Health = 1,
        .Sprite = { .Text = "player" },
    };
    const Level level
    {
        .Id = { .Text = "camera-cadence" },
        .Minimum = {-2, -2},
        .Maximum = {2, 2},
        .VerticalExtent = 2,
        .Entities = {player},
        .EntityCount = 1,
    };
    GameWorld world;
    REQUIRE(world.Prepare(level) == Status::Success);
    REQUIRE(world.BuildNext() == Status::Success);
    TickDriver driver;
    const TickInput input{ .Axis = {1, 0} };
    RenderFrame frame;
    camera::CameraDirector director;
    math::CriticalSpringState expected;
    uint64 previousNanoseconds = 0;
    uint64 presentationSequence = 0;
    for (const uint64 elapsedMilliseconds : FRAME_TIMES_MILLISECONDS)
    {
        CAPTURE(elapsedMilliseconds);
        const uint64 elapsedNanoseconds = elapsedMilliseconds * MILLISECOND;
        REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(elapsedNanoseconds), input) == Status::Success);
        REQUIRE(driver.GetDiscardedTicks() == 0);
        REQUIRE(driver.GetClampedTime() == Duration{});
        const uint64 hash = world.GetReplayHash();
        ++presentationSequence;
        REQUIRE(world.ExtractPresentation(driver, presentationSequence, true, director, frame));
        REQUIRE(world.GetReplayHash() == hash);
        REQUIRE(frame.Count == ROOM_FLOOR_DRAWS + 1);
        const Vec2 drawnPositionWorld = frame.Draws[ROOM_FLOOR_DRAWS].Position;
        const float64 elapsedSeconds =
            static_cast<float64>(elapsedNanoseconds) / static_cast<float64>(NANOSECONDS_PER_SECOND);
        // Both previous and current equal the spawn pose until the first tick completes.
        const float64 sampledSeconds = elapsedSeconds < TICK_SECONDS ? 0.0 : elapsedSeconds - TICK_SECONDS;
        const float64 expectedPositionXWorld = static_cast<float64>(PLAYER_SPEED_METRES_PER_SECOND) * sampledSeconds;
        REQUIRE(frame.Camera.PresentationSequence == presentationSequence);
        REQUIRE(frame.Camera.CurrentTick == world.GetTick());
        REQUIRE(frame.Camera.PreviousTick == (frame.Tick == 0 ? 0 : frame.Tick - 1));
        REQUIRE(frame.Camera.RenderAlpha == driver.GetAlpha());
        REQUIRE(frame.CameraTrace.Desired.Position.X == static_cast<float64>(drawnPositionWorld.X));
        REQUIRE(frame.CameraTrace.Desired.Position.Y == static_cast<float64>(drawnPositionWorld.Y));
        REQUIRE(frame.CameraTrace.IsReprimed == (presentationSequence == 1));
        // Integrate one spring step per callback from the measured schedule, independent of tick count.
        const float64 deltaSeconds = ludus::foundation::time::ToSeconds({elapsedNanoseconds - previousNanoseconds});
        previousNanoseconds = elapsedNanoseconds;
        math::CriticalSpringStep step;
        REQUIRE(math::TryComputeCriticalSpringStep(static_cast<float64>(FOLLOW_SMOOTH_TIME_SECONDS),
                                                   deltaSeconds,
                                                   step) == math::MathStatus::Success);
        const float64 targetX = static_cast<float64>(drawnPositionWorld.X);
        expected.Displacement.X -= targetX;
        REQUIRE(math::TryAdvanceCriticalSpring(step, expected, expected) == math::MathStatus::Success);
        expected.Displacement.X += targetX;
        REQUIRE(frame.Camera.Pose.Position.X == Catch::Approx(expected.Displacement.X).margin(1.0e-12));
        REQUIRE(director.GetPublished().Pose.Position == frame.Camera.Pose.Position);
        REQUIRE(static_cast<float64>(drawnPositionWorld.X) ==
                Catch::Approx(expectedPositionXWorld).epsilon(0).margin(POSITION_TOLERANCE_METRES));
    }
}

TEST_CASE("Live follow cuts across room replacement and retains the last frame on target loss", "[world-demo][camera]")
{
    Session session;
    Load(session);
    camera::CameraDirector director;
    RenderFrame frame;
    TickDriver& driver = session.Driver;
    GameWorld& world = session.World();
    const TickInput move{ .Axis = {1, 0} };
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(0), {}) == Status::Success);
    REQUIRE(world.ExtractPresentation(driver, 1, true, director, frame));
    const float64 spawnX = frame.Camera.Pose.Position.X;
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(55 * MILLISECOND), move) == Status::Success);
    REQUIRE(world.ExtractPresentation(driver, 2, true, director, frame));
    REQUIRE(frame.Camera.Pose.Position.X > spawnX);
    REQUIRE(frame.Camera.Pose.Position.X < frame.CameraTrace.Desired.Position.X);
    const uint64 revision = frame.Camera.DiscontinuityRevision;
    const uint64 binding = frame.CameraTrace.BindingId;

    // The same room reuses the creation sequence. Skip the baseline presentation so only World identity cuts.
    Load(session);
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(60 * MILLISECOND), {}) == Status::Success);
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(65 * MILLISECOND), {}) == Status::Success);
    REQUIRE(world.ExtractPresentation(driver, 3, true, director, frame));
    REQUIRE(frame.CameraTrace.BindingId == binding);
    REQUIRE(frame.CameraTrace.IsReprimed == true);
    REQUIRE(frame.Camera.DiscontinuityRevision == revision + 1);
    REQUIRE(frame.Camera.Pose.Position.X == spawnX);
    const usize acceptedCount = frame.Count;
    REQUIRE(world.QueueDestroy(world.FindAuthored("player-start")) == Status::Success);
    REQUIRE(driver.Advance(MakeWorldTickCallback(world), At(80 * MILLISECOND), {}) == Status::Success);
    REQUIRE_FALSE(world.ExtractPresentation(driver, 4, true, director, frame));
    REQUIRE(frame.Count == acceptedCount);
    REQUIRE(frame.Tick == 0);
    REQUIRE(frame.Camera.PresentationSequence == 3);
    REQUIRE(frame.Camera.Pose.Position.X == spawnX);
    REQUIRE(director.GetPublished().PresentationSequence == 3);
    REQUIRE(world.ExtractPresentation(driver, 5, false, director, frame));
    REQUIRE(frame.Camera.Pose.Position.X == static_cast<float64>(world.GetLevel().Camera.X));
}

TEST_CASE("Live follow uses accepted time and primes the inspected and resumed poses", "[world-demo][camera]")
{
    GameWorld world = Build();
    TickDriver driver;
    constexpr uint64 CAP = 40 * MILLISECOND;
    REQUIRE(driver.Configure({ .MaximumFrameDelta = {CAP} }) == Status::Success);
    camera::CameraDirector director;
    RenderFrame frame;
    const TickInput move{ .Axis = {1, 0} };
    const TickCallback tick = MakeWorldTickCallback(world);
    REQUIRE(driver.Advance(tick, At(0), {}) == Status::Success);
    REQUIRE(world.ExtractPresentation(driver, 1, true, director, frame));
    const float64 initialX = frame.Camera.Pose.Position.X;
    REQUIRE(driver.Advance(tick, At(NANOSECONDS_PER_SECOND), move) == Status::Success);
    REQUIRE(world.ExtractPresentation(driver, 2, true, director, frame));
    const float64 targetX = frame.CameraTrace.Desired.Position.X;
    REQUIRE(targetX > initialX);
    math::CriticalSpringStep step;
    REQUIRE(math::TryComputeCriticalSpringStep(static_cast<float64>(FOLLOW_SMOOTH_TIME_SECONDS),
                                               ludus::foundation::time::ToSeconds({CAP}),
                                               step) == math::MathStatus::Success);
    const float64 remaining = (1 + step.Omega * step.DeltaSeconds) * step.Decay;
    REQUIRE(frame.Camera.Pose.Position.X == Catch::Approx(targetX + (initialX - targetX) * remaining).margin(1.0e-12));

    driver.SetMode(TickMode::Paused);
    REQUIRE(driver.Advance(tick, At(2 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
    REQUIRE(world.ExtractPresentation(driver, 3, true, director, frame));
    REQUIRE(frame.CameraTrace.IsReprimed == true);
    REQUIRE(frame.Camera.Pose.Position == frame.CameraTrace.Desired.Position);
    REQUIRE(driver.Advance(tick, At(3 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
    REQUIRE(world.ExtractPresentation(driver, 4, true, director, frame));
    REQUIRE(frame.CameraTrace.IsReprimed == false);
    REQUIRE(driver.Step(tick) == Status::Success);
    REQUIRE(driver.Advance(tick, At(4 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
    REQUIRE(world.ExtractPresentation(driver, 5, true, director, frame));
    REQUIRE(frame.CameraTrace.IsReprimed == true);
    driver.SetMode(TickMode::Playing);
    REQUIRE(driver.Advance(tick, At(5 * NANOSECONDS_PER_SECOND), {}, false) == Status::Success);
    REQUIRE(driver.Advance(tick, At(20 * NANOSECONDS_PER_SECOND), {}) == Status::Success);
    REQUIRE(world.ExtractPresentation(driver, 6, true, director, frame));
    REQUIRE(frame.CameraTrace.IsReprimed == true);
    REQUIRE(frame.Camera.Pose.Position == frame.CameraTrace.Desired.Position);
}

TEST_CASE("Commit preflight faults without publishing spawns or presentation", "[world-demo]")
{
    auto world = Build(3);
    RenderFrame frame;
    REQUIRE(world.Extract(1, frame));
    const auto old = world.FindAuthored("guard-a");
    REQUIRE(world.QueueDestroy(old) == Status::Success);
    uint64 request = 0;
    REQUIRE(world.QueueSpawn(ExtraGuard(), request) == Status::Success);
    REQUIRE(world.RunTick({}) == Status::CapacityExceeded);
    REQUIRE(world.GetTick() == 0);
    REQUIRE(world.GetPhase() == Phase::Faulted);
    REQUIRE(world.GetPlayerPose().Tick == 0);
    REQUIRE(world.GetPlayerPose().Playback.GetTimeSeconds() == 0);
    REQUIRE(world.GetTraceRing().back().LastPhase == Phase::Commit);
    REQUIRE(world.GetTraceRing().back().Result == Status::CapacityExceeded);
    REQUIRE(world.Registry().IsAlive(old));
    REQUIRE(world.GetOutbox().empty());
    REQUIRE_FALSE(world.Extract(1, frame));
    // The retained frame still holds the room floor, the floor collision box, the three entities and the
    // room's placements.
    REQUIRE(frame.Count == ROOM_FLOOR_DRAWS + 4 + world.GetPlacements().size());
}
TEST_CASE("Gameplay command overflow retains failure context without publishing", "[world-demo]")
{
    Level level;
    REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
    level.Entities[1].Position = {-5.5F, 0};
    level.Entities[1].Health = 1;
    GameWorld world;
    REQUIRE(world.Prepare(level) == Status::Success);
    while (world.IsBuilt() == false)
    {
        REQUIRE(world.BuildNext() == Status::Success);
    }
    uint64 request = 0;
    for (usize index = 0; index < 32; ++index)
    {
        REQUIRE(world.QueueSpawn(ExtraGuard(), request) == Status::Success);
    }
    REQUIRE(world.RunTick({ .IsPressed = true }) == Status::CapacityExceeded);
    REQUIRE(world.GetPhase() == Phase::Faulted);
    REQUIRE(world.GetTraceRing()[0].LastPhase == Phase::Gameplay);
    REQUIRE(world.GetTraceRing()[0].Commands == 32);
    REQUIRE(world.GetTraceRing()[0].Result == Status::CapacityExceeded);
    REQUIRE(world.GetOutbox().empty());
    REQUIRE(world.Transforms().GetOwners().GetSize() == 3);
}

TEST_CASE("A failed tick cannot publish a newly reached level outcome", "[world-demo]")
{
    Level level;
    REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
    level.Entities[2].Position = level.Entities[0].Position;
    GameWorld world;
    REQUIRE(world.Prepare(level, 3) == Status::Success);
    while (world.IsBuilt() == false)
    {
        REQUIRE(world.BuildNext() == Status::Success);
    }
    uint64 request = 0;
    REQUIRE(world.QueueSpawn(ExtraGuard(), request) == Status::Success);
    REQUIRE(world.RunTick({}) == Status::CapacityExceeded);
    REQUIRE(world.GetPhase() == Phase::Faulted);
    REQUIRE(world.GetNextLevel().View().empty());
    REQUIRE(world.GetOutbox().empty());
}

TEST_CASE("Owned completions reject old world, request and revision values", "[world-demo]")
{
    auto world = Build();
    const auto player = world.FindAuthored("player-start");
    Completion old;
    REQUIRE(world.BeginRequest(player, old) == Status::Success);
    Completion foreign;
    REQUIRE(world.BeginRequest(player, foreign) == Status::Success);
    ++foreign.Entity.World;
    Completion current;
    REQUIRE(world.BeginRequest(player, current) == Status::Success);
    REQUIRE(world.SubmitCompletion(old) == Status::Success);
    REQUIRE(world.SubmitCompletion(foreign) == Status::InvalidEntity);
    --foreign.Entity.World;
    foreign.State = CompletionState::Cancelled;
    REQUIRE(world.SubmitCompletion(foreign) == Status::Success);
    REQUIRE(world.RunTick({}) == Status::Success);
    REQUIRE(world.GetStaleCompletions() == 3);
    current.Velocity = {6, 0};
    REQUIRE(world.SubmitCompletion(current) == Status::Success);
    const auto before = world.Transforms().Find(player)->Current.X;
    REQUIRE(world.RunTick({}) == Status::Success);
    REQUIRE(world.Transforms().Find(player)->Current.X > before);
    REQUIRE(world.SubmitCompletion(current) == Status::InvalidConfiguration);
    Completion leases[16];
    for (auto& ticket : leases)
    {
        REQUIRE(world.BeginRequest(player, ticket) == Status::Success);
    }
    Completion rejected;
    REQUIRE(world.BeginRequest(player, rejected) == Status::CapacityExceeded);
    for (auto& ticket : leases)
    {
        ticket.State = CompletionState::Cancelled;
        REQUIRE(world.SubmitCompletion(ticket) == Status::Success);
    }
    REQUIRE(world.RunTick({}) == Status::Success);
    REQUIRE(world.BeginRequest(player, rejected) == Status::Success);
}
TEST_CASE("Same-build replay hashes exclude world identity and rendering", "[world-demo]")
{
    auto first = Build();
    auto second = Build();
    REQUIRE(first.Registry().GetWorld() != second.Registry().GetWorld());
    for (usize tick = 0; tick < 120; ++tick)
    {
        const TickInput input{ .Axis = {tick < 60 ? 1.0F : -1.0F, 0}, .IsPressed = tick % 30 == 0 };
        REQUIRE(first.RunTick(input) == Status::Success);
        REQUIRE(second.RunTick(input) == Status::Success);
        REQUIRE(first.GetReplayHash() == second.GetReplayHash());
        RenderFrame frame;
        REQUIRE(first.Extract(0.5F, frame));
        REQUIRE(first.GetReplayHash() == second.GetReplayHash());
    }
}

TEST_CASE("Replay boundaries include runtime colliders and outstanding tickets", "[world-demo]")
{
    auto first = Build();
    auto second = Build();
    auto recipe = ExtraGuard();
    uint64 request = 0;
    REQUIRE(first.QueueSpawn(recipe, request) == Status::Success);
    REQUIRE(first.GetReplayHash() == 0);
    recipe.HalfExtent.X *= 2;
    REQUIRE(second.QueueSpawn(recipe, request) == Status::Success);
    REQUIRE(first.RunTick({}) == Status::Success);
    REQUIRE(second.RunTick({}) == Status::Success);
    REQUIRE(first.GetReplayHash() != second.GetReplayHash());
    auto third = Build();
    auto fourth = Build();
    Completion ticket;
    REQUIRE(third.BeginRequest(third.FindAuthored("player-start"), ticket) == Status::Success);
    REQUIRE(fourth.BeginRequest(fourth.FindAuthored("player-start"), ticket) == Status::Success);
    REQUIRE(third.GetReplayHash() == fourth.GetReplayHash());
    REQUIRE(fourth.SubmitCompletion(ticket) == Status::Success);
    REQUIRE(fourth.GetReplayHash() == 0);
}

TEST_CASE("Compiled definitions run the same gameplay with enter/stay/exit triggers", "[world-demo]")
{
    Level level
    {
        .Id = { .Text = "first-room" },
        .Seed = 42,
        .Minimum = {-12, -7},
        .Maximum = {12, 7},
        .Camera = {},
        .VerticalExtent = 14,
        .Entities =
            {
                {
                    .Id = { .Text = "player-start" },
                    .Type = Kind::Player,
                    .Position = {0, 0},
                    .Speed = 4,
                    .Health = 3,
                    .Sprite = { .Text = "player" },
                },
                {
                    .Id = { .Text = "guard-a" },
                    .Type = Kind::Enemy,
                    .Position = {0.8F, 0},
                    .Speed = 2,
                    .Health = 1,
                    .Sprite = { .Text = "guard" },
                    .Target = { .Text = "player-start" },
                },
                {
                    .Id = { .Text = "exit-a" },
                    .Type = Kind::Exit,
                    .Position = {0, 0},
                    .HalfExtent = {.5F, 1},
                    .NextLevel = { .Text = "second-room" },
                },
            },
        .EntityCount = 3,
    };
    GameWorld world;
    REQUIRE(world.Prepare(level) == Status::Success);
    while (world.IsBuilt() == false)
    {
        REQUIRE(world.BuildNext() == Status::Success);
    }
    const auto guard = world.FindAuthored("guard-a");
    const auto player = world.FindAuthored("player-start");
    REQUIRE(world.RunTick({ .IsPressed = true }) == Status::Success);
    REQUIRE_FALSE(world.Registry().IsAlive(guard));
    REQUIRE(world.HealthValues().Find(player)->Current == 3);
    REQUIRE(world.GetContacts().size() == 1);
    REQUIRE(world.GetContacts()[0].Kind == ContactPhase::Enter);
    REQUIRE(world.GetNextLevel().View() == "second-room");
    REQUIRE(world.GetOutbox().size() == 3);
    world.ConsumeOutbox();
    REQUIRE(world.RunTick({}) == Status::Success);
    REQUIRE(world.GetContacts()[0].Kind == ContactPhase::Stay);
    REQUIRE(world.GetOutbox().empty());
    for (usize tick = 0; tick < 20; ++tick)
    {
        REQUIRE(world.RunTick({ .Axis = {1, 0} }) == Status::Success);
    }
    REQUIRE(world.Transforms().Find(player)->Current.X > 1);
    REQUIRE(world.GetOutbox().empty());
}
TEST_CASE("Swept static collision stops crossing a thin floor", "[world-demo]")
{
    auto world = Build();
    const auto player = world.FindAuthored("player-start");
    for (usize tick = 0; tick < 100; ++tick)
    {
        REQUIRE(world.RunTick({ .Axis = {0, -1} }) == Status::Success);
    }
    REQUIRE(world.Transforms().Find(player)->Current.Y == Catch::Approx(-3.1F));
}

TEST_CASE("World authoring decoder preserves outputs and rejects incompatible sample recipes",
          "[world-demo][world-authoring]")
{
    Level level;
    REQUIRE(ReadWorldLevel(ExampleLevel(), level).Error == LevelError::None);
    const auto originalSeed = level.Seed;
    const auto source = std::string(ExampleLevel());
    for (const auto& replacement : {std::pair{"\"ludus.world-demo.v1\"", "\"unknown.schema\""},
                                    std::pair{"\"scale_x\": 1", "\"scale_x\": 0"},
                                    std::pair{"\"seed\": \"42\"", "\"seed\": \"18446744073709551616\""},
                                    std::pair{"\"target\": \"player-start\"", "\"target\": \"exit-a\""},
                                    std::pair{"\"speed\": 4", "\"speed\": 4, \"speed\": 5"},
                                    std::pair{"\"half_x\": 10", "\"unknown\": 10"}})
    {
        auto invalid = source;
        const auto position = invalid.find(replacement.first);
        REQUIRE(position != std::string::npos);
        invalid.replace(position, std::string_view(replacement.first).size(), replacement.second);
        CHECK(ReadWorldLevel(invalid, level).Error != LevelError::None);
        CHECK(level.Seed == originalSeed);
        CHECK(level.EntityCount == 3);
    }
    CHECK(ReadWorldLevel(std::string(65537, ' '), level).Error == LevelError::Capacity);
    CHECK(level.Seed == originalSeed);
    REQUIRE(ReadWorldLevel(BuiltinLevel("second-room"), level).Error == LevelError::None);
    CHECK(level.Id.View() == "second-room");
}

TEST_CASE("Melee uses the current component tip and post-Motion distance", "[world-demo][animation]")
{
    // Closing by 0.1 m leaves the guard just beyond the resting 2 m reach. Tick one extends it by 1/120 m.
    for (const float32 separation : {2.105F, 2.115F})
    {
        Level level;
        REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
        level.Entities[1].Position.X = level.Entities[0].Position.X + separation;
        GameWorld world;
        REQUIRE(world.Prepare(level) == Status::Success);
        while (world.IsBuilt() == false)
        {
            REQUIRE(world.BuildNext() == Status::Success);
        }
        REQUIRE(world.RunTick({ .Axis = {1, 0}, .IsPressed = true }) == Status::Success);
        const PlayerPose& pose = world.GetPlayerPose();
        REQUIRE(pose.Tick == 1);
        REQUIRE(pose.Reach == pose.TipComponent.X);
        REQUIRE(pose.TipComponent.X == Catch::Approx(2 + 1.0 / 120));
        const EntityId guard = world.FindAuthored("guard-a");
        const uint32 expectedHealth = separation < 2.11F ? 1 : 2;
        REQUIRE(world.HealthValues().Find(guard)->Current == expectedHealth);
    }
}

TEST_CASE("Player pose matches headless ticks through catch-up, zero-tick frames and loop wrap",
          "[world-demo][animation]")
{
    GameWorld headless = Build();
    GameWorld presented = Build();
    TickDriver driver;
    const TickCallback callback = MakeWorldTickCallback(presented);
    RenderFrame frame;
    REQUIRE(driver.Advance(callback, At(0), {}) == Status::Success);
    for (uint64 group = 0; group < 21; ++group)
    {
        // Every 50 ms contains a short frame without a tick and a three-tick catch-up.
        const uint64 start = group * 50 * MILLISECOND;
        REQUIRE(driver.Advance(callback, At(start + MILLISECOND), {}) == Status::Success);
        REQUIRE(presented.Extract(driver.GetAlpha(), frame) == true);
        REQUIRE(presented.GetReplayHash() == headless.GetReplayHash());
        REQUIRE(driver.Advance(callback, At(start + 50 * MILLISECOND), {}) == Status::Success);
        for (usize tick = 0; tick < 3; ++tick)
        {
            REQUIRE(headless.RunTick({}) == Status::Success);
        }
        REQUIRE(presented.Extract(driver.GetAlpha(), frame) == true);
        const PlayerPose& pose = presented.GetPlayerPose();
        REQUIRE(pose.Tick == headless.GetTick());
        REQUIRE(pose.Playback.GetTimeSeconds() == headless.GetPlayerPose().Playback.GetTimeSeconds());
        REQUIRE(pose.TipComponent == headless.GetPlayerPose().TipComponent);
        REQUIRE(presented.GetReplayHash() == headless.GetReplayHash());
    }
    REQUIRE(presented.GetPlayerPose().Playback.GetCycle() == 1);
    REQUIRE(presented.GetPlayerPose().TipComponent.X == Catch::Approx(2.025));
}

TEST_CASE("Paused step advances the player pose once and a failed evaluation preserves it", "[world-demo][animation]")
{
    GameWorld world = Build();
    TickDriver driver;
    const TickCallback callback = MakeWorldTickCallback(world);
    driver.SetMode(TickMode::Paused);
    REQUIRE(driver.Advance(callback, At(0), {}) == Status::Success);
    REQUIRE(driver.Step(callback) == Status::Success);
    REQUIRE(driver.GetMode() == TickMode::Paused);
    const PlayerPose committed = world.GetPlayerPose();
    REQUIRE(committed.Tick == 1);
    REQUIRE(world.GetTraceRing().back().PoseResult == ludus::animation::AnimationStatus::Success);
    REQUIRE(committed.Playback.GetTimeSeconds() == 1.0 / TICKS_PER_SECOND);
    REQUIRE(driver.Advance(callback, At(NANOSECONDS_PER_SECOND), {}) == Status::Success);
    REQUIRE(world.GetPlayerPose().Playback.GetTimeSeconds() == committed.Playback.GetTimeSeconds());

    ludus::world_demo::internal::WorldTestAccess::InvalidateComponentPose(world);
    REQUIRE(driver.Step(callback) == Status::InvalidConfiguration);
    REQUIRE(driver.GetMode() == TickMode::Faulted);
    REQUIRE(world.GetPhase() == Phase::Faulted);
    REQUIRE(world.GetTraceRing().back().LastPhase == Phase::PlayerPose);
    REQUIRE(world.GetTraceRing().back().PoseResult == ludus::animation::AnimationStatus::InvalidArgument);
    REQUIRE(world.GetTick() == committed.Tick);
    REQUIRE(world.GetPlayerPose().Tick == committed.Tick);
    REQUIRE(world.GetPlayerPose().Playback.GetTimeSeconds() == committed.Playback.GetTimeSeconds());
    REQUIRE(world.GetPlayerPose().TipComponent == committed.TipComponent);
    REQUIRE(world.GetPlayerPose().Reach == committed.Reach);
    REQUIRE(world.RunTick({}) == Status::InvalidPhase);
}

TEST_CASE("A retiring player no longer requires pose evaluation", "[world-demo][animation]")
{
    GameWorld world = Build();
    REQUIRE(world.RunTick({}) == Status::Success);
    REQUIRE(world.QueueDestroy(world.FindAuthored("player-start")) == Status::Success);
    ludus::world_demo::internal::WorldTestAccess::InvalidateComponentPose(world);
    REQUIRE(world.RunTick({ .IsPressed = true }) == Status::Success);
    REQUIRE(world.GetTraceRing().back().PoseResult == ludus::animation::AnimationStatus::NotEvaluated);
    REQUIRE(world.GetPlayerPose().Tick == 1);
}

TEST_CASE("Room shot cuts on the exact tick and seeks to the same fractional presentation", "[world-demo][sequencer]")
{
    using namespace ludus::gameplay::sequencer;
    GameWorld world = Build();
    TickDriver driver;
    const TickCallback tick = MakeWorldTickCallback(world);
    RoomShot shot;
    REQUIRE(shot.Prepare() == SequenceStatus::Success);
    camera::CameraDirector director;
    RenderFrame frame;
    // All authored entities are active in this replay. They draw in creation order above the scatter.
    const uint64 creation = world.Registry().GetCreationSequence(world.FindAuthored("player-start"));
    REQUIRE(creation > 0);
    const usize player = ROOM_FLOOR_DRAWS + world.GetLevel().CollisionCount + world.GetPlacements().size() +
                         static_cast<usize>(creation - 1);
    constexpr uint64 CUT_MILLISECONDS = 2000;
    constexpr uint64 FRAME_MILLISECONDS = 25;
    uint64 wideRevision = 0;
    for (uint64 elapsed = 0; elapsed <= CUT_MILLISECONDS + FRAME_MILLISECONDS; elapsed += FRAME_MILLISECONDS)
    {
        REQUIRE(driver.Advance(tick, At(elapsed * MILLISECOND), {}) == Status::Success);
        const uint64 hash = world.GetReplayHash();
        const SequenceTime playhead = RoomShot::GetPlayhead(world.GetTick(), driver);
        REQUIRE(shot.Extract(world, driver, elapsed + 1, playhead, director, frame));
        REQUIRE(world.GetReplayHash() == hash);
        REQUIRE(frame.Count > player);
        REQUIRE(frame.Tick == world.GetTick());
        REQUIRE(frame.Camera.CurrentTick == frame.Tick);
        REQUIRE(frame.Camera.PresentationSequence == elapsed + 1);
        REQUIRE(frame.Camera == director.GetPublished());
        REQUIRE(frame.CameraTrace.Published == frame.Camera);
        if (elapsed < CUT_MILLISECONDS)
        {
            REQUIRE(frame.Camera.Pose.Position.X == 0);
            REQUIRE(frame.Camera.Lens.VerticalSpan == 14);
            wideRevision = frame.Camera.DiscontinuityRevision;
        }
        else
        {
            REQUIRE(frame.Camera.Pose.Position.X == -4);
            REQUIRE(frame.Camera.Lens.VerticalSpan == 6);
            REQUIRE(frame.Camera.DiscontinuityRevision == wideRevision + 1);
            if (elapsed == CUT_MILLISECONDS)
            {
                REQUIRE(playhead.Tick == 120);
                REQUIRE(playhead.Numerator == 0);
                REQUIRE(frame.Draws[player].Position.X == -2);
            }
        }
    }
    REQUIRE(frame.Draws[player].Position.X == Catch::Approx(-2.05F));
    REQUIRE(frame.Draws[player].Position.Y == 1);
    camera::CameraDirector seekDirector;
    RenderFrame seek;
    REQUIRE(shot.Extract(world, driver, 1, {121, 1, 2}, seekDirector, seek));
    REQUIRE(seek.Camera.Pose == frame.Camera.Pose);
    REQUIRE(seek.Camera.Lens == frame.Camera.Lens);
    REQUIRE(seek.Count == frame.Count);
    for (usize index = 0; index < frame.Count; ++index)
    {
        REQUIRE(seek.Draws[index].Position.X == frame.Draws[index].Position.X);
        REQUIRE(seek.Draws[index].Position.Y == frame.Draws[index].Position.Y);
    }
    REQUIRE(shot.Extract(world, driver, 2, {119, 999, 1000}, seekDirector, seek));
    REQUIRE(seek.Camera.Pose.Position.X == 0);
    REQUIRE(shot.Extract(world, driver, 3, {240}, seekDirector, seek));
    REQUIRE(seek.Camera.Lens.MinimumVisibleWidth == 24);
    REQUIRE(seek.Draws[player].Position.X == -6);
    REQUIRE(seek.Draws[player].Position.Y == 0);
}

TEST_CASE("A bad playhead or lost player preserves the entire accepted shot", "[world-demo][sequencer]")
{
    using namespace ludus::gameplay::sequencer;
    GameWorld world = Build();
    TickDriver driver;
    driver.SetMode(TickMode::Paused);
    RoomShot shot;
    REQUIRE(shot.Prepare() == SequenceStatus::Success);
    camera::CameraDirector director;
    RenderFrame frame;
    REQUIRE(shot.Extract(world, driver, 1, {120}, director, frame));
    const RenderFrame accepted = frame;
    const auto checkRetained = [&]() {
        REQUIRE(frame.Camera == accepted.Camera);
        REQUIRE(frame.CameraTrace.Published == accepted.Camera);
        REQUIRE(director.GetPublished() == accepted.Camera);
        REQUIRE(frame.Count == accepted.Count);
        REQUIRE(frame.Tick == accepted.Tick);
        for (usize index = 0; index < frame.Count; ++index)
        {
            REQUIRE(frame.Draws[index].Position.X == accepted.Draws[index].Position.X);
            REQUIRE(frame.Draws[index].Position.Y == accepted.Draws[index].Position.Y);
        }
    };
    const RoomShot unprepared;
    REQUIRE_FALSE(unprepared.Extract(world, driver, 2, {}, director, frame));
    checkRetained();
    REQUIRE_FALSE(shot.Extract(world, driver, 2, {0, 1, 1}, director, frame));
    checkRetained();
    REQUIRE(world.QueueDestroy(world.FindAuthored("player-start")) == Status::Success);
    REQUIRE(driver.Step(MakeWorldTickCallback(world)) == Status::Success);
    const SequenceTime playhead = RoomShot::GetPlayhead(world.GetTick(), driver);
    REQUIRE(playhead.Tick == 1);
    REQUIRE(playhead.Numerator == 0);
    REQUIRE_FALSE(shot.Extract(world, driver, 3, playhead, director, frame));
    checkRetained();
    REQUIRE(shot.Extract(world, driver, 4, {240}, director, frame));
    REQUIRE(frame.Camera.PresentationSequence == 4);
}
