// RG4b pass-merging qualification through the installed SDK, as a packaged macOS Metal app. It runs the cooked
// rg2/merge pair (an opaque pass that clears color and depth, then a transparent pass that loads both and discards
// depth at the end) and the rg2/merge_split control (a bilinear upscale samples the opaque color between two opaque
// passes; Transparent draws are admitted only in all-raster graphs, so the control draws the opaque item alone) in
// Direct, the serial OrderedGraph control and the MergedOrderedGraph candidate, all through one
// RenderGraphActivation, and:
//   - compares every export of every mode with Direct byte for byte, at two extents and across a reload staged
//     while the previous generation's frame is in flight;
//   - logs the lowering's logical-to-physical pass groups, the boundary each split pass reports (operation,
//     logical resource and plan-dump version) and the planned attachment load, store and sampled bytes;
//   - counts the physical raster operations the RHI timed in one frame of each mode, so the report is tied to
//     submitted work;
//   - alternates serial and merged frames in one process and logs GPU frame and CPU Render p50/p95 times with the
//     paired merged-minus-serial difference, and RHI logical bytes.
// See "Qualify pass merging (RG4b)" in docs/development/render-graph-pass-scheduling.md.
#include "render_graph_scratch.h"
#include "renderer_composite.h"
#include "rg4_merge_package.h"
#include "rg4_merge_split_package.h"

#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#include <cstring>
#include <new>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
namespace scratch = ludus::render_graph_scratch;
namespace composite = ludus::shaders::renderer_composite;
using Status = rhi::RasterStatus;
constexpr logging::LogCategory LOG_MERGE{"RG4b"};
/// Measured extent and its transposed resize partner; every resource of a generation takes it.
constexpr uint32 WIDTH = 1920;
constexpr uint32 HEIGHT = 1080;
constexpr usize RGBA_BYTES = 4;
constexpr uint64 TIMEOUT = 30 * time::NANOSECONDS_PER_SECOND;
constexpr float64 NANOSECONDS_PER_MICROSECOND = 1000;
constexpr usize VERTEX_COUNT = 3;
/// Opaque item and two transparent panes, one partly behind it and one in front of it.
constexpr usize ITEM_COUNT = 3;
constexpr float32 PANE_OFFSET_X = .3F;
constexpr float32 PANE_OFFSET_Z = .25F;
constexpr float32 PANE_ALPHA = .5F;
constexpr usize MODE_COUNT = 3;
constexpr usize DIRECT = 0;
constexpr usize SERIAL = 1;
constexpr usize MERGED = 2;
const StaticArray<renderer::RenderGraphExecution, MODE_COUNT> MODES{
    {renderer::RenderGraphExecution::Direct,
     renderer::RenderGraphExecution::OrderedGraph,
     renderer::RenderGraphExecution::MergedOrderedGraph}};
const StaticArray<const char*, MODE_COUNT> MODE_NAMES{{"direct", "serial", "merged"}};
/// RenderGraphPassBoundary values, in declaration order, as the log names them.
constexpr usize BOUNDARY_COUNT = 8;
const StaticArray<const char*, BOUNDARY_COUNT> BOUNDARY_NAMES{{"None",
                                                               "Merged",
                                                               "Cleared",
                                                               "FirstUse",
                                                               "MergingDisabled",
                                                               "InterveningRead",
                                                               "InterveningOperation",
                                                               "Incompatible"}};
static_assert(static_cast<usize>(renderer::RenderGraphPassBoundary::Incompatible) + 1 == BOUNDARY_COUNT,
              "name every pass boundary");
