#include "fence_world.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/allocation_statistics.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/world/tick_driver.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::tests;
using ludus::foundation::GetAllocationStatistics;
using ludus::foundation::GetContainerAllocationDomain;
using ludus::foundation::time::NANOSECONDS_PER_MILLISECOND;
using ludus::foundation::time::Timestamp;
using ludus::gameplay::world::Status;
using ludus::gameplay::world::TickDriver;
using ludus::gameplay::world::TickInput;

namespace
{
constexpr WorldElementPredicate RIGHT_SIDE{ .Field = "Edge.Side", .Value = 1 };

Status Turn(void* contextOrNull, TickInput /*input*/) noexcept
{
    constexpr float32 RADIANS_PER_TICK = 0.1F;
    LUDUS_ASSERT(contextOrNull != nullptr);
    static_cast<FenceEntity*>(contextOrNull)->Angle += RADIANS_PER_TICK;
    return Status::Success;
}

/// Repeatable pseudo-random choices (Knuth's MMIX linear congruential generator).
struct Choices final
{
    uint64 State = 1;

    [[nodiscard]] uint32 Pick(uint32 count) noexcept
    {
        constexpr uint64 MULTIPLIER = 6364136223846793005;
        constexpr uint64 INCREMENT = 1442695040888963407;
        constexpr uint32 HIGH_BITS = 33;
        State = State * MULTIPLIER + INCREMENT;
        return static_cast<uint32>(State >> HIGH_BITS) % count;
    }
};

/// Holds one job until the test runs or drops it.
struct HeldRunner final : WorldDataJobRunner
{
    WorldDataJob* JobOrNull = nullptr;

    [[nodiscard]] bool Start(WorldDataJob& inoutJob) noexcept override
    {
        if (JobOrNull != nullptr)
        {
            return false;
        }
        JobOrNull = &inoutJob;
        return true;
    }

    [[nodiscard]] WorldDataJob& Take()
    {
        REQUIRE(JobOrNull != nullptr);
        WorldDataJob& job = *JobOrNull;
        JobOrNull = nullptr;
        return job;
    }
};
} // namespace

TEST_CASE("A turning source refreshes its elements through host ticks without extraction or allocation")
{
    FenceFixture fixture;
    fixture.World.Add("a", 2);
    fixture.World.Add("b", 1);
    fixture.Activate();
    (void)fixture.Present();
    FenceEntity& fence = fixture.World.Get("a");
    TickDriver driver;
    constexpr uint64 FRAME_COUNT = 40;
    constexpr uint64 FRAME_MILLISECONDS = 17;
    constexpr uint64 WARM_UP_FRAMES = 4;
    const WorldDataCounters before = fixture.Session.GetCounters();
    uint64 movedFrames = 0;
    for (uint64 frame = 1; frame <= FRAME_COUNT; ++frame)
    {
        const float32 angle = fence.Angle;
        REQUIRE(driver.Advance({ .Run = Turn, .ContextOrNull = &fence },
                               Timestamp{frame * FRAME_MILLISECONDS * NANOSECONDS_PER_MILLISECOND},
                               {}) == Status::Success);
        if (fence.Angle != angle)
        {
            ++movedFrames;
            fixture.Commit({ .Entity = "a" });
        }
        const uint64 allocations = GetAllocationStatistics(GetContainerAllocationDomain()).AllocationCount;
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
        REQUIRE(fixture.Session.Prepare({ .View = 1, .Render = frame, .Revision = fixture.Session.GetRevision() }) ==
                Progress::Ready);
        if (frame > WARM_UP_FRAMES)
        {
            REQUIRE(GetAllocationStatistics(GetContainerAllocationDomain()).AllocationCount == allocations);
        }
        fixture.Consumer.Follow(fixture.Session.GetRecords(0));
        REQUIRE(fixture.Consumer.Matches(fixture.Session.GetRecords(0)) == true);
        RequireFullElementParity(fixture.World, fixture.Session, fixture.Declaration);
    }
    const WorldDataCounters after = fixture.Session.GetCounters();
    constexpr uint64 MOVING_ROWS = 4;
    REQUIRE(movedFrames > 2);
    REQUIRE(after.Selections == before.Selections);
    REQUIRE(after.Inspections == before.Inspections);
    REQUIRE(after.Expansions == before.Expansions);
    REQUIRE(after.RowVisits - before.RowVisits == movedFrames * MOVING_ROWS);
    REQUIRE(after.PlacedElements - before.PlacedElements == movedFrames * MOVING_ROWS);
}

