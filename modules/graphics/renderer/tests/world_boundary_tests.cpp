#include "slit_world.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <bit>

namespace
{
using namespace ludus::testing::screens;
using ludus::content::Digest;
using ludus::runtime::variables::Progress;
using renderer::WorldBoundaryLookup;
using renderer::WorldBoundaryOwner;
using renderer::WorldScreenKind;
using staging::ValueType;
using staging::WorldRecordField;
using staging::WorldRecordLayout;

constexpr usize EDGE_STRIDE = 48;
constexpr usize DIRECTION_OFFSET = 16;
constexpr usize COVERED_OFFSET = 32;
constexpr usize EDGE_CAPACITY = 8;
constexpr float64 TOLERANCE = 1e-6;
constexpr StaticArray<WorldRecordField, BOUNDARY_COLUMN_COUNT> EDGE_FIELDS{{
    {"OriginWorld", ValueType::Float32, VECTOR_WIDTH, 0},
    {"DirectionWorld", ValueType::Float32, VECTOR_WIDTH, DIRECTION_OFFSET},
    {"CoveredDirectionWorld", ValueType::Float32, VECTOR_WIDTH, COVERED_OFFSET},
}};
constexpr WorldRecordLayout EDGE_LAYOUT{
    "Main/edges",
    {ludus::content::render_graph_format::ShaderTarget::Metal, {{1}}},
    EDGE_STRIDE,
    EDGE_CAPACITY,
    EDGE_FIELDS,
};

template <typename ItemType>
void SwapValues(ItemType& inoutFirst, ItemType& inoutSecond) noexcept
{
    ItemType first = Move(inoutFirst);
    inoutFirst = Move(inoutSecond);
    inoutSecond = Move(first);
}

struct Edge final
{
    math::Vector3 OriginWorld;
    math::Vector3 DirectionWorld;
    math::Vector3 CoveredDirectionWorld;
};

[[nodiscard]] math::Vector3 ReadVector(const data::WorldDataRecords& records, usize offset)
{
    StaticArray<uint8, VECTOR_WIDTH * sizeof(float32)> bytes{};
    REQUIRE(offset + bytes.GetSize() <= records.Bytes.GetSize());
    for (usize i = 0; i < bytes.GetSize(); ++i)
    {
        bytes[i] = records.Bytes[offset + i];
    }
    return std::bit_cast<math::Vector3>(bytes);
}

[[nodiscard]] Edge ReadEdge(const data::WorldDataRecords& records, usize row)
{
    const usize first = row * records.Stride;
    return {ReadVector(records, first),
            ReadVector(records, first + DIRECTION_OFFSET),
            ReadVector(records, first + COVERED_OFFSET)};
}

void RequireNear(math::Vector3 actual, math::Vector3d expected)
{
    CHECK(static_cast<float64>(actual.X) == Catch::Approx(expected.X).margin(TOLERANCE));
    CHECK(static_cast<float64>(actual.Y) == Catch::Approx(expected.Y).margin(TOLERANCE));
    CHECK(static_cast<float64>(actual.Z) == Catch::Approx(expected.Z).margin(TOLERANCE));
}

/// One World, one session and one declaration that a test edits.
struct Fixture final
{
    SlitWorld World;
    data::WorldDataDeclaration Declaration = MakeBoundaryDeclaration(World, EDGE_LAYOUT);
    data::WorldDataSession Session;
    uint64 Frame = 0;

    void Activate()
    {
        data::WorldDataError error;
        REQUIRE(Session.Activate({&Declaration, 1}, World, nullptr, error) == data::WorldDataStatus::Ready);
    }

    void Commit(std::string_view entity, data::WorldChangeKind kind)
    {
        data::WorldChange change{ .Entity = entity, .Kind = kind };
        if (kind == data::WorldChangeKind::Component)
        {
            change.Component = SCREEN_COMPONENT;
        }
        REQUIRE(Session.Commit({&change, 1}) == Progress::Ready);
    }

    /// Present, then require the version to equal a full extraction by a new session and provider.
    data::WorldDataRecords Present()
    {
        REQUIRE(Session.Present(++Frame) == Progress::Ready);
        const data::WorldDataRecords records = Session.GetRecords(0);
        renderer::WorldBoundaryProvider provider(World, SCREEN_COMPONENTS);
        data::WorldDataDeclaration declaration = Declaration;
        declaration.Elements.ProviderOrNull = &provider;
        data::WorldDataSession session;
        data::WorldDataError error;
        REQUIRE(session.Activate({&declaration, 1}, World, nullptr, error) == data::WorldDataStatus::Ready);
        REQUIRE(session.Present(1) == Progress::Ready);
        const data::WorldDataRecords full = session.GetRecords(0);
        REQUIRE(full.ExtractedCount == records.ExtractedCount);
        REQUIRE(full.Elements.GetSize() == records.Elements.GetSize());
        REQUIRE(full.Bytes.GetSize() == records.Bytes.GetSize());
        bool isEqual = true;
        for (usize i = 0; i < full.Bytes.GetSize(); ++i)
        {
            isEqual = isEqual == true && full.Bytes[i] == records.Bytes[i];
        }
        for (usize row = 0; row < full.Elements.GetSize(); ++row)
        {
            isEqual = isEqual == true && full.Elements[row].Member == records.Elements[row].Member &&
                      full.Elements[row].Key == records.Elements[row].Key;
        }
        REQUIRE(isEqual == true);
        return records;
    }

