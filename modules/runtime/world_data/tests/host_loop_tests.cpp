#include "knife_world.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/allocation_statistics.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/world/tick_driver.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::tests;
using ludus::foundation::AllocationDomain;
using ludus::foundation::GetAllocationStatistics;
using ludus::foundation::GetContainerAllocationDomain;
using ludus::foundation::GetSystemAllocationDomain;
using ludus::foundation::time::NANOSECONDS_PER_MILLISECOND;
using ludus::foundation::time::Timestamp;
using ludus::gameplay::world::Status;
using ludus::gameplay::world::TickDriver;
using ludus::gameplay::world::TickInput;
using ludus::gameplay::world::TickMode;

namespace
{
constexpr uint64 MAIN_VIEW = 1;
constexpr uint64 SECOND_VIEW = 2;
constexpr float32 RADIANS_PER_TICK = 0.1F;

/// Fixed ticks, then interpolated presentation, extraction and two views: the order in
/// docs/architecture/frame-update.md#presentation-and-rendering.
struct HostLoop final
{
    KnifeWorld World;
    WorldDataSession Session;
    WorldDataDeclaration Declaration = MakeKnifeDeclaration();
    TickDriver Driver;
    float32 PreviousAngle = 0;
    float32 CurrentAngle = 0;
    uint64 Milliseconds = 1;
    uint64 Frame = 0;

    HostLoop()
    {
        (void)World.Add("knife-a", "arm");
        World.Add("knife-b").Position = {2, 0, 0};
        World.Save();
        Enter();
    }

    void Enter()
    {
        WorldDataError error;
        REQUIRE(Session.Activate({&Declaration, 1}, World, nullptr, error) == WorldDataStatus::Ready);
    }

    static Status Tick(void* contextOrNull, TickInput /*input*/) noexcept
    {
        LUDUS_ASSERT(contextOrNull != nullptr);
        HostLoop& loop = *static_cast<HostLoop*>(contextOrNull);
        loop.PreviousAngle = loop.CurrentAngle;
        loop.CurrentAngle += RADIANS_PER_TICK;
        return Status::Success;
    }

    /// One presentation callback. Reports the presented pose only when it differs.
    void RunFrame(uint64 elapsedMilliseconds)
    {
        Milliseconds += elapsedMilliseconds;
        REQUIRE(Driver.Advance({ .Run = Tick, .ContextOrNull = this },
                               Timestamp{Milliseconds * NANOSECONDS_PER_MILLISECOND},
                               {}) == Status::Success);
        const bool isPlaying = Driver.GetMode() == TickMode::Playing;
        const float32 alpha = isPlaying == true ? Driver.GetAlpha() : 1.0F;
        const float32 angle = PreviousAngle + (CurrentAngle - PreviousAngle) * alpha;
        TestEntity& knife = World.Get("knife-b");
        if (knife.Angle != angle)
        {
            knife.Angle = angle;
            const WorldChange change{ .Entity = "knife-b" };
            REQUIRE(Session.Commit({&change, 1}) == Progress::Ready);
        }
        REQUIRE(Session.Present(++Frame) == Progress::Ready);
        REQUIRE(Session.Prepare({ .View = MAIN_VIEW, .Render = Frame, .Revision = Session.GetRevision() }) ==
                Progress::Ready);
        REQUIRE(Session.Prepare({ .View = SECOND_VIEW, .Render = Frame, .Revision = Session.GetRevision() }) ==
                Progress::Ready);
    }
};

struct AllocationCounts final
{
    uint64 Containers = 0;
    uint64 System = 0;
};

AllocationCounts CountAllocations()
{
    return
    {
        .Containers = GetAllocationStatistics(GetContainerAllocationDomain()).AllocationCount,
        .System = GetAllocationStatistics(GetSystemAllocationDomain()).AllocationCount,
    };
}
} // namespace

