// Persistent history of the unchanged compute ray tracing template on the CPU render-graph executor and on the selected
// device: the primary hit records of the last frame and the raw accumulation of several frames.
//
// Both executions draw the same random numbers, because the generator works in integers. Comparison contract:
//
// * Every record holds the same jitter bits and sample index in both executions.
// * Edge rule: a ray that passes a triangle edge within the rounding of two compilers may name another triangle. The
//   comparison counts these pixels, admits EDGE_PIXEL_SHARE of the image and compares no geometry or radiance there.
// * Elsewhere distances and barycentric coordinates differ by at most HIT_TOLERANCE, and the accumulated sums by at
//   most RADIANCE_TOLERANCE of the brightest pixel per frame.
#include "cpu_graph_capture.h"
#include "render_graph_record_run.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstring>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

constexpr uint32 PIXEL_COUNT = RECORD_RUN_WIDTH * RECORD_RUN_HEIGHT;
constexpr uint32 FRAME_COUNT = 4;
constexpr uint64 REVISION = 11;
constexpr uint32 SHADE_PASS = 1;

/// The words of one primary hit record (primary_hit_record.slang).
struct HitRecord final
{
    uint32 TriangleTag;
    float32 DistanceWorld;
    float32 Barycentrics[2];
    uint32 JitterBits[2];
    uint32 SampleIndex;
    uint32 Flags;
};

/// A floor seen from above, a blocker over its left quarter and a sun that throws the blocker's shadow onto the floor.
/// The floor ends before the right side of the image, whose pixels miss.
struct HistoryScene final
{
    static constexpr usize CORNERS = 4;
    static constexpr usize INDICES = 6;
    using Quad = StaticArray<math::Vector3, CORNERS>;
    StaticArray<Quad, 2> Quads{{Quad{{{-1, -1, 0}, {0.5F, -1, 0}, {0.5F, 1, 0}, {-1, 1, 0}}},
                                Quad{{{-1, -2, 1}, {-0.5F, -2, 1}, {-0.5F, 2, 1}, {-1, 2, 1}}}}};
    StaticArray<uint32, INDICES> Indices{{0, 1, 2, 0, 2, 3}};
    uint32 MaterialIndex = 0;
    renderer::SceneShaderMaterial Material;
    StaticArray<renderer::RenderGraphMesh, 2> Meshes{};
    StaticArray<renderer::RenderGraphItem, 2> Items{};
    renderer::DirectLight Sun;
    renderer::ViewDescription Camera;
    renderer::SceneShaderInputs Inputs;

    HistoryScene()
    {
        constexpr float32 EYE_Z_WORLD = 4;
        constexpr float32 DEPTH_RANGE_WORLD = 8;
        for (uint32 item = 0; item < 2; ++item)
        {
            Meshes[item].Geometry = {Quads[item].GetData(), CORNERS, Indices.GetData(), INDICES};
            Meshes[item].MaterialBindings = {&MaterialIndex, 1};
            Items[item].SourceId = item + 1;
            Items[item].MeshIndex = item;
        }
        Material.BaseColor = {0.5F, 0.25F, 0.125F};
        Sun.SourceId = 3;
        Sun.Intensity = 2;
        Sun.Direction = {1, 0, -1};
        Camera.OrthographicCamera = true;
        Camera.CameraPosition = {0, 0, EYE_Z_WORLD};
        Camera.WorldToClip.Columns[2] = {0, 0, -1 / DEPTH_RANGE_WORLD, 0};
        Camera.WorldToClip.Columns[3] = {0, 0, EYE_Z_WORLD / DEPTH_RANGE_WORLD, 1};
        Inputs.Materials = {&Material, 1};
        Inputs.Lights = {&Sun, 1};
        Inputs.Environment = {0.125F, 0.25F, 0.5F};
    }
    HistoryScene(const HistoryScene&) = delete;
    HistoryScene& operator=(const HistoryScene&) = delete;
};

/// Raw history of a capture after FRAME_COUNT frames.
struct HistoryOutput final
{
    Array<HitRecord> Records;
    Array<math::Vector4> Accumulation;
};

