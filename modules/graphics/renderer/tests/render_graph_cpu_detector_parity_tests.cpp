// The unchanged Virtual detector template (float32 UTD, issue 3689) executed by the CPU render-graph executor and by
// the selected device from one set of shader sources, and both against the independent binary64 reference.
//
// Comparison contract, for each scenario of virtual_detector_scenarios.h:
//
// * Raw cells of either execution meet the reference tolerances of CheckDetectorCells.
// * A raw sample has the same status in both executions, except that the binary32 phase bound of a sample at its limit
//   may admit it in one of them only.
// * Samples that both executions measured differ by less than DETECTOR_FIELD_TOLERANCE in the total field.
// * Shadow boundary: rounding may put a sample on different sides, where the direct and the diffracted field exchange
//   the same share. The diffracted field is compared where both executions agree that the direct path is visible or
//   not.
// * One host reproduces every byte of the raw buffers and the picture for any number of workers and in every frame.
//
// This shows that the CPU executor preserves the authored algorithm. It does not replace the reference: both executions
// run the same shader, so an error in the shader appears in both.
#include "cpu_graph_capture.h"
#include "graph_frame_timing.h"
#include "render_graph_record_run.h"
#include "virtual_detector_scenarios.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace cpu_tests = ludus::graphics::render_graph_cpu::tests;

constexpr uint32 STATUS_MASK = LUDUS_DETECTOR_HEADER_STATUS_MASK << LUDUS_DETECTOR_HEADER_STATUS_SHIFT;

/// One raw sample, as main_shaders/detector_records.luslh lays it out.
struct DetectorSampleRecord final
{
    float32 Field[2];
    float32 DiffractedField[2];
    uint32 Header[4];

    [[nodiscard]] uint32 GetStatus() const
    {
        return (Header[0] & STATUS_MASK) >> LUDUS_DETECTOR_HEADER_STATUS_SHIFT;
    }
};
static_assert(sizeof(DetectorSampleRecord) == LUDUS_DETECTOR_SAMPLE_BYTES);

/// Raw buffers and picture of one execution, up to the bench's last sample and one cell past its last one.
struct DetectorOutput final
{
    Array<DetectorSampleRecord> Samples;
    Array<DetectorCellBytes> Cells;
    Array<uint8> Colors;
};

/// Copy the last frame of a capture. The whole buffers come back, so equal bytes include unused records.
[[nodiscard]] DetectorOutput ReadCapture(const CpuGraphCapture& capture)
{
    return
    {
        .Samples = capture.Read<DetectorSampleRecord>(capture.FindResource("/samples")),
        .Cells = capture.Read<DetectorCellBytes>(capture.FindResource("/cells")),
        .Colors = capture.Read<uint8>(capture.FindResource("/color")),
    };
}

[[nodiscard]] bool AreOutputsEqual(const DetectorOutput& first, const DetectorOutput& second)
{
    return first.Samples.GetSize() == second.Samples.GetSize() && first.Cells.GetSize() == second.Cells.GetSize() &&
           std::memcmp(first.Samples.GetData(),
                       second.Samples.GetData(),
                       first.Samples.GetSize() * sizeof(DetectorSampleRecord)) == 0 &&
           std::memcmp(first.Cells.GetData(),
                       second.Cells.GetData(),
                       first.Cells.GetSize() * sizeof(DetectorCellBytes)) == 0 &&
           cpu_tests::AreEqual(first.Colors, second.Colors) == true;
}

[[nodiscard]] renderer::RenderGraphSceneDescription DescribeBench(DetectorBench& inoutBench, uint64 revision)
{
    renderer::RenderGraphSceneDescription description = inoutBench.Describe();
    description.SourceGeneration = revision;
    return description;
}

[[nodiscard]] renderer::ViewDescription MakeInspectionCamera()
{
    renderer::ViewDescription camera;
    camera.OrthographicCamera = true;
    return camera;
}
} // namespace

