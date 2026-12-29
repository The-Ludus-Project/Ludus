// The planar mask and detector frame queries (issue 4166) of a graph that never calls the field estimator: raw GPU
// records against the CPU reference and against openings written out by hand.

#include "../../../../tests/sdk_consumer/planar_screen_fixture.h"
#include "../src/internal/reference_data.h"
#include "render_graph_record_run.h"
#include "virtual_detector_bench.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace format = ludus::content::scene_format;
namespace renderer = ludus::graphics::renderer;
namespace testing = ludus::graphics::renderer::testing;
using renderer::AnalyticSurfaceKind;
using testing::DetectorBench;

namespace
{
constexpr uint32 CELL_COUNT = 64;
constexpr uint32 EDGE_RECORD_COUNT = 8;
constexpr uint32 EDGES_PER_SURFACE = 4;
constexpr float64 TOLERANCE_WORLD = 2e-6;
/// SceneQuery of scene_shader.slang.
constexpr uint32 QUERY_MISS = 0;
constexpr uint32 QUERY_SURFACE = 1;
constexpr testing::RecordPackage MASK_PACKAGE =
{
    .Directory = LUDUS_RG3_PLANAR_MASK_DIRECTORY,
    .File = "rg2_planar_mask.lurgrt",
};
struct UintWord final
{
    uint32 X = 0;
    uint32 Y = 0;
    uint32 Z = 0;
    uint32 W = 0;
};
/// PlanarMaskCellRecord of planar_mask_records.luslh.
struct CellRecord final
{
    UintWord Closest;
    UintWord Blocked;
    UintWord Mapping;
    math::Vector4 OriginAndMinimumWorld;
    math::Vector4 DirectionAndMaximumWorld;
    math::Vector4 LocalAndSweep;
    math::Vector4 CenterAndAreaWorld;
    math::Vector4 HalfAxisXAndWindowX;
    math::Vector4 HalfAxisYAndWindowY;
};
/// PlanarMaskEdgeRecord of planar_mask_records.luslh.
struct EdgeRecord final
{
    UintWord Identity;
    math::Vector4 PointAndBoundaryLocal;
    math::Vector4 TangentAndCountWorld;
    math::Vector4 OpaqueSideWorld;
};
math::Vector3d GetVector(math::Vector4 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
math::Vector3d ToDouble(math::Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
void CheckNear(math::Vector4 actual, math::Vector3d expected)
{
    const math::Vector3d offset = GetVector(actual) - expected;
    CHECK(math::Sqrt(math::Dot(offset, offset)) < TOLERANCE_WORLD);
}
/// Whether the CPU finds an opaque part of any screen between two points.
bool IsBlocked(const DetectorBench& bench,
               math::Vector3d beginWorld,
               math::Vector3d endWorld,
               const renderer::AnalyticEdge* ownedOrNull)
{
    constexpr float64 MARGIN_WORLD = 1e-4;
    const math::Vector3d offsetWorld = endWorld - beginWorld;
    const float64 lengthWorld = math::Sqrt(math::Dot(offsetWorld, offsetWorld));
    const renderer::AnalyticScreenSegment segment =
    {
        .OriginWorld = beginWorld,
        .DirectionWorld = offsetWorld * (1 / lengthWorld),
        .MinDistanceWorld = MARGIN_WORLD,
        .MaxDistanceWorld = lengthWorld - MARGIN_WORLD,
    };
    return renderer::IsAnalyticScreenSegmentBlocked({bench.Surfaces.GetData(), bench.SurfaceCount},
                                                    segment,
                                                    ownedOrNull);
}
void CheckEdges(testing::RecordRun& inoutRun, const DetectorBench& bench)
{
    Array<EdgeRecord> records;
    REQUIRE(records.TryResize(EDGE_RECORD_COUNT) == true);
    inoutRun.Read(inoutRun.FindRecordResource({ .WorkItemCount = EDGE_RECORD_COUNT }),
                  BorrowedView<EdgeRecord>{records.GetData(), records.GetSize()});
    uint32 valid = 0;
    for (uint32 index = 0; index < EDGE_RECORD_COUNT; ++index)
    {
        const EdgeRecord& record = records[index];
        renderer::AnalyticEdge edge;
        const bool isValid = renderer::TryGetAnalyticEdge({bench.Surfaces.GetData(), bench.SurfaceCount},
                                                          index / EDGES_PER_SURFACE,
                                                          index % EDGES_PER_SURFACE,
                                                          edge);
        CAPTURE(index);
        REQUIRE(record.Identity.W == (isValid == true ? 1U : 0U));
        if (isValid == false)
        {
            continue;
        }
        ++valid;
        CHECK(record.Identity.X == edge.Index);
        CHECK(record.Identity.Y == edge.BoundaryId);
        CHECK(record.Identity.Z == static_cast<uint32>(edge.SourceId));
        CHECK(record.PointAndBoundaryLocal.W == edge.BoundaryLocal);
        CHECK(record.TangentAndCountWorld.W ==
              static_cast<float32>(renderer::GetAnalyticEdgeCount(bench.Surfaces[edge.Index])));
        CheckNear(record.PointAndBoundaryLocal, edge.PointWorld);
        CheckNear(record.TangentAndCountWorld, edge.TangentWorld);
        CheckNear(record.OpaqueSideWorld, edge.OpaqueSideWorld);
    }
    CHECK(valid > 0);
}
struct CellSummary final
{
    uint32 Open = 0;
    uint32 Blocked = 0;
    uint32 BlockedLegs = 0;
};
CellSummary CheckCells(testing::RecordRun& inoutRun, const DetectorBench& bench)
{
    Array<CellRecord> records;
    REQUIRE(records.TryResize(CELL_COUNT) == true);
    inoutRun.Read(inoutRun.FindRecordResource({ .WorkItemCount = CELL_COUNT }),
                  BorrowedView<CellRecord>{records.GetData(), records.GetSize()});
    const BorrowedView<const renderer::AnalyticSurface> surfaces{bench.Surfaces.GetData(), bench.SurfaceCount};
    const format::PlanarMaskBoundaries boundaries = format::GetPlanarMaskBoundaries(bench.Surfaces[0].Mask);
    const math::Vector3d lightWorld = ToDouble(bench.Light.Position);
    CellSummary summary;
    for (uint32 cell = 0; cell < CELL_COUNT; ++cell)
    {
        const CellRecord& record = records[cell];
        CAPTURE(cell);
        // The detector's frame: footprint, and both inverse mappings back to this cell.
        const renderer::VirtualDetectorFootprint footprint =
            renderer::GetVirtualDetectorCellFootprint(bench.Detector, cell);
        CheckNear(record.CenterAndAreaWorld, footprint.CenterWorld);
        CheckNear(record.HalfAxisXAndWindowX, footprint.HalfAxisXWorld);
        CheckNear(record.HalfAxisYAndWindowY, footprint.HalfAxisYWorld);
        CHECK(math::Abs(static_cast<float64>(record.CenterAndAreaWorld.W) - footprint.AreaWorld) < TOLERANCE_WORLD);
        CHECK(record.Mapping.X == cell);
        CHECK(record.Mapping.Y == cell);
        // Membership over a sweep of the mask's local x.
        if (cell < boundaries.Count)
        {
            CHECK(record.LocalAndSweep.W == boundaries.ValuesLocal[cell]);
            CHECK(record.Mapping.W == 0);
        }
        CHECK(record.Mapping.W ==
              (format::IsPlanarMaskOpen(boundaries, static_cast<float64>(record.LocalAndSweep.W)) == true ? 1U : 0U));
        // The closest hit of the recorded segment, which the CPU traces from the same words.
        renderer::AnalyticSurfaceHit hit;
        const bool isHit = renderer::TryTraceAnalyticSurfaces(surfaces,
                                                              GetVector(record.OriginAndMinimumWorld),
                                                              GetVector(record.DirectionAndMaximumWorld),
                                                              static_cast<float64>(record.OriginAndMinimumWorld.W),
                                                              static_cast<float64>(record.DirectionAndMaximumWorld.W),
                                                              hit);
        REQUIRE(record.Closest.X == (isHit == true ? QUERY_SURFACE : QUERY_MISS));
        CHECK(record.Blocked.X == record.Closest.X);
        if (isHit == true)
        {
            CHECK(record.Closest.Y == static_cast<uint32>(bench.Surfaces[hit.Index].Kind));
            CHECK(record.Closest.Z == static_cast<uint32>(hit.SourceId));
            CHECK(record.Closest.W == (hit.IsFrontFace == true ? 1U : 0U));
            CHECK(math::Abs(static_cast<float64>(record.LocalAndSweep.Z) - hit.DistanceWorld) < TOLERANCE_WORLD);
            CHECK(record.Blocked.W == 1);
            if (hit.Index == 0)
            {
                CHECK(format::IsPlanarMaskOpen(boundaries, static_cast<float64>(record.LocalAndSweep.X)) == false);
            }
        }
        // Screens alone: naming an edge that the segment does not end on opens nothing.
        const bool isScreened = IsBlocked(bench, footprint.CenterWorld, lightWorld, nullptr);
        CHECK(record.Blocked.Y == (isScreened == true ? 1U : 0U));
        CHECK(record.Blocked.Z == record.Blocked.Y);
        summary.Open += isScreened == true ? 0 : 1;
        summary.Blocked += isScreened == true ? 1 : 0;
        for (uint32 index = 0; index < renderer::GetAnalyticEdgeCount(bench.Surfaces[0]); ++index)
        {
            renderer::AnalyticEdge edge;
            REQUIRE(renderer::TryGetAnalyticEdge(surfaces, 0, index, edge) == true);
            const math::Vector3d middleWorld = (lightWorld + footprint.CenterWorld) * 0.5;
            const math::Vector3d pointWorld =
                edge.PointWorld + edge.TangentWorld * math::Dot(middleWorld - edge.PointWorld, edge.TangentWorld);
            const uint32 legs = (record.Mapping.Z >> (2 * index)) & 3U;
            const uint32 expected = (IsBlocked(bench, lightWorld, pointWorld, &edge) == true ? 1U : 0U) |
                                    (IsBlocked(bench, pointWorld, footprint.CenterWorld, &edge) == true ? 2U : 0U);
            CAPTURE(index);
            CHECK(legs == expected);
            summary.BlockedLegs += expected != 0 ? 1 : 0;
        }
    }
    return summary;
}
void MakeRow(DetectorBench& outBench)
{
    outBench.Light.Kind = renderer::LightKind::Point;
    outBench.Light.Position = {0, 0.02F, 0.5F};
    outBench.Detector.Columns = CELL_COUNT;
    outBench.Detector.WidthWorld = 0.9F;
    outBench.Detector.HeightWorld = 0.05F;
}
} // namespace

TEST_CASE("A graph of its own reads the same planar mask and detector frame as the CPU",
          "[render-graph][gpu][planar-mask][reference-compute]")
{
    testing::RecordRun run;
    run.Open(MASK_PACKAGE);
    uint64 revision = 1;
    const auto draw = [&run, &revision](DetectorBench& inoutBench) {
        const renderer::SceneShaderInputs& inputs = inoutBench.MakeInputs();
        run.Draw({{inoutBench.Meshes.GetData(), inoutBench.MeshCount},
                  {inoutBench.Items.GetData(), inoutBench.MeshCount},
                  &inputs,
                  revision++});
        CheckEdges(run, inoutBench);
        return CheckCells(run, inoutBench);
    };
    for (const renderer::PlanarMask& mask :
         {testing::BENCH_KNIFE_EDGE, testing::BENCH_SINGLE_SLIT, testing::BENCH_DOUBLE_SLIT})
    {
        CAPTURE(mask.OpeningCount, mask.Flags);
        DetectorBench bench;
        MakeRow(bench);
        bench.AddMask(mask, {});
        const CellSummary straight = draw(bench);
        CHECK(straight.Open > 0);
        CHECK(straight.Blocked > 0);
        CHECK(straight.BlockedLegs == 0);
        testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
        const CellSummary skewed = draw(bench);
        CHECK(skewed.Open == straight.Open);
    }
    for (const bool isCut : {false, true})
    {
        CAPTURE(isCut);
        renderer::PlanarMask evaluated;
        REQUIRE(ludus::testing::screens::BuildDoubleSlit(isCut, evaluated) == true);
        DetectorBench straight;
        MakeRow(straight);
        straight.AddMask(evaluated, {});
        const CellSummary summary = draw(straight);
        CHECK(summary.Open > 0);
        CHECK(summary.Blocked > 0);
        CHECK(summary.BlockedLegs == 0);
        // An unrelated half-plane behind the mask blocks some receiver legs, and a mirrored, stretched mask keeps its
        // openings (the double slit is symmetric).
        DetectorBench bench;
        MakeRow(bench);
        bench.AddMask(evaluated, {{{-1, 0, 0}, {0, 3, 0}, {0, 0, 1}}, {}});
        bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {0.15F, 0, -0.5F}});
        testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
        CHECK(draw(bench).BlockedLegs > 0);
    }
}