[[nodiscard]] HistoryOutput DrawOnCpu(const HistoryScene& scene, threading::JobSystem* jobSystemOrNull)
{
    CpuGraphCapture capture("compute_ray_tracing");
    renderer::RenderGraphSceneDescription description;
    description.Meshes = {scene.Meshes.GetData(), scene.Meshes.GetSize()};
    description.Items = {scene.Items.GetData(), scene.Items.GetSize()};
    description.Inputs = scene.Inputs;
    description.HasMaterialInterface = true;
    description.SourceGeneration = REVISION;
    capture.Prepare(description, scene.Camera);
    for (uint32 frame = 0; frame < FRAME_COUNT; ++frame)
    {
        capture.Execute(jobSystemOrNull);
    }
    HistoryOutput output
    {
        .Records = capture.Read<HitRecord>(capture.FindResource("/hits")),
        .Accumulation = capture.ReadAccumulation(SHADE_PASS),
    };
    REQUIRE(output.Records.GetSize() == PIXEL_COUNT);
    REQUIRE(output.Accumulation.GetSize() == usize{PIXEL_COUNT} * renderer::RENDER_GRAPH_ACCUMULATION_WORDS);
    return output;
}
} // namespace

TEST_CASE("Hit records and accumulated history of the unchanged graph repeat on one host",
          "[render-graph][render-graph-cpu][cpu-parity][host]")
{
    const HistoryScene scene;
    const HistoryOutput output = DrawOnCpu(scene, nullptr);
    uint32 wrongCounts = 0;
    for (uint32 pixel = 0; pixel < PIXEL_COUNT; ++pixel)
    {
        const math::Vector4& sum = output.Accumulation[usize{pixel} * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
        wrongCounts += std::bit_cast<uint32>(sum.W) == FRAME_COUNT ? 0U : 1U;
    }
    CHECK(wrongCounts == 0);
    OutputDigest records;
    records.Add(output.Records);
    records.Report("hit records");
    OutputDigest accumulation;
    accumulation.Add(output.Accumulation);
    accumulation.Report("accumulation");

    threading::JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = 3 }) == threading::JobStatus::Ok);
    const HistoryOutput parallel = DrawOnCpu(scene, &jobs);
    CHECK(std::memcmp(parallel.Records.GetData(), output.Records.GetData(), PIXEL_COUNT * sizeof(HitRecord)) == 0);
    CHECK(std::memcmp(parallel.Accumulation.GetData(),
                      output.Accumulation.GetData(),
                      output.Accumulation.GetSize() * sizeof(math::Vector4)) == 0);
}

