#include "contour_world.hpp"
#include "publication_fixture.hpp"
#include "reference_raster.h"

#include <catch2/catch_test_macros.hpp>

#include <bit>

namespace
{
using namespace ludus::testing::screens;
using data::WorldDataStatus;
using data::WorldElementCoverage;
using ludus::content::render_graph_format::ShaderTarget;
using ludus::runtime::world_data::tests::ReferenceDevice;
using staging::ValueType;
using staging::WorldRecordField;
using Status = ludus::graphics::rhi::RasterStatus;
constexpr usize SEGMENT_FIELDS = 3;
constexpr usize CORNER_FIELDS = 4;
constexpr StaticArray<WorldRecordField, SEGMENT_FIELDS> SEGMENTS{{
    {"BeginWorld", ValueType::Float32, VECTOR_WIDTH, 0},
    {"EndWorld", ValueType::Float32, VECTOR_WIDTH, 16},
    {"CoveredDirectionWorld", ValueType::Float32, VECTOR_WIDTH, 32},
}};
constexpr StaticArray<WorldRecordField, CORNER_FIELDS> CORNERS{{
    {"PositionWorld", ValueType::Float32, VECTOR_WIDTH, 0},
    {"FirstDirectionWorld", ValueType::Float32, VECTOR_WIDTH, 16},
    {"SecondDirectionWorld", ValueType::Float32, VECTOR_WIDTH, 32},
    {"NormalWorld", ValueType::Float32, VECTOR_WIDTH, 48},
}};
constexpr Layouts LAYOUTS{{
    {"Main/segments", {ShaderTarget::Spirv, {{1}}}, 48, 12, SEGMENTS},
    {"Main/corners", {ShaderTarget::Spirv, {{2}}}, 64, 8, CORNERS},
}};

[[nodiscard]] math::Vector3 ReadVector(const data::WorldDataRecords& records, usize row, usize field)
{
    StaticArray<uint8, sizeof(math::Vector3)> bytes{};
    const usize first = row * records.Stride + field * 16;
    REQUIRE(first + bytes.GetSize() <= records.Bytes.GetSize());
    for (usize i = 0; i < bytes.GetSize(); ++i)
    {
        bytes[i] = records.Bytes[first + i];
    }
    return std::bit_cast<math::Vector3>(bytes);
}

void RequireRebuild(ContourWorld& inoutFixture)
{
    renderer::WorldBoundaryProvider provider(inoutFixture.World,
                                             SCREEN_COMPONENTS,
                                             renderer::WorldBoundaryDomain::FiniteSegment);
    renderer::WorldContourDeclarations declarations = inoutFixture.Declarations;
    for (data::WorldDataDeclaration& declaration : declarations)
    {
        declaration.Elements.ProviderOrNull = &provider;
    }
    data::WorldDataSession session;
    data::WorldDataError error;
    REQUIRE(session.Activate(declarations, inoutFixture.World, nullptr, error) == WorldDataStatus::Ready);
    REQUIRE(session.Present(1) == Progress::Ready);
    for (usize stream = 0; stream < PROJECTIONS; ++stream)
    {
        const data::WorldDataRecords expected = session.GetRecords(stream);
        const data::WorldDataRecords actual = inoutFixture.Session.GetRecords(stream);
        REQUIRE(actual.Bytes.GetSize() == expected.Bytes.GetSize());
        REQUIRE(actual.Elements.GetSize() == expected.Elements.GetSize());
        for (usize i = 0; i < expected.Bytes.GetSize(); ++i)
        {
            REQUIRE(expected.Bytes[i] == actual.Bytes[i]);
        }
        for (usize row = 0; row < expected.Elements.GetSize(); ++row)
        {
            REQUIRE(expected.Elements[row].Key == actual.Elements[row].Key);
            REQUIRE(expected.Elements[row].Member == actual.Elements[row].Member);
        }
    }
}

TEST_CASE("One finite evaluation supplies ordered endpoints, incident directions and independent selections")
{
    ContourWorld fixture(LAYOUTS);
    renderer::WorldContourScene scene;
    const auto prepare = [&](WorldElementCoverage coverage) {
        return fixture.Provider.PrepareContours(fixture.Session, FINITE_CONSUMER, coverage, scene);
    };
    REQUIRE(fixture.Provider.GetOperations().GetSize() == renderer::WORLD_CONTOUR_OPERATIONS);
    REQUIRE(fixture.Activate() == WorldDataStatus::Ready);
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
    REQUIRE(prepare(WorldElementCoverage::Complete) == WorldDataStatus::Ready);
    REQUIRE(scene.Segments.GetSize() == 4);
    REQUIRE(scene.Corners.GetSize() == 4);
    REQUIRE(scene.Surfaces.GetSize() == 1);
    REQUIRE(scene.Surfaces[0].Mask.IsOccupiedAtInfinity == true);
    REQUIRE(fixture.Provider.GetEvaluationCount() == 1);
    const data::WorldDataRecords edges = fixture.Session.GetRecords(0);
    const data::WorldDataRecords corners = fixture.Session.GetRecords(1);
    const renderer::EvaluatedWorldScreen* evaluationOrNull = fixture.Provider.GetEvaluationOrNull("screen");
    REQUIRE(evaluationOrNull != nullptr);
    for (usize row = 0; row < scene.Corners.GetSize(); ++row)
    {
        const geometry::PlanarVertex& vertex = evaluationOrNull->Contours.Vertices[scene.Corners[row].Boundary];
        const math::Vector3 position = ReadVector(corners, row, 0);
        const math::Vector3 first = ReadVector(corners, row, 1);
        const math::Vector3 second = ReadVector(corners, row, 2);
        const math::Vector3 normal = ReadVector(corners, row, 3);
        REQUIRE(normal.Z == 1);
        REQUIRE(math::Cross(first, second).Z == 1);
        for (usize side = 0; side < scene.Segments.GetSize(); ++side)
        {
            const math::Vector3 begin = ReadVector(edges, side, 0);
            const math::Vector3 end = ReadVector(edges, side, 1);
            if (scene.Segments[side].Boundary == vertex.OutgoingSegment)
            {
                REQUIRE(math::LengthSquared(begin - position) == 0);
                REQUIRE(math::Dot(end - begin, first) > 0);
                REQUIRE(math::Dot(math::Cross(first, normal), ReadVector(edges, side, 2)) == 1);
            }
            if (scene.Segments[side].Boundary == vertex.IncomingSegment)
            {
                REQUIRE(math::LengthSquared(end - position) == 0);
                REQUIRE(math::Dot(begin - end, second) > 0);
            }
        }
    }
    const data::WorldElementId saved{"screen", scene.Segments[3].Key};
    const data::WorldElementId corner{"screen", scene.Corners[2].Key};
    SECTION("Independent compaction and empty subsets leave scene coverage intact")
    {
        fixture.Declarations[0].Elements.Filter = { .Subset = {&saved, 1}, .HasSubset = true };
        REQUIRE(fixture.Activate() == WorldDataStatus::Ready);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
        REQUIRE(prepare(WorldElementCoverage::Complete) == WorldDataStatus::Incomplete);
        REQUIRE(scene.Segments.GetSize() == 4);
        REQUIRE(prepare(WorldElementCoverage::Partial) == WorldDataStatus::Ready);
        REQUIRE(scene.Segments.GetSize() == 1);
        REQUIRE(scene.Segments[0].Key == saved.Key);
        REQUIRE(scene.Corners.GetSize() == 4);
        REQUIRE(scene.Corners[2].Key == corner.Key);
        fixture.Declarations[0].Elements.Filter = { .HasSubset = true };
        fixture.Declarations[1].Elements.Filter = { .Subset = {&corner, 1}, .HasSubset = true };
        REQUIRE(fixture.Activate() == WorldDataStatus::Ready);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
        REQUIRE(prepare(WorldElementCoverage::Partial) == WorldDataStatus::Ready);
        REQUIRE(scene.Segments.IsEmpty() == true);
        REQUIRE(scene.Corners.GetSize() == 1);
        REQUIRE(scene.Corners[0].Key == corner.Key);
        REQUIRE(scene.Surfaces[0].Mask.SegmentCount == 4);
        REQUIRE(fixture.Provider.GetEvaluationCount() == 1);
    }
    SECTION("Visibility uses the extracted pose and rejects a newer evaluation with the same keys")
    {
        ScreenEntity& entity = fixture.World.Entities[0];
        entity.Position.X = 1;
        REQUIRE(prepare(WorldElementCoverage::Complete) == WorldDataStatus::Ready);
        REQUIRE(scene.Surfaces[0].ShapeToWorld.Translation.X == 0);
        entity.Screen.Nodes[1].Width *= 2;
        data::WorldElementInspection inspection;
        REQUIRE(fixture.Provider.Inspect(0, "screen", inspection) == WorldDataStatus::Ready);
        REQUIRE(prepare(WorldElementCoverage::Complete) == WorldDataStatus::Unresolved);
        REQUIRE(scene.Surfaces[0].ShapeToWorld.Translation.X == 0);
        REQUIRE(fixture.Commit() == true);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
        REQUIRE(prepare(WorldElementCoverage::Complete) == WorldDataStatus::Ready);
        REQUIRE(scene.Surfaces[0].ShapeToWorld.Translation.X == 1);
        entity.Screen.Root = 0;
        REQUIRE(fixture.Commit() == true);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
        REQUIRE(prepare(WorldElementCoverage::Complete) == WorldDataStatus::Ready);
        REQUIRE(scene.Surfaces[0].Kind == renderer::AnalyticSurfaceKind::Plane);
        REQUIRE(scene.Segments.IsEmpty() == true);
        REQUIRE(scene.Corners.IsEmpty() == true);
    }
    SECTION("Motion reuses topology and same-count replacements invalidate saved selections")
    {
        ScreenEntity& entity = fixture.World.Entities[0];
        entity.Angle = 0.4F;
        entity.Position = {1, 2, 3};
        REQUIRE(fixture.Commit(data::WorldChangeKind::Placement) == true);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
        RequireRebuild(fixture);
        REQUIRE(fixture.Provider.GetEvaluationCount() == 1);
        entity.Screen.ScreenToEntity.Translation.X = 2;
        REQUIRE(fixture.Commit() == true);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
        RequireRebuild(fixture);
        REQUIRE(fixture.Provider.GetEvaluationCount() == 1);
        entity.Screen.Nodes[1].Id = 12;
        REQUIRE(fixture.Commit() == true);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
        RequireRebuild(fixture);
        REQUIRE(fixture.Provider.GetEvaluationCount() == 2);
        REQUIRE(fixture.Session.GetRecords(0).IsRemapped == true);
        REQUIRE(fixture.Session.GetRecords(1).IsRemapped == true);
        REQUIRE(fixture.Provider.CheckOwner(scene.Corners[2]) == renderer::WorldBoundaryLookup::Stale);
        fixture.Declarations[1].Elements.Filter = { .Subset = {&corner, 1}, .HasSubset = true };
        REQUIRE(fixture.Activate() == WorldDataStatus::Ready);
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Blocked);
        REQUIRE(fixture.Session.GetError(1).Status == WorldDataStatus::Unresolved);
    }
    SECTION("A line consumer or missing corner capability cannot dispatch")
    {
        REQUIRE(fixture.Provider.PrepareContours(fixture.Session, {}, WorldElementCoverage::Complete, scene) ==
                WorldDataStatus::Unsupported);
        REQUIRE(fixture.Provider.PrepareContours(fixture.Session,
                                                 { .HasFiniteSides = true },
                                                 WorldElementCoverage::Complete,
                                                 scene) == WorldDataStatus::Unsupported);
        fixture.Declarations[0].Elements.ProviderOrNull = &fixture.World.Boundaries;
        REQUIRE(fixture.Activate() == WorldDataStatus::InvalidPlan);
    }
}