    /// Present a failure that keeps the last version.
    data::WorldDataError PresentFailure()
    {
        const uint64 version = Session.GetRecords(0).Version;
        REQUIRE(Session.Present(++Frame) == Progress::Blocked);
        REQUIRE(Session.GetRecords(0).Version == version);
        const data::WorldDataError error = Session.GetError(0);
        REQUIRE(error.Message.Length != 0);
        return error;
    }

    [[nodiscard]] Array<renderer::AnalyticSurface> MakeSurfaces() const
    {
        Array<renderer::AnalyticSurface> surfaces;
        REQUIRE(World.TryMakeSurfaces(surfaces) == true);
        return surfaces;
    }
};

[[nodiscard]] bool IsBlocked(const Array<renderer::AnalyticSurface>& surfaces, float64 x)
{
    renderer::AnalyticSurfaceHit hit;
    return renderer::TryTraceAnalyticSurfaces({surfaces.GetData(), surfaces.GetSize()},
                                              {x, 0, -1},
                                              {0, 0, 1},
                                              0,
                                              2,
                                              hit);
}

/// Every row must describe the edge that visibility names with the row's owner.
void RequireVisibilityEdges(const Fixture& fixture, const data::WorldDataRecords& records)
{
    const Array<renderer::AnalyticSurface> surfaces = fixture.MakeSurfaces();
    Array<WorldBoundaryOwner> owners;
    REQUIRE(fixture.World.Boundaries.ResolveRows(records, owners) == data::WorldDataStatus::Ready);
    REQUIRE(owners.GetSize() == records.GetActiveCount());
    for (usize row = 0; row < owners.GetSize(); ++row)
    {
        CHECK(fixture.World.Boundaries.CheckOwner(owners[row]) == WorldBoundaryLookup::Found);
        const renderer::EvaluatedWorldScreen* evaluationOrNull =
            fixture.World.Boundaries.GetEvaluationOrNull(owners[row].Entity.View());
        REQUIRE(evaluationOrNull != nullptr);
        CHECK(evaluationOrNull->Boundaries[owners[row].Boundary].Key == owners[row].Key);
        bool isFound = false;
        for (uint32 surface = 0; surface < surfaces.GetSize(); ++surface)
        {
            renderer::AnalyticEdge edge;
            const uint32 count = renderer::GetAnalyticEdgeCount(surfaces[surface]);
            for (uint32 i = 0; surfaces[surface].SourceId == owners[row].SourceId && i < count; ++i)
            {
                REQUIRE(renderer::TryGetAnalyticEdge({surfaces.GetData(), surfaces.GetSize()}, surface, i, edge) ==
                        true);
                if (edge.BoundaryId == owners[row].BoundaryId)
                {
                    const Edge packed = ReadEdge(records, row);
                    RequireNear(packed.OriginWorld, edge.PointWorld);
                    RequireNear(packed.DirectionWorld, edge.TangentWorld);
                    RequireNear(packed.CoveredDirectionWorld, edge.OpaqueSideWorld);
                    isFound = true;
                }
            }
        }
        CHECK(isFound == true);
    }
}

[[nodiscard]] data::WorldElementId GetRowId(const data::WorldDataRecords& records, usize row)
{
    const data::WorldElementRow& element = records.Elements[row];
    return { .Entity = records.Members[element.Member].Key.View(), .Key = element.Key };
}
} // namespace

TEST_CASE("One slit screen and three separate screens list the same four lines", "[renderer][world-boundaries]")
{
    struct Line final
    {
        float64 X;
        float64 Covered;
    };
    constexpr StaticArray<Line, 4> LINES{{{-0.12, -1}, {-0.08, 1}, {0.08, -1}, {0.12, 1}}};
    Fixture cut;
    SetDoubleSlit(cut.World.Add("screen"));
    cut.Activate();
    Fixture separate;
    AddSeparateScreens(separate.World);
    separate.Activate();

    const data::WorldDataRecords one = cut.Present();
    const data::WorldDataRecords three = separate.Present();
    CHECK(one.Members.GetSize() == 1);
    CHECK(three.Members.GetSize() == VECTOR_WIDTH);
    for (const data::WorldDataRecords* records : {&one, &three})
    {
        CHECK(records->ExtractedCount == LINES.GetSize());
        CHECK(records->OmittedCount == 0);
        REQUIRE(records->GetActiveCount() == LINES.GetSize());
        for (usize row = 0; row < LINES.GetSize(); ++row)
        {
            const Edge edge = ReadEdge(*records, row);
            RequireNear(edge.OriginWorld, {LINES[row].X, 0, 0});
            RequireNear(edge.DirectionWorld, {0, 1, 0});
            RequireNear(edge.CoveredDirectionWorld, {LINES[row].Covered, 0, 0});
        }
    }
    data::WorldDataRange rows;
    REQUIRE(three.FindRows("left", rows) == true);
    CHECK(rows.Count == 1);
    REQUIRE(three.FindRows("middle", rows) == true);
    CHECK(rows.Count == 2);
    REQUIRE(three.FindRows("right", rows) == true);
    CHECK(rows.Count == 1);
    RequireVisibilityEdges(cut, one);
    RequireVisibilityEdges(separate, three);
    // The constructions share physics, not provenance.
    CHECK((one.Elements[0].Key == three.Elements[0].Key) == false);

    // Visibility blocks once per screen region, whichever construction supplies it.
    const Array<renderer::AnalyticSurface> cutSurfaces = cut.MakeSurfaces();
    const Array<renderer::AnalyticSurface> separateSurfaces = separate.MakeSurfaces();
    CHECK(cutSurfaces.GetSize() == 1);
    for (const float64 x : {-1.0, -0.121, -0.119, -0.1, -0.081, -0.079, 0.0, 0.079, 0.081, 0.1, 0.119, 0.121, 1.0})
    {
        const bool isOpen = math::Abs(x) > 0.08 && math::Abs(x) < 0.12;
        CHECK(IsBlocked(cutSurfaces, x) != isOpen);
        CHECK(IsBlocked(separateSurfaces, x) != isOpen);
    }
}

