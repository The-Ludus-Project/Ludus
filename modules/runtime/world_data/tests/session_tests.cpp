#include "knife_world.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/worker_queue.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::tests;
using ludus::foundation::threading::WorkerQueue;
using ludus::foundation::threading::WorkerQueueStatus;

namespace
{
/// Two parented knives, one free knife and one declaration.
struct Fixture final
{
    KnifeWorld World;
    WorldDataDeclaration Declaration = MakeKnifeDeclaration();
    WorldDataSession Session;
    Mirror Consumer;
    uint64 Frame = 0;

    explicit Fixture(WorldDataJobRunner* inoutRunnerOrNull = nullptr, usize deferredRows = 0)
    {
        Declaration.DeferredRows = deferredRows;
        World.Add("knife-a", "arm").Position = {1, 0, 0};
        World.Add("knife-c", "arm").Position = {0, 1, 0};
        World.Add("knife-e").Position = {0, 0, 1};
        World.Save();
        WorldDataError error;
        REQUIRE(Session.Activate({&Declaration, 1}, World, inoutRunnerOrNull, error) == WorldDataStatus::Ready);
    }

    void Commit(const WorldChange& change)
    {
        REQUIRE(Session.Commit({&change, 1}) == Progress::Ready);
    }

    /// Present, then compare the version and the consumer's patched copy with a full extraction.
    WorldDataRecords Present()
    {
        REQUIRE(Session.Present(++Frame) == Progress::Ready);
        Consumer.Follow(Session.GetRecords(0));
        RequireFullParity(World, Session, Declaration);
        const WorldDataRecords records = Session.GetRecords(0);
        REQUIRE(Consumer.Matches(records) == true);
        REQUIRE(records.LastRevision == Session.GetRevision());
        return records;
    }

    [[nodiscard]] uint64 GetVisits() const
    {
        return Session.GetCounters().RowVisits;
    }
};

/// Accepts jobs but runs them only when the test asks.
struct HeldRunner final : WorldDataJobRunner
{
    static constexpr usize MAX_HELD_JOBS = 4;
    StaticArray<WorldDataJob*, MAX_HELD_JOBS> Jobs{};
    usize Count = 0;
    bool ShouldAccept = true;

    [[nodiscard]] bool Start(WorldDataJob& inoutJob) noexcept override
    {
        if (ShouldAccept == false || Count == MAX_HELD_JOBS)
        {
            return false;
        }
        Jobs[Count++] = &inoutJob;
        return true;
    }

    [[nodiscard]] WorldDataJob& Take(usize index)
    {
        REQUIRE(index < Count);
        WorldDataJob& job = *Jobs[index];
        for (usize i = index + 1; i < Count; ++i)
        {
            Jobs[i - 1] = Jobs[i];
        }
        --Count;
        return job;
    }
};

/// Packs on a real worker thread and reports completion from the owner's poll.
struct WorkerRunner final : WorldDataJobRunner
{
    WorkerQueue Queue;
    WorldDataSession* SessionOrNull = nullptr;
    WorldDataJob* JobOrNull = nullptr;
    Progress Result = Progress::Inactive;

    static void Execute(void* contextOrNull) noexcept
    {
        LUDUS_ASSERT(contextOrNull != nullptr);
        static_cast<WorkerRunner*>(contextOrNull)->JobOrNull->Execute();
    }

    static void Complete(void* contextOrNull) noexcept
    {
        LUDUS_ASSERT(contextOrNull != nullptr);
        WorkerRunner& runner = *static_cast<WorkerRunner*>(contextOrNull);
        runner.Result = runner.SessionOrNull->Complete(*runner.JobOrNull);
    }

    [[nodiscard]] bool Start(WorldDataJob& inoutJob) noexcept override
    {
        JobOrNull = &inoutJob;
        return Queue.Submit(Execute, Complete, this) == WorkerQueueStatus::Ready;
    }
};
} // namespace

