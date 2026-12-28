#include "fence_world.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/runtime/render_callbacks/session.hpp>
#include <ludus/runtime/render_callbacks/value_codec.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::runtime::world_data;
using namespace ludus::runtime::world_data::tests;
namespace callbacks = ludus::runtime::render_callbacks;
using ludus::content::Digest;
using ludus::content::identity_records::WorldQueryCardinality;
using ludus::foundation::math::kHalfPi;
using ludus::foundation::math::NearlyEqual;

namespace
{
constexpr usize NORMAL_OFFSET = 16;
constexpr usize Y_LANE = sizeof(float32);
constexpr float64 TOLERANCE = 1e-6;
constexpr WorldElementPredicate RIGHT_SIDE{ .Field = "Edge.Side", .Value = 1 };

[[nodiscard]] bool IsNear(float32 actual, float64 expected)
{
    return NearlyEqual(static_cast<float64>(actual), expected, TOLERANCE, 0);
}

[[nodiscard]] WorldDataStatus TryActivate(FenceFixture& inoutFixture, const WorldElementPlan& plan)
{
    WorldDataDeclaration declaration = inoutFixture.Declaration;
    declaration.Elements = plan;
    const uint64 activation = inoutFixture.Session.GetRecords(0).Activation;
    WorldDataError error;
    const WorldDataStatus status = inoutFixture.Session.Activate({&declaration, 1}, inoutFixture.World, nullptr, error);
    if (status != WorldDataStatus::Ready)
    {
        REQUIRE(error.Message.Length != 0);
        REQUIRE(inoutFixture.Session.GetRecords(0).Activation == activation);
    }
    return status;
}

constexpr usize ROWS_PER_MATCH = 2;

/// A producer collection of two rows per entity: its X position and the opposite.
class PairExecutor final : public callbacks::Executor
{
public:
    bool Start(const callbacks::Request& request,
               BorrowedView<uint8> outOutputs,
               callbacks::Status& outStatus) noexcept override
    {
        callbacks::ValueReader reader({request.Inputs.GetDataOrNull() + callbacks::DIGEST_BYTES,
                                       request.Inputs.GetSize() - callbacks::DIGEST_BYTES});
        callbacks::ValueWriter writer(outOutputs);
        uint32 count = 0;
        bool isValid = reader.Transfer(count) == true && writer.Transfer(count * uint32{ROWS_PER_MATCH}) == true;
        for (uint32 match = 0; isValid == true && match < count; ++match)
        {
            StaticArray<float32, FLOAT3_LANES> positionWorld{};
            isValid = reader.Transfer(positionWorld) == true && writer.Transfer(match) == true &&
                      writer.Transfer(uint32{0}) == true && writer.Transfer(positionWorld[0]) == true &&
                      writer.Transfer(match) == true && writer.Transfer(uint32{1}) == true &&
                      writer.Transfer(-positionWorld[0]) == true;
        }
        outStatus = isValid == true ? callbacks::Succeed()
                                    : callbacks::Fail(callbacks::Outcome::Failed, "Repair the test producer");
        return true;
    }

    void Stop(uint64) noexcept override {}
};

constexpr WorldDataColumn PAIR_READ
{
    .Input = {"OriginWorld", HostType::Float32, FLOAT3_LANES, "m", "World"},
    .Kind = WorldDataColumnKind::PositionWorld,
};
constexpr ludus::runtime::render_script_staging::WorldRecordInput PAIR_OUTPUT{"Offset", HostType::Float32, 1, "m"};
constexpr WorldRecordField PAIR_FIELD{"Offset", ValueType::Float32, 1, 0};
constexpr WorldRecordMapping PAIR_MAPPING{ .Destination = "Offset", .Unit = "m" };
constexpr WorldRecordKey PAIR_KEY{ludus::content::render_graph_format::ShaderTarget::Metal, {{3}}};
constexpr WorldDataProducer PAIR_PRODUCER
{
    .Digest = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
    .Mode = ExtractionMode::Collection,
    .InputCapacity = KNIFE_CAPACITY,
    .OutputCapacity = EDGE_CAPACITY,
    .Columns = {&PAIR_READ, 1},
    .Outputs = {&PAIR_OUTPUT, 1},
};
} // namespace