TEST_CASE("Boundary provenance names the operand, its side and its copy", "[renderer][world-boundaries]")
{
    constexpr uint64 STRIP = 12;
    constexpr uint64 ARRAY = 13;
    SlitWorld world;
    SetDoubleSlit(world.Add("screen"));
    renderer::EvaluatedWorldScreen evaluation;
    REQUIRE(renderer::TryEvaluateWorldScreen(world.Entities[0].Screen, evaluation) ==
            geometry::GeometryStatus::Success);
    REQUIRE(evaluation.Boundaries.GetSize() == renderer::MAX_ANALYTIC_EDGES);
    for (usize i = 0; i < evaluation.Boundaries.GetSize(); ++i)
    {
        const renderer::WorldBoundary& boundary = evaluation.Boundaries[i];
        CHECK(boundary.BoundaryId == i);
        CHECK(boundary.IsOpaqueAbove == (i % 2 != 0));
        REQUIRE(boundary.SourceCount == 1);
        const renderer::WorldBoundarySource& source = evaluation.Sources[boundary.FirstSource];
        CHECK(source.Key == boundary.Key);
        CHECK(source.OperandId == STRIP);
        CHECK(source.Side == (i % 2 == 0 ? geometry::PlanarSide::Positive : geometry::PlanarSide::Negative));
        REQUIRE(source.CopyCount == 1);
        CHECK(evaluation.Copies[source.FirstCopy].ArrayId == ARRAY);
        CHECK(evaluation.Copies[source.FirstCopy].Copy == i / 2);
        for (usize other = 0; other < i; ++other)
        {
            CHECK((evaluation.Boundaries[other].Key == boundary.Key) == false);
        }
    }
}

TEST_CASE("Boundary keys survive motion, another root and a reordered node table", "[renderer][world-boundaries]")
{
    Fixture fixture;
    SetDoubleSlit(fixture.World.Add("screen"));
    fixture.Activate();
    data::WorldDataCapture before;
    REQUIRE(before.TryCopy(fixture.Present()) == true);
    const data::WorldDataRecords first = before.GetRecords();
    const auto requireSameKeys = [&first](const data::WorldDataRecords& records) {
        REQUIRE(records.Elements.GetSize() == first.Elements.GetSize());
        for (usize row = 0; row < first.Elements.GetSize(); ++row)
        {
            CHECK(records.Elements[row].Key == first.Elements[row].Key);
        }
        CHECK(records.IsRemapped == false);
    };
    ScreenEntity& entity = fixture.World.Entities[0];
    renderer::WorldBoundaryProvider& provider = fixture.World.Boundaries;

    // Motion places the same local lines again without evaluating the construction.
    const uint64 evaluations = provider.GetEvaluationCount();
    const uint64 expansions = fixture.Session.GetCounters().Expansions;
    entity.Position = {3, -2, 5};
    entity.Angle = 0.5F;
    entity.Scale = 2;
    fixture.Commit("screen", data::WorldChangeKind::Placement);
    const data::WorldDataRecords moved = fixture.Present();
    requireSameKeys(moved);
    RequireVisibilityEdges(fixture, moved);
    CHECK(provider.GetEvaluationCount() == evaluations);
    CHECK(fixture.Session.GetCounters().Expansions == expansions);

    // Another root adds a strip that lies inside the opaque part, so its own seams stay hidden.
    constexpr uint64 ADDED = 30;
    Array<Node> nodes = entity.Screen.Nodes;
    nodes.Add({ .Id = ADDED, .Operation = Operation::Strip, .Width = 0.02 });
    nodes.Add({ .Id = ADDED + 1, .Operation = Operation::Union, .First = CUT_NODES - 1, .Second = CUT_NODES });
    SetConstruction(entity, {nodes.GetData(), nodes.GetSize()}, CUT_NODES + 1, false);
    fixture.Commit("screen", data::WorldChangeKind::Component);
    requireSameKeys(fixture.Present());
    CHECK(provider.GetEvaluationCount() == evaluations + 1);

    // Swap two unrelated rows of the table.
    SwapValues(nodes[0], nodes[CUT_NODES]);
    nodes[CUT_NODES - 1].First = CUT_NODES;
    nodes[CUT_NODES + 1].Second = 0;
    SetConstruction(entity, {nodes.GetData(), nodes.GetSize()}, CUT_NODES + 1, false);
    fixture.Commit("screen", data::WorldChangeKind::Component);
    requireSameKeys(fixture.Present());
}