// The Direct3D 12 profile cannot cook this graph: its passes share a packed Buffer, not one ordered structured record.
#if defined(LUDUS_CPU_PARITY_HISTORY_DIRECTORY)
namespace
{
constexpr float64 HIT_TOLERANCE = 1e-5;
constexpr float64 RADIANCE_TOLERANCE = 1e-5;
constexpr float64 EDGE_PIXEL_SHARE = 0.005;

struct HistoryComparison final
{
    uint32 EdgePixels = 0;         ///< Pixels whose rays name different triangles.
    uint32 RecordDifferences = 0;  ///< Records with other jitter bits, sample index or flags.
    uint32 HitCount = 0;           ///< Compared records that hold a hit.
    float64 MaximumHitError = 0;   ///< Largest distance or barycentric difference.
    uint32 CountDifferences = 0;   ///< Accumulations with a different or wrong number of samples.
    float64 MaximumMeanError = 0;  ///< Largest difference of the mean radiance.
    float64 BrightestRadiance = 0; ///< Largest mean radiance, which scales the tolerance.
};

[[nodiscard]] HistoryComparison CompareHistory(const Array<HitRecord>& cpuRecords,
                                               const Array<HitRecord>& gpuRecords,
                                               const Array<math::Vector4>& cpuHistory,
                                               const Array<math::Vector4>& gpuHistory)
{
    HistoryComparison result;
    for (uint32 pixel = 0; pixel < PIXEL_COUNT; ++pixel)
    {
        const HitRecord& first = cpuRecords[pixel];
        const HitRecord& second = gpuRecords[pixel];
        const bool hasEqualSample = first.JitterBits[0] == second.JitterBits[0] &&
                                    first.JitterBits[1] == second.JitterBits[1] &&
                                    first.SampleIndex == second.SampleIndex && first.Flags == second.Flags;
        result.RecordDifferences += hasEqualSample == true ? 0U : 1U;
        const math::Vector4& cpuSum = cpuHistory[usize{pixel} * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
        const math::Vector4& gpuSum = gpuHistory[usize{pixel} * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
        const bool hasEveryFrame =
            std::bit_cast<uint32>(cpuSum.W) == FRAME_COUNT && std::bit_cast<uint32>(gpuSum.W) == FRAME_COUNT;
        result.CountDifferences += hasEveryFrame == true ? 0U : 1U;
        if (first.TriangleTag != second.TriangleTag)
        {
            ++result.EdgePixels;
            continue;
        }
        if (first.TriangleTag != 0)
        {
            ++result.HitCount;
            const float32 differences[] = {first.DistanceWorld - second.DistanceWorld,
                                           first.Barycentrics[0] - second.Barycentrics[0],
                                           first.Barycentrics[1] - second.Barycentrics[1]};
            for (const float32 difference : differences)
            {
                result.MaximumHitError = math::Max(result.MaximumHitError, static_cast<float64>(math::Abs(difference)));
            }
        }
        const float32 cpuChannels[] = {cpuSum.X, cpuSum.Y, cpuSum.Z};
        const float32 gpuChannels[] = {gpuSum.X, gpuSum.Y, gpuSum.Z};
        for (usize channel = 0; channel < 3; ++channel)
        {
            const float64 cpuMean = static_cast<float64>(cpuChannels[channel]) / FRAME_COUNT;
            const float64 gpuMean = static_cast<float64>(gpuChannels[channel]) / FRAME_COUNT;
            result.BrightestRadiance = math::Max(result.BrightestRadiance, cpuMean);
            result.MaximumMeanError = math::Max(result.MaximumMeanError, math::Abs(cpuMean - gpuMean));
        }
    }
    return result;
}
} // namespace

TEST_CASE("Hit records and accumulated history match between the CPU and the GPU",
          "[render-graph][render-graph-cpu][gpu][cpu-parity][history]")
{
    const HistoryScene scene;
    RecordRun run;
    run.Open({ .Directory = LUDUS_CPU_PARITY_HISTORY_DIRECTORY, .File = "cpu_parity_history.lurgrt" });
    run.Draw(
    {
        .Meshes = {scene.Meshes.GetData(), scene.Meshes.GetSize()},
        .Items = {scene.Items.GetData(), scene.Items.GetSize()},
        .Inputs = &scene.Inputs,
        .Revision = REVISION,
        .CameraOrNull = &scene.Camera,
    });
    for (uint32 frame = 1; frame < FRAME_COUNT; ++frame)
    {
        run.Render();
    }
    Array<HitRecord> gpuRecords;
    REQUIRE(gpuRecords.TryResize(PIXEL_COUNT) == true);
    run.Read(run.FindRecordResource({}), BorrowedView<HitRecord>{gpuRecords.GetData(), gpuRecords.GetSize()});
    const HistoryOutput cpuOutput = DrawOnCpu(scene, nullptr);
    const HistoryComparison comparison =
        CompareHistory(cpuOutput.Records, gpuRecords, cpuOutput.Accumulation, run.ReadAccumulation(SHADE_PASS));
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(run.GetDevice(), information) == rhi::DeviceStatus::Ready);
    WARN("adapter=" << information.Adapter.Name.GetData() << " frames=" << FRAME_COUNT
                    << " hits=" << comparison.HitCount << " edge_pixels=" << comparison.EdgePixels
                    << " record_differences=" << comparison.RecordDifferences << " count_differences="
                    << comparison.CountDifferences << " maximum_hit_error=" << comparison.MaximumHitError
                    << " maximum_mean_error=" << comparison.MaximumMeanError
                    << " brightest_radiance=" << comparison.BrightestRadiance);
    CHECK(comparison.HitCount > PIXEL_COUNT / 2);
    CHECK(comparison.BrightestRadiance > 0.1);
    CHECK(comparison.RecordDifferences == 0);
    CHECK(comparison.CountDifferences == 0);
    CHECK(comparison.EdgePixels <= EDGE_PIXEL_SHARE * PIXEL_COUNT);
    CHECK(comparison.MaximumHitError <= HIT_TOLERANCE);
    CHECK(comparison.MaximumMeanError <= RADIANCE_TOLERANCE * comparison.BrightestRadiance);
}
#endif