TEST_CASE("Edits publish data, identities, removals and count together")
{
    Fixture fixture;
    WorldDataRecords records = fixture.Present();
    REQUIRE(records.Version == 1);
    REQUIRE(records.IsRemapped == true);
    REQUIRE(records.ChangedRows.GetSize() == 1);

    SECTION("a parent moves exactly the rows that inherit its pose")
    {
        const uint64 visits = fixture.GetVisits();
        fixture.World.Get("arm").Angle = 0.5F;
        fixture.Commit({ .Entity = "arm" });
        records = fixture.Present();
        REQUIRE(records.Version == 2);
        REQUIRE(records.IsRemapped == false);
        REQUIRE(records.ChangedRows[0].Count == 2);
        REQUIRE(fixture.GetVisits() == visits + 2);
        REQUIRE(fixture.Session.GetCounters().Selections == 1);
    }
    SECTION("repeated edits before one presentation coalesce")
    {
        const uint64 visits = fixture.GetVisits();
        for (usize i = 0; i < 4; ++i)
        {
            fixture.World.Get("knife-e").Position.X += 1;
            fixture.Commit({ .Entity = "knife-e" });
        }
        REQUIRE(fixture.Present().Version == 2);
        REQUIRE(fixture.GetVisits() == visits + 1);
    }
    SECTION("duplicate, undo, delete and the last removal")
    {
        fixture.World.Add("knife-b", "arm").Position = {3, 0, 0};
        fixture.World.Save();
        const uint64 visits = fixture.GetVisits();
        fixture.Commit({ .Entity = "knife-b", .Kind = WorldChangeKind::Structure });
        records = fixture.Present();
        REQUIRE(records.Members.GetSize() == 4);
        REQUIRE(records.IsRemapped == true);
        REQUIRE(records.Removed.IsEmpty() == true);
        // Rows after the insertion moved, but only the new entity was read.
        REQUIRE(fixture.GetVisits() == visits + 1);
        REQUIRE(records.ChangedRows[0].First == 1);

        fixture.World.Remove("knife-b");
        fixture.World.Save();
        fixture.Commit({ .Entity = "knife-b", .Kind = WorldChangeKind::Structure });
        records = fixture.Present();
        REQUIRE(records.Members.GetSize() == 3);
        REQUIRE(records.Removed.GetSize() == 1);
        REQUIRE(records.Removed[0].View() == "knife-b");
        REQUIRE(fixture.GetVisits() == visits + 1);

        for (const std::string_view key : StaticArray<std::string_view, 3>{{"knife-a", "knife-e", "knife-c"}})
        {
            fixture.World.Remove(key);
            fixture.World.Save();
            fixture.Commit({ .Entity = key, .Kind = WorldChangeKind::Structure });
            records = fixture.Present();
        }
        REQUIRE(records.Members.IsEmpty() == true);
        REQUIRE(records.Bytes.IsEmpty() == true);
        REQUIRE(records.Removed[0].View() == "knife-c");
        REQUIRE(records.Version == 6);
        REQUIRE(fixture.Session.Prepare({ .View = 1, .Render = 1, .Revision = fixture.Session.GetRevision() }) ==
                Progress::Ready);
    }
    SECTION("replacing one owner at a fixed count reports a remap")
    {
        fixture.World.Remove("knife-e");
        fixture.World.Add("knife-f").Position = {0, 0, 1};
        fixture.World.Save();
        fixture.Commit({ .Entity = "knife-e", .Kind = WorldChangeKind::Structure });
        fixture.Commit({ .Entity = "knife-f", .Kind = WorldChangeKind::Structure });
        records = fixture.Present();
        REQUIRE(records.Version == 2);
        REQUIRE(records.IsRemapped == true);
        // Both owners pack the same bytes, so identity is the only change.
        REQUIRE(records.ChangedRows.IsEmpty() == true);
    }
    SECTION("reparenting follows the new parent afterwards")
    {
        REQUIRE(fixture.World.Get("knife-e").Parent.Set("arm") == true);
        fixture.World.Save();
        fixture.Commit({ .Entity = "knife-e", .Kind = WorldChangeKind::Structure });
        (void)fixture.Present();
        const uint64 visits = fixture.GetVisits();
        fixture.World.Get("arm").Position = {0, 5, 0};
        fixture.Commit({ .Entity = "arm" });
        (void)fixture.Present();
        REQUIRE(fixture.GetVisits() == visits + 3);
    }
    SECTION("tags select, while another component's tag does not")
    {
        fixture.World.Get("knife-c").HasTag = false;
        fixture.World.Save();
        fixture.Commit({ .Entity = "knife-c", .Kind = WorldChangeKind::Structure, .Component = "camera" });
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
        REQUIRE(fixture.Session.GetCounters().Selections == 1);
        fixture.Commit({ .Entity = "knife-c", .Kind = WorldChangeKind::Structure, .Component = "edge" });
        REQUIRE(fixture.Present().Members.GetSize() == 2);
        REQUIRE(fixture.Session.GetCounters().Selections == 2);
    }
    SECTION("a property edit visits its row, and an equal packed value publishes nothing")
    {
        fixture.World.Get("knife-a").Reach = 2;
        fixture.World.Save();
        fixture.Commit({ .Entity = "knife-a", .Kind = WorldChangeKind::Component, .Component = "knife" });
        REQUIRE(fixture.Present().Version == 2);
        // Below binary32 resolution.
        fixture.World.Get("knife-a").Reach = 2.00000000001;
        fixture.World.Save();
        fixture.Commit({ .Entity = "knife-a", .Kind = WorldChangeKind::Component, .Component = "knife" });
        records = fixture.Present();
        REQUIRE(records.Version == 2);
        REQUIRE(records.FirstRevision == fixture.Session.GetRevision());
        REQUIRE(fixture.Session.GetCounters().Unchanged == 1);
        REQUIRE(fixture.Session.GetCounters().Selections == 1);
    }
    SECTION("a selection also reads kept rows whose authored fields changed")
    {
        fixture.World.Get("knife-a").Reach = 4;
        fixture.World.Remove("knife-e");
        fixture.World.Save();
        const uint64 visits = fixture.GetVisits();
        fixture.Commit({ .Entity = "knife-e", .Kind = WorldChangeKind::Structure });
        (void)fixture.Present();
        REQUIRE(fixture.GetVisits() == visits + 1);
    }
    SECTION("a shared source revisits rows only when a mapped value changed")
    {
        const uint64 visits = fixture.GetVisits();
        fixture.Commit({ .Entity = "light" });
        REQUIRE(fixture.Present().Version == 1);
        REQUIRE(fixture.GetVisits() == visits);
        fixture.World.Get("light").Position = {0, 9, 0};
        fixture.Commit({ .Entity = "light" });
        REQUIRE(fixture.Present().ChangedRows[0].Count == 3);
        REQUIRE(fixture.GetVisits() == visits + 3);
        // The light also follows its own parent.
        REQUIRE(fixture.World.Get("light").Parent.Set("camera") == true);
        fixture.World.Save();
        fixture.Commit({ .Entity = "light", .Kind = WorldChangeKind::Structure });
        (void)fixture.Present();
        fixture.World.Get("camera").Position = {4, 0, 0};
        fixture.Commit({ .Entity = "camera" });
        REQUIRE(fixture.Present().Version == 3);
    }
    SECTION("a broad revision reads everything and is counted apart from fine changes")
    {
        const uint64 visits = fixture.GetVisits();
        const uint64 fine = fixture.Session.GetCounters().FineChanges;
        fixture.World.Get("knife-a").Position.X = 7;
        REQUIRE(fixture.Session.Invalidate() == Progress::Ready);
        REQUIRE(fixture.Present().Version == 2);
        REQUIRE(fixture.GetVisits() == visits + 3);
        REQUIRE(fixture.Session.GetCounters().BroadInvalidations == 1);
        REQUIRE(fixture.Session.GetCounters().FineChanges == fine);
    }
}