TEST_CASE("Count, width and spacing edits change lines without changing membership", "[renderer][world-boundaries]")
{
    constexpr usize STRIP = 1;
    constexpr usize COPIES = 2;
    Fixture fixture;
    SetDoubleSlit(fixture.World.Add("screen"));
    AddSeparateScreens(fixture.World);
    // Keys must ascend.
    SwapValues(fixture.World.Entities[0], fixture.World.Entities[1]);
    SwapValues(fixture.World.Entities[1], fixture.World.Entities[2]);
    SwapValues(fixture.World.Entities[2], fixture.World.Entities[3]);
    fixture.Activate();
    data::WorldDataCapture before;
    REQUIRE(before.TryCopy(fixture.Present()) == true);
    REQUIRE(before.GetRecords().GetActiveCount() == EDGE_CAPACITY);
    ScreenEntity& entity = *fixture.World.FindOrNull("screen");

    entity.Screen.Nodes[STRIP].Width = 0.06;
    entity.Screen.Nodes[COPIES].Pitch = 0.3;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    const data::WorldDataRecords wide = fixture.Present();
    CHECK(wide.IsRemapped == false);
    CHECK(wide.Members.GetSize() == before.GetRecords().Members.GetSize());
    CHECK(static_cast<float64>(ReadEdge(wide, wide.GetActiveCount() - 1).OriginWorld.X) == Catch::Approx(0.18));

    entity.Screen.Nodes[COPIES].Count = 1;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    const data::WorldDataRecords single = fixture.Present();
    CHECK(single.IsRemapped == true);
    CHECK(single.Removed.IsEmpty() == true);
    CHECK(single.RemovedElements.GetSize() == 2);
    CHECK(single.GetActiveCount() == EDGE_CAPACITY - 2);
    RequireVisibilityEdges(fixture, single);

    // One surface cannot hold more openings, so neither may the records of a host that supplies no further IDs.
    entity.Screen.Nodes[COPIES].Count = 3;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    CHECK(fixture.PresentFailure().Status == data::WorldDataStatus::Limit);
    entity.Screen.Nodes[COPIES].Count = 2;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    CHECK(fixture.Present().GetActiveCount() == EDGE_CAPACITY);

    // The declared bound counts possible lines, whatever the filter keeps.
    fixture.Declaration.Elements.MaxElements = EDGE_CAPACITY - 1;
    data::WorldDataError error;
    REQUIRE(fixture.Session.Replace(0, fixture.Declaration, error) == data::WorldDataStatus::Ready);
    CHECK(fixture.PresentFailure().Status == data::WorldDataStatus::Limit);
}