TEST_CASE("A declaration accepts only element operations, domains and types that the provider supports")
{
    FenceFixture fixture;
    fixture.Activate();
    REQUIRE(fixture.Present().GetActiveCount() == 0);
    const WorldElementPlan valid = fixture.Declaration.Elements;

    WorldElementPlan plan = valid;
    plan.Operation = "corners";
    REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::Unsupported);
    plan = valid;
    plan.ProviderOrNull = nullptr;
    REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::Unsupported);
    plan = valid;
    plan.InputDomain = "plane";
    REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::InvalidPlan);
    plan = valid;
    plan.ElementType = "corner";
    REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::InvalidPlan);
    plan = valid;
    plan.MaxElements = 0;
    REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::InvalidPlan);
    plan.MaxElements = MAX_ELEMENT_STORAGE_BYTES;
    REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::InvalidPlan);
    // The columns declare World space.
    plan = valid;
    plan.Space = WorldElementSpace::Local;
    REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::InvalidPlan);
    // Only one operation can prove that nothing is missing.
    plan = valid;
    plan.Operation = "sketch";
    REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::Unsupported);
    plan.Coverage = WorldElementCoverage::Partial;
    REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::Ready);

    const StaticArray<WorldElementPredicate, 3> invalidPredicates{{
        { .Field = "Edge.Height" },
        { .Field = "Edge.Side", .Lane = 1 },
        { .Field = "Edge.Side", .Value = 1e308 * 10 },
    }};
    for (const WorldElementPredicate& predicate : invalidPredicates)
    {
        plan = valid;
        plan.Filter.Predicates = {&predicate, 1};
        REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::InvalidPlan);
    }
    const WorldElementId saved{ .Entity = "a", .Key = MakeEdgeKey(0, 0) };
    plan = valid;
    plan.Filter.Subset = {&saved, 1};
    REQUIRE(TryActivate(fixture, plan) == WorldDataStatus::InvalidPlan);
}

TEST_CASE("One source yields zero, two, four or six rows without a stale tail")
{
    FenceFixture fixture;
    fixture.World.Add("a", 0);
    fixture.Activate();
    WorldDataRecords records = fixture.Present();
    REQUIRE(records.Version == 1);
    REQUIRE(records.IsExpanded == true);
    REQUIRE(records.Members.GetSize() == 1);
    REQUIRE(records.Bytes.IsEmpty() == true);

    const uint64 selections = fixture.Session.GetCounters().Selections;
    const StaticArray<usize, 8> postCounts{{1, 2, 3, 0, 3, 1, 0, 2}};
    for (const usize postCount : postCounts)
    {
        const usize previous = records.GetActiveCount();
        const uint64 version = records.Version;
        fixture.World.Get("a").PostCount = postCount;
        fixture.CommitEdit("a");
        records = fixture.Present();
        const usize count = postCount * EDGES_PER_POST;
        REQUIRE(records.GetActiveCount() == count);
        REQUIRE(records.ExtractedCount == count);
        REQUIRE(records.IsRemapped == true);
        REQUIRE(records.Version == version + 1);
        REQUIRE(records.RemovedElements.GetSize() == (previous > count ? previous - count : 0));
        REQUIRE(records.Removed.IsEmpty() == true);
    }
    // An expansion edit never repeats the query.
    REQUIRE(fixture.Session.GetCounters().Selections == selections);

    usize row = 0;
    REQUIRE(records.FindElement({ .Entity = "a", .Key = MakeEdgeKey(1, 0) }, row) == true);
    REQUIRE(row == 2);
    REQUIRE(records.FindElement({ .Entity = "a", .Key = MakeEdgeKey(2, 0) }, row) == false);
    REQUIRE(records.FindElement({ .Entity = "b", .Key = MakeEdgeKey(1, 0) }, row) == false);
    REQUIRE(records.FindRow("a", row) == false);
    REQUIRE(row == 2);
}

TEST_CASE("Element keys follow a replacement of the same count and a new provider order")
{
    FenceFixture fixture;
    fixture.World.Add("a", 2);
    fixture.World.Add("b", 1);
    FenceEntity& fence = fixture.World.Get("a");
    fixture.Activate();
    REQUIRE(fixture.Present().GetActiveCount() == 6);

    // Post 1 becomes post 5. The count stays the same.
    fence.Posts[1] = 5;
    fixture.CommitEdit("a");
    WorldDataRecords records = fixture.Present();
    REQUIRE(records.GetActiveCount() == 6);
    REQUIRE(records.IsRemapped == true);
    REQUIRE(records.RemovedElements.GetSize() == 2);
    REQUIRE(records.RemovedElements[0].Entity.View() == "a");
    REQUIRE((records.RemovedElements[0].Key == MakeEdgeKey(1, 0)) == true);
    REQUIRE(records.ChangedRows.GetSize() == 1);
    REQUIRE(records.ChangedRows[0].First == 2);
    REQUIRE(records.ChangedRows[0].Count == 2);

    // The provider visits the posts the other way round. Nothing is removed, but each row has a new owner.
    fence.Posts[0] = 5;
    fence.Posts[1] = 0;
    fixture.CommitEdit("a");
    records = fixture.Present();
    REQUIRE(records.IsRemapped == true);
    REQUIRE(records.RemovedElements.IsEmpty() == true);
    REQUIRE((records.Elements[0].Key == MakeEdgeKey(5, 0)) == true);
    REQUIRE((records.Elements[2].Key == MakeEdgeKey(0, 0)) == true);

    // A new value keeps the owners.
    fence.Width = 1;
    fixture.CommitEdit("a");
    records = fixture.Present();
    REQUIRE(records.IsRemapped == false);
    REQUIRE(records.ChangedRows[0].Count == 4);
}