TEST_CASE("A predicate reselects when its component changes")
{
    Fixture fixture;
    fixture.Declaration.Query.Enabled = ludus::content::identity_records::WorldQueryEnabled::Enabled;
    WorldDataError error;
    REQUIRE(fixture.Session.Replace(0, fixture.Declaration, error) == WorldDataStatus::Ready);
    REQUIRE(fixture.Present().Members.GetSize() == 3);
    const uint64 selections = fixture.Session.GetCounters().Selections;
    fixture.Commit({ .Entity = "knife-a" });
    (void)fixture.Present();
    REQUIRE(fixture.Session.GetCounters().Selections == selections);
    fixture.World.Get("knife-a").IsEnabled = false;
    fixture.World.Save();
    fixture.Commit({ .Entity = "knife-a", .Kind = WorldChangeKind::Component, .Component = "knife" });
    REQUIRE(fixture.Present().Members.GetSize() == 2);
    REQUIRE(fixture.Session.GetCounters().Selections == selections + 1);
}

TEST_CASE("A failed extraction keeps the last complete version and recovers with every held change")
{
    Fixture fixture;
    (void)fixture.Present();
    const uint64 accepted = fixture.Session.GetRevision();

    // Commit a valid move together with the change that fails.
    fixture.World.Get("knife-e").Position.X = 3;
    fixture.Commit({ .Entity = "knife-e" });
    SECTION("nonfinite pose")
    {
        fixture.World.Get("knife-a").Position.X = std::numeric_limits<float32>::infinity();
        fixture.Commit({ .Entity = "knife-a" });
    }
    SECTION("missing parent")
    {
        REQUIRE(fixture.World.Get("knife-a").Parent.Set("ghost") == true);
        fixture.World.Save();
        fixture.Commit({ .Entity = "knife-a", .Kind = WorldChangeKind::Structure });
    }
    SECTION("parent cycle")
    {
        REQUIRE(fixture.World.Get("arm").Parent.Set("knife-a") == true);
        fixture.World.Save();
        fixture.Commit({ .Entity = "arm", .Kind = WorldChangeKind::Structure });
    }
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Blocked);
    REQUIRE(fixture.Session.GetError(0).Status != WorldDataStatus::Ready);
    REQUIRE(fixture.Session.GetError(0).Message.Length != 0);
    REQUIRE(fixture.Session.GetRecords(0).Version == 1);
    REQUIRE(fixture.Session.GetRecords(0).LastRevision == accepted);
    REQUIRE(fixture.Consumer.Matches(fixture.Session.GetRecords(0)) == true);
    // A frozen render of the accepted revision may proceed. The newest one may not.
    REQUIRE(fixture.Session.Prepare({ .View = 1, .Render = 1, .Revision = accepted }) == Progress::Ready);
    REQUIRE(fixture.Session.Prepare({ .View = 1, .Render = 2, .Revision = fixture.Session.GetRevision() }) ==
            Progress::Blocked);
    // Without a change or Retry the failure does not repeat.
    const uint64 failures = fixture.Session.GetCounters().Failures;
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Blocked);
    REQUIRE(fixture.Session.GetCounters().Failures == failures);

    fixture.World.Get("knife-a").Position.X = 1;
    REQUIRE(fixture.World.Get("knife-a").Parent.Set("arm") == true);
    REQUIRE(fixture.World.Get("arm").Parent.Set("") == true);
    fixture.World.Save();
    REQUIRE(fixture.Session.Retry(0) == Progress::Ready);
    REQUIRE(fixture.Present().Version == 2);
    REQUIRE(fixture.Session.GetError(0).Status == WorldDataStatus::Ready);
    // Retry after success is harmless.
    const uint64 visits = fixture.GetVisits();
    REQUIRE(fixture.Session.Retry(0) == Progress::Ready);
    (void)fixture.Present();
    REQUIRE(fixture.GetVisits() == visits);
}

