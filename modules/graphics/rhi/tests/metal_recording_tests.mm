#include "metal_recording_tests.h"
#include "internal/raster.h"
#include "internal/readback.h"
#include "merged_frame.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#import <Metal/Metal.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::rhi::testing
{
namespace
{
using namespace foundation;
using backend::MetalRecordingTrace;
constexpr usize IMAGE_BYTES = usize{96} * 64 * 4;
constexpr usize RED_SAMPLE = (usize{16} * 96 + 12) * 4;
using Image = StaticArray<uint8, IMAGE_BYTES>;

struct RecordingProbe final
{
    MetalRecordingTrace Trace;
    id<MTLSharedEvent> GateOrNull = nil;
    id<MTLCommandBuffer> FirstOrNull = nil;
    bool HasWaited = false;
    usize RecycledBeforeWait = 0;
    ~RecordingProbe() noexcept
    {
        GateOrNull.signaledValue = 1;
        backend::SetMetalFrameObserver(nullptr, nullptr);
        backend::SetMetalRecordingTrace(nullptr);
    }
    static void Observe(void* contextOrNull, backend::MetalFrameEvent event, void* objectOrNull) noexcept
    {
        RecordingProbe& probe = *static_cast<RecordingProbe*>(contextOrNull);
        id<MTLCommandBuffer> commandOrNull = (__bridge id<MTLCommandBuffer>)objectOrNull;
        if (event == backend::MetalFrameEvent::OpenCommand && probe.FirstOrNull == nil)
        {
            probe.FirstOrNull = commandOrNull;
            probe.GateOrNull = [commandOrNull.device newSharedEvent];
            if (probe.GateOrNull != nil)
            {
                [commandOrNull encodeWaitForEvent:probe.GateOrNull value:1];
            }
        }
        if (event == backend::MetalFrameEvent::WaitForSlot && commandOrNull != nil)
        {
            probe.HasWaited =
                commandOrNull == probe.FirstOrNull && commandOrNull.status < MTLCommandBufferStatusCompleted;
            probe.RecycledBeforeWait = probe.Trace.Recycled;
            probe.GateOrNull.signaledValue = 1;
        }
    }
};
void CompareReports(const GraphReport& control, const GraphReport& candidate)
{
    REQUIRE(candidate.DependencyCount == control.DependencyCount);
    REQUIRE(candidate.ReportedDependencies == candidate.DependencyCount);
    REQUIRE(candidate.DrawCount == control.DrawCount);
    REQUIRE(candidate.RasterPasses == control.RasterPasses);
    REQUIRE(candidate.MergedPasses == control.MergedPasses);
    for (usize index = 0; index < control.DependencyCount; ++index)
    {
        const GraphDependency& left = control.Dependencies[index];
        const GraphDependency& right = candidate.Dependencies[index];
        REQUIRE(left.Before == right.Before);
        REQUIRE(left.After == right.After);
        REQUIRE(left.Resource == right.Resource);
        REQUIRE(left.Hazard == right.Hazard);
        REQUIRE(left.Source == right.Source);
        REQUIRE(left.Destination == right.Destination);
    }
}
} // namespace

void CheckMetalRecording(DeviceHandle device, SurfaceHandle surface, const qa::OrderedFrameInputs& inputs)
{
    RecordingProbe probe;
    backend::SetMetalRecordingTrace(&probe.Trace);
    OrderedGraph graph;
    GraphReport report;
    const GraphCompileOptions workers{ .RecordingWorkers = 2, .MinimumDrawsPerWorker = 2 };
    constexpr uint32 MAX_REPEATS = 240;
    StaticArray<RasterDraw, MAX_REPEATS> overlays{};
    const auto build = [&](GraphCompileOptions options, uint32 draws = 1) {
        REQUIRE(draws <= MAX_REPEATS);
        return qa::BuildMergedFrame(device,
                                    inputs,
                                    graph,
                                    report,
                                    true,
                                    3,
                                    false,
                                    options,
                                    {overlays.GetData(), draws});
    };
    // The first write imports an undefined attachment. Establish the same previous-frame
    // sampled state for both controls so the external dependency is also comparable.
    const auto primeAttachment = [&]() {
        REQUIRE(build({}) == RasterStatus::Ready);
        SubmissionToken token;
        REQUIRE(ExecuteOrderedGraph(device, surface, graph, token) == RasterStatus::Ready);
        Image pixels{};
        REQUIRE(backend::ReadHeadlessPixels({pixels.GetData(), pixels.GetSize()}));
    };
    if (backend::IsMetalWorkerRecordingSupported() == false)
    {
        // The worker schedule is refused before any GPU work, and the serial control still renders.
        constexpr uint32 QUALIFYING_DRAWS = 64;
        REQUIRE(build(workers, QUALIFYING_DRAWS) == RasterStatus::Unsupported);
        REQUIRE(DiscardOrderedGraph(device, graph) == RasterStatus::Ready);
        REQUIRE(build({}, QUALIFYING_DRAWS) == RasterStatus::Ready);
        SubmissionToken token;
        REQUIRE(ExecuteOrderedGraph(device, surface, graph, token) == RasterStatus::Ready);
        Image pixels{};
        REQUIRE(backend::ReadHeadlessPixels({pixels.GetData(), pixels.GetSize()}));
        CHECK(probe.Trace.Groups == 0);
        SKIP("[capability-unavailable:metal-worker-recording] This Metal device cannot run parallel render encoders");
    }
    SECTION("Reject invalid schedules before execution and allow discard")
    {
        REQUIRE(build({ .RecordingWorkers = 3 }) == RasterStatus::InvalidDescription);
        REQUIRE(DiscardOrderedGraph(device, graph) == RasterStatus::Ready);
        REQUIRE(build({ .RecordingWorkers = 1, .MinimumDrawsPerWorker = 0 }) == RasterStatus::InvalidDescription);
        REQUIRE(DiscardOrderedGraph(device, graph) == RasterStatus::Ready);
        REQUIRE(build(workers) == RasterStatus::Ready);
        REQUIRE(DiscardOrderedGraph(device, graph) == RasterStatus::Ready);
        CHECK(probe.Trace.Groups == 0);
        REQUIRE(build({ .RecordingWorkers = 2, .MinimumDrawsPerWorker = 3 }) == RasterStatus::Ready);
        SubmissionToken token;
        REQUIRE(ExecuteOrderedGraph(device, surface, graph, token) == RasterStatus::Ready);
        CHECK(probe.Trace.Groups == 0);
    }
    SECTION("Join a partial launch without submitting")
    {
        probe.Trace.ShouldReverse = true;
        probe.Trace.ShouldFail = true;
        REQUIRE(build(workers) == RasterStatus::Ready);
        SubmissionToken token;
        REQUIRE(ExecuteOrderedGraph(device, surface, graph, token) == RasterStatus::Failed);
        CHECK(probe.Trace.Finish[0] != 0);
        CHECK(probe.Trace.Finish[1] == 0);
        CHECK(probe.Trace.Submit == 0);
        CHECK(GetStartup().State == StartupState::Failed);
    }
    SECTION("Device loss after recording retires the joined workers")
    {
        probe.Trace.ShouldLoseDevice = true;
        REQUIRE(build(workers) == RasterStatus::Ready);
        SubmissionToken token;
        REQUIRE(ExecuteOrderedGraph(device, surface, graph, token) == RasterStatus::DeviceLost);
        CHECK(probe.Trace.Finish[0] != 0);
        CHECK(probe.Trace.Finish[1] != 0);
        CHECK(probe.Trace.Submit == 0);
        CHECK(GetStartup().State == StartupState::DeviceLost);
    }
    SECTION("The next slot can record while a pending slot blocks recycling")
    {
        backend::SetMetalFrameObserver(RecordingProbe::Observe, &probe);
        SubmissionToken first;
        REQUIRE(build(workers) == RasterStatus::Ready);
        REQUIRE(ExecuteOrderedGraph(device, surface, graph, first) == RasterStatus::Ready);
        REQUIRE((probe.GateOrNull != nil));
        REQUIRE(GetStatus(device, first) == RasterStatus::Pending);
        REQUIRE(build(workers) == RasterStatus::Ready);
        REQUIRE(DiscardOrderedGraph(device, graph) == RasterStatus::Ready);
        SubmissionToken second;
        REQUIRE(build(workers) == RasterStatus::Ready);
        REQUIRE(ExecuteOrderedGraph(device, surface, graph, second) == RasterStatus::Ready);
        REQUIRE(GetStatus(device, first) == RasterStatus::Pending);
        REQUIRE(probe.Trace.Recycled == 0);
        SubmissionToken third;
        REQUIRE(build(workers) == RasterStatus::Ready);
        REQUIRE(ExecuteOrderedGraph(device, surface, graph, third) == RasterStatus::Ready);
        CHECK(probe.HasWaited == true);
        CHECK(probe.RecycledBeforeWait == 0);
        CHECK(probe.Trace.Recycled == workers.RecordingWorkers);
        CHECK(GetStatus(device, first) == RasterStatus::Ready);
    }
    SECTION("The Load overlay sees its producer even when recorded first")
    {
        primeAttachment();
        Image control{};
        Image actual{};
        GraphReport reference;
        for (uint32 turn = 0; turn < 2; ++turn)
        {
            probe.Trace = {};
            probe.Trace.ShouldReverse = turn == 1;
            const GraphCompileOptions options = turn == 0 ? GraphCompileOptions{} : workers;
            REQUIRE(
                qa::BuildMergedFrame(device, inputs, graph, report, true, 2, false, options, {overlays.GetData(), 2}) ==
                RasterStatus::Ready);
            REQUIRE(report.RasterPasses == 2);
            REQUIRE(report.MergedPasses == 1);
            REQUIRE(report.DependencyCount > 0);
            SubmissionToken token;
            REQUIRE(ExecuteOrderedGraph(device, surface, graph, token) == RasterStatus::Ready);
            REQUIRE(backend::ReadHeadlessPixels({actual.GetData(), actual.GetSize()}));
            if (turn == 0)
            {
                reference = report;
                control = actual;
                // Each half-alpha red overlay adds 0.25 to half the previous red value.
                CHECK(control[RED_SAMPLE] == 159);
            }
            else
            {
                REQUIRE(probe.Trace.Groups == 1);
                CHECK(probe.Trace.Finish[1] <= probe.Trace.Start[0]);
                CompareReports(reference, report);
                CHECK(std::memcmp(control.GetData(), actual.GetData(), IMAGE_BYTES) == 0);
            }
        }
    }
    SECTION("The owner waits for either delayed partition before submitting")
    {
        Image control{};
        Image actual{};
        for (usize run = 0; run < 3; ++run)
        {
            probe.Trace = {};
            if (run != 0)
            {
                probe.Trace.DelayMicroseconds[run - 1] = 2000;
            }
            REQUIRE(build(run == 0 ? GraphCompileOptions{} : workers, 64) == RasterStatus::Ready);
            SubmissionToken token;
            REQUIRE(ExecuteOrderedGraph(device, surface, graph, token) == RasterStatus::Ready);
            REQUIRE(backend::ReadHeadlessPixels({actual.GetData(), actual.GetSize()}));
            if (run == 0)
            {
                control = actual;
                continue;
            }
            CHECK(probe.Trace.JoinEnd >= probe.Trace.Finish[0]);
            CHECK(probe.Trace.JoinEnd >= probe.Trace.Finish[1]);
            CHECK(probe.Trace.Finish[run - 1] - probe.Trace.Start[run - 1] >= 2000000);
            CHECK(std::memcmp(control.GetData(), actual.GetData(), IMAGE_BYTES) == 0);
        }
    }
    SECTION("Blended dependencies survive reversed completion and timed schedules")
    {
        primeAttachment();
        const bool shouldMeasure = std::getenv("LUDUS_R15_BENCHMARK") != nullptr;
        const uint32 repeats[]{1, 16, 64, 128, MAX_REPEATS};
        const uint32 iterations = shouldMeasure == true ? 70 : 1;
        StaticArray<backend::MetalBindingInput, DEFAULT_GRAPH_PACKET_COUNT> compact{};
        Image control{};
        Image actual{};
        GraphReport reference;
        for (const uint32 draws : repeats)
        {
            for (uint32 iteration = 0; iteration < iterations; ++iteration)
            {
                constexpr uint32 SCHEDULES = 4;
                for (uint32 turn = 0; turn < SCHEDULES; ++turn)
                {
                    const uint32 schedule = (turn + iteration) % SCHEDULES;
                    const uint32 count = schedule == 3 ? 2 : schedule;
                    probe.Trace = {};
                    if (schedule == 3)
                    {
                        probe.Trace.Compact = {compact.GetData(), 2 + 2 * draws};
                    }
                    probe.Trace.ShouldReverse = iteration == 0 && count == 2;
                    const uint64 start = time::NowTicks();
                    REQUIRE(build({ .RecordingWorkers = count, .MinimumDrawsPerWorker = 2 }, draws) ==
                            RasterStatus::Ready);
                    const uint64 planned = time::NowTicks();
                    const RasterStatus armed = ArmGpuTiming(device);
                    REQUIRE((armed == RasterStatus::Ready || armed == RasterStatus::Unsupported));
                    SubmissionToken token;
                    const uint64 begin = time::NowTicks();
                    REQUIRE(ExecuteOrderedGraph(device, surface, graph, token) == RasterStatus::Ready);
                    const uint64 end = time::NowTicks();
                    REQUIRE(backend::ReadHeadlessPixels({actual.GetData(), actual.GetSize()}));
                    const uint64 completed = time::NowTicks();
                    REQUIRE(GetStatus(device, token) == RasterStatus::Ready);
                    const MetalRecordingTrace& trace = probe.Trace;
                    REQUIRE(trace.Groups == (count == 0 ? 0 : 1));
                    REQUIRE(trace.RecordingEnd > trace.RecordingStart);
                    if (count > 0)
                    {
                        REQUIRE(trace.Thread[0] != threading::GetCallingThreadId().Value);
                    }
                    if (count == 2)
                    {
                        REQUIRE(trace.Thread[1] != trace.Thread[0]);
                        REQUIRE(trace.Thread[1] != threading::GetCallingThreadId().Value);
                        if (trace.ShouldReverse == true)
                        {
                            REQUIRE(trace.Finish[1] <= trace.Start[0]);
                        }
                    }
                    if (iteration == 0 && count == 0)
                    {
                        reference = report;
                        control = actual;
                        REQUIRE(control[RED_SAMPLE] == 255);
                    }
                    else
                    {
                        CompareReports(reference, report);
                        REQUIRE(std::memcmp(control.GetData(), actual.GetData(), IMAGE_BYTES) == 0);
                    }
                    if (shouldMeasure == true && iteration >= 6)
                    {
                        GpuTiming timing;
                        REQUIRE(GetGpuTiming(device, timing) == RasterStatus::Ready);
                        if (armed == RasterStatus::Ready)
                        {
                            REQUIRE(timing.State == GpuTimingState::Available);
                        }
                        StorageUsage storage;
                        REQUIRE(GetStorageUsage(device, storage) == RasterStatus::Ready);
                        std::printf("R15,%u,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%."
                                    "0f,%zu,%zu,%llu,%llu,%zu,%zu,%llu\n",
                                    report.DrawCount,
                                    count,
                                    iteration,
                                    planned - start,
                                    end - begin,
                                    completed - end,
                                    trace.Setup,
                                    trace.Dispatch[0],
                                    trace.Start[0],
                                    trace.Finish[0],
                                    trace.Dispatch[1],
                                    trace.Start[1],
                                    trace.Finish[1],
                                    trace.JoinStart,
                                    trace.JoinEnd,
                                    trace.Submit,
                                    timing.DurationNanoseconds,
                                    report.PlanStorageBytes,
                                    trace.PoolBytes,
                                    trace.RecordingEnd - trace.RecordingStart,
                                    trace.CopyTicks,
                                    trace.Compact.GetSize() * sizeof(backend::MetalBindingInput),
                                    storage.PeakHostBytes,
                                    storage.PeakResourceBytes);
                    }
                }
            }
        }
    }
}
} // namespace ludus::graphics::rhi::testing