TEST_CASE("Sources join, leave and return with their own rows")
{
    FenceFixture fixture;
    fixture.World.Add("b", 1);
    fixture.World.Add("d", 2);
    fixture.Activate();
    (void)fixture.Present();
    const WorldDataCounters before = fixture.Session.GetCounters();

    fixture.World.Add("a", 1);
    fixture.World.Add("c", 0);
    fixture.Commit({ .Entity = "a", .Kind = WorldChangeKind::Structure });
    WorldDataRecords records = fixture.Present();
    REQUIRE(records.Members.GetSize() == 4);
    REQUIRE(records.GetActiveCount() == 8);
    WorldDataRange rows;
    REQUIRE(records.FindRows("c", rows) == true);
    REQUIRE(rows.Count == 0);
    REQUIRE(records.FindRows("d", rows) == true);
    REQUIRE(rows.First == 4);
    // The kept sources were inspected, but not extracted or read again.
    REQUIRE(fixture.Session.GetCounters().Expansions - before.Expansions == 2);
    REQUIRE(fixture.Session.GetCounters().RowVisits - before.RowVisits == 2);

    const FenceEntity removed = fixture.World.Get("b");
    fixture.World.Remove("b");
    fixture.Commit({ .Entity = "b", .Kind = WorldChangeKind::Structure });
    records = fixture.Present();
    REQUIRE(records.GetActiveCount() == 6);
    REQUIRE(records.Removed.GetSize() == 1);
    REQUIRE(records.RemovedElements.GetSize() == 2);
    REQUIRE(records.RemovedElements[0].Entity.View() == "b");

    // A selection finds an authored edit that the host did not name.
    fixture.World.Get("a").Tint = 7;
    fixture.Commit({ .Entity = "camera", .Kind = WorldChangeKind::Structure });
    REQUIRE(ReadFloat(fixture.Present(), 0, TINT_OFFSET) == 7.0F);

    // Removing a source without rows still changes the matched entities.
    const uint64 version = fixture.Session.GetRecords(0).Version;
    fixture.World.Remove("c");
    fixture.Commit({ .Entity = "c", .Kind = WorldChangeKind::Structure });
    records = fixture.Present();
    REQUIRE(records.Version == version + 1);
    REQUIRE(records.IsRemapped == false);
    REQUIRE(records.ChangedRows.IsEmpty() == true);
    REQUIRE(records.Members.GetSize() == 2);

    fixture.World.Add("b", 0) = removed;
    fixture.Commit({ .Entity = "b", .Kind = WorldChangeKind::Structure });
    REQUIRE(fixture.Present().GetActiveCount() == 8);
}

TEST_CASE("Points and directions follow the resolved pose once and rigid motion reuses the elements")
{
    FenceFixture fixture;
    fixture.World.Add("yard", 0).IsFence = false;
    fixture.World.Add("a", 1, "yard");
    fixture.World.Add("b", 1);
    fixture.World.Get("yard").Position = {10, 0, 0};
    fixture.World.Get("yard").Angle = static_cast<float32>(kHalfPi);
    fixture.World.Get("a").Position = {2, 0, 0};
    fixture.Activate();
    WorldDataRecords records = fixture.Present();
    // The left edge at x = -0.5 moves by 2, turns to +Y and moves by 10.
    REQUIRE(IsNear(ReadFloat(records, 0, 0), 10) == true);
    REQUIRE(IsNear(ReadFloat(records, 0, Y_LANE), 1.5) == true);
    REQUIRE(IsNear(ReadFloat(records, 0, NORMAL_OFFSET), 0) == true);
    REQUIRE(IsNear(ReadFloat(records, 0, NORMAL_OFFSET + Y_LANE), -1) == true);

    // Moving the parent names only the parent.
    const WorldDataCounters before = fixture.Session.GetCounters();
    fixture.World.Get("yard").Angle = 0;
    fixture.Commit({ .Entity = "yard" });
    records = fixture.Present();
    WorldDataCounters after = fixture.Session.GetCounters();
    REQUIRE(ReadFloat(records, 0, 0) == 11.5F);
    REQUIRE(ReadFloat(records, 0, NORMAL_OFFSET) == -1.0F);
    REQUIRE(after.Inspections == before.Inspections);
    REQUIRE(after.Expansions == before.Expansions);
    REQUIRE(after.Selections == before.Selections);
    REQUIRE(after.PlacedElements - before.PlacedElements == 2);
    REQUIRE(after.RowVisits - before.RowVisits == 2);
    REQUIRE(records.IsRemapped == false);

    // Uniform scale moves points, keeps directions unit length and leaves plain values alone.
    fixture.World.Get("a").Scale = {2, 2, 2};
    fixture.Commit({ .Entity = "a" });
    records = fixture.Present();
    REQUIRE(ReadFloat(records, 0, 0) == 11.0F);
    REQUIRE(ReadFloat(records, 0, 12) == 0.25F);
    REQUIRE(ReadFloat(records, 0, NORMAL_OFFSET) == -1.0F);

    const StaticArray<Vector3, 3> unsupported{{{1, 2, 1}, {-1, 1, 1}, {0, 0, 0}}};
    for (const Vector3 scale : unsupported)
    {
        fixture.World.Get("a").Scale = scale;
        fixture.Commit({ .Entity = "a" });
        const WorldDataError error = fixture.PresentFailure();
        REQUIRE(error.Status == WorldDataStatus::InvalidValue);
        REQUIRE(error.Entity.View() == "a");
    }
    fixture.World.Get("a").Scale = {1, 1, 1};
    fixture.Commit({ .Entity = "a" });
    REQUIRE(ReadFloat(fixture.Present(), 0, 0) == 11.5F);
}