/// Exports compared per mode: the merged color, and in the split control also the upscale destination.
constexpr usize MAX_EXPORTS = 2;
/// Frames rendered and discarded per mode before timing, so pipelines and attachments are warm.
constexpr usize WARMUP_FRAMES = 16;
/// Paired serial and merged frames timed per workload, alternating which mode goes first.
constexpr usize TIMED_PAIRS = 200;
constexpr uint32 PERCENTILE_5 = 5;
constexpr uint32 PERCENTILE_50 = 50;
constexpr uint32 PERCENTILE_95 = 95;
constexpr uint32 PERCENT = 100;
/// RHI readback staging packs rows to this many bytes (RequestTextureReadback); bands must fit a slice.
constexpr usize STAGING_ROW_ALIGNMENT = 256;
constexpr usize WORKLOAD_COUNT = 2;
struct Workload final
{
    const char* Name = "";
    BorrowedView<const uint8> Package;
    /// Raster passes of the serial lowering and of the merged one.
    uint32 SerialPasses = 0;
    uint32 MergedPasses = 0;
    /// Scene items the graph covers: the opaque item first, then the transparent panes.
    usize ItemCount = 0;
};

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

bool IsWaiting(Status status) noexcept
{
    return status == Status::Pending || status == Status::NotReady;
}

template <typename Poll>
bool Wait(rhi::DeviceHandle device, const char* operation, Poll poll)
{
    const uint64 start = time::NowTicks();
    Status status = Status::Pending;
    do
    {
        static_cast<void>(rhi::PollLifetime(device));
        status = poll();
        if (status == Status::Ready)
        {
            return true;
        }
    } while (IsWaiting(status) == true && time::NowTicks() - start < TIMEOUT);
    LUDUS_LOG_ERROR(LOG_MERGE, "{} status={}", operation, static_cast<uint32>(status));
    return false;
}

float64 GetPercentile(Array<float64>& inoutSamples, uint32 percentile) noexcept
{
    if (inoutSamples.IsEmpty() == true)
    {
        return 0;
    }
    Sort(inoutSamples.GetData(), inoutSamples.GetSize(), [](float64 left, float64 right) noexcept {
        return left < right;
    });
    return inoutSamples[(inoutSamples.GetSize() - 1) * percentile / PERCENT];
}

/// Timing samples of one mode, in microseconds.
struct Samples final
{
    Array<float64> Gpu;
    Array<float64> Cpu;
};