TEST_CASE("Finite sides split by a cutter require a new selection")
{
    ContourWorld fixture(LAYOUTS);
    ScreenEntity& screen = fixture.World.Entities[0];
    SetAperture(screen, true);
    REQUIRE(fixture.Activate() == WorldDataStatus::Ready);
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
    const data::WorldDataRecords edges = fixture.Session.GetRecords(0);
    data::WorldElementId saved;
    for (usize row = 0; row < edges.GetActiveCount(); ++row)
    {
        if (ReadVector(edges, row, 0).X == 0.1F && ReadVector(edges, row, 1).X == 0.1F)
        {
            saved = {"screen", edges.Elements[row].Key};
        }
    }
    REQUIRE(saved.Entity == "screen");
    fixture.Declarations[0].Elements.Filter = { .Subset = {&saved, 1}, .HasSubset = true };
    REQUIRE(fixture.Activate() == WorldDataStatus::Ready);
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
    screen.Screen.Nodes[1].CentreU = 0.08;
    REQUIRE(fixture.Commit() == true);
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Blocked);
    REQUIRE(fixture.Session.GetError(0).Status == WorldDataStatus::Unresolved);
    renderer::WorldBoundaryOwner owner;
    REQUIRE(fixture.Provider.FindBoundary(saved, owner) == renderer::WorldBoundaryLookup::Lost);
    REQUIRE(fixture.Submit(WorldElementCoverage::Partial) == Progress::Blocked);
}