TEST_CASE("A spinning member updates its fields through ticks and interpolation without another selection")
{
    HostLoop loop;
    Mirror mirror;
    loop.RunFrame(0);
    REQUIRE(loop.Session.GetRecords(0).Version == 1);
    REQUIRE(loop.Session.GetRecords(0).Members.GetSize() == 2);
    mirror.Follow(loop.Session.GetRecords(0));

    constexpr usize FRAME_COUNT = 40;
    constexpr uint64 FRAME_MILLISECONDS = 7;
    const WorldDataCounters before = loop.Session.GetCounters();
    for (usize i = 0; i < FRAME_COUNT; ++i)
    {
        loop.RunFrame(FRAME_MILLISECONDS);
        mirror.Follow(loop.Session.GetRecords(0));
        RequireFullParity(loop.World, loop.Session, loop.Declaration);
        REQUIRE(mirror.Matches(loop.Session.GetRecords(0)) == true);
    }
    const WorldDataCounters after = loop.Session.GetCounters();
    REQUIRE(after.Selections == before.Selections);
    REQUIRE(after.Publications > before.Publications + 2);
    // One row per moving frame. The other knife is never read again.
    REQUIRE(after.RowVisits - before.RowVisits == after.FineChanges - before.FineChanges);
    REQUIRE(after.ChangedBytes - before.ChangedBytes == (after.Publications - before.Publications) * KNIFE_STRIDE);
}

TEST_CASE("Static frames, extra views and pause reuse the published version until an explicit step or refresh")
{
    HostLoop loop;
    loop.Driver.SetMode(TickMode::Paused);
    loop.RunFrame(0);
    const WorldDataCounters before = loop.Session.GetCounters();
    const AllocationCounts allocations = CountAllocations();
    constexpr usize FRAME_COUNT = 5;
    constexpr uint64 FRAME_MILLISECONDS = 16;
    for (usize i = 0; i < FRAME_COUNT; ++i)
    {
        loop.RunFrame(FRAME_MILLISECONDS);
    }
    REQUIRE(CountAllocations().Containers == allocations.Containers);
    REQUIRE(CountAllocations().System == allocations.System);
    REQUIRE(loop.Session.GetRecords(0).Version == 1);
    REQUIRE(loop.Session.GetCounters().RowVisits == before.RowVisits);
    REQUIRE(loop.Session.GetCounters().Selections == before.Selections);
    REQUIRE(loop.Session.GetCounters().Unchanged == before.Unchanged);
    REQUIRE(loop.Session.Prepare({ .View = MAIN_VIEW, .Render = loop.Frame, .Revision = loop.Session.GetRevision() }) ==
            Progress::Reused);

    REQUIRE(loop.Driver.Step({ .Run = HostLoop::Tick, .ContextOrNull = &loop }) == Status::Success);
    loop.RunFrame(FRAME_MILLISECONDS);
    REQUIRE(loop.Session.GetRecords(0).Version == 2);
    REQUIRE(loop.World.Get("knife-b").Angle == loop.CurrentAngle);
    RequireFullParity(loop.World, loop.Session, loop.Declaration);

    // An explicit refresh reads every row but publishes nothing new.
    REQUIRE(loop.Session.Refresh(0) == Progress::Ready);
    REQUIRE(
        loop.Session.Prepare({ .View = MAIN_VIEW, .Render = loop.Frame + 1, .Revision = loop.Session.GetRevision() }) ==
        Progress::Pending);
    loop.RunFrame(FRAME_MILLISECONDS);
    REQUIRE(loop.Session.GetRecords(0).Version == 2);
    REQUIRE(loop.Session.GetCounters().Selections == before.Selections + 1);
    REQUIRE(loop.Session.GetCounters().Unchanged == before.Unchanged + 1);
    REQUIRE(loop.Session.GetCounters().RowVisits == before.RowVisits + 1 + 2);
}

TEST_CASE("World re-entry starts a fresh activation and a capture keeps its version")
{
    HostLoop loop;
    constexpr uint64 FRAME_MILLISECONDS = 20;
    loop.RunFrame(0);
    WorldDataCapture capture;
    REQUIRE(capture.GetRecords().Version == 0);
    REQUIRE(capture.TryCopy(loop.Session.GetRecords(0)) == true);
    Mirror frozen;
    frozen.Follow(capture.GetRecords());
    const uint64 activation = loop.Session.GetRecords(0).Activation;

    loop.RunFrame(FRAME_MILLISECONDS);
    loop.RunFrame(FRAME_MILLISECONDS);
    REQUIRE(loop.Session.GetRecords(0).Version > 1);
    loop.Enter();
    REQUIRE(loop.Session.GetRecords(0).Version == 0);
    REQUIRE(loop.Session.Prepare({ .View = MAIN_VIEW, .Render = 1, .Revision = loop.Session.GetRevision() }) ==
            Progress::Pending);
    loop.Frame = 0;
    loop.RunFrame(FRAME_MILLISECONDS);
    REQUIRE(loop.Session.GetRecords(0).Version == 1);
    REQUIRE(loop.Session.GetRecords(0).Activation == activation + 1);
    REQUIRE(loop.Session.GetRecords(0).IsRemapped == true);
    RequireFullParity(loop.World, loop.Session, loop.Declaration);

    REQUIRE(capture.GetRecords().Version == 1);
    REQUIRE(capture.GetRecords().Activation == activation);
    REQUIRE(frozen.Matches(capture.GetRecords()) == true);
    usize row = 0;
    REQUIRE(capture.GetRecords().FindRow("knife-b", row) == true);
    REQUIRE(row == 1);
    // A capture may copy itself without losing its rows.
    REQUIRE(capture.TryCopy(capture.GetRecords()) == true);
    REQUIRE(frozen.Matches(capture.GetRecords()) == true);
}