struct Qualification final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    renderer::RenderGraphActivation Activation;
    StaticArray<math::Vector3, VERTEX_COUNT> Positions{{{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}}};
    StaticArray<uint32, VERTEX_COUNT> Indices{{0, 1, 2}};
    renderer::RenderGraphMesh Mesh;
    StaticArray<renderer::RenderGraphItem, ITEM_COUNT> Items{};
    renderer::ViewDescription Camera;
    StaticArray<uint32, MAX_EXPORTS> Exports{};
    usize ExportCount = 0;
    uint32 Width = WIDTH;
    uint32 Height = HEIGHT;
    uint64 Revision = 0;
    /// Items of the staged workload's scene, a prefix of Items.
    usize ItemCount = ITEM_COUNT;
    uint64 PeakLogical = 0;
    usize TransferBytes = 0;

    void InitializeScene() noexcept
    {
        Mesh.Geometry = {Positions.GetData(), Positions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Items[0].SourceId = 1;
        Items[0].Material.Color = {1, 0, 0, 1};
        Items[1].SourceId = 2;
        Items[1].Coverage = renderer::RenderGraphMaterial::Transparent;
        Items[1].Material.Color = {0, PANE_ALPHA, 0, PANE_ALPHA};
        Items[1].MeshToWorld.Translation.X = PANE_OFFSET_X;
        Items[1].MeshToWorld.Translation.Z = PANE_OFFSET_Z;
        Items[2].SourceId = 3;
        Items[2].Coverage = renderer::RenderGraphMaterial::Transparent;
        Items[2].Material.Color = {0, 0, PANE_ALPHA, PANE_ALPHA};
        Items[2].MeshToWorld.Translation.X = -PANE_OFFSET_X;
        Items[2].MeshToWorld.Translation.Z = -PANE_OFFSET_Z;
    }

    void SampleBytes() noexcept
    {
        rhi::AllocationTelemetry memory;
        if (rhi::GetAllocationTelemetry(Device, memory) == Status::Ready)
        {
            PeakLogical = memory.LogicalBytes > PeakLogical ? memory.LogicalBytes : PeakLogical;
        }
    }

    /// Rewrite the workload's cooked generation to the current extent and stage it.
    bool Stage(const Workload& workload) noexcept
    {
        Array<uint8> bytes;
        renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
        if (scratch::WriteScratchGeneration(workload.Package, {0, Width, Height}, bytes) == false ||
            package.Get() == nullptr ||
            package->Decode({bytes.GetData(), bytes.GetSize()}) != renderer::RenderGraphPackageStatus::Ready)
        {
            LUDUS_LOG_ERROR(LOG_MERGE, "{} could not decode the rewritten generation", workload.Name);
            return false;
        }
        const renderer::RenderGraphPlan plan = package->GetPlan();
        const usize passes = plan.Passes.GetSize();
        ItemCount = workload.ItemCount;
        ExportCount = 0;
        Exports[ExportCount++] = plan.Passes[passes - 1].Color;
        if (passes == 3)
        {
            Exports[ExportCount++] = plan.Passes[1].Color;
        }
        const Status staged = Activation.Stage(Move(package));
        SampleBytes();
        if (IsAccepted(staged) == false)
        {
            LUDUS_LOG_ERROR(LOG_MERGE, "{} stage status={}", workload.Name, static_cast<uint32>(staged));
            return false;
        }
        return true;
    }

    /// Poll until the staged generation draws the current scene revision.
    bool Publish() noexcept
    {
        ++Revision;
        const uint64 target = Activation.GetReport().CandidateGeneration;
        bool hasUpdated = false;
        return Wait(Device, "publication", [&]() {
            const Status polled = Activation.Poll();
            const renderer::RenderGraphActivationReport report = Activation.GetReport();
            if (report.Candidate == renderer::RenderGraphCandidateState::Failed ||
                report.Candidate == renderer::RenderGraphCandidateState::RestartRequired)
            {
                return report.LastFailure;
            }
            renderer::RenderGraph* graphOrNull = Activation.GetActiveOrNull();
            const bool isActive = graphOrNull != nullptr && report.ActiveGeneration == target;
            if (hasUpdated == true && isActive == true && graphOrNull->GetDrawableSceneRevision() == Revision)
            {
                return Status::Ready;
            }
            if (hasUpdated == false &&
                (report.Candidate == renderer::RenderGraphCandidateState::NeedsUpdate || isActive == true))
            {
                renderer::RenderGraphReport extraction;
                const Status updated = Activation.Update({&Mesh, 1},
                                                         {Items.GetData(), ItemCount},
                                                         {&Camera, 1},
                                                         Revision,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         extraction);
                hasUpdated = IsAccepted(updated);
                return hasUpdated == true ? Status::Pending : updated;
            }
            return IsAccepted(polled) == true ? Status::Pending : polled;
        });
    }

    bool Submit(rhi::SubmissionToken& outToken) noexcept
    {
        return rhi::SetFrameTarget(Device, Surface, { .Width = Width, .Height = Height }) == rhi::DeviceStatus::Ready &&
               IsAccepted(Activation.GetActiveOrNull()->Render(Surface, Width, Height, outToken)) == true &&
               outToken.IsNull() == false;
    }

    /// Read one completed export in row bands that fit the RHI's transfer slices.
    bool ReadExport(uint32 resource, Array<uint8>& outPixels) noexcept
    {
        const usize rowPitch = usize{Width} * RGBA_BYTES;
        const usize stagingPitch =
            (rowPitch + STAGING_ROW_ALIGNMENT - 1) / STAGING_ROW_ALIGNMENT * STAGING_ROW_ALIGNMENT;
        const uint32 bandRows = static_cast<uint32>(TransferBytes / stagingPitch);
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect = rhi::TextureAspect::Depth;
        if (bandRows == 0 || outPixels.TryResize(rowPitch * Height) == false ||
            Wait(Device,
                 "export",
                 [&] { return Activation.GetActiveOrNull()->GetExport(resource, texture, aspect); }) == false ||
            aspect != rhi::TextureAspect::Color)
        {
            return false;
        }
        for (uint32 row = 0; row < Height; row += bandRows)
        {
            const uint32 rows = Height - row < bandRows ? Height - row : bandRows;
            rhi::ReadbackTicket ticket;
            if (IsAccepted(rhi::RequestTextureReadback(Device,
                                                       texture,
                                                       { .Mip = 0, .X = 0, .Y = row, .Width = Width, .Height = rows },
                                                       rowPitch,
                                                       ticket)) == false ||
                Wait(Device,
                     "readback",
                     [&] {
                         return rhi::CopyReadback(Device,
                                                  ticket,
                                                  outPixels.GetData() + usize{row} * rowPitch,
                                                  usize{rows} * rowPitch);
                     }) == false ||
                rhi::Release(Device, ticket) != Status::Ready)
            {
                return false;
            }
        }
        return true;
    }

    /// Render one frame in a mode, wait for it and read every export.
    bool Capture(usize mode, StaticArray<Array<uint8>, MAX_EXPORTS>& outPixels) noexcept
    {
        rhi::SubmissionToken completion;
        if (Activation.SetExecution(MODES[mode]) != Status::Ready || Submit(completion) == false ||
            Wait(Device, "frame", [&] { return rhi::GetStatus(Device, completion); }) == false)
        {
            return false;
        }
        for (usize i = 0; i < ExportCount; ++i)
        {
            if (ReadExport(Exports[i], outPixels[i]) == false)
            {
                return false;
            }
        }
        SampleBytes();
        return true;
    }

    /// Count the physical raster operations the RHI timed in one frame of the current mode.
    bool CountTimedRasterPasses(uint32& outCount) noexcept
    {
        rhi::SubmissionToken completion;
        rhi::GpuPassTimings timings;
        if (rhi::ArmGpuPassTimings(Device) != Status::Ready || Submit(completion) == false ||
            Wait(Device, "frame", [&] { return rhi::GetStatus(Device, completion); }) == false ||
            Wait(Device, "pass timestamps", [&] {
                const Status status = rhi::GetGpuPassTimings(Device, timings);
                if (status != Status::Ready)
                {
                    return status;
                }
                return timings.State == rhi::GpuTimingState::Pending || timings.State == rhi::GpuTimingState::Armed
                           ? Status::Pending
                       : timings.State == rhi::GpuTimingState::Available ? Status::Ready
                                                                         : Status::Failed;
            }) == false)
        {
            return false;
        }
        outCount = 0;
        for (usize i = 0; i < timings.Count; ++i)
        {
            outCount += timings.Passes[i].Kind == rhi::GpuPassKind::Raster ? 1U : 0U;
        }
        return timings.DroppedPasses == 0;
    }

    /// Time one frame of a mode: GPU frame duration and the CPU time of Render, which includes lowering.
    bool Time(usize mode, Samples& inoutSamples) noexcept
    {
        if (Activation.SetExecution(MODES[mode]) != Status::Ready || rhi::ArmGpuTiming(Device) != Status::Ready)
        {
            return false;
        }
        rhi::SubmissionToken completion;
        const uint64 start = time::NowTicks();
        if (Submit(completion) == false)
        {
            return false;
        }
        const uint64 cpu = time::NowTicks() - start;
        rhi::GpuTiming timing;
        if (Wait(Device, "frame", [&] { return rhi::GetStatus(Device, completion); }) == false ||
            Wait(Device, "GPU timestamps", [&] {
                const Status status = rhi::GetGpuTiming(Device, timing);
                if (status != Status::Ready)
                {
                    return status;
                }
                return timing.State == rhi::GpuTimingState::Pending || timing.State == rhi::GpuTimingState::Armed
                           ? Status::Pending
                       : timing.State == rhi::GpuTimingState::Available ? Status::Ready
                                                                        : Status::Failed;
            }) == false)
        {
            return false;
        }
        return inoutSamples.Gpu.TryAdd(timing.DurationNanoseconds / NANOSECONDS_PER_MICROSECOND) == true &&
               inoutSamples.Cpu.TryAdd(static_cast<float64>(cpu) / NANOSECONDS_PER_MICROSECOND) == true;
    }
};

