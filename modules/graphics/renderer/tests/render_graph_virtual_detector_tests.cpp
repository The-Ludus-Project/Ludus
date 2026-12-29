// The Virtual detector template (issue 3689) on the GPU against its binary64 CPU reference: raw cell records of several
// benches, and the same records from another inspection camera.

#include "../src/internal/reference_data.h"
#include "render_graph_record_run.h"
#include "virtual_detector_bench.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace testing = ludus::graphics::renderer::testing;
using renderer::AnalyticSurfaceKind;
using renderer::VirtualDetectorCell;
using renderer::VirtualDetectorRecord;
using renderer::VirtualDetectorStatus;
using testing::DetectorBench;

namespace
{
/// Largest difference of the GPU's relative field: the transition function's 5e-4 and the admitted phase rounding.
constexpr float64 FIELD_TOLERANCE = 1.5e-3;
constexpr float64 POWER_TOLERANCE = 4e-3;
constexpr float64 POSITION_TOLERANCE_WORLD = 1e-6;
/// Both halves nonzero, so both generation words are checked.
constexpr uint64 FIRST_REVISION = (uint64{3} << 32) | 5;
constexpr testing::RecordPackage DETECTOR_PACKAGE =
{
    .Directory = LUDUS_RG3_VIRTUAL_DETECTOR_TEMPLATE_DIRECTORY,
    .File = "rg2_virtual_detector_template.lurgrt",
};
struct CellBytes final
{
    StaticArray<uint8, LUDUS_DETECTOR_CELL_BYTES> Values{};
};
struct DetectorDraw final
{
    uint64 Revision = 0;
    const renderer::ViewDescription* CameraOrNull = nullptr;
};
Array<CellBytes> DrawBench(testing::RecordRun& inoutRun, DetectorBench& inoutBench, const DetectorDraw& draw)
{
    const renderer::SceneShaderInputs& inputs = inoutBench.MakeInputs();
    inoutRun.Draw({{inoutBench.Meshes.GetData(), inoutBench.MeshCount},
                   {inoutBench.Items.GetData(), inoutBench.MeshCount},
                   &inputs,
                   draw.Revision,
                   draw.CameraOrNull});
    Array<CellBytes> cells;
    // The detector's cells and the first unused one: the whole buffer exceeds one readback.
    REQUIRE(cells.TryResize(usize{inoutBench.Detector.Columns} * inoutBench.Detector.Rows + 1) == true);
    // The resolve pass is the only one with a work item per cell, and binds the samples before its cells.
    inoutRun.Read(inoutRun.FindRecordResource({ .WorkItemCount = LUDUS_DETECTOR_MAX_CELLS, .IsSecondBuffer = true }),
                  BorrowedView<CellBytes>{cells.GetData(), cells.GetSize()});
    return cells;
}
VirtualDetectorRecord Decode(const CellBytes& bytes)
{
    VirtualDetectorRecord record;
    REQUIRE(renderer::TryDecodeVirtualDetectorRecord({bytes.Values.GetData(), bytes.Values.GetSize()}, record) == true);
    return record;
}
float64 MeasureDistance(renderer::WaveField first, renderer::WaveField second)
{
    const float64 real = first.Real - second.Real;
    const float64 imaginary = first.Imaginary - second.Imaginary;
    return math::Sqrt(real * real + imaginary * imaginary);
}
struct ParitySummary final
{
    usize Measured = 0;
    usize Unresolved = 0;
    usize PrecisionLimited = 0;
};
ParitySummary CheckParity(testing::RecordRun& inoutRun, DetectorBench& inoutBench, uint64 revision)
{
    const Array<CellBytes> stored = DrawBench(inoutRun, inoutBench, { .Revision = revision });
    const Array<VirtualDetectorCell> expected = inoutBench.Measure();
    ParitySummary summary;
    for (usize index = 0; index < expected.GetSize(); ++index)
    {
        const VirtualDetectorRecord actual = Decode(stored[index]);
        const VirtualDetectorCell& cell = expected[index];
        CAPTURE(revision, index, actual.Cell.Status, cell.Status);
        CAPTURE(actual.Cell.Field.Real, actual.Cell.Field.Imaginary, cell.Field.Real, cell.Field.Imaginary);
        CHECK(actual.Response == inoutBench.Detector.Response);
        CHECK(actual.Columns == inoutBench.Detector.Columns);
        CHECK(actual.Rows == inoutBench.Detector.Rows);
        CHECK(actual.SourceGeneration == revision);
        const math::Vector3d offsetWorld = actual.Cell.PositionWorld - cell.PositionWorld;
        CHECK(math::Dot(offsetWorld, offsetWorld) < POSITION_TOLERANCE_WORLD * POSITION_TOLERANCE_WORLD);
        if (actual.Cell.Status == VirtualDetectorStatus::PhasePrecision)
        {
            CHECK(actual.Cell.RelativePower == 0);
            ++summary.PrecisionLimited;
            continue;
        }
        CHECK(actual.Cell.Status == cell.Status);
        CHECK(actual.Cell.HasBlockedPath == cell.HasBlockedPath);
        CHECK(MeasureDistance(actual.Cell.Field, cell.Field) < FIELD_TOLERANCE);
        CHECK(math::Abs(actual.Cell.RelativePower - cell.RelativePower) < POWER_TOLERANCE);
        // The two may put a sample within rounding of the shadow boundary on different sides; the total agrees.
        if (actual.Cell.IsDirectVisible == cell.IsDirectVisible)
        {
            CHECK(MeasureDistance(actual.Cell.DiffractedField, cell.DiffractedField) < FIELD_TOLERANCE);
        }
        summary.Measured += cell.Status == VirtualDetectorStatus::Measured ? 1 : 0;
        summary.Unresolved += cell.Status == VirtualDetectorStatus::Measured ? 0 : 1;
    }
    // Memory past the last cell is cleared.
    CHECK(Decode(stored[expected.GetSize()]).Cell.Status == VirtualDetectorStatus::Unwritten);
    return summary;
}
void MakeKnifeEdge(DetectorBench& outBench)
{
    constexpr uint32 COLUMNS = 48;
    constexpr uint32 ROWS = 6;
    outBench.AddSurface(AnalyticSurfaceKind::HalfPlane, {});
    outBench.Detector.Columns = COLUMNS;
    outBench.Detector.Rows = ROWS;
    outBench.Detector.WidthWorld = 1.2F;
    outBench.Detector.HeightWorld = 0.4F;
}
} // namespace