TEST_CASE("One moved record among 10,000 reads, packs and changes one row without allocating")
{
    constexpr usize RECORD_COUNT = 10'000;
    constexpr usize DIGIT_COUNT = 5;
    constexpr usize DECIMAL = 10;
    KnifeWorld world;
    REQUIRE(world.Entities.TryEnsureCapacity(RECORD_COUNT + KNIFE_CAPACITY) == true);
    StaticArray<char, DIGIT_COUNT + 1> key{{'r'}};
    for (usize i = 0; i < RECORD_COUNT; ++i)
    {
        usize value = i;
        for (usize digit = DIGIT_COUNT; digit > 0; --digit)
        {
            key[digit] = static_cast<char>('0' + value % DECIMAL);
            value /= DECIMAL;
        }
        (void)world.Add({key.GetData(), key.GetSize()}, i % 2 == 0 ? "arm" : "");
    }
    world.Save();
    const WorldDataDeclaration declaration = MakeKnifeDeclaration(RECORD_COUNT);
    WorldDataSession session;
    WorldDataError error;
    REQUIRE(session.Activate({&declaration, 1}, world, nullptr, error) == WorldDataStatus::Ready);
    uint64 frame = 0;
    REQUIRE(session.Present(++frame) == Progress::Ready);
    REQUIRE(session.GetCounters().RowVisits == RECORD_COUNT);

    constexpr std::string_view MOVED = "r04999";
    const WorldChange change{ .Entity = MOVED };
    const auto move = [&] {
        world.Get(MOVED).Position.X += 1;
        REQUIRE(session.Commit({&change, 1}) == Progress::Ready);
        REQUIRE(session.Present(++frame) == Progress::Ready);
    };
    // The first edits size the reused arrays.
    move();
    move();
    const WorldDataCounters before = session.GetCounters();
    const AllocationCounts allocations = CountAllocations();
    move();
    const AllocationCounts moved = CountAllocations();
    const WorldDataCounters after = session.GetCounters();
    REQUIRE(moved.Containers == allocations.Containers);
    REQUIRE(moved.System == allocations.System);
    REQUIRE(after.Selections == before.Selections);
    REQUIRE(after.RowVisits - before.RowVisits == 1);
    REQUIRE(after.PackedBytes - before.PackedBytes == KNIFE_STRIDE);
    REQUIRE(after.ChangedBytes - before.ChangedBytes == KNIFE_STRIDE);
    REQUIRE(session.GetRecords(0).ChangedRows.GetSize() == 1);
    REQUIRE(session.GetRecords(0).ChangedRows[0].First == 4999);
    RequireFullParity(world, session, declaration);

    // The parent moves its half of the records and nothing else.
    world.Get("arm").Position.Y += 1;
    const WorldChange parent{ .Entity = "arm" };
    REQUIRE(session.Commit({&parent, 1}) == Progress::Ready);
    REQUIRE(session.Present(++frame) == Progress::Ready);
    REQUIRE(session.GetCounters().RowVisits - after.RowVisits == RECORD_COUNT / 2);
    REQUIRE(session.GetCounters().Selections == before.Selections);
    RequireFullParity(world, session, declaration);

    // An edit to an entity that no declaration reads visits nothing.
    const WorldDataCounters quiet = session.GetCounters();
    const WorldChange camera{ .Entity = "camera" };
    REQUIRE(session.Commit({&camera, 1}) == Progress::Ready);
    REQUIRE(session.Present(++frame) == Progress::Ready);
    REQUIRE(session.GetCounters().RowVisits == quiet.RowVisits);
    REQUIRE(session.GetCounters().FineChanges == quiet.FineChanges);
    REQUIRE(session.GetRecords(0).LastRevision == session.GetRevision());
}