TEST_CASE("A screen with more openings than one mask lists every edge of its surfaces", "[renderer][world-boundaries]")
{
    constexpr usize COPIES = 2;
    constexpr usize SLITS = 3;
    constexpr usize INTERVALS = SLITS + 1;
    constexpr uint64 FIRST_INTERVAL_ID = 100;
    constexpr float32 ANGLE = 0.5F;
    Fixture fixture;
    ScreenEntity& entity = fixture.World.Add("screen");
    SetDoubleSlit(entity);
    entity.Position = {0.5F, 0.25F, 2};
    entity.Angle = 1;
    for (usize i = 0; i < INTERVALS; ++i)
    {
        entity.Screen.IntervalSourceIds.Add(FIRST_INTERVAL_ID + i);
    }
    const auto edit = [&fixture]() {
        fixture.Commit("screen", data::WorldChangeKind::Component);
        return fixture.Present();
    };
    fixture.Activate();
    data::WorldDataCapture pair;
    REQUIRE(pair.TryCopy(fixture.Present()) == true);
    REQUIRE(pair.GetRecords().GetActiveCount() == renderer::MAX_ANALYTIC_EDGES);
    CHECK(fixture.MakeSurfaces().GetSize() == 1);

    // Two openings fit one surface. The third gives each opaque interval its own, and the first copies keep their keys.
    entity.Screen.Nodes[COPIES].Count = SLITS;
    const data::WorldDataRecords split = edit();
    REQUIRE(split.GetActiveCount() == 2 * SLITS);
    CHECK(split.Elements[0].Key == pair.GetRecords().Elements[0].Key);
    RequireVisibilityEdges(fixture, split);
    Array<renderer::AnalyticSurface> surfaces = fixture.MakeSurfaces();
    REQUIRE(surfaces.GetSize() == INTERVALS);
    for (usize i = 0; i < INTERVALS; ++i)
    {
        CHECK(surfaces[i].SourceId == FIRST_INTERVAL_ID + i);
    }

    // Visibility opens exactly between the listed edges.
    entity.Position = {0, 0, 0};
    entity.Angle = 0;
    fixture.Commit("screen", data::WorldChangeKind::Placement);
    const data::WorldDataRecords placed = fixture.Present();
    surfaces = fixture.MakeSurfaces();
    constexpr float64 STEP = 0.001;
    for (usize row = 0; row < placed.GetActiveCount(); ++row)
    {
        const Edge edge = ReadEdge(placed, row);
        const float64 x = static_cast<float64>(edge.OriginWorld.X);
        const float64 covered = static_cast<float64>(edge.CoveredDirectionWorld.X);
        CHECK(IsBlocked(surfaces, x + STEP * covered) == true);
        CHECK(IsBlocked(surfaces, x - STEP * covered) == false);
    }

    // A common angle turns the edges and the surfaces together, inside the entity's pose.
    entity.Position = {0.5F, 0.25F, 2};
    entity.Angle = 1;
    const float32 cosine = math::Cos(ANGLE);
    const float32 sine = math::Sin(ANGLE);
    entity.Screen.ScreenToEntity.Columns[0] = {cosine, sine, 0};
    entity.Screen.ScreenToEntity.Columns[1] = {-sine, cosine, 0};
    const data::WorldDataRecords turned = edit();
    REQUIRE(turned.GetActiveCount() == 2 * SLITS);
    const float64 angle = static_cast<float64>(entity.Angle + ANGLE);
    RequireNear(ReadEdge(turned, 0).DirectionWorld, {-math::Sin(angle), math::Cos(angle), 0});
    RequireVisibilityEdges(fixture, turned);

    // Every interval needs an ID.
    entity.Screen.IntervalSourceIds.Resize(INTERVALS - 1);
    fixture.Commit("screen", data::WorldChangeKind::Component);
    CHECK(fixture.PresentFailure().Status == data::WorldDataStatus::Limit);
}

TEST_CASE("A saved boundary that disappears or coincides asks to be rebound", "[renderer][world-boundaries]")
{
    constexpr usize NEAR_STRIP = 1;
    constexpr usize FAR_STRIP = 2;
    constexpr usize LOWER_FAR = 2;
    constexpr usize UPPER_NEAR = 1;
    constexpr StaticArray<Node, 5> NODES{{
        { .Id = 1, .Operation = Operation::Plane },
        { .Id = 2, .Operation = Operation::Strip, .CentreU = -1, .Width = 1 },
        { .Id = 3, .Operation = Operation::Strip, .CentreU = 1, .Width = 1 },
        { .Id = 4, .Operation = Operation::Union, .First = 1, .Second = 2 },
        { .Id = 5, .Operation = Operation::Difference, .First = 0, .Second = 3 },
    }};
    Fixture fixture;
    ScreenEntity& entity = fixture.World.Add("screen");
    SetConstruction(entity, NODES, NODES.GetSize() - 1, false);
    fixture.Activate();
    data::WorldDataCapture before;
    REQUIRE(before.TryCopy(fixture.Present()) == true);
    REQUIRE(before.GetRecords().GetActiveCount() == renderer::MAX_ANALYTIC_EDGES);
    const auto save = [&fixture](const data::WorldElementId& id) {
        fixture.Declaration.Elements.Filter.Subset = {&id, 1};
        fixture.Declaration.Elements.Filter.HasSubset = true;
        data::WorldDataError error;
        REQUIRE(fixture.Session.Replace(0, fixture.Declaration, error) == data::WorldDataStatus::Ready);
    };
    const data::WorldElementId lowerFar = GetRowId(before.GetRecords(), LOWER_FAR);
    const data::WorldElementId upperNear = GetRowId(before.GetRecords(), UPPER_NEAR);
    save(lowerFar);
    CHECK(fixture.Present().GetActiveCount() == 1);

    // Both strips now begin at -1.5. The far strip covers the near one's upper side.
    entity.Screen.Nodes[FAR_STRIP].CentreU = 0;
    entity.Screen.Nodes[FAR_STRIP].Width = 3;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    data::WorldDataError error = fixture.PresentFailure();
    CHECK(error.Status == data::WorldDataStatus::Unresolved);
    CHECK(error.Message.View().find("ambiguous") != std::string_view::npos);
    CHECK(error.Element == lowerFar.Key);
    WorldBoundaryOwner owner;
    CHECK(fixture.World.Boundaries.FindBoundary(lowerFar, owner) == WorldBoundaryLookup::Ambiguous);
    CHECK(fixture.World.Boundaries.FindBoundary(upperNear, owner) == WorldBoundaryLookup::Lost);
    CHECK(owner.Generation == 0);

    save(upperNear);
    error = fixture.PresentFailure();
    CHECK(error.Status == data::WorldDataStatus::Unresolved);
    CHECK(error.Message.View().find("no longer has") != std::string_view::npos);

    // Rebind to the combined line, then separate the strips again.
    const renderer::EvaluatedWorldScreen* evaluationOrNull = fixture.World.Boundaries.GetEvaluationOrNull("screen");
    REQUIRE(evaluationOrNull != nullptr);
    REQUIRE(evaluationOrNull->Boundaries.GetSize() == 2);
    CHECK(evaluationOrNull->Boundaries[0].SourceCount == 2);
    const data::WorldElementId combined{ .Entity = "screen", .Key = evaluationOrNull->Boundaries[0].Key };
    save(combined);
    CHECK(static_cast<float64>(ReadEdge(fixture.Present(), 0).OriginWorld.X) == Catch::Approx(-1.5));
    entity.Screen.Nodes[NEAR_STRIP].CentreU = -4;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    CHECK(fixture.PresentFailure().Status == data::WorldDataStatus::Unresolved);
    save(lowerFar);
    CHECK(fixture.Present().GetActiveCount() == 1);
}