TEST_CASE("The unchanged UTD detector graph matches the binary64 reference on the CPU",
          "[render-graph][render-graph-cpu][cpu-parity][host]")
{
    CpuGraphCapture capture("virtual_detector");
    threading::JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = 3 }) == threading::JobStatus::Ok);
    OutputDigest samples;
    OutputDigest cells;
    OutputDigest colors;
    uint64 revision = DETECTOR_FIRST_REVISION;
    for (uint8 index = 0; index < static_cast<uint8>(DetectorScenario::Count); ++index)
    {
        const DetectorScenario scenario = static_cast<DetectorScenario>(index);
        CAPTURE(index);
        DetectorBench bench;
        MakeDetectorScenario(scenario, bench);
        capture.Prepare(DescribeBench(bench, revision), MakeInspectionCamera());
        capture.Execute();
        const DetectorOutput output = ReadCapture(capture);
        const DetectorSummary summary =
            CheckDetectorCells({output.Cells.GetData(), output.Cells.GetSize()}, bench, revision);
        CheckDetectorSummary(scenario, summary, bench);
        samples.Add(output.Samples);
        cells.Add(output.Cells);
        colors.Add(output.Colors);
        capture.Execute(&jobs);
        CHECK(AreOutputsEqual(ReadCapture(capture), output) == true);
        ++revision;
    }
    samples.Report("detector samples");
    cells.Report("detector cells");
    colors.Report("detector colors");
}

// The Direct3D 12 profile cannot cook this graph: its passes share packed Buffers, not one ordered structured record.
#if defined(LUDUS_CPU_PARITY_DETECTOR_DIRECTORY)
namespace
{
constexpr RecordPackage DETECTOR_PACKAGE =
{
    .Directory = LUDUS_CPU_PARITY_DETECTOR_DIRECTORY,
    .File = "cpu_parity_detector.lurgrt",
};
struct SampleComparison final
{
    uint32 ComparedCount = 0;           ///< Samples that both executions measured.
    uint32 StatusDifferences = 0;       ///< Different statuses that the phase bound does not explain.
    uint32 PhaseBoundDifferences = 0;   ///< Samples at the binary32 phase bound that one execution admitted.
    uint32 ShadowSideDifferences = 0;   ///< Samples on different sides of a shadow boundary.
    float64 MaximumFieldError = 0;      ///< Largest distance of the total fields.
    float64 MaximumDiffractedError = 0; ///< Largest distance of the diffracted fields on equal sides.
};

[[nodiscard]] float64 GetDistance(const float32 (&first)[2], const float32 (&second)[2])
{
    return MeasureFieldDistance({static_cast<float64>(first[0]), static_cast<float64>(first[1])},
                                {static_cast<float64>(second[0]), static_cast<float64>(second[1])});
}

void CompareSamples(const Array<DetectorSampleRecord>& cpuSamples,
                    const Array<DetectorSampleRecord>& gpuSamples,
                    SampleComparison& inoutResult)
{
    REQUIRE(cpuSamples.GetSize() == gpuSamples.GetSize());
    for (usize index = 0; index < cpuSamples.GetSize(); ++index)
    {
        const DetectorSampleRecord& first = cpuSamples[index];
        const DetectorSampleRecord& second = gpuSamples[index];
        if (first.GetStatus() != second.GetStatus())
        {
            const bool isAtPhaseBound = first.GetStatus() == LUDUS_DETECTOR_STATUS_PHASE_PRECISION ||
                                        second.GetStatus() == LUDUS_DETECTOR_STATUS_PHASE_PRECISION;
            inoutResult.PhaseBoundDifferences += isAtPhaseBound == true ? 1U : 0U;
            inoutResult.StatusDifferences += isAtPhaseBound == true ? 0U : 1U;
            continue;
        }
        if (first.GetStatus() != LUDUS_DETECTOR_STATUS_MEASURED)
        {
            continue;
        }
        ++inoutResult.ComparedCount;
        inoutResult.MaximumFieldError =
            math::Max(inoutResult.MaximumFieldError, GetDistance(first.Field, second.Field));
        if (((first.Header[0] ^ second.Header[0]) & LUDUS_DETECTOR_HEADER_DIRECT) != 0)
        {
            ++inoutResult.ShadowSideDifferences;
            continue;
        }
        inoutResult.MaximumDiffractedError =
            math::Max(inoutResult.MaximumDiffractedError, GetDistance(first.DiffractedField, second.DiffractedField));
    }
}

[[nodiscard]] usize GetSampleCount(const DetectorBench& bench)
{
    const renderer::VirtualDetector& detector = bench.Detector;
    return usize{detector.Columns} * detector.Rows * detector.FootprintSamples * detector.FootprintSamples;
}

[[nodiscard]] DetectorOutput DrawOnGpu(RecordRun& inoutRun, DetectorBench& inoutBench, uint64 revision)
{
    const renderer::SceneShaderInputs& inputs = inoutBench.MakeInputs();
    inoutRun.Draw({{inoutBench.Meshes.GetData(), inoutBench.MeshCount},
                   {inoutBench.Items.GetData(), inoutBench.MeshCount},
                   &inputs,
                   revision});
    DetectorOutput output;
    REQUIRE(output.Samples.TryResize(GetSampleCount(inoutBench)) == true);
    REQUIRE(output.Cells.TryResize(usize{inoutBench.Detector.Columns} * inoutBench.Detector.Rows + 1) == true);
    inoutRun.Read(inoutRun.FindRecordResource({ .WorkItemCount = LUDUS_DETECTOR_MAX_SAMPLES }),
                  BorrowedView<DetectorSampleRecord>{output.Samples.GetData(), output.Samples.GetSize()});
    // The resolve pass binds the samples before its cells.
    inoutRun.Read(inoutRun.FindRecordResource({ .WorkItemCount = LUDUS_DETECTOR_MAX_CELLS, .IsSecondBuffer = true }),
                  BorrowedView<DetectorCellBytes>{output.Cells.GetData(), output.Cells.GetSize()});
    output.Colors = inoutRun.ReadColor();
    return output;
}

/// Copy the first records of a buffer.
template <typename Record>
[[nodiscard]] Array<Record> TakeFirst(const Array<Record>& records, usize count)
{
    Array<Record> first;
    REQUIRE(count <= records.GetSize());
    for (usize index = 0; index < count; ++index)
    {
        REQUIRE(first.TryAdd(records[index]) == true);
    }
    return first;
}
} // namespace