TEST_CASE("Overflow is rejected without truncation")
{
    Fixture fixture;
    fixture.Declaration = MakeKnifeDeclaration(3);
    WorldDataError error;
    REQUIRE(fixture.Session.Replace(0, fixture.Declaration, error) == WorldDataStatus::Ready);
    (void)fixture.Present();
    (void)fixture.World.Add("knife-z");
    fixture.World.Save();
    fixture.Commit({ .Entity = "knife-z", .Kind = WorldChangeKind::Structure });
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Blocked);
    REQUIRE(fixture.Session.GetError(0).Status == WorldDataStatus::Limit);
    REQUIRE(fixture.Session.GetRecords(0).Members.GetSize() == 3);
    fixture.World.Remove("knife-z");
    fixture.World.Save();
    fixture.Commit({ .Entity = "knife-z", .Kind = WorldChangeKind::Structure });
    REQUIRE(fixture.Present().Version == 1);
}

TEST_CASE("A replacement compiles before it switches and republishes under its own layout")
{
    Fixture fixture;
    (void)fixture.Present();
    WorldDataDeclaration replacement = fixture.Declaration;
    replacement.Mappings = {};
    WorldDataError error;
    REQUIRE(fixture.Session.Replace(0, replacement, error) == WorldDataStatus::InvalidPlan);
    REQUIRE(error.Message.Length != 0);
    REQUIRE(fixture.Session.Replace(1, fixture.Declaration, error) == WorldDataStatus::InvalidPlan);
    REQUIRE(fixture.Present().Version == 1);

    fixture.Declaration.Layout.Key.Digest[0] = 2;
    REQUIRE(fixture.Session.Replace(0, fixture.Declaration, error) == WorldDataStatus::Ready);
    REQUIRE(fixture.Session.GetRecords(0).LayoutKey == KNIFE_KEY);
    REQUIRE(fixture.Session.Prepare({ .View = 1, .Render = 1, .Revision = fixture.Session.GetRevision() }) ==
            Progress::Pending);
    const WorldDataRecords records = fixture.Present();
    REQUIRE(records.Version == 2);
    REQUIRE(records.LayoutKey == fixture.Declaration.Layout.Key);
    // Equal bytes under another layout are still new to the consumer.
    REQUIRE(records.ChangedRows[0].Count == 3);
}

