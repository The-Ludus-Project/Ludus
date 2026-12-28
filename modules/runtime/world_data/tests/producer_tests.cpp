#include "fence_world.hpp"
#include "knife_world.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/runtime/render_callbacks/value_codec.hpp>
#include <ludus_world/Distance.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::tests;
namespace callbacks = ludus::runtime::render_callbacks;
namespace distance = ludus_world::Distance;

namespace
{
constexpr WorldRecordField DISTANCE_FIELD{"Distance", ValueType::Float32, 1, 0};
constexpr WorldRecordMapping DISTANCE_MAPPING{ .Destination = "Distance", .Unit = "m" };

WorldDataDeclaration MakeDistances(callbacks::Executor& inoutExecutor)
{
    WorldDataDeclaration declaration = MakeKnifeDeclaration();
    declaration.Layout = {"Main/distances", KNIFE_KEY, sizeof(float32), KNIFE_CAPACITY, {&DISTANCE_FIELD, 1}};
    declaration.Columns = {};
    declaration.Mappings = {&DISTANCE_MAPPING, 1};
    declaration.ProducerOrNull = &distance::PRODUCER;
    declaration.ExecutorOrNull = &inoutExecutor;
    return declaration;
}

float32 ReadDistance(const WorldDataRecords& records, std::string_view key)
{
    usize row = 0;
    REQUIRE(records.FindRow(key, row) == true);
    callbacks::ValueReader reader({records.Bytes.GetDataOrNull() + row * records.Stride, records.Stride});
    float32 value = 0;
    REQUIRE(reader.Transfer(value) == true);
    return value;
}

// Hold a real generated adapter's result while the owner edits or replaces the declaration.
class DelayedExecutor final : public callbacks::Executor
{
public:
    bool Start(const callbacks::Request& request, BorrowedView<uint8>, callbacks::Status& outStatus) noexcept override
    {
        Run = request.Context.Run;
        if (Bytes.TryResize(request.OutputBytes) == false)
        {
            outStatus = callbacks::Fail(callbacks::Outcome::Failed, "Free memory and retry");
            return true;
        }
        LUDUS_REQUIRE(Static.Start(request, Bytes, Result) == true);
        return false;
    }

    void Stop(uint64 run) noexcept override
    {
        Stopped = run;
    }

    callbacks::StaticExecutor Static{distance::GetRegistry()};
    callbacks::Status Result;
    Array<uint8> Bytes;
    uint64 Run = 0;
    uint64 Stopped = 0;
};
} // namespace

TEST_CASE("World Data collection tracks a shared light and stable elements across removal and overflow")
{
    KnifeWorld world;
    world.Add("b").Position.X = 2;
    (void)world.Add("a");
    world.Save();
    callbacks::StaticExecutor executor(distance::GetRegistry());
    WorldDataDeclaration declaration = MakeDistances(executor);
    WorldDataSession session;
    WorldDataError error;
    REQUIRE(session.Activate({&declaration, 1}, world, nullptr, error) == WorldDataStatus::Ready);
    REQUIRE(session.Present(1) == Progress::Ready);
    const WorldDataRecords first = session.GetRecords(0);
    REQUIRE(first.Members.GetSize() == 3);
    CHECK(first.Members[0].Key.View() == "a#00000000");
    CHECK(ReadDistance(first, "b#00000001") == 4);
    const uint64 source = first.Members[1].SourceId;
    CHECK(first.Members[2].SourceId == source);

    WorldChange change{ .Entity = "camera" };
    REQUIRE(session.Commit({&change, 1}) == Progress::Ready);
    REQUIRE(session.Present(2) == Progress::Ready);
    CHECK(session.GetCounters().RowVisits == 2);

    world.Get("light").Position.X = 1;
    change.Entity = "light";
    REQUIRE(session.Commit({&change, 1}) == Progress::Ready);
    REQUIRE(session.Present(3) == Progress::Ready);
    const WorldDataRecords moved = session.GetRecords(0);
    REQUIRE(moved.Members.GetSize() == 2);
    CHECK(moved.Members[1].SourceId == source);
    CHECK(ReadDistance(moved, "b#00000000") == 1);
    REQUIRE(moved.Removed.GetSize() == 1);
    CHECK(moved.Removed[0].View() == "b#00000001");
    CHECK(session.GetCounters().Selections == 1);

    for (const std::string_view key : {"c", "d", "e", "f", "g", "h", "i"})
    {
        world.Add(key).Position.X = 8;
    }
    world.Get("light").Position.X = -4;
    world.Save();
    REQUIRE(session.Invalidate() == Progress::Ready);
    REQUIRE(session.Present(4) == Progress::Blocked);
    CHECK(session.GetRecords(0).Version == moved.Version);
    CHECK(session.GetError(0).Message.View().empty() == false);
    world.Remove("light");
    world.Save();
    REQUIRE(session.Invalidate() == Progress::Ready);
    REQUIRE(session.Present(5) == Progress::Blocked);
    CHECK(session.GetError(0).Status == WorldDataStatus::Unresolved);
    CHECK(session.GetRecords(0).Version == moved.Version);
}