usize CountMismatches(const Array<uint8>& expected, const Array<uint8>& actual) noexcept
{
    if (expected.GetSize() != actual.GetSize())
    {
        return expected.GetSize() > actual.GetSize() ? expected.GetSize() : actual.GetSize();
    }
    usize mismatches = 0;
    for (usize i = 0; i < expected.GetSize(); ++i)
    {
        mismatches += expected[i] != actual[i] ? 1U : 0U;
    }
    return mismatches;
}

/// Capture every mode at the current extent and compare each export with Direct; log the lowering reports.
bool CompareModes(Qualification& inoutRun, const Workload& workload, const char* step) noexcept
{
    Qualification& run = inoutRun;
    StaticArray<StaticArray<Array<uint8>, MAX_EXPORTS>, MODE_COUNT> pixels{};
    for (usize mode = 0; mode < MODE_COUNT; ++mode)
    {
        if (run.Capture(mode, pixels[mode]) == false)
        {
            LUDUS_LOG_ERROR(LOG_MERGE, "{} {} could not capture {}", workload.Name, step, MODE_NAMES[mode]);
            return false;
        }
        if (mode == DIRECT)
        {
            continue;
        }
        usize mismatches = 0;
        for (usize i = 0; i < run.ExportCount; ++i)
        {
            mismatches += CountMismatches(pixels[DIRECT][i], pixels[mode][i]);
        }
        // Require a drawn image: the export center differs from its corner, which only the clear covers.
        const Array<uint8>& image = pixels[mode][0];
        const usize center = (usize{run.Width} * (run.Height / 2) + run.Width / 2) * RGBA_BYTES;
        const bool isDrawn = std::memcmp(image.GetData(), image.GetData() + center, RGBA_BYTES) != 0;
        const renderer::RenderGraphExecutionReport report = run.Activation.GetActiveOrNull()->GetExecutionReport();
        const uint32 expected = mode == MERGED ? workload.MergedPasses : workload.SerialPasses;
        uint32 timed = 0;
        if (run.CountTimedRasterPasses(timed) == false)
        {
            return false;
        }
        LUDUS_LOG_INFO(LOG_MERGE,
                       "parity workload={} step={} mode={} extent={}x{} exports={} mismatched_bytes={} drawn={} "
                       "physical_passes={} timed_raster_operations={} merged_passes={} planned_load_bytes={} "
                       "planned_store_bytes={} planned_sampled_bytes={}",
                       workload.Name,
                       step,
                       MODE_NAMES[mode],
                       run.Width,
                       run.Height,
                       run.ExportCount,
                       mismatches,
                       isDrawn,
                       report.RasterPasses,
                       timed,
                       report.MergedPasses,
                       report.PlannedLoadBytes,
                       report.PlannedStoreBytes,
                       report.PlannedSampledBytes);
        for (usize pass = 0; pass < report.PhysicalPassOf.GetSize() && report.PhysicalPassOf[pass] != format::ABSENT;
             ++pass)
        {
            const renderer::RenderGraphPhysicalPass& group = report.PhysicalPasses[report.PhysicalPassOf[pass]];
            LUDUS_LOG_INFO(LOG_MERGE,
                           "  pass={} name={} group={} group_passes={}..{} loads={}/{} stores={}/{} sampled_by={} "
                           "exported={} boundary={} boundary_operation={} boundary_resource={} boundary_version={}",
                           pass,
                           report.PassNames[pass].GetData(),
                           report.PhysicalPassOf[pass],
                           group.FirstPass,
                           group.LastPass,
                           static_cast<uint32>(group.ColorLoad),
                           static_cast<uint32>(group.DepthLoad),
                           static_cast<uint32>(group.ColorStore),
                           static_cast<uint32>(group.DepthStore),
                           group.SampledBy,
                           group.IsExported,
                           BOUNDARY_NAMES[static_cast<usize>(report.Boundaries[pass])],
                           report.BoundaryOperation[pass],
                           report.BoundaryResource[pass],
                           report.BoundaryVersion[pass]);
        }
        if (mismatches != 0 || isDrawn == false || report.Result != Status::Ready || report.Execution != MODES[mode] ||
            report.RasterPasses != expected || timed < expected)
        {
            LUDUS_LOG_ERROR(LOG_MERGE,
                            "{} {} {} failed its parity or grouping check",
                            workload.Name,
                            step,
                            MODE_NAMES[mode]);
            return false;
        }
    }
    return true;
}