TEST_CASE("Invalid declarations keep the running activation")
{
    Fixture fixture;
    (void)fixture.Present();
    WorldDataError error;
    const auto requireRejected = [&fixture, &error](const WorldDataDeclaration& declaration) {
        REQUIRE(fixture.Session.Activate({&declaration, 1}, fixture.World, nullptr, error) ==
                WorldDataStatus::InvalidPlan);
        REQUIRE(error.Message.Length != 0);
        REQUIRE(fixture.Session.GetRecords(0).Version == 1);
    };
    WorldDataDeclaration declaration = MakeKnifeDeclaration();
    declaration.Columns = {};
    requireRejected(declaration);
    declaration = MakeKnifeDeclaration();
    declaration.Query.Capacity = KNIFE_CAPACITY + 1;
    requireRejected(declaration);
    declaration.Query.Capacity = 0;
    requireRejected(declaration);
    StaticArray<WorldDataColumn, KNIFE_FIELD_COUNT> columns = KNIFE_COLUMNS;
    declaration = MakeKnifeDeclaration();
    declaration.Columns = columns;
    columns[0].Input.Unit = "mm";
    requireRejected(declaration);
    columns = KNIFE_COLUMNS;
    columns[1].Input.Type = HostType::Int32;
    requireRejected(declaration);
    columns = KNIFE_COLUMNS;
    columns[2].Property = {};
    requireRejected(declaration);
    // Annotation views without storage are rejected before their text is read.
    columns = KNIFE_COLUMNS;
    columns[0].Input.Unit = {nullptr, 1};
    requireRejected(declaration);
    REQUIRE(fixture.Session.Replace(0, declaration, error) == WorldDataStatus::InvalidPlan);
    columns = KNIFE_COLUMNS;
    columns[0].Input.Space = {nullptr, 1};
    requireRejected(declaration);
    REQUIRE(fixture.Session.Replace(0, declaration, error) == WorldDataStatus::InvalidPlan);
    REQUIRE(fixture.Session.GetRecords(0).Version == 1);
    REQUIRE(fixture.Session.Activate({}, fixture.World, nullptr, error) == WorldDataStatus::InvalidPlan);
    REQUIRE(fixture.Session.Commit({nullptr, 1}) == Progress::Denied);
    REQUIRE(fixture.Session.Refresh(1) == Progress::Denied);
    REQUIRE(fixture.Session.Present(fixture.Frame) == Progress::Stale);

    WorldDataSession inactive;
    REQUIRE(inactive.Present(1) == Progress::Inactive);
    REQUIRE(inactive.Commit({}) == Progress::Inactive);
    REQUIRE(inactive.GetRecords(0).Version == 0);
}