TEST_CASE("The unchanged UTD detector graph preserves its raw records between the CPU and the GPU",
          "[render-graph][render-graph-cpu][gpu][virtual-detector][cpu-parity]")
{
    RecordRun run;
    run.Open(DETECTOR_PACKAGE);
    CpuGraphCapture capture("virtual_detector");
    SampleComparison comparison;
    uint32 maximumColorDifference = 0;
    uint64 revision = DETECTOR_FIRST_REVISION;
    for (uint8 index = 0; index < static_cast<uint8>(DetectorScenario::Count); ++index)
    {
        CAPTURE(index);
        DetectorBench bench;
        MakeDetectorScenario(static_cast<DetectorScenario>(index), bench);
        const DetectorOutput gpuOutput = DrawOnGpu(run, bench, revision);
        static_cast<void>(CheckDetectorCells({gpuOutput.Cells.GetData(), gpuOutput.Cells.GetSize()}, bench, revision));
        capture.Prepare(DescribeBench(bench, revision), MakeInspectionCamera());
        capture.Execute();
        const DetectorOutput cpuOutput = ReadCapture(capture);
        CompareSamples(TakeFirst(cpuOutput.Samples, GetSampleCount(bench)), gpuOutput.Samples, comparison);
        for (usize byte = 0; byte < cpuOutput.Colors.GetSize(); ++byte)
        {
            const uint32 first = cpuOutput.Colors[byte];
            const uint32 second = gpuOutput.Colors[byte];
            maximumColorDifference =
                math::Max(maximumColorDifference, first > second ? first - second : second - first);
        }
        ++revision;
    }
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(run.GetDevice(), information) == rhi::DeviceStatus::Ready);
    WARN("adapter=" << information.Adapter.Name.GetData() << " compared_samples=" << comparison.ComparedCount
                    << " status_differences=" << comparison.StatusDifferences
                    << " phase_bound_differences=" << comparison.PhaseBoundDifferences << " shadow_side_differences="
                    << comparison.ShadowSideDifferences << " maximum_field_error=" << comparison.MaximumFieldError
                    << " maximum_diffracted_error=" << comparison.MaximumDiffractedError
                    << " maximum_color_difference=" << maximumColorDifference);
    CHECK(comparison.ComparedCount > 1000);
    CHECK(comparison.StatusDifferences == 0);
    CHECK(comparison.MaximumFieldError < DETECTOR_FIELD_TOLERANCE);
    CHECK(comparison.MaximumDiffractedError < DETECTOR_FIELD_TOLERANCE);
}

TEST_CASE("Measure the UTD detector graph on the CPU and the GPU", "[.][cpu-timing]")
{
    RecordPackage package = DETECTOR_PACKAGE;
    package.HasGpuTiming = true;
    RecordRun run;
    run.Open(package);
    DetectorBench bench;
    MakeDetectorScenario(DetectorScenario::SkewedPlaneWave, bench);
    static_cast<void>(DrawOnGpu(run, bench, DETECTOR_FIRST_REVISION));
    const float64 gpuMilliseconds = MeasureGpuFrames(run.GetDevice(), [&run] { run.Render(); });
    CpuGraphCapture capture("virtual_detector");
    capture.Prepare(DescribeBench(bench, DETECTOR_FIRST_REVISION), MakeInspectionCamera());
    ReportFrameTimes("virtual detector, 48x6 cells, 3x3 samples", run.GetDevice(), gpuMilliseconds, capture);
}
#endif