TEST_CASE("Finite loops keep straight subdivisions as vertices without duplicating corner terms")
{
    ContourWorld fixture(LAYOUTS);
    renderer::WorldScreen& screen = fixture.World.Entities[0].Screen;
    screen.Nodes[0] = { .Id = 1, .Operation = Operation::Rectangle, .CentreU = -0.5, .Width = 1, .Height = 2 };
    screen.Nodes[1] = { .Id = 2, .Operation = Operation::Rectangle, .CentreU = 0.5, .Width = 1, .Height = 2 };
    screen.Nodes[2].Operation = Operation::Union;
    REQUIRE(fixture.Activate() == WorldDataStatus::Ready);
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
    REQUIRE(fixture.Session.GetRecords(0).GetActiveCount() == 6);
    REQUIRE(fixture.Session.GetRecords(1).GetActiveCount() == 4);
    const BorrowedView<const data::WorldElementOperation> operations = fixture.Provider.GetOperations();
    REQUIRE(operations[2].Id == renderer::ENUMERATE_VERTICES_OPERATION);
    REQUIRE(operations[3].Id == renderer::ENUMERATE_LOOPS_OPERATION);
    data::WorldElementInspection inspection;
    REQUIRE(fixture.Provider.Inspect(2, "screen", inspection) == WorldDataStatus::Ready);
    REQUIRE(inspection.MaxElements == 6);
    REQUIRE(fixture.Provider.Inspect(3, "screen", inspection) == WorldDataStatus::Ready);
    REQUIRE(inspection.MaxElements == 1);
    REQUIRE(fixture.Provider.Inspect(4, "screen", inspection) == WorldDataStatus::Unsupported);
    REQUIRE(fixture.Provider.GetEvaluationCount() == 1);
}