TEST_CASE("A running job finishes its frozen inputs while newer poses coalesce")
{
    HeldRunner runner;
    Fixture fixture(&runner, 1);
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
    REQUIRE(fixture.Session.HasJobs() == true);
    const uint64 frozen = fixture.Session.GetRevision();
    for (usize i = 0; i < 3; ++i)
    {
        fixture.World.Get("knife-a").Position.X += 1;
        fixture.Commit({ .Entity = "knife-a" });
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
    }
    REQUIRE(runner.Count == 1);
    WorldDataJob& first = runner.Take(0);
    first.Execute();
    REQUIRE(fixture.Session.Complete(first) == Progress::Ready);
    REQUIRE(fixture.Session.GetRecords(0).Version == 1);
    REQUIRE(fixture.Session.GetRecords(0).FirstRevision == frozen);
    REQUIRE(fixture.Session.GetRecords(0).LastRevision == frozen);
    // The render that froze the same revision can start.
    REQUIRE(fixture.Session.Prepare({ .View = 1, .Render = 1, .Revision = frozen }) == Progress::Ready);
    REQUIRE(fixture.Session.Prepare({ .View = 1, .Render = 2, .Revision = fixture.Session.GetRevision() }) ==
            Progress::Pending);

    // One more extraction carries all three later moves.
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
    WorldDataJob& second = runner.Take(0);
    second.Execute();
    REQUIRE(fixture.Session.Complete(second) == Progress::Ready);
    REQUIRE(fixture.Session.Complete(second) == Progress::Stale);
    REQUIRE(fixture.Session.GetRecords(0).Version == 2);
    (void)fixture.Present();
    REQUIRE(fixture.Session.GetCounters().Jobs == 2);
    REQUIRE(fixture.GetVisits() == 4);
}

TEST_CASE("Late, dropped and failed jobs never replace a complete version")
{
    HeldRunner runner;
    runner.ShouldAccept = false;
    Fixture fixture(&runner, 1);
    // A refused job packs on the owner thread.
    (void)fixture.Present();
    REQUIRE(fixture.Session.GetCounters().Jobs == 0);
    runner.ShouldAccept = true;
    fixture.World.Get("knife-a").Position.X = 5;
    fixture.Commit({ .Entity = "knife-a" });
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);

    SECTION("replaced declaration, then an older job reporting after a newer one")
    {
        WorldDataError error;
        fixture.Declaration.Layout.Key.Digest[0] = 2;
        REQUIRE(fixture.Session.Replace(0, fixture.Declaration, error) == WorldDataStatus::Ready);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
        REQUIRE(runner.Count == 2);
        WorldDataJob& older = runner.Take(0);
        WorldDataJob& newer = runner.Take(0);
        newer.Execute();
        REQUIRE(fixture.Session.Complete(newer) == Progress::Ready);
        older.Execute();
        REQUIRE(fixture.Session.Complete(older) == Progress::Stale);
        REQUIRE(fixture.Present().Version == 2);
    }
    SECTION("ended activation")
    {
        WorldDataError error;
        REQUIRE(fixture.Session.Activate({&fixture.Declaration, 1}, fixture.World, nullptr, error) ==
                WorldDataStatus::Ready);
        REQUIRE(fixture.Session.HasJobs() == true);
        fixture.Frame = 0;
        (void)fixture.Present();
        WorldDataJob& late = runner.Take(0);
        late.Execute();
        REQUIRE(fixture.Session.Complete(late) == Progress::Stale);
        REQUIRE(fixture.Present().Version == 1);
    }
    SECTION("dropped before it ran")
    {
        REQUIRE(fixture.Session.Complete(runner.Take(0)) == Progress::Blocked);
        REQUIRE(fixture.Session.GetRecords(0).Version == 1);
        REQUIRE(fixture.Session.GetError(0).Status == WorldDataStatus::InvalidValue);
        REQUIRE(fixture.Session.Retry(0) == Progress::Ready);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
        WorldDataJob& retried = runner.Take(0);
        retried.Execute();
        REQUIRE(fixture.Session.Complete(retried) == Progress::Ready);
        REQUIRE(fixture.Present().Version == 2);
    }
    SECTION("dropped selection with a later move")
    {
        fixture.World.Add("knife-b").Position = {0, 0, 2};
        fixture.World.Save();
        fixture.Commit({ .Entity = "knife-b", .Kind = WorldChangeKind::Structure });
        WorldDataJob& valid = runner.Take(0);
        valid.Execute();
        REQUIRE(fixture.Session.Complete(valid) == Progress::Ready);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
        // This move marks a row of the selection that never publishes.
        fixture.World.Get("knife-e").Position.X = 8;
        fixture.Commit({ .Entity = "knife-e" });
        REQUIRE(fixture.Session.Complete(runner.Take(0)) == Progress::Blocked);
        REQUIRE(fixture.Session.GetRecords(0).Members.GetSize() == 3);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
        WorldDataJob& recovered = runner.Take(0);
        recovered.Execute();
        REQUIRE(fixture.Session.Complete(recovered) == Progress::Ready);
        (void)fixture.Present();
    }
    SECTION("invalid value")
    {
        fixture.World.Get("knife-a").Position.X = std::numeric_limits<float32>::quiet_NaN();
        fixture.Commit({ .Entity = "knife-a" });
        WorldDataJob& valid = runner.Take(0);
        valid.Execute();
        REQUIRE(fixture.Session.Complete(valid) == Progress::Ready);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
        WorldDataJob& invalid = runner.Take(0);
        invalid.Execute();
        REQUIRE(fixture.Session.Complete(invalid) == Progress::Blocked);
        REQUIRE(fixture.Session.GetError(0).Entity.View() == "knife-a");
        REQUIRE(fixture.Session.GetRecords(0).Version == 2);
        fixture.World.Get("knife-a").Position.X = 6;
        fixture.Commit({ .Entity = "knife-a" });
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
        WorldDataJob& repaired = runner.Take(0);
        repaired.Execute();
        REQUIRE(fixture.Session.Complete(repaired) == Progress::Ready);
        (void)fixture.Present();
    }
    REQUIRE(fixture.Session.HasJobs() == false);
}