TEST_CASE("World Data producer faults, cancellation and edits retire only the matching run")
{
    KnifeWorld world;
    (void)world.Add("a");
    world.Save();
    DelayedExecutor worker;
    WorldDataDeclaration declaration = MakeDistances(worker);
    WorldDataSession session;
    WorldDataError error;
    REQUIRE(session.Activate({&declaration, 1}, world, nullptr, error) == WorldDataStatus::Ready);
    REQUIRE(session.Present(1) == Progress::Pending);
    const WorldChange change{ .Entity = "a" };
    world.Get("a").Position.X = 2;
    REQUIRE(session.Commit({&change, 1}) == Progress::Ready);
    REQUIRE(session.CompleteProducer(worker.Run, worker.Result, worker.Bytes) == Progress::Ready);
    CHECK(session.GetRecords(0).LastRevision == 1);
    CHECK(ReadDistance(session.GetRecords(0), "a#00000000") == 0);
    REQUIRE(session.Present(2) == Progress::Pending);
    const uint64 cancelled = worker.Run;
    REQUIRE(session.CancelProducer(0) == Progress::Ready);
    CHECK(session.CancelProducer(0) == Progress::Stale);
    CHECK(worker.Stopped == cancelled);
    REQUIRE(session.Present(3) == Progress::Pending);
    REQUIRE(session.CompleteProducer(cancelled, worker.Result, worker.Bytes) == Progress::Stale);
    const callbacks::Status fault = callbacks::Fail(callbacks::Outcome::Failed, "Restart the worker");
    REQUIRE(session.CompleteProducer(worker.Run, fault, {}) == Progress::Blocked);
    CHECK(session.GetError(0).Message.View() == "Restart the worker");
    REQUIRE(session.Retry(0) == Progress::Ready);
    REQUIRE(session.Present(4) == Progress::Pending);
    const uint64 replaced = worker.Run;
    callbacks::StaticExecutor replacement(distance::GetRegistry());
    declaration.ExecutorOrNull = &replacement;
    REQUIRE(session.Replace(0, declaration, error) == WorldDataStatus::Ready);
    CHECK(worker.Stopped == replaced);
    REQUIRE(session.CompleteProducer(replaced, worker.Result, worker.Bytes) == Progress::Stale);
    CHECK(session.GetRecords(0).Version == 1);
    REQUIRE(session.Present(5) == Progress::Ready);
    CHECK(ReadDistance(session.GetRecords(0), "a#00000001") == 4);

    declaration = MakeKnifeDeclaration();
    REQUIRE(session.Replace(0, declaration, error) == WorldDataStatus::Ready);
    REQUIRE(session.Present(6) == Progress::Ready);
    CHECK(session.GetRecords(0).Members[0].Key.View() == "a");
    CHECK(session.GetRecords(0).Removed.GetSize() == 2);
    world.Remove("a");
    world.Save();
    declaration = MakeDistances(worker);
    REQUIRE(session.Replace(0, declaration, error) == WorldDataStatus::Ready);
    REQUIRE(session.Present(7) == Progress::Pending);
    REQUIRE(session.CompleteProducer(worker.Run, worker.Result, worker.Bytes) == Progress::Ready);
    CHECK(session.GetRecords(0).Members.IsEmpty() == true);
    CHECK(session.GetRecords(0).Bytes.IsEmpty() == true);
    CHECK(session.GetRecords(0).Removed.GetSize() == 1);
}

TEST_CASE("World Data rejects malformed worker results before publication")
{
    KnifeWorld world;
    world.Add("a").Position.X = 2;
    world.Save();
    DelayedExecutor worker;
    WorldDataDeclaration declaration = MakeDistances(worker);
    WorldDataSession session;
    WorldDataError error;
    REQUIRE(session.Activate({&declaration, 1}, world, nullptr, error) == WorldDataStatus::Ready);
    REQUIRE(session.Present(1) == Progress::Pending);
    SECTION("truncated")
    {
        worker.Bytes.Clear();
    }
    SECTION("excess rows")
    {
        worker.Bytes[0] = KNIFE_CAPACITY + 1;
    }
    SECTION("unknown source")
    {
        worker.Bytes[sizeof(uint32)] = 1;
    }
    SECTION("duplicate identity")
    {
        worker.Bytes[2 * sizeof(uint32)] = 0;
    }
    SECTION("nonfinite")
    {
        constexpr usize VALUE = 3 * sizeof(uint32);
        worker.Bytes[VALUE + 2] = 0xC0;
        worker.Bytes[VALUE + 3] = 0x7F;
    }
    REQUIRE(session.CompleteProducer(worker.Run, worker.Result, worker.Bytes) == Progress::Blocked);
    CHECK(session.GetRecords(0).Version == 0);
    CHECK(session.GetError(0).Status == WorldDataStatus::InvalidValue);
}