TEST_CASE("Finite publications keep both streams and visibility through delayed and failed corner transfers")
{
    const ReferenceDevice device;
    ContourWorld fixture(LAYOUTS);
    REQUIRE(fixture.Publisher.Initialize(device.Device, PAIR_DESCRIPTION) == Status::Ready);
    REQUIRE(fixture.Activate() == WorldDataStatus::Ready);
    const auto submit = [&] {
        REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Ready);
        RequireRebuild(fixture);
        REQUIRE(fixture.Submit() == Progress::Pending);
    };
    const auto finish = [&] {
        for (usize step = 0; step < 20; ++step)
        {
            ReferenceDevice::CompleteTransfers();
            if (fixture.Publisher.Advance() == Progress::Ready)
            {
                return;
            }
        }
        FAIL("The pair did not publish");
    };
    submit();
    finish();
    const Snapshot frozen = fixture.Publisher.GetSnapshot();
    ScreenEntity& entity = fixture.World.Entities[0];
    SetAperture(entity, true);
    REQUIRE(fixture.Commit() == true);
    submit();
    finish();
    Snapshot shown = fixture.Publisher.GetSnapshot();
    REQUIRE(GetScene(shown).Segments.GetSize() == 8);
    REQUIRE(GetScene(shown).Corners.GetSize() == 8);
    entity.Screen.Nodes[1].CentreU = 0.08;
    REQUIRE(fixture.Commit() == true);
    submit();
    // The third backing is new. Prime it before forcing a transfer into reusable storage.
    finish();
    const Snapshot previous = fixture.Publisher.GetSnapshot();
    REQUIRE(GetScene(previous).Surfaces[0].Mask.SegmentCount == 8);
    entity.Screen.Nodes[1].CentreU = 0.09;
    REQUIRE(fixture.Commit() == true);
    submit();
    REQUIRE(fixture.Publisher.Advance() == Progress::Pending);
    REQUIRE(fixture.Publisher.GetSnapshot().Get() == previous.Get());
    REQUIRE(ReferenceDevice::GetPendingTransferCount() == 0);
    // Both earlier generations are pinned. Release the plate view and keep the frozen hole.
    shown.Reset();
    REQUIRE(fixture.Publisher.Advance() == Progress::Pending);
    REQUIRE(ReferenceDevice::GetPendingTransferCount() == 1);
    ReferenceDevice::CompleteTransfers();
    REQUIRE(fixture.Publisher.Advance() == Progress::Pending);
    REQUIRE(fixture.Publisher.GetSnapshot().Get() == previous.Get());
    REQUIRE(ReferenceDevice::GetPendingTransferCount() == 1);
    for (usize slot = 0; slot < ludus::graphics::rhi::internal::LIFETIME_TRANSFERS; ++slot)
    {
        ReferenceDevice::CompleteTransfer(slot, Status::Failed);
    }
    REQUIRE(fixture.Publisher.Advance() == Progress::Blocked);
    REQUIRE(fixture.Publisher.GetStatus().Stream == 1);
    REQUIRE(fixture.Publisher.GetSnapshot().Get() == previous.Get());
    REQUIRE(fixture.Publisher.Retry() == Progress::Pending);
    finish();
    const Snapshot current = fixture.Publisher.GetSnapshot();
    REQUIRE(current->GetRevision() == fixture.Session.GetRevision());
    REQUIRE(GetScene(current).Revision == current->GetRevision());
    REQUIRE(GetScene(frozen).Surfaces[0].Mask.SegmentCount == 4);
    REQUIRE(frozen->GetStream(1).ActiveCount == 4);
    fixture.Declarations[1].Layout.Capacity = 4;
    REQUIRE(fixture.Activate() == WorldDataStatus::Ready);
    REQUIRE(fixture.Session.Present(++fixture.Frame) == Progress::Blocked);
    REQUIRE(fixture.Session.GetError(1).Status == WorldDataStatus::Limit);
    REQUIRE(fixture.Submit() == Progress::Blocked);
    REQUIRE(fixture.Publisher.GetSnapshot().Get() == current.Get());
}
} // namespace