TEST_CASE("Local elements ignore the pose of their source")
{
    FenceFixture fixture;
    fixture.World.Add("a", 1).Position = {4, 0, 0};
    StaticArray<WorldDataColumn, EDGE_FIELD_COUNT> columns{};
    StaticArray<WorldRecordMapping, 3> mappings{};
    for (usize i = 0; i < columns.GetSize(); ++i)
    {
        columns[i] = fixture.Declaration.Columns[i];
    }
    for (usize i = 0; i < mappings.GetSize(); ++i)
    {
        mappings[i] = fixture.Declaration.Mappings[i];
    }
    columns[0].Input.Space = "Local";
    columns[1].Input.Space = "Local";
    mappings[0].Space = "Local";
    mappings[1].Space = "Local";
    fixture.Declaration.Columns = columns;
    fixture.Declaration.Mappings = mappings;
    fixture.Declaration.Elements.Space = WorldElementSpace::Local;
    fixture.Activate();
    REQUIRE(ReadFloat(fixture.Present(), 0, 0) == -0.5F);
    const WorldDataCounters before = fixture.Session.GetCounters();
    fixture.World.Get("a").Position = {6, 0, 0};
    fixture.Commit({ .Entity = "a" });
    REQUIRE(ReadFloat(fixture.Present(), 0, 0) == -0.5F);
    REQUIRE(fixture.Session.GetCounters().RowVisits == before.RowVisits);
    REQUIRE(fixture.Session.GetCounters().PlacedElements == 0);
}

TEST_CASE("A filter compacts rows, keeps their owners and reuses extracted and placed elements")
{
    FenceFixture fixture;
    fixture.World.Add("a", 2);
    fixture.World.Add("b", 1).Position = {0, 3, 0};
    fixture.Activate();
    (void)fixture.Present();
    const WorldDataCounters before = fixture.Session.GetCounters();

    fixture.Declaration.Elements.Filter.Predicates = {&RIGHT_SIDE, 1};
    fixture.Replace();
    WorldDataRecords records = fixture.Present();
    REQUIRE(records.GetActiveCount() == 3);
    REQUIRE(records.ExtractedCount == 6);
    REQUIRE(records.RemovedElements.GetSize() == 3);
    REQUIRE((records.Elements[1].Key == MakeEdgeKey(1, 1)) == true);
    REQUIRE(records.Elements[2].Member == 1);
    REQUIRE(ReadWord(records, 1, SIDE_OFFSET) == 1);
    const WorldDataCounters after = fixture.Session.GetCounters();
    REQUIRE(after.Expansions == before.Expansions);
    REQUIRE(after.PlacedElements == before.PlacedElements);
    REQUIRE(after.FilteredElements - before.FilteredElements == 6);

    // Hiding the first post shifts the rows behind it.
    fixture.World.Get("a").Posts[0] = 1;
    fixture.World.Get("a").PostCount = 1;
    fixture.CommitEdit("a");
    records = fixture.Present();
    usize row = 0;
    REQUIRE(records.FindElement({ .Entity = "a", .Key = MakeEdgeKey(1, 1) }, row) == true);
    REQUIRE(row == 0);

    // A World-space predicate sees motion.
    const WorldElementPredicate above
    {
        .Field = "Edge.PointLocal",
        .Lane = 1,
        .Comparison = WorldElementComparison::Greater,
        .Value = 1,
    };
    fixture.Declaration.Elements.Filter.Predicates = {&above, 1};
    fixture.Replace();
    records = fixture.Present();
    REQUIRE(records.GetActiveCount() == 2);
    REQUIRE(records.Elements[0].Member == 1);
    fixture.World.Get("a").Position = {0, 2, 0};
    fixture.Commit({ .Entity = "a" });
    REQUIRE(fixture.Present().GetActiveCount() == 4);
}

TEST_CASE("Every comparison keeps the lanes that it names")
{
    FenceFixture fixture;
    fixture.World.Add("a", 3);
    fixture.Activate();
    (void)fixture.Present();
    struct Expectation final
    {
        WorldElementComparison Comparison{};
        usize Count = 0;
    };
    // The points are at -0.5, 0.5, 1.5, 2.5, 3.5 and 4.5.
    const StaticArray<Expectation, 6> expectations{{
        {WorldElementComparison::Equal, 1},
        {WorldElementComparison::NotEqual, 5},
        {WorldElementComparison::Less, 2},
        {WorldElementComparison::LessEqual, 3},
        {WorldElementComparison::Greater, 3},
        {WorldElementComparison::GreaterEqual, 4},
    }};
    for (const Expectation& expectation : expectations)
    {
        const WorldElementPredicate predicate
        {
            .Field = "Edge.PointLocal",
            .Comparison = expectation.Comparison,
            .Value = 1.5,
        };
        fixture.Declaration.Elements.Filter.Predicates = {&predicate, 1};
        fixture.Replace();
        REQUIRE(fixture.Present().GetActiveCount() == expectation.Count);
    }
}