TEST_CASE("World Data rejects competing producers and mismatched worker generations")
{
    KnifeWorld world;
    (void)world.Add("a");
    world.Save();
    callbacks::StaticExecutor executor(distance::GetRegistry());
    WorldDataDeclaration declaration = MakeDistances(executor);
    WorldDataSession session;
    WorldDataError error;
    const StaticArray<WorldDataDeclaration, 2> competing{{declaration, declaration}};
    CHECK(session.Activate(competing, world, nullptr, error) == WorldDataStatus::InvalidPlan);
    REQUIRE(session.Activate({&declaration, 1}, world, nullptr, error) == WorldDataStatus::Ready);
    REQUIRE(session.Present(1) == Progress::Ready);
    WorldDataDeclaration invalid = declaration;
    invalid.Columns = KNIFE_COLUMNS;
    CHECK(session.Replace(0, invalid, error) == WorldDataStatus::InvalidPlan);
    invalid = declaration;
    invalid.ExecutorOrNull = nullptr;
    CHECK(session.Replace(0, invalid, error) == WorldDataStatus::InvalidPlan);
    invalid = declaration;
    invalid.Layout.Capacity = 1;
    CHECK(session.Replace(0, invalid, error) == WorldDataStatus::InvalidPlan);

    WorldDataProducer edited = distance::PRODUCER;
    edited.Digest = "0000000000000000000000000000000000000000000000000000000000000000";
    invalid = declaration;
    invalid.ProducerOrNull = &edited;
    REQUIRE(session.Replace(0, invalid, error) == WorldDataStatus::Ready);
    edited = {};
    REQUIRE(session.Present(2) == Progress::Blocked);
    CHECK(session.GetRecords(0).Version == 1);
    CHECK(session.GetError(0).Message.View().empty() == false);
    REQUIRE(session.Replace(0, declaration, error) == WorldDataStatus::Ready);
    REQUIRE(session.Present(3) == Progress::Ready);
    CHECK(session.GetError(0).Status == WorldDataStatus::Ready);
}

TEST_CASE("World Data exchanges an element expansion and a collection producer, and rejects both at once")
{
    FenceFixture fixture;
    fixture.World.Add("a", 1).Position.X = 2;
    fixture.World.Add("light", 0).IsFence = false;
    fixture.Activate();
    const WorldDataRecords expanded = fixture.Present();
    REQUIRE(expanded.IsExpanded == true);
    REQUIRE(expanded.GetActiveCount() == 2);
    const uint64 expandedVersion = expanded.Version;

    callbacks::StaticExecutor executor(distance::GetRegistry());
    WorldDataDeclaration producer = MakeDistances(executor);
    producer.Query = fixture.Declaration.Query;
    WorldDataDeclaration both = producer;
    both.Elements = fixture.Declaration.Elements;
    WorldDataError error;
    CHECK(fixture.Session.Replace(0, both, error) == WorldDataStatus::InvalidPlan);
    CHECK(error.Message.View().empty() == false);

    // Rows of elements and rows of a producer never share an owner, so consumers must refresh in full.
    REQUIRE(fixture.Session.Replace(0, producer, error) == WorldDataStatus::Ready);
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
    const WorldDataRecords collected = fixture.Session.GetRecords(0);
    CHECK(collected.Version == expandedVersion + 1);
    CHECK(collected.IsExpanded == false);
    CHECK(collected.IsRemapped == true);
    CHECK(collected.Elements.IsEmpty() == true);
    REQUIRE(collected.Members.GetSize() == 2);
    CHECK(ReadDistance(collected, "a#00000001") == 4);

    // A move keeps the selection but replaces the producer's rows.
    fixture.World.Get("a").Position.X = 1;
    fixture.Commit({ .Entity = "a" });
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
    REQUIRE(fixture.Session.GetRecords(0).Members.GetSize() == 1);
    CHECK(ReadDistance(fixture.Session.GetRecords(0), "a#00000000") == 1);

    fixture.Replace();
    const WorldDataRecords restored = fixture.Present();
    CHECK(restored.IsExpanded == true);
    CHECK(restored.IsRemapped == true);
    CHECK(restored.GetActiveCount() == 2);
    REQUIRE(restored.Members.GetSize() == 1);
    CHECK(restored.Members[0].Key.View() == "a");
}