TEST_CASE("An operand used twice still gives one line one key", "[renderer][world-boundaries]")
{
    constexpr StaticArray<Node, 4> NODES{{
        { .Id = 1, .Operation = Operation::Plane },
        { .Id = 2, .Operation = Operation::Strip, .Width = 1 },
        { .Id = 3, .Operation = Operation::Union, .First = 1, .Second = 1 },
        { .Id = 4, .Operation = Operation::Difference, .First = 0, .Second = 2 },
    }};
    SlitWorld world;
    ScreenEntity& entity = world.Add("screen");
    SetConstruction(entity, NODES, NODES.GetSize() - 1, false);
    renderer::EvaluatedWorldScreen twice;
    REQUIRE(renderer::TryEvaluateWorldScreen(entity.Screen, twice) == geometry::GeometryStatus::Success);
    REQUIRE(twice.Boundaries.GetSize() == 2);
    CHECK(twice.Boundaries[0].SourceCount == 2);
    entity.Screen.Nodes[2].Second = 0;
    entity.Screen.Nodes[2].IsEnabled = false;
    renderer::EvaluatedWorldScreen once;
    REQUIRE(renderer::TryEvaluateWorldScreen(entity.Screen, once) == geometry::GeometryStatus::Success);
    CHECK(once.Boundaries[0].Key == twice.Boundaries[0].Key);
    CHECK(once.Boundaries[1].Key == twice.Boundaries[1].Key);
}

TEST_CASE("Screens without lines publish zero rows and recover", "[renderer][world-boundaries]")
{
    constexpr usize STRIP = 1;
    constexpr usize COPIES = 2;
    Fixture fixture;
    ScreenEntity& entity = fixture.World.Add("screen");
    entity.Screen.Kind = WorldScreenKind::Plane;
    fixture.Activate();
    const data::WorldDataRecords plane = fixture.Present();
    CHECK(plane.Version == 1);
    CHECK(plane.Members.GetSize() == 1);
    CHECK(plane.GetActiveCount() == 0);
    CHECK(fixture.MakeSurfaces()[0].Kind == renderer::AnalyticSurfaceKind::Plane);

    SetDoubleSlit(entity);
    fixture.Commit("screen", data::WorldChangeKind::Component);
    CHECK(fixture.Present().GetActiveCount() == renderer::MAX_ANALYTIC_EDGES);

    // A disabled difference passes the whole plane through.
    entity.Screen.Nodes[CUT_NODES - 1].IsEnabled = false;
    entity.Screen.IsStrictSlitScreen = false;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    CHECK(fixture.Present().GetActiveCount() == 0);
    CHECK(fixture.World.Boundaries.GetEvaluationOrNull("screen")->Coverage == renderer::WorldScreenCoverage::Full);
    CHECK(IsBlocked(fixture.MakeSurfaces(), 0.1) == true);

    // A plane minus itself leaves nothing to draw or to diffract.
    entity.Screen.Nodes[CUT_NODES - 1].IsEnabled = true;
    entity.Screen.Nodes[CUT_NODES - 1].Second = 0;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    CHECK(fixture.Present().GetActiveCount() == 0);
    CHECK(fixture.World.Boundaries.GetEvaluationOrNull("screen")->Coverage == renderer::WorldScreenCoverage::Empty);
    CHECK(fixture.MakeSurfaces().IsEmpty() == true);

    entity.Screen.Nodes[CUT_NODES - 1].Second = COPIES;
    entity.Screen.Nodes[STRIP].Width = 0.02;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    const data::WorldDataRecords slits = fixture.Present();
    CHECK(slits.GetActiveCount() == renderer::MAX_ANALYTIC_EDGES);
    RequireVisibilityEdges(fixture, slits);
}