TEST_CASE("A saved subset keeps its elements across reordering and asks for a rebind when one is lost")
{
    FenceFixture fixture;
    FenceEntity& fence = fixture.World.Add("a", 3);
    const StaticArray<WorldElementId, 3> saved{{
        { .Entity = "a", .Key = MakeEdgeKey(2, 1) },
        { .Entity = "a", .Key = MakeEdgeKey(0, 0) },
        { .Entity = "a", .Key = MakeEdgeKey(2, 1) },
    }};
    fixture.Declaration.Elements.Filter.HasSubset = true;
    fixture.Declaration.Elements.Filter.Subset = saved;
    fixture.Activate();
    REQUIRE(fixture.Present().GetActiveCount() == 2);

    fence.Posts[0] = 2;
    fence.Posts[2] = 0;
    fixture.CommitEdit("a");
    REQUIRE((fixture.Present().Elements[0].Key == MakeEdgeKey(2, 1)) == true);

    // The count stays three, but post 2 is gone.
    fence.Posts[0] = 4;
    fixture.CommitEdit("a");
    WorldDataError error = fixture.PresentFailure();
    REQUIRE(error.Status == WorldDataStatus::Unresolved);
    REQUIRE(error.Entity.View() == "a");
    REQUIRE(error.HasElement == true);
    REQUIRE((error.Element == MakeEdgeKey(2, 1)) == true);
    fence.Posts[0] = 2;
    fixture.CommitEdit("a");
    REQUIRE(fixture.Present().GetActiveCount() == 2);

    fence.IsFence = false;
    fixture.Commit({ .Entity = "a", .Kind = WorldChangeKind::Structure });
    error = fixture.PresentFailure();
    REQUIRE(error.Status == WorldDataStatus::Unresolved);

    // An empty subset is a choice of nothing, not a missing filter.
    fence.IsFence = true;
    fixture.Declaration.Elements.Filter.Subset = {};
    fixture.Replace();
    REQUIRE(fixture.Present().GetActiveCount() == 0);
    REQUIRE(fixture.Present().ExtractedCount == 6);
}

TEST_CASE("Exactly one applies to the filtered elements and not to the selected entities")
{
    FenceFixture fixture;
    fixture.World.Add("a", 1);
    fixture.World.Add("b", 0);
    fixture.Declaration.Elements.Cardinality = WorldQueryCardinality::ExactlyOne;
    fixture.Activate();
    WorldDataError error = fixture.PresentFailure();
    REQUIRE(error.Status == WorldDataStatus::Unresolved);
    REQUIRE(error.Message.View().find("2 filtered elements") != std::string_view::npos);

    fixture.Declaration.Elements.Filter.Predicates = {&RIGHT_SIDE, 1};
    fixture.Replace();
    REQUIRE(fixture.Present().GetActiveCount() == 1);

    fixture.World.Get("a").PostCount = 0;
    fixture.CommitEdit("a");
    REQUIRE(fixture.PresentFailure().Status == WorldDataStatus::Unresolved);
    fixture.World.Get("b").PostCount = 1;
    fixture.CommitEdit("b");
    REQUIRE(fixture.Present().Elements[0].Member == 1);
}

TEST_CASE("Expansion bounds hold before a filter and before any source is expanded")
{
    FenceFixture fixture;
    fixture.World.Add("a", 1);
    fixture.World.Add("b", 1);
    fixture.Declaration.Elements.MaxElements = 6;
    fixture.Declaration.Elements.Filter.Predicates = {&RIGHT_SIDE, 1};
    fixture.Activate();
    REQUIRE(fixture.Present().GetActiveCount() == 2);

    // Four rows would remain and fit the layout, but eight elements exceed the bound.
    fixture.World.Get("a").PostCount = 3;
    fixture.CommitEdit("a");
    const uint64 expansions = fixture.Session.GetCounters().Expansions;
    WorldDataError error = fixture.PresentFailure();
    REQUIRE(error.Status == WorldDataStatus::Limit);
    REQUIRE(error.Message.View().find("8 possible elements") != std::string_view::npos);
    REQUIRE(error.Message.View().find("bound of 6") != std::string_view::npos);
    REQUIRE(fixture.Session.GetCounters().Expansions == expansions);

    // Retry repeats the failed work after the host raised the bound.
    fixture.Declaration.Elements.MaxElements = 8;
    fixture.Replace();
    REQUIRE(fixture.Present().GetActiveCount() == 4);

    // The provider bounds one source.
    fixture.Declaration.Elements.MaxElements = EDGE_BOUND;
    fixture.World.Get("a").PostCount = MAX_FENCE_EDGES / EDGES_PER_POST + 1;
    fixture.Replace();
    error = fixture.PresentFailure();
    REQUIRE(error.Status == WorldDataStatus::Limit);
    REQUIRE(error.Entity.View() == "a");
}