/// Time alternating serial and merged frames and log percentiles and the paired difference.
bool TimeModes(Qualification& inoutRun, const Workload& workload) noexcept
{
    Qualification& run = inoutRun;
    StaticArray<Samples, MODE_COUNT> samples{};
    Samples discarded;
    for (usize frame = 0; frame < WARMUP_FRAMES; ++frame)
    {
        if (run.Time(SERIAL, discarded) == false || run.Time(MERGED, discarded) == false)
        {
            return false;
        }
    }
    Array<float64> gpuGain;
    Array<float64> cpuGain;
    usize mergedFaster = 0;
    for (usize pair = 0; pair < TIMED_PAIRS; ++pair)
    {
        // Alternate which mode goes first, so drift and the previous frame's tail fall on both.
        const usize first = pair % 2 == 0 ? SERIAL : MERGED;
        const usize second = first == SERIAL ? MERGED : SERIAL;
        if (run.Time(first, samples[first]) == false || run.Time(second, samples[second]) == false)
        {
            return false;
        }
        const float64 gpu = samples[SERIAL].Gpu[pair] - samples[MERGED].Gpu[pair];
        if (gpuGain.TryAdd(gpu) == false ||
            cpuGain.TryAdd(samples[SERIAL].Cpu[pair] - samples[MERGED].Cpu[pair]) == false)
        {
            return false;
        }
        mergedFaster += gpu > 0 ? 1U : 0U;
    }
    for (usize mode = SERIAL; mode < MODE_COUNT; ++mode)
    {
        LUDUS_LOG_INFO(LOG_MERGE,
                       "timing workload={} mode={} extent={}x{} frames={} gpu_p50_us={} gpu_p95_us={} cpu_p50_us={} "
                       "cpu_p95_us={}",
                       workload.Name,
                       MODE_NAMES[mode],
                       run.Width,
                       run.Height,
                       samples[mode].Gpu.GetSize(),
                       GetPercentile(samples[mode].Gpu, PERCENTILE_50),
                       GetPercentile(samples[mode].Gpu, PERCENTILE_95),
                       GetPercentile(samples[mode].Cpu, PERCENTILE_50),
                       GetPercentile(samples[mode].Cpu, PERCENTILE_95));
    }
    LUDUS_LOG_INFO(LOG_MERGE,
                   "paired workload={} pairs={} merged_faster={} gpu_gain_p5_us={} gpu_gain_p50_us={} "
                   "gpu_gain_p95_us={} cpu_gain_p50_us={} logical_peak_bytes={}",
                   workload.Name,
                   TIMED_PAIRS,
                   mergedFaster,
                   GetPercentile(gpuGain, PERCENTILE_5),
                   GetPercentile(gpuGain, PERCENTILE_50),
                   GetPercentile(gpuGain, PERCENTILE_95),
                   GetPercentile(cpuGain, PERCENTILE_50),
                   run.PeakLogical);
    return true;
}