TEST_CASE("GPU virtual detector records match the CPU reference",
          "[render-graph][gpu][virtual-detector][reference-compute]")
{
    testing::RecordRun run;
    run.Open(DETECTOR_PACKAGE);
    uint64 revision = FIRST_REVISION;
    {
        // A tilted plane wave, a skewed bench and a sampled footprint.
        DetectorBench bench;
        MakeKnifeEdge(bench);
        bench.Light.Direction = {0.1F, 0.3F, -0.95F};
        bench.Detector.FootprintSamples = 3;
        bench.Detector.Response = renderer::VirtualDetectorResponse::LinearXV1;
        testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
        const ParitySummary summary = CheckParity(run, bench, revision++);
        CHECK(summary.Measured == usize{bench.Detector.Columns} * bench.Detector.Rows);
    }
    {
        DetectorBench bench;
        bench.Detector.FootprintSamples = 2;
        bench.Detector.Response = renderer::VirtualDetectorResponse::LinearXV1;
        bench.AddQuad({-0.25F, 0, 0}, {0.1F, 0, 0}, {0, 1, 0});
        CHECK(CheckParity(run, bench, revision++).Unresolved == 1);
        bench.Detector.Geometry = renderer::VirtualDetectorGeometry::BlockOnly;
        CHECK(CheckParity(run, bench, revision++).Measured == 1);
    }
    {
        // A rigid, parent-placed knife with its occupied side reversed independently of its front.
        DetectorBench bench;
        MakeKnifeEdge(bench);
        bench.Surfaces[0].ShapeToWorld.Columns[0] = {-1, 0, 0};
        bench.Light.Kind = renderer::LightKind::Point;
        bench.Light.Position = {0.02F, 0.1F, 0.8F};
        bench.Light.WavelengthWorld = bench.Detector.WavelengthWorld;
        testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
        const ParitySummary summary = CheckParity(run, bench, revision++);
        CHECK(summary.Measured == usize{bench.Detector.Columns} * bench.Detector.Rows);
    }
    {
        // A point source behind a slit.
        DetectorBench bench;
        MakeKnifeEdge(bench);
        bench.Surfaces[0].ShapeToWorld.Translation = {0.1F, 0, 0};
        bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{-1, 0, 0}, {0, -1, 0}, {0, 0, 1}}, {-0.1F, 0, 0}});
        bench.Light.Kind = renderer::LightKind::Point;
        bench.Light.Position = {0.02F, 0.1F, 0.8F};
        testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
        const ParitySummary summary = CheckParity(run, bench, revision++);
        CHECK(summary.Measured == usize{bench.Detector.Columns} * bench.Detector.Rows);
    }
    {
        // A point source behind a double slit: four edges of one planar mask, and a strip that shades the middle.
        DetectorBench bench;
        MakeKnifeEdge(bench);
        bench.SurfaceCount = 0;
        bench.AddMask(testing::BENCH_DOUBLE_SLIT, {});
        bench.Light.Kind = renderer::LightKind::Point;
        bench.Light.Position = {0.01F, 0.1F, 0.5F};
        testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
        const ParitySummary summary = CheckParity(run, bench, revision++);
        CHECK(summary.Measured == usize{bench.Detector.Columns} * bench.Detector.Rows);
        bench.Detector.FootprintSamples = 2;
        bench.Detector.Response = renderer::VirtualDetectorResponse::LinearXV1;
        CHECK(CheckParity(run, bench, revision++).Measured == summary.Measured);
    }
    for (const renderer::VirtualDetectorGeometry geometry :
         {renderer::VirtualDetectorGeometry::Reject, renderer::VirtualDetectorGeometry::BlockOnly})
    {
        // A mesh and a sphere over some of the straight and edge paths.
        DetectorBench bench;
        MakeKnifeEdge(bench);
        bench.Light.Kind = renderer::LightKind::Point;
        bench.Light.Position = {-0.2F, 0, 1};
        bench.Detector.Geometry = geometry;
        bench.AddQuad({-0.35F, 0.05F, -0.5F}, {0.03F, 0, 0}, {0, 0.03F, 0});
        bench.AddSurface(AnalyticSurfaceKind::Sphere,
                         {{{0.04F, 0, 0}, {0, 0.04F, 0}, {0, 0, 0.04F}}, {-0.3F, -0.05F, 0.2F}});
        const ParitySummary summary = CheckParity(run, bench, revision++);
        CHECK(summary.Measured > 0);
        CHECK((summary.Unresolved > 0) == (geometry == renderer::VirtualDetectorGeometry::Reject));
    }
    {
        // Two screens in a row, the second in the first edge's way to some cells, then a scene without a coherent
        // source.
        DetectorBench bench;
        MakeKnifeEdge(bench);
        bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {-0.1F, 0, -0.5F}});
        const ParitySummary partial = CheckParity(run, bench, revision++);
        CHECK(partial.Unresolved > 0);
        CHECK(partial.Measured > 0);
        bench.Light.CoherenceWidthMeters = 1;
        const ParitySummary refused = CheckParity(run, bench, revision++);
        CHECK(refused.Measured == 0);
    }
    {
        // Green light: binary32 resolves the phase only near the shadow boundary, and says so elsewhere.
        DetectorBench bench;
        MakeKnifeEdge(bench);
        bench.Detector.WavelengthWorld = 550e-9F;
        bench.Detector.WidthWorld = 0.01F;
        const ParitySummary summary = CheckParity(run, bench, revision++);
        CHECK(summary.PrecisionLimited > 0);
        CHECK(summary.Measured > 0);
    }
}

TEST_CASE("Moving the inspection camera changes no virtual detector record",
          "[render-graph][gpu][virtual-detector][reference-compute]")
{
    testing::RecordRun run;
    run.Open(DETECTOR_PACKAGE);
    DetectorBench bench;
    MakeKnifeEdge(bench);
    const Array<CellBytes> first = DrawBench(run, bench, { .Revision = FIRST_REVISION });
    renderer::ViewDescription camera;
    camera.OrthographicCamera = true;
    camera.CameraPosition = {2, 1, 3};
    camera.WorldToClip.Columns[0] = {0, 0.5F, 0, 0};
    camera.WorldToClip.Columns[1] = {-0.5F, 0, 0, 0};
    const Array<CellBytes> second = DrawBench(run, bench, { .Revision = FIRST_REVISION, .CameraOrNull = &camera });
    usize changed = 0;
    for (usize cell = 0; cell < first.GetSize(); ++cell)
    {
        for (usize byte = 0; byte < first[cell].Values.GetSize(); ++byte)
        {
            changed += first[cell].Values[byte] == second[cell].Values[byte] ? 0 : 1;
        }
    }
    CHECK(changed == 0);
    CHECK(Decode(first[0]).Cell.Status == VirtualDetectorStatus::Measured);
}