TEST_CASE("A filtered result beyond the record capacity publishes nothing and recovers")
{
    FenceFixture fixture;
    fixture.World.Add("a", 3);
    fixture.World.Add("b", 1);
    fixture.Activate();
    REQUIRE(fixture.Present().GetActiveCount() == EDGE_CAPACITY);

    fixture.World.Get("b").PostCount = 2;
    fixture.CommitEdit("b");
    const WorldDataError error = fixture.PresentFailure();
    REQUIRE(error.Status == WorldDataStatus::Limit);
    REQUIRE(error.Message.View().find("10 filtered elements exceed the bound of 8") != std::string_view::npos);
    // A retry without a repair fails the same way.
    REQUIRE(fixture.Session.Retry(0) == Progress::Ready);
    REQUIRE(fixture.PresentFailure().Status == WorldDataStatus::Limit);

    // Moving the other fence meanwhile must not hide the pending edit.
    fixture.World.Get("a").PostCount = 1;
    fixture.World.Get("a").Position = {0, 1, 0};
    fixture.Commit({ .Entity = "a" });
    fixture.CommitEdit("a");
    REQUIRE(fixture.Present().GetActiveCount() == 6);
}

TEST_CASE("Empty, unsupported, lost and incomplete sources are different outcomes")
{
    FenceFixture fixture;
    fixture.World.Add("a", 0);
    fixture.World.Add("b", 1);
    fixture.Activate();
    REQUIRE(fixture.Present().GetActiveCount() == 2);

    fixture.World.Get("a").IsMesh = true;
    fixture.CommitEdit("a");
    WorldDataError error = fixture.PresentFailure();
    REQUIRE(error.Status == WorldDataStatus::Unsupported);
    REQUIRE(error.Entity.View() == "a");
    fixture.World.Get("a").IsMesh = false;

    REQUIRE(fixture.World.Get("a").Gate.Set("gate") == true);
    fixture.CommitEdit("a");
    error = fixture.PresentFailure();
    REQUIRE(error.Status == WorldDataStatus::Unresolved);
    REQUIRE(error.Entity.View() == "a");
    fixture.World.Get("a").Gate = {};

    fixture.World.Get("a").CurveCount = 2;
    fixture.CommitEdit("a");
    error = fixture.PresentFailure();
    REQUIRE(error.Status == WorldDataStatus::Incomplete);
    REQUIRE(error.Entity.View() == "a");

    fixture.Declaration.Elements.Coverage = WorldElementCoverage::Partial;
    fixture.Replace();
    WorldDataRecords records = fixture.Present();
    REQUIRE(records.OmittedCount == 2);
    REQUIRE(records.GetActiveCount() == 2);
    // The reported coverage is part of the version.
    const uint64 version = records.Version;
    fixture.World.Get("a").CurveCount = 1;
    fixture.CommitEdit("a");
    records = fixture.Present();
    REQUIRE(records.OmittedCount == 1);
    REQUIRE(records.Version == version + 1);
    REQUIRE(records.ChangedRows.IsEmpty() == true);
}