bool Qualify(Qualification& inoutRun, const Workload& workload) noexcept
{
    Qualification& run = inoutRun;
    renderer::RenderGraphPackage identity;
    const renderer::RenderGraphPackageStatus decoded = identity.Decode(workload.Package);
    if (decoded != renderer::RenderGraphPackageStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_MERGE, "{} package status={}", workload.Name, static_cast<uint32>(decoded));
        return false;
    }
    const Status initialized = run.Activation.Initialize(run.Device,
                                                         identity.GetInterfaceIdentity(),
                                                         composite::Vertex(),
                                                         composite::Fragment());
    if (initialized != Status::Ready)
    {
        LUDUS_LOG_ERROR(LOG_MERGE, "{} activation status={}", workload.Name, static_cast<uint32>(initialized));
        return false;
    }
    run.Width = WIDTH;
    run.Height = HEIGHT;
    if (run.Stage(workload) == false || run.Publish() == false || CompareModes(run, workload, "initial") == false)
    {
        return false;
    }
    // Reload at the transposed extent while the merged frame is in flight, then back; the activation applies
    // the last requested mode to each generation it activates.
    for (usize reload = 0; reload < 2; ++reload)
    {
        rhi::SubmissionToken inFlight;
        if (run.Submit(inFlight) == false)
        {
            return false;
        }
        const bool wasPending = rhi::GetStatus(run.Device, inFlight) == Status::Pending;
        run.Width = reload == 0 ? HEIGHT : WIDTH;
        run.Height = reload == 0 ? WIDTH : HEIGHT;
        rhi::SubmissionToken first;
        if (run.Stage(workload) == false || run.Publish() == false || run.Submit(first) == false ||
            Wait(run.Device, "frame", [&] { return rhi::GetStatus(run.Device, first); }) == false ||
            run.Activation.GetActiveOrNull()->GetExecutionReport().Execution !=
                renderer::RenderGraphExecution::MergedOrderedGraph ||
            CompareModes(run, workload, reload == 0 ? "reload-resized" : "reload-restored") == false)
        {
            LUDUS_LOG_ERROR(LOG_MERGE, "{} reload {} failed", workload.Name, reload);
            return false;
        }
        LUDUS_LOG_INFO(LOG_MERGE,
                       "reload workload={} step={} replaced_frame_pending={}",
                       workload.Name,
                       reload,
                       wasPending);
    }
    return TimeModes(run, workload);
}