TEST_CASE("Declarations publish independently and complete jobs in any order")
{
    HeldRunner runner;
    KnifeWorld world;
    (void)world.Add("knife-a");
    (void)world.Add("knife-b");
    world.Save();
    StaticArray<WorldDataDeclaration, 2> declarations{{MakeKnifeDeclaration(), MakeKnifeDeclaration()}};
    REQUIRE(declarations[1].Query.Component.Set("knife") == true);
    declarations[1].Query.Enabled = ludus::content::identity_records::WorldQueryEnabled::Disabled;
    declarations[0].DeferredRows = 1;
    declarations[1].DeferredRows = 1;
    world.Get("knife-b").IsEnabled = false;
    world.Save();
    WorldDataSession session;
    WorldDataError error;
    REQUIRE(session.Activate(declarations, world, &runner, error) == WorldDataStatus::Ready);
    REQUIRE(session.Present(1) == Progress::Pending);
    WorldDataJob& last = runner.Take(1);
    last.Execute();
    REQUIRE(session.Complete(last) == Progress::Ready);
    REQUIRE(session.GetRecords(1).Members.GetSize() == 1);
    REQUIRE(session.GetRecords(0).Version == 0);
    REQUIRE(session.Prepare({ .View = 1, .Render = 1, .Revision = session.GetRevision() }) == Progress::Pending);
    WorldDataJob& first = runner.Take(0);
    first.Execute();
    REQUIRE(session.Complete(first) == Progress::Ready);
    REQUIRE(session.Prepare({ .View = 1, .Render = 1, .Revision = session.GetRevision() }) == Progress::Ready);
    REQUIRE(session.GetRecords(0).Members.GetSize() == 2);
}

TEST_CASE("Packing on a worker matches the owner thread")
{
    WorkerRunner runner;
    REQUIRE(runner.Queue.Initialize() == WorkerQueueStatus::Ready);
    Fixture fixture(&runner, 2);
    runner.SessionOrNull = &fixture.Session;
    constexpr usize FRAME_COUNT = 30;
    for (usize i = 0; i < FRAME_COUNT; ++i)
    {
        fixture.World.Get("arm").Angle += 0.1F;
        fixture.Commit({ .Entity = "arm" });
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Pending);
        REQUIRE(runner.Queue.WaitForCompletion() == true);
        REQUIRE(runner.Result == Progress::Ready);
        (void)fixture.Present();
    }
    REQUIRE(fixture.Session.GetCounters().Jobs == FRAME_COUNT);
    REQUIRE(runner.Queue.Shutdown() == WorkerQueueStatus::Ready);
}

