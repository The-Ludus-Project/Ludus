#include "internal/room_shot.h"
#include "internal/world.h"
#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/sequencer/time.hpp>
#include <new>
using namespace ludus::world_demo;
namespace
{
isize gFailAt = -1;
usize gCalls = 0;
} // namespace
// Containers allocate through this single aligned nothrow seam. Catch2's
// ordinary allocations remain untouched, and no assertion executes while a
// failure is armed. Kept in a separate non-sanitized executable.
// libc++ names the replaceable allocation functions' parameters with reserved
// identifiers (`__sz`), so these replacements cannot match its declarations.
// NOLINTBEGIN(readability-inconsistent-declaration-parameter-name)
void* operator new(usize bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    const auto call = gCalls++;
    if (gFailAt >= 0 && call == static_cast<usize>(gFailAt))
    {
        return nullptr;
    }
    void* memory = nullptr;
    const auto align = static_cast<usize>(alignment);
    return posix_memalign(&memory, align < sizeof(void*) ? sizeof(void*) : align, bytes) == 0 ? memory : nullptr;
}
// NOLINTEND(readability-inconsistent-declaration-parameter-name)
TEST_CASE("Every candidate allocation failure preserves the active world", "[world-demo][allocation]")
{
    Session session;
    REQUIRE(session.RequestLoad(ExampleLevel()).Error == LevelError::None);
    while (session.GetLoadStage() != LoadStage::Ready)
    {
        REQUIRE(session.PollLoad() == Status::Success);
    }
    REQUIRE(session.Activate());
    const auto old = session.World().FindAuthored("player-start");
    const auto hash = session.World().GetReplayHash();
    // Measure preparation separately from Catch2 so every allocation, including the rig, is exercised.
    REQUIRE(session.RequestLoad(ExampleLevel()).Error == LevelError::None);
    gCalls = 0;
    const Status prepared = session.PollLoad();
    const usize candidateAllocations = gCalls;
    REQUIRE(prepared == Status::Success);
    REQUIRE(candidateAllocations > 0);
    REQUIRE(session.World().GetPlacements().empty() == false);
    for (usize allocation = 0; allocation < candidateAllocations; ++allocation)
    {
        REQUIRE(session.RequestLoad(ExampleLevel()).Error == LevelError::None);
        gCalls = 0;
        gFailAt = static_cast<isize>(allocation);
        const auto status = session.PollLoad();
        gFailAt = -1;
        REQUIRE(status == Status::AllocationFailure);
        REQUIRE(session.GetLoadStage() == LoadStage::Failed);
        REQUIRE(session.World().Registry().IsAlive(old));
        REQUIRE(session.World().GetReplayHash() == hash);
    }
}
TEST_CASE("Prepared ticks, commands, completions and render extraction never allocate", "[world-demo][allocation]")
{
    Level level;
    REQUIRE(ReadLevel(ExampleLevel(), level).Error == LevelError::None);
    GameWorld world;
    REQUIRE(world.Prepare(level) == Status::Success);
    while (world.IsBuilt() == false)
    {
        REQUIRE(world.BuildNext() == Status::Success);
    }
    Recipe extra = level.Entities[1];
    extra.Id = { .Text = "extra-guard" };
    uint64 request = 0;
    RenderFrame frame;
    TickDriver driver;
    ludus::gameplay::camera::CameraDirector director;
    RoomShot shot;
    REQUIRE(shot.Prepare() == ludus::gameplay::sequencer::SequenceStatus::Success);
    const auto before = gCalls;
    const auto spawn = world.QueueSpawn(extra, request);
    Status tick = Status::Success;
    bool rendered = true;
    for (usize index = 0; index < 120; ++index)
    {
        tick = world.RunTick({ .IsPressed = index % 30 == 0 });
        rendered &= world.Extract(0.5F, frame);
        rendered &= world.ExtractPresentation(driver, index, true, director, frame);
        rendered &= shot.Extract(world, driver, index, RoomShot::GetPlayhead(world.GetTick(), driver), director, frame);
        world.ConsumeOutbox();
        if (tick != Status::Success)
        {
            break;
        }
    }
    const auto after = gCalls;
    REQUIRE(spawn == Status::Success);
    REQUIRE(tick == Status::Success);
    REQUIRE(rendered);
    REQUIRE(after == before);
    // Extraction drew the room's placements (with their cosmetic tint) without allocating.
    REQUIRE(frame.Count > level.CollisionCount + level.EntityCount);
}