bool Run(const Workload& workload) noexcept
{
    Qualification run;
    run.InitializeScene();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = true;
    rhi::LifetimeCapabilities capabilities;
    rhi::MeasurementAdapter adapter;
    if (rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, run.Device, run.Surface) !=
            rhi::DeviceStatus::Ready ||
        rhi::GetLifetimeCapabilities(run.Device, capabilities) != Status::Ready ||
        rhi::GetMeasurementAdapter(run.Device, adapter) != Status::Ready)
    {
        return false;
    }
    run.TransferBytes = capabilities.TransferBytes;
    LUDUS_LOG_INFO(LOG_MERGE, "adapter={} workload={}", static_cast<const char*>(adapter.Name), workload.Name);
    const bool hasPassed = Qualify(run, workload);
    run.Activation.Reset();
    return hasPassed;
}
} // namespace

int main()
{
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    const StaticArray<Workload, WORKLOAD_COUNT> workloads{
        {{"merge", {RG4_MERGE_PACKAGE.GetData(), RG4_MERGE_PACKAGE.GetSize()}, 2, 1, ITEM_COUNT},
         {"merge-split", {RG4_MERGE_SPLIT_PACKAGE.GetData(), RG4_MERGE_SPLIT_PACKAGE.GetSize()}, 3, 3, 1}}};
    bool hasPassed = true;
    for (const Workload& workload : workloads)
    {
        hasPassed = Run(workload) == true && hasPassed == true;
        rhi::Shutdown();
    }
    LUDUS_LOG_INFO(LOG_MERGE, "pass merging {}", hasPassed == true ? "passed" : "failed");
    static_cast<void>(logging::LogSystem::Shutdown());
    return hasPassed == true ? 0 : 1;
}