TEST_CASE("A change of an entity that elements derive from inspects only the sources that name it")
{
    FenceFixture fixture;
    fixture.World.Add("gate", 0, "a").IsFence = false;
    fixture.World.Add("a", 1);
    fixture.World.Add("b", 1);
    REQUIRE(fixture.World.Get("a").Gate.Set("gate") == true);
    fixture.Activate();
    (void)fixture.Present();

    WorldDataCounters before = fixture.Session.GetCounters();
    fixture.World.Get("gate").Position = {1, 0, 0};
    fixture.Commit({ .Entity = "gate" });
    REQUIRE(ReadFloat(fixture.Present(), 0, 0) == 0.5F);
    WorldDataCounters after = fixture.Session.GetCounters();
    REQUIRE(after.Inspections - before.Inspections == 1);
    REQUIRE(after.Expansions - before.Expansions == 1);
    REQUIRE(after.Selections == before.Selections);

    // Moving the fence carries its gate along.
    before = after;
    fixture.World.Get("a").Position = {1, 0, 0};
    fixture.Commit({ .Entity = "a" });
    REQUIRE(ReadFloat(fixture.Present(), 0, 0) == 1.5F);
    REQUIRE(fixture.Session.GetCounters().Inspections == before.Inspections);

    // Unrelated edits reach nothing.
    fixture.Commit({ .Entity = "a", .Kind = WorldChangeKind::Component, .Component = "sound" });
    fixture.Commit({ .Entity = "camera" });
    (void)fixture.Present();
    REQUIRE(fixture.Session.GetCounters().Inspections == before.Inspections);

    // A failed extraction leaves its dependencies unknown, and the repair still reaches it.
    REQUIRE(fixture.World.Get("b").Gate.Set("gate") == true);
    REQUIRE(fixture.World.Get("a").Gate.Set("") == true);
    fixture.World.Get("gate").Width = ludus::foundation::math::kPi * 1e308 * 10;
    fixture.CommitEdit("a");
    fixture.CommitEdit("b");
    REQUIRE(fixture.PresentFailure().Entity.View() == "b");
    fixture.World.Get("gate").Width = 0.25;
    fixture.Commit({ .Entity = "gate", .Kind = WorldChangeKind::Component, .Component = "gate" });
    (void)fixture.Present();
    REQUIRE(fixture.World.Get("a").Gate.Set("gate") == true);
    fixture.CommitEdit("a");
    (void)fixture.Present();

    // Lose the gate, repair it, then edit it again.
    const FenceEntity gate = fixture.World.Get("gate");
    fixture.World.Remove("gate");
    fixture.Commit({ .Entity = "gate", .Kind = WorldChangeKind::Structure });
    REQUIRE(fixture.PresentFailure().Status == WorldDataStatus::Unresolved);
    fixture.World.Add("gate", 0) = gate;
    fixture.Commit({ .Entity = "gate", .Kind = WorldChangeKind::Structure });
    (void)fixture.Present();
    fixture.World.Get("gate").Width = 1;
    fixture.Commit({ .Entity = "gate", .Kind = WorldChangeKind::Component, .Component = "gate" });
    REQUIRE(ReadFloat(fixture.Present(), 0, 12) == 1.25F);
}

TEST_CASE("One source and several sources give the same records with different owners")
{
    FenceFixture single;
    single.World.Add("wall", 2);
    single.Activate();
    const WorldDataRecords one = single.Present();

    FenceFixture several;
    several.World.Add("left", 1);
    several.World.Add("right", 1).Position = {2, 0, 0};
    several.Activate();
    const WorldDataRecords two = several.Present();

    REQUIRE(one.GetActiveCount() == 4);
    REQUIRE(two.GetActiveCount() == 4);
    REQUIRE(one.Bytes.GetSize() == two.Bytes.GetSize());
    bool isEqual = true;
    for (usize i = 0; i < one.Bytes.GetSize(); ++i)
    {
        isEqual = isEqual == true && one.Bytes[i] == two.Bytes[i];
    }
    REQUIRE(isEqual == true);
    REQUIRE(one.Members.GetSize() == 1);
    REQUIRE(two.Members.GetSize() == 2);
    // Both fences number their own posts from zero, so the entity tells the elements apart.
    REQUIRE((two.Elements[0].Key == two.Elements[2].Key) == true);
    REQUIRE(two.Elements[0].Member != two.Elements[2].Member);
    usize row = 0;
    REQUIRE(two.FindElement({ .Entity = "right", .Key = MakeEdgeKey(0, 0) }, row) == true);
    REQUIRE(row == 2);
}

TEST_CASE("A provider that breaks its contract cannot publish")
{
    struct Expectation final
    {
        ProviderFault Fault{};
        WorldDataStatus Status{};
        bool HasElement = false;
    };
    const StaticArray<Expectation, 4> expectations{{
        {ProviderFault::RepeatedKey, WorldDataStatus::InvalidValue, true},
        {ProviderFault::ExceededBound, WorldDataStatus::Limit, false},
        {ProviderFault::LongNormal, WorldDataStatus::InvalidValue, true},
        {ProviderFault::MissingLane, WorldDataStatus::InvalidValue, true},
    }};
    FenceFixture fixture;
    fixture.World.Add("a", 1);
    fixture.Activate();
    (void)fixture.Present();
    for (const Expectation& expectation : expectations)
    {
        fixture.World.Fault = expectation.Fault;
        fixture.World.Get("a").Width += 1;
        fixture.CommitEdit("a");
        const WorldDataError error = fixture.PresentFailure();
        REQUIRE(error.Status == expectation.Status);
        REQUIRE(error.HasElement == expectation.HasElement);
        REQUIRE(error.Entity.View() == "a");
        // The elements that were extracted before the edit must not stand in for the failed ones.
        REQUIRE(fixture.Session.Retry(0) == Progress::Ready);
        REQUIRE(fixture.PresentFailure().Status == expectation.Status);
    }
    // A refusal counts even when the provider hides it.
    fixture.World.Fault = ProviderFault::InvisibleRefusal;
    fixture.World.Get("a").Width = ludus::foundation::math::kPi * 1e308 * 10;
    fixture.CommitEdit("a");
    REQUIRE(fixture.PresentFailure().Status == WorldDataStatus::InvalidValue);
    fixture.World.Fault = ProviderFault::None;
    fixture.World.Get("a").Width = 1;
    fixture.CommitEdit("a");
    REQUIRE(fixture.Present().GetActiveCount() == 2);
}