TEST_CASE("Any sequence of edits, failures and repairs matches a full extraction")
{
    constexpr uint32 SEED_COUNT = 12;
    constexpr usize STEP_COUNT = 150;
    constexpr StaticArray<std::string_view, 4> KEYS{{"a", "b", "c", "d"}};
    usize failureCount = 0;
    for (uint32 seed = 1; seed <= SEED_COUNT; ++seed)
    {
        FenceFixture fixture;
        fixture.World.Add("gate", 0).IsFence = false;
        for (const std::string_view key : KEYS)
        {
            fixture.World.Add(key, 1);
        }
        fixture.Activate();
        (void)fixture.Present();
        Choices choices{ .State = seed };
        for (usize step = 0; step < STEP_COUNT; ++step)
        {
            INFO("seed " << seed << " step " << step);
            constexpr uint32 MAX_EDITS = 3;
            for (uint32 edit = 0; edit <= choices.Pick(MAX_EDITS); ++edit)
            {
                const std::string_view key = KEYS[choices.Pick(static_cast<uint32>(KEYS.GetSize()))];
                FenceEntity& fence = fixture.World.Get(key);
                FenceEntity& gate = fixture.World.Get("gate");
                switch (choices.Pick(10))
                {
                    case 0:
                    case 1:
                        fence.PostCount = choices.Pick(4);
                        fixture.CommitEdit(key);
                        break;
                    case 2:
                        fence.Posts[0] = 6 - fence.Posts[0];
                        fixture.CommitEdit(key);
                        break;
                    case 3:
                        fence.Angle += 0.25F;
                        fixture.Commit({ .Entity = key });
                        break;
                    case 4:
                        fence.IsFence = fence.IsFence == false;
                        fixture.Commit({ .Entity = key, .Kind = WorldChangeKind::Structure });
                        break;
                    case 5:
                        fence.Tint += 1;
                        fixture.CommitEdit(key);
                        break;
                    case 6:
                        REQUIRE(fence.Gate.Set(fence.Gate.Length == 0 ? "gate" : "") == true);
                        fixture.CommitEdit(key);
                        break;
                    case 7:
                        gate.Position.X += 0.5F;
                        fixture.Commit({ .Entity = "gate" });
                        break;
                    case 8:
                        fence.IsMesh = fence.IsMesh == false && choices.Pick(3) == 0;
                        fixture.CommitEdit(key);
                        break;
                    default:
                        fixture.Declaration.Elements.Filter.Predicates = {&RIGHT_SIDE, choices.Pick(2)};
                        fixture.Replace();
                        break;
                }
            }
            WorldDataCapture before;
            REQUIRE(before.TryCopy(fixture.Session.GetRecords(0)) == true);
            if (fixture.Session.Present(++fixture.Frame) == Progress::Ready)
            {
                fixture.Consumer.Follow(fixture.Session.GetRecords(0));
            }
            else
            {
                ++failureCount;
                REQUIRE(fixture.Session.GetRecords(0).Version == before.GetRecords().Version);
            }
            RequireIdentityChanges(before.GetRecords(), fixture.Session.GetRecords(0));
            REQUIRE(fixture.Consumer.Matches(fixture.Session.GetRecords(0)) == true);
            RequireFullElementParity(fixture.World, fixture.Session, fixture.Declaration);
        }
    }
    // The sequences must exercise overflow and unsupported sources.
    REQUIRE(failureCount > SEED_COUNT);
}

TEST_CASE("Expansion edits during a deferred job wait for it and survive its loss")
{
    HeldRunner runner;
    FenceFixture fixture;
    fixture.World.Add("a", 1);
    fixture.World.Add("b", 2);
    fixture.Declaration.DeferredRows = 1;
    fixture.Activate(&runner);
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);

    // The job owns its values, so the newer edit cannot reach it.
    fixture.World.Get("a").PostCount = 2;
    fixture.CommitEdit("a");
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
    WorldDataJob& first = runner.Take();
    first.Execute();
    REQUIRE(fixture.Session.Complete(first) == Progress::Ready);
    WorldDataRecords records = fixture.Session.GetRecords(0);
    REQUIRE(records.GetActiveCount() == 6);
    REQUIRE(records.LastRevision + 1 == fixture.Session.GetRevision());
    WorldDataCapture capture;
    REQUIRE(capture.TryCopy(records) == true);

    // Drop the next job without running it, then change the selection too.
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
    REQUIRE(fixture.Session.Complete(runner.Take()) == Progress::Blocked);
    REQUIRE(fixture.Session.GetRecords(0).Version == 1);
    fixture.World.Remove("b");
    fixture.Commit({ .Entity = "b", .Kind = WorldChangeKind::Structure });
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
    fixture.World.Get("a").Position = {1, 0, 0};
    fixture.Commit({ .Entity = "a" });
    WorldDataJob& second = runner.Take();
    second.Execute();
    REQUIRE(fixture.Session.Complete(second) == Progress::Ready);
    records = fixture.Session.GetRecords(0);
    REQUIRE(records.GetActiveCount() == 4);
    REQUIRE(records.RemovedElements.GetSize() == 4);
    REQUIRE(ReadFloat(records, 0, 0) == -0.5F);

    // The motion committed during the job is still due.
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
    WorldDataJob& third = runner.Take();
    third.Execute();
    REQUIRE(fixture.Session.Complete(third) == Progress::Ready);
    REQUIRE(ReadFloat(fixture.Session.GetRecords(0), 0, 0) == 0.5F);
    RequireFullElementParity(fixture.World, fixture.Session, fixture.Declaration);

    // The capture kept its rows, owners and lookup.
    const WorldDataRecords kept = capture.GetRecords();
    usize row = 0;
    REQUIRE(kept.GetActiveCount() == 6);
    REQUIRE(kept.FindElement({ .Entity = "b", .Key = MakeEdgeKey(1, 1) }, row) == true);
    REQUIRE(row == 5);
}