TEST_CASE("Finite, curved and tilted geometry is refused by name", "[renderer][world-boundaries]")
{
    Fixture fixture;
    ScreenEntity& entity = fixture.World.Add("screen");
    SetDoubleSlit(entity);
    fixture.Activate();
    REQUIRE(fixture.Present().GetActiveCount() == renderer::MAX_ANALYTIC_EDGES);
    const auto refuse = [&fixture](data::WorldDataStatus status) {
        fixture.Commit("screen", data::WorldChangeKind::Component);
        const data::WorldDataError error = fixture.PresentFailure();
        CHECK(error.Status == status);
        CHECK(error.Entity.View() == "screen");
        CHECK(fixture.World.Boundaries.GetEvaluationOrNull("screen") == nullptr);
    };
    entity.Screen.Kind = WorldScreenKind::Unsupported;
    refuse(data::WorldDataStatus::Unsupported);
    const auto setLeaf = [&entity](const Node& leaf) {
        const StaticArray<Node, 3> nodes{{
            { .Id = 1, .Operation = Operation::Plane },
            leaf,
            { .Id = 3, .Operation = Operation::Difference, .First = 0, .Second = 1 },
        }};
        SetConstruction(entity, nodes, 2, false);
    };
    setLeaf({ .Id = 2, .Operation = Operation::Rectangle, .Width = 1, .Height = 1 });
    refuse(data::WorldDataStatus::Unsupported);
    setLeaf({ .Id = 2, .Operation = Operation::Disk, .Width = 1 });
    refuse(data::WorldDataStatus::Unsupported);
    setLeaf({ .Id = 2, .Operation = Operation::Strip, .Width = 1, .RotationRadians = 0.1 });
    refuse(data::WorldDataStatus::Unsupported);
    setLeaf({ .Id = 2, .Operation = Operation::Strip, .Width = -1 });
    refuse(data::WorldDataStatus::InvalidValue);
    entity.Screen.Kind = WorldScreenKind::PlanarMask;
    refuse(data::WorldDataStatus::InvalidValue);
    setLeaf({ .Id = 2, .Operation = Operation::Strip, .Width = 1 });
    fixture.Commit("screen", data::WorldChangeKind::Component);
    CHECK(fixture.Present().GetActiveCount() == 2);

    // A unit direction cannot follow a mirror.
    entity.Scale = -1;
    fixture.Commit("screen", data::WorldChangeKind::Placement);
    CHECK(fixture.PresentFailure().Status == data::WorldDataStatus::InvalidValue);
}

TEST_CASE("Authored masks and half-planes list the lines that visibility uses", "[renderer][world-boundaries]")
{
    Fixture fixture;
    ScreenEntity& half = fixture.World.Add("half");
    half.Screen.Kind = WorldScreenKind::HalfPlane;
    half.Position = {0, 0, 1};
    ScreenEntity& mask = fixture.World.Add("mask");
    mask.Screen.Kind = WorldScreenKind::PlanarMask;
    mask.Screen.Mask.OpeningCount = 2;
    mask.Screen.Mask.Flags = ludus::content::scene_format::PLANAR_MASK_OPEN_BELOW;
    mask.Screen.Mask.Openings[0].EndLocal = -0.5F;
    mask.Screen.Mask.Openings[1] = { .BeginLocal = 0.25F, .EndLocal = 0.75F };
    fixture.Activate();
    data::WorldDataCapture before;
    REQUIRE(before.TryCopy(fixture.Present()) == true);
    REQUIRE(before.GetRecords().GetActiveCount() == 4);
    RequireVisibilityEdges(fixture, before.GetRecords());
    CHECK(ReadEdge(before.GetRecords(), 0).CoveredDirectionWorld.X == 1);

    fixture.World.FindOrNull("half")->Screen.IsCoveredSideFlipped = true;
    fixture.Commit("half", data::WorldChangeKind::Component);
    const data::WorldDataRecords flipped = fixture.Present();
    CHECK(ReadEdge(flipped, 0).CoveredDirectionWorld.X == -1);
    CHECK(flipped.Elements[0].Key == before.GetRecords().Elements[0].Key);
    CHECK(flipped.IsRemapped == false);
    RequireVisibilityEdges(fixture, flipped);
}

TEST_CASE("Filtering lines never changes what a screen blocks", "[renderer][world-boundaries]")
{
    constexpr StaticArray<float64, 6> POINTS{{-0.13, -0.1, -0.05, 0.05, 0.1, 0.13}};
    Fixture fixture;
    SetDoubleSlit(fixture.World.Add("screen"));
    fixture.Activate();
    data::WorldDataCapture all;
    REQUIRE(all.TryCopy(fixture.Present()) == true);
    const Array<renderer::AnalyticSurface> before = fixture.MakeSurfaces();
    const uint64 evaluations = fixture.World.Boundaries.GetEvaluationCount();

    constexpr StaticArray<data::WorldElementPredicate, 1> RIGHT{{
        { .Field = renderer::BOUNDARY_ORIGIN_FIELD, .Comparison = data::WorldElementComparison::Greater },
    }};
    const data::WorldElementId kept = GetRowId(all.GetRecords(), 2);
    for (usize filter = 0; filter < 3; ++filter)
    {
        // Keep one side, one saved line, then none.
        fixture.Declaration.Elements.Filter =
        {
            .Predicates = filter == 0 ? BorrowedView<const data::WorldElementPredicate>{RIGHT}
                                      : BorrowedView<const data::WorldElementPredicate>{INFINITE_LINES},
            .Subset = {&kept, filter == 1 ? usize{1} : usize{0}},
            .HasSubset = filter != 0,
        };
        data::WorldDataError error;
        REQUIRE(fixture.Session.Replace(0, fixture.Declaration, error) == data::WorldDataStatus::Ready);
        const data::WorldDataRecords records = fixture.Present();
        CHECK(records.ExtractedCount == renderer::MAX_ANALYTIC_EDGES);
        CHECK(records.GetActiveCount() == 2 - filter);
        RequireVisibilityEdges(fixture, records);
        const Array<renderer::AnalyticSurface> after = fixture.MakeSurfaces();
        REQUIRE(after.GetSize() == before.GetSize());
        CHECK(renderer::GetAnalyticEdgeCount(after[0]) == renderer::MAX_ANALYTIC_EDGES);
        for (const float64 x : POINTS)
        {
            CHECK(IsBlocked(after, x) == IsBlocked(before, x));
        }
    }
    CHECK(fixture.World.Boundaries.GetEvaluationCount() == evaluations);
}

