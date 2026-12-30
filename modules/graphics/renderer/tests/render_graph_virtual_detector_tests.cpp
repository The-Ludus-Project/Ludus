// The Virtual detector template (issue 3689) on the GPU against its binary64 CPU reference: raw cell records of several
// benches, and the same records from another inspection camera.

#include "render_graph_record_run.h"
#include "virtual_detector_scenarios.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace testing = ludus::graphics::renderer::testing;
using renderer::VirtualDetectorStatus;
using testing::DetectorBench;
using testing::DetectorCellBytes;
using testing::DetectorScenario;

namespace
{
constexpr testing::RecordPackage DETECTOR_PACKAGE =
{
    .Directory = LUDUS_RG3_VIRTUAL_DETECTOR_TEMPLATE_DIRECTORY,
    .File = "rg2_virtual_detector_template.lurgrt",
};
struct DetectorDraw final
{
    uint64 Revision = 0;
    const renderer::ViewDescription* CameraOrNull = nullptr;
};
Array<DetectorCellBytes> DrawBench(testing::RecordRun& inoutRun, DetectorBench& inoutBench, const DetectorDraw& draw)
{
    const renderer::SceneShaderInputs& inputs = inoutBench.MakeInputs();
    inoutRun.Draw({{inoutBench.Meshes.GetData(), inoutBench.MeshCount},
                   {inoutBench.Items.GetData(), inoutBench.MeshCount},
                   &inputs,
                   draw.Revision,
                   draw.CameraOrNull});
    Array<DetectorCellBytes> cells;
    // The detector's cells and the first unused one: the whole buffer exceeds one readback.
    REQUIRE(cells.TryResize(usize{inoutBench.Detector.Columns} * inoutBench.Detector.Rows + 1) == true);
    // The resolve pass is the only one with a work item per cell, and binds the samples before its cells.
    inoutRun.Read(inoutRun.FindRecordResource({ .WorkItemCount = LUDUS_DETECTOR_MAX_CELLS, .IsSecondBuffer = true }),
                  BorrowedView<DetectorCellBytes>{cells.GetData(), cells.GetSize()});
    return cells;
}
} // namespace

TEST_CASE("GPU virtual detector records match the CPU reference",
          "[render-graph][gpu][virtual-detector][reference-compute]")
{
    testing::RecordRun run;
    run.Open(DETECTOR_PACKAGE);
    uint64 revision = testing::DETECTOR_FIRST_REVISION;
    for (uint8 index = 0; index < static_cast<uint8>(DetectorScenario::Count); ++index)
    {
        const DetectorScenario scenario = static_cast<DetectorScenario>(index);
        CAPTURE(index);
        DetectorBench bench;
        testing::MakeDetectorScenario(scenario, bench);
        const Array<DetectorCellBytes> cells = DrawBench(run, bench, { .Revision = revision });
        testing::CheckDetectorSummary(scenario,
                                      testing::CheckDetectorCells({cells.GetData(), cells.GetSize()}, bench, revision),
                                      bench);
        ++revision;
    }
}

TEST_CASE("Moving the inspection camera changes no virtual detector record",
          "[render-graph][gpu][virtual-detector][reference-compute]")
{
    testing::RecordRun run;
    run.Open(DETECTOR_PACKAGE);
    DetectorBench bench;
    testing::MakeKnifeEdge(bench);
    const Array<DetectorCellBytes> first = DrawBench(run, bench, { .Revision = testing::DETECTOR_FIRST_REVISION });
    renderer::ViewDescription camera;
    camera.OrthographicCamera = true;
    camera.CameraPosition = {2, 1, 3};
    camera.WorldToClip.Columns[0] = {0, 0.5F, 0, 0};
    camera.WorldToClip.Columns[1] = {-0.5F, 0, 0, 0};
    const Array<DetectorCellBytes> second =
        DrawBench(run, bench, { .Revision = testing::DETECTOR_FIRST_REVISION, .CameraOrNull = &camera });
    usize changed = 0;
    for (usize cell = 0; cell < first.GetSize(); ++cell)
    {
        for (usize byte = 0; byte < first[cell].Values.GetSize(); ++byte)
        {
            changed += first[cell].Values[byte] == second[cell].Values[byte] ? 0 : 1;
        }
    }
    CHECK(changed == 0);
    CHECK(testing::DecodeDetectorCell(first[0]).Cell.Status == VirtualDetectorStatus::Measured);
}