TEST_CASE("A packing failure names the element that needs the repair")
{
    FenceFixture fixture;
    fixture.World.Add("a", 1);
    fixture.World.Add("b", 2);
    fixture.Activate();
    (void)fixture.Present();
    // Beyond binary32, so only the record conversion rejects it.
    fixture.World.Get("b").Width = 1e300;
    fixture.CommitEdit("b");
    const WorldDataError error = fixture.PresentFailure();
    REQUIRE(error.Status == WorldDataStatus::InvalidValue);
    REQUIRE(error.Entity.View() == "b");
    REQUIRE(error.HasElement == true);
    REQUIRE((error.Element == MakeEdgeKey(0, 0)) == true);
}

TEST_CASE("A declaration can switch between one row per entity and expanded elements")
{
    FenceFixture fixture;
    fixture.World.Add("a", 0);
    fixture.World.Add("b", 2);
    fixture.Activate();
    REQUIRE(fixture.Present().GetActiveCount() == 4);

    const WorldDataDeclaration expanded = fixture.Declaration;
    const WorldRecordField tint{"Tint", ValueType::Float32, 1, TINT_OFFSET};
    fixture.Declaration.Elements = {};
    fixture.Declaration.Query.Capacity = EDGE_CAPACITY;
    fixture.Declaration.Mappings = {};
    fixture.Declaration.Columns = {&expanded.Columns[EDGE_FIELD_COUNT - 1], 1};
    fixture.Declaration.Layout.Fields = {&tint, 1};
    fixture.Replace();
    WorldDataRecords records = fixture.Present();
    REQUIRE(records.IsExpanded == false);
    REQUIRE(records.IsRemapped == true);
    REQUIRE(records.GetActiveCount() == 2);
    REQUIRE(records.Elements.IsEmpty() == true);
    REQUIRE(records.ExtractedCount == 0);
    usize row = 0;
    REQUIRE(records.FindRow("b", row) == true);
    REQUIRE(row == 1);

    fixture.Declaration = expanded;
    fixture.World.Get("b").PostCount = 0;
    fixture.Replace();
    records = fixture.Present();
    REQUIRE(records.IsExpanded == true);
    REQUIRE(records.IsRemapped == true);
    REQUIRE(records.GetActiveCount() == 0);
}

TEST_CASE("A declaration can switch between expanded elements and a producer collection but not combine them")
{
    FenceFixture fixture;
    fixture.World.Add("a", 1).Position.X = 1;
    fixture.World.Add("b", 2).Position.X = 2;
    fixture.Activate();
    REQUIRE(fixture.Present().GetActiveCount() == 6);
    const WorldDataDeclaration expanded = fixture.Declaration;

    PairExecutor executor;
    WorldDataDeclaration combined = expanded;
    combined.Columns = {};
    combined.ProducerOrNull = &PAIR_PRODUCER;
    combined.ExecutorOrNull = &executor;
    WorldDataError error;
    REQUIRE(fixture.Session.Replace(0, combined, error) == WorldDataStatus::InvalidPlan);
    REQUIRE(error.Message.View().find("element operation") != std::string_view::npos);

    fixture.Declaration = combined;
    fixture.Declaration.Elements = {};
    fixture.Declaration.Layout = {"Main/pairs", PAIR_KEY, sizeof(float32), EDGE_CAPACITY, {&PAIR_FIELD, 1}};
    fixture.Declaration.Mappings = {&PAIR_MAPPING, 1};
    fixture.Replace();
    WorldDataRecords records = fixture.Present();
    REQUIRE(records.IsExpanded == false);
    REQUIRE(records.IsRemapped == true);
    REQUIRE(records.Elements.IsEmpty() == true);
    REQUIRE(records.ExtractedCount == 0);
    REQUIRE(records.GetActiveCount() == 2 * ROWS_PER_MATCH);
    REQUIRE(records.Members[1].Key.View() == "a#00000001");
    REQUIRE(ReadFloat(records, 1, 0) == -1);
    REQUIRE(records.Removed.GetSize() == 2);
    REQUIRE(records.Removed[0].View() == "a");

    // The next version has entity keys again, so every collection key is gone.
    fixture.World.Remove("b");
    fixture.Declaration = expanded;
    fixture.Replace();
    records = fixture.Present();
    REQUIRE(records.IsExpanded == true);
    REQUIRE(records.IsRemapped == true);
    REQUIRE(records.Members.GetSize() == 1);
    REQUIRE(records.Members[0].Key.View() == "a");
    REQUIRE(records.GetActiveCount() == EDGES_PER_POST);
    REQUIRE(records.RemovedElements.IsEmpty() == true);
    REQUIRE(records.Removed.GetSize() == 2 * ROWS_PER_MATCH);
    REQUIRE(records.Removed[3].View() == "b#00000001");

    // Later versions compare entities with entities.
    fixture.World.Remove("a");
    fixture.Commit({ .Entity = "a", .Kind = WorldChangeKind::Structure });
    records = fixture.Present();
    REQUIRE(records.Removed.GetSize() == 1);
    REQUIRE(records.Removed[0].View() == "a");
}