TEST_CASE("An owner is stale after its screen was evaluated again", "[renderer][world-boundaries]")
{
    constexpr usize STRIP = 1;
    Fixture fixture;
    SetDoubleSlit(fixture.World.Add("screen"));
    fixture.Activate();
    data::WorldDataCapture frozen;
    REQUIRE(frozen.TryCopy(fixture.Present()) == true);
    renderer::WorldBoundaryProvider& provider = fixture.World.Boundaries;
    Array<WorldBoundaryOwner> owners;
    REQUIRE(provider.ResolveRows(frozen.GetRecords(), owners) == data::WorldDataStatus::Ready);

    // Motion keeps the topology, so its owners stay valid.
    ScreenEntity& entity = fixture.World.Entities[0];
    entity.Position = {1, 0, 0};
    fixture.Commit("screen", data::WorldChangeKind::Placement);
    (void)fixture.Present();
    CHECK(provider.CheckOwner(owners[0]) == WorldBoundaryLookup::Found);

    // The first copy leaves, so row 0 of the frozen version is another line now.
    constexpr usize COPIES = 2;
    entity.Screen.Nodes[COPIES].IsCentred = false;
    entity.Screen.Nodes[COPIES].Count = 1;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    (void)fixture.Present();
    for (const WorldBoundaryOwner& owner : owners)
    {
        CHECK(provider.CheckOwner(owner) == WorldBoundaryLookup::Stale);
    }
    Array<WorldBoundaryOwner> unchanged = owners;
    CHECK(provider.ResolveRows(frozen.GetRecords(), unchanged) == data::WorldDataStatus::Unresolved);
    CHECK(unchanged.GetSize() == owners.GetSize());
    WorldBoundaryOwner found;
    CHECK(provider.FindBoundary(GetRowId(frozen.GetRecords(), 0), found) == WorldBoundaryLookup::Found);
    CHECK(provider.CheckOwner(found) == WorldBoundaryLookup::Found);
    CHECK(provider.FindBoundary(GetRowId(frozen.GetRecords(), 3), found) == WorldBoundaryLookup::Lost);

    // Undo restores the keys, never an old generation.
    SetDoubleSlit(entity);
    fixture.Commit("screen", data::WorldChangeKind::Component);
    (void)fixture.Present();
    CHECK(provider.CheckOwner(owners[0]) == WorldBoundaryLookup::Stale);
    REQUIRE(provider.ResolveRows(frozen.GetRecords(), owners) == data::WorldDataStatus::Ready);
    CHECK(provider.CheckOwner(owners[0]) == WorldBoundaryLookup::Found);

    // A failed evaluation, a removed entity and another World leave no owner behind.
    entity.Screen.Nodes[STRIP].Width = -1;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    (void)fixture.PresentFailure();
    CHECK(provider.CheckOwner(owners[0]) == WorldBoundaryLookup::Stale);
    entity.Screen.Nodes[STRIP].Width = 0.04;
    fixture.Commit("screen", data::WorldChangeKind::Component);
    REQUIRE(provider.ResolveRows(fixture.Present(), owners) == data::WorldDataStatus::Ready);
    provider.Reset();
    CHECK(provider.CheckOwner(owners[0]) == WorldBoundaryLookup::Stale);
    fixture.World.Entities.RemoveAt(0);
    fixture.Commit("screen", data::WorldChangeKind::Structure);
    const data::WorldDataRecords empty = fixture.Present();
    CHECK(empty.GetActiveCount() == 0);
    CHECK(empty.RemovedElements.GetSize() == renderer::MAX_ANALYTIC_EDGES);
}

TEST_CASE("Two sessions share one evaluation of a screen", "[renderer][world-boundaries]")
{
    Fixture fixture;
    SetDoubleSlit(fixture.World.Add("screen"));
    fixture.Activate();
    (void)fixture.Present();
    data::WorldDataSession second;
    data::WorldDataError error;
    data::WorldDataDeclaration local = fixture.Declaration;
    local.Elements.Filter.Predicates = {};
    REQUIRE(second.Activate({&local, 1}, fixture.World, nullptr, error) == data::WorldDataStatus::Ready);
    REQUIRE(second.Present(1) == Progress::Ready);
    CHECK(second.GetRecords(0).GetActiveCount() == renderer::MAX_ANALYTIC_EDGES);
    CHECK(fixture.World.Boundaries.GetEvaluationCount() == 1);
}