TEST_CASE("Random edit sequences match a full extraction with and without jobs")
{
    // A linear congruential generator (Lehmer, modulus 2^31 - 1) keeps failures reproducible.
    constexpr uint64 MULTIPLIER = 48271;
    constexpr uint64 MODULUS = 2147483647;
    constexpr usize STEP_COUNT = 400;
    constexpr usize KEY_COUNT = 9;
    constexpr usize ACTION_COUNT = 8;
    constexpr StaticArray<std::string_view, KEY_COUNT> KEYS{
        {"knife-a", "knife-b", "knife-c", "knife-d", "knife-e", "knife-f", "arm", "light", "camera"}};
    for (const usize deferredRows : StaticArray<usize, 3>{{0, 1, 3}})
    {
        HeldRunner runner;
        Fixture fixture(&runner, deferredRows);
        uint64 state = 1 + deferredRows;
        const auto draw = [&state](uint64 bound) {
            state = state * MULTIPLIER % MODULUS;
            return state % bound;
        };
        const auto finishJobs = [&runner, &fixture, &draw] {
            while (runner.Count != 0)
            {
                WorldDataJob& job = runner.Take(0);
                if (draw(4) != 0)
                {
                    job.Execute();
                }
                // A dropped job fails until Retry.
                (void)fixture.Session.Complete(job);
                REQUIRE(fixture.Session.Retry(0) == Progress::Ready);
            }
        };
        const auto has = [&fixture](std::string_view key) {
            for (const TestEntity& entity : fixture.World.Entities)
            {
                if (entity.Key.View() == key)
                {
                    return true;
                }
            }
            return false;
        };
        for (usize step = 0; step < STEP_COUNT; ++step)
        {
            const std::string_view key = KEYS[draw(KEY_COUNT)];
            const uint64 action = draw(ACTION_COUNT);
            const bool isKnife = key.starts_with("knife");
            if (has(key) == false)
            {
                fixture.World.Add(key, draw(2) == 0 ? "arm" : "").Position = {static_cast<float32>(draw(5)), 0, 0};
                fixture.World.Save();
                fixture.Commit({ .Entity = key, .Kind = WorldChangeKind::Structure });
            }
            else if (action == 0 && isKnife == true)
            {
                fixture.World.Remove(key);
                fixture.World.Save();
                fixture.Commit({ .Entity = key, .Kind = WorldChangeKind::Structure });
            }
            else if (action == 1 && isKnife == true)
            {
                fixture.World.Get(key).HasTag = fixture.World.Get(key).HasTag == false;
                fixture.World.Save();
                fixture.Commit({ .Entity = key, .Kind = WorldChangeKind::Structure, .Component = "edge" });
            }
            else if (action == 2 && isKnife == true)
            {
                fixture.World.Get(key).Reach = static_cast<float64>(draw(3));
                fixture.World.Save();
                fixture.Commit({ .Entity = key, .Kind = WorldChangeKind::Component, .Component = "knife" });
            }
            else if (action == 3 && isKnife == true)
            {
                REQUIRE(fixture.World.Get(key).Parent.Set(draw(2) == 0 ? "arm" : "light") == true);
                fixture.World.Save();
                fixture.Commit({ .Entity = key, .Kind = WorldChangeKind::Structure });
            }
            else
            {
                fixture.World.Get(key).Position.Y = static_cast<float32>(draw(4));
                fixture.World.Get(key).Angle = static_cast<float32>(draw(3));
                fixture.Commit({ .Entity = key });
            }
            if (draw(3) == 0)
            {
                (void)fixture.Session.Present(++fixture.Frame);
            }
            if (draw(5) == 0)
            {
                finishJobs();
                fixture.Consumer.Follow(fixture.Session.GetRecords(0));
            }
            if (draw(40) == 0)
            {
                WorldDataError error;
                REQUIRE(fixture.Session.Replace(0, fixture.Declaration, error) == WorldDataStatus::Ready);
            }
            if (draw(6) == 0)
            {
                // Settle, then compare the version and the patched copy.
                while (fixture.Session.Present(++fixture.Frame) != Progress::Ready)
                {
                    finishJobs();
                    fixture.Consumer.Follow(fixture.Session.GetRecords(0));
                }
                (void)fixture.Present();
            }
        }
        finishJobs();
        REQUIRE(fixture.Session.HasJobs() == false);
    }
}
