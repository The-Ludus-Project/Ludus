#include "graph_fork_fixture.hpp"
#include "graph_output.h"
#include "graph_visibility.h"
#include <ludus/graphics/rhi/measurement.h>

#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>

namespace ludus::graphics::renderer::frame_tests
{
namespace
{
constexpr uint64 TIMEOUT_SECONDS = LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS;
constexpr usize FRAMES = 4;
constexpr uint64 GPU_PASSES = 2;
constexpr uint64 CROSSINGS = 3;

struct DeviceSession final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    explicit DeviceSession(bool shouldMeasure = false, bool isFork = false)
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.Compute = true;
        description.EnableGpuTiming = shouldMeasure;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus status =
            rhi::CreateDevice({}, { .Width = RESIZED, .Height = 1 }, description, Device, Surface, &failure);
        // A host without a Vulkan driver fails instance creation before any adapter is enumerated.
        if (status != rhi::DeviceStatus::Ready && (failure.Error == rhi::StartupError::AdapterUnavailable ||
                                                   failure.Error == rhi::StartupError::InstanceUnavailable))
        {
            if (isFork == true)
            {
                SKIP("[capability-unavailable:concurrent-graph] No native device");
            }
            SKIP("[capability-unavailable:serial-graph] No native device");
        }
        REQUIRE(status == rhi::DeviceStatus::Ready);
    }
    DeviceSession(const DeviceSession&) = delete;
    DeviceSession& operator=(const DeviceSession&) = delete;
    ~DeviceSession()
    {
        static_cast<void>(rhi::DestroyDevice(Device));
        rhi::Shutdown();
    }
};

template <typename FrameType>
void RunFrame(const FrameType& frame, GraphFrameRunner& inoutRunner)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(TIMEOUT_SECONDS)) == time::TimeStatus::Ok);
    const GraphFrameIdentity previous = inoutRunner.GetCommittedFrame();
    Status status = frame.Begin(inoutRunner);
    while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        REQUIRE(inoutRunner.GetCommittedFrame() == previous);
        status = inoutRunner.Poll(frame.Plan.Frame);
        threading::SleepFor(time::Microseconds(100));
    }
    const GraphFrameReport report = inoutRunner.GetReport();
    CAPTURE(report.Pass,
            report.Completed,
            report.Submissions,
            report.DeviceStatus,
            report.Transfers.Status,
            report.Transfers.DeviceStatus);
    REQUIRE(status == Status::Committed);
    CHECK(report.Completed == PASS_COUNT);
}

TEST_CASE("Serial GPU visibility, binary64 host history and GPU export match a single CPU owner", "[graph-frame][gpu]")
{
    const DeviceSession session;
    const rhi::RasterShaderDescription visibility = shaders::graph_visibility::Compute();
    const rhi::RasterShaderDescription output = shaders::graph_output::Compute();
    StaticArray<Frame, FRAMES> host;
    StaticArray<Frame, FRAMES> mixed;
    GraphFrameRunner control;
    GraphFrameRunner candidate;
    for (usize index = 0; index < FRAMES; ++index)
    {
        const uint64 epoch = index + 1;
        const bool shouldReset = index != 1;
        const uint32 width = epoch == FRAMES ? RESIZED : WIDTH;
        CAPTURE(epoch, width, shouldReset);
        host[index].Prepare(control, epoch, shouldReset, width);
        mixed[index].Prepare(candidate, epoch, shouldReset, width, session.Device);
        Frame& frame = mixed[index];
        REQUIRE(frame.Plan.Inventory.Identity == host[index].Plan.Inventory.Identity);
        frame.Programs[VISIBILITY] =
        {
            .ComputeOrNull = &visibility,
            .Groups = {width, 1, 1},
            .Surface = session.Surface,
            .Target = { .Width = width, .Height = 1, .ShouldPresentToSurface = false },
        };
        frame.Programs[OUTPUT] = frame.Programs[VISIBILITY];
        frame.Programs[OUTPUT].ComputeOrNull = &output;
        RunFrame(host[index], control);
        RunFrame(frame, candidate);
        CheckResult(control, {epoch, shouldReset == true ? 1U : 2U, width});
        CheckResult(candidate, {epoch, shouldReset == true ? 1U : 2U, width});
        const GraphFrameReport report = candidate.GetReport();
        CHECK(control.GetReport().Submissions == 0);
        CHECK(control.GetReport().Transfers.StagedBytes == 0);
        CHECK(report.Submissions == GPU_PASSES);
        CHECK(report.Transfers.LogicalBytes == CROSSINGS * width * sizeof(uint32));
        CHECK(report.Transfers.StagedBytes == report.Transfers.LogicalBytes);
        CHECK(report.Transfers.Uploads == 1);
        CHECK(report.Transfers.Readbacks == 2);
        for (const GraphPublishedCopy& reference : control.GetPublished())
        {
            const GraphPublishedCopy& actual = GetVersion(candidate, reference.Version.Resource);
            REQUIRE(actual.Binding.Host.GetSize() == reference.Binding.Host.GetSize());
            CHECK(std::memcmp(actual.Binding.Host.GetDataOrNull(),
                              reference.Binding.Host.GetDataOrNull(),
                              reference.Binding.Host.GetSize()) == 0);
        }
    }
}

TEST_CASE("Measured host work and GPU queue envelopes guide automatic placement", "[graph-frame][graph-placement][gpu]")
{
    const DeviceSession session;
    const rhi::RasterShaderDescription visibility = shaders::graph_visibility::Compute();
    const rhi::RasterShaderDescription output = shaders::graph_output::Compute();
    Frame host;
    Frame mixed;
    Frame selected;
    GraphFrameRunner cpu;
    GraphFrameRunner gpu;
    GraphFrameRunner automatic;
    host.Prepare(cpu, 1, true);
    mixed.Prepare(gpu, 1, true, WIDTH, session.Device);
    mixed.Programs[VISIBILITY] =
    {
        .ComputeOrNull = &visibility,
        .Groups = {WIDTH, 1, 1},
        .Surface = session.Surface,
        .Target = { .Width = WIDTH, .Height = 1, .ShouldPresentToSurface = false },
    };
    mixed.Programs[OUTPUT] = mixed.Programs[VISIBILITY];
    mixed.Programs[OUTPUT].ComputeOrNull = &output;
    RunFrame(host, cpu);
    RunFrame(mixed, gpu);
    const BorrowedView<const GraphFrameInterval> local = cpu.GetIntervals();
    const BorrowedView<const GraphFrameInterval> remote = gpu.GetIntervals();
    REQUIRE(local.GetSize() == PASS_COUNT);
    REQUIRE(remote.GetSize() == PASS_COUNT);
    StaticArray<GraphPassCosts, PASS_COUNT> observations{};
    for (usize pass = 0; pass < EXPORT; ++pass)
    {
        REQUIRE(local[pass].Activity == GraphFrameActivity::Host);
        observations[pass][HOST] = {local[pass].EndNanoseconds - local[pass].StartNanoseconds,
                                    GraphCostSource::Measured};
        if (remote[pass].Activity == GraphFrameActivity::Queue)
        {
            observations[pass][GPU] = {remote[pass].EndNanoseconds - remote[pass].StartNanoseconds,
                                       GraphCostSource::Estimated};
        }
    }
    observations[EXPORT][HOST] = {0, GraphCostSource::Estimated};
    PlacementProbe probe;
    probe.Costs.Identity = mixed.Plan.Inventory.Identity;
    probe.Costs.Passes = observations;
    // Between-kernel gaps include owner polling and synchronization as well as transfer time.
    constexpr uint64 BYTES = WIDTH * sizeof(uint32);
    REQUIRE(remote[RESOLVE].StartNanoseconds >= remote[VISIBILITY].EndNanoseconds);
    REQUIRE(remote[OUTPUT].StartNanoseconds >= remote[RESOLVE].EndNanoseconds);
    probe.Costs.Links[GPU][HOST] = {0,
                                    BYTES,
                                    remote[RESOLVE].StartNanoseconds - remote[VISIBILITY].EndNanoseconds,
                                    0,
                                    GraphCostSource::Estimated};
    probe.Costs.Links[HOST][GPU] = {0,
                                    BYTES,
                                    remote[OUTPUT].StartNanoseconds - remote[RESOLVE].EndNanoseconds,
                                    0,
                                    GraphCostSource::Estimated};
    selected.Prepare(automatic, 1, true, WIDTH, session.Device, 0, &probe);
    REQUIRE(probe.Report.Trials.GetSize() == 4);
    CHECK(probe.Report.Trials[0].SingleOwner == HOST);
    for (usize pass = 0; pass < PASS_COUNT; ++pass)
    {
        if (selected.Plan.Passes[pass].Owner == GPU)
        {
            selected.Programs[pass] = mixed.Programs[pass];
        }
    }
    const uint64 start = time::NowTicks();
    RunFrame(selected, automatic);
    const uint64 wallNanoseconds = time::NowTicks() - start;
    const GraphPlacementTrial& trial = probe.Report.Trials[probe.Report.Selected];
    const BorrowedView<const GraphFrameInterval> observed = automatic.GetIntervals();
    const uint64 kernelSpan = observed[OUTPUT].EndNanoseconds - observed[VISIBILITY].StartNanoseconds;
    uint64 activeNanoseconds = 0;
    for (const GraphFrameInterval& interval : observed)
    {
        activeNanoseconds += interval.EndNanoseconds - interval.StartNanoseconds;
    }
    CAPTURE(probe.Report.Selected, trial.CriticalPath, activeNanoseconds, kernelSpan, wallNanoseconds, trial.Estimated);
    CHECK(trial.Missing == 0);
    CHECK(kernelSpan <= wallNanoseconds);
    CHECK(trial.CriticalPath <= probe.Report.Trials[0].CriticalPath);
    CheckResult(automatic, {1, 1});
    for (const GraphPublishedCopy& expected : cpu.GetPublished())
    {
        const GraphPublishedCopy& actual = GetVersion(automatic, expected.Version.Resource);
        REQUIRE(actual.Binding.Host.GetSize() == expected.Binding.Host.GetSize());
        CHECK(std::memcmp(actual.Binding.Host.GetDataOrNull(),
                          expected.Binding.Host.GetDataOrNull(),
                          expected.Binding.Host.GetSize()) == 0);
    }
}

void CompareFork(bool hasPair, bool shouldMeasure)
{
    const DeviceSession session(shouldMeasure, true);
    StaticArray<rhi::DeviceHandle, 2> devices{session.Device};
    StaticArray<rhi::SurfaceHandle, 2> surfaces{session.Surface};
    if (hasPair == true)
    {
        rhi::DeviceDescription description;
        description.Required.Compute = true;
        REQUIRE(rhi::CreateDevice({}, { .Width = WIDTH, .Height = 1 }, description, devices[1], surfaces[1]) ==
                rhi::DeviceStatus::Ready);
    }
    const usize count = hasPair == true ? 2 : 1;
    const rhi::RasterShaderDescription output = shaders::graph_output::Compute();
    StaticArray<ForkFrame, FRAMES> host;
    GraphFrameRunner single;
    StaticArray<ForkFrame, FRAMES> serial;
    StaticArray<ForkFrame, FRAMES> concurrent;
    GraphFrameRunner control;
    GraphFrameRunner candidate;
    bool hasMeasuredOverlap = false;
    StaticArray<uint32, WIDTH> expected{};
    for (usize index = 0; index < FRAMES; ++index)
    {
        const uint64 epoch = index + 1;
        serial[index].Prepare(control, epoch, false, {devices.GetData(), count}, {surfaces.GetData(), count}, output);
        concurrent[index]
            .Prepare(candidate, epoch, true, {devices.GetData(), count}, {surfaces.GetData(), count}, output);
        const GraphSchedule& plan = concurrent[index].Plan;
        REQUIRE(plan.Inventory.Identity == serial[index].Plan.Inventory.Identity);
        REQUIRE(plan.Digest != serial[index].Plan.Digest);
        for (uint32 pass : plan.Order)
        {
            REQUIRE(plan.Passes[pass].Owner == serial[index].Plan.Passes[pass].Owner);
        }
        if (hasPair == true)
        {
            const GraphAdapterRelation relation =
                CompareGraphAdapters(plan.Inventory.Executors[GPU], plan.Inventory.Executors[SECOND_GPU]);
            SUCCEED("Adapter relation " << static_cast<uint32>(relation));
        }
        if (hasPair == false)
        {
            host[index].Prepare(single, epoch, false, {nullptr, 0}, {nullptr, 0}, output);
            REQUIRE(host[index].Plan.Inventory.Identity == plan.Inventory.Identity);
            RunFrame(host[index], single);
            CHECK(single.GetReport().Submissions == 0);
            CHECK(single.GetReport().Transfers.StagedBytes == 0);
        }
        RunFrame(serial[index], control);
        if (shouldMeasure == true)
        {
            REQUIRE(rhi::ArmGpuTiming(session.Device) == rhi::RasterStatus::Ready);
        }
        RunFrame(concurrent[index], candidate);
        const GraphFrameReport report = candidate.GetReport();
        CHECK(report.Submissions == count);
        CHECK(report.Transfers.Uploads == count);
        CHECK(report.Transfers.Readbacks == count);
        CHECK(report.Transfers.LogicalBytes == 2 * count * WIDTH * sizeof(uint32));
        CHECK(report.Transfers.StagedBytes == control.GetReport().Transfers.StagedBytes);
        CHECK(control.GetReport().PeakInFlight == 1);
        CHECK(report.PeakInFlight <= count + 1);
        const GraphPublishedCopy& actual = GetVersion(candidate, JOIN);
        if (hasPair == false)
        {
            const GraphPublishedCopy& hostResult = GetVersion(single, JOIN);
            REQUIRE(hostResult.Binding.Host.GetSize() == actual.Binding.Host.GetSize());
            CHECK(std::memcmp(hostResult.Binding.Host.GetDataOrNull(),
                              actual.Binding.Host.GetDataOrNull(),
                              actual.Binding.Host.GetSize()) == 0);
        }
        const GraphPublishedCopy& reference = GetVersion(control, JOIN);
        REQUIRE(actual.Binding.Host.GetSize() == WIDTH * sizeof(uint32));
        REQUIRE(actual.Binding.Host.GetSize() == reference.Binding.Host.GetSize());
        CHECK(std::memcmp(actual.Binding.Host.GetDataOrNull(),
                          reference.Binding.Host.GetDataOrNull(),
                          actual.Binding.Host.GetSize()) == 0);
        for (usize x = 0; x < WIDTH; ++x)
        {
            const uint32 input = static_cast<uint32>(x + epoch);
            const uint32 image = OPAQUE | (input * GRAY);
            expected[x] += LEFT_WEIGHT * (hasPair == true ? image : input) + image;
            CHECK(Read<uint32>(actual.Binding.Host, x) == expected[x]);
        }
        const BorrowedView<const GraphFrameInterval> intervals = candidate.GetIntervals();
        REQUIRE(intervals.GetSize() == PASS_COUNT);
        const GraphFrameInterval& left = intervals[LEFT];
        const GraphFrameInterval& right = intervals[RIGHT];
        CHECK(left.Activity == (hasPair == true ? GraphFrameActivity::Queue : GraphFrameActivity::Worker));
        CHECK(right.Activity == GraphFrameActivity::Queue);
        CHECK(intervals[JOIN].Activity == GraphFrameActivity::Worker);
        CHECK(intervals[SEED].EndNanoseconds <= left.StartNanoseconds);
        CHECK(intervals[SEED].EndNanoseconds <= right.StartNanoseconds);
        CHECK(intervals[JOIN].StartNanoseconds >= left.EndNanoseconds);
        CHECK(intervals[JOIN].StartNanoseconds >= right.EndNanoseconds);
        CHECK(control.GetIntervals()[LEFT].EndNanoseconds <= control.GetIntervals()[RIGHT].StartNanoseconds);
        if (shouldMeasure == true)
        {
            rhi::GpuTiming timing;
            REQUIRE(rhi::GetGpuTiming(session.Device, timing) == rhi::RasterStatus::Ready);
            REQUIRE(timing.State == rhi::GpuTimingState::Available);
            // No clock conversion. A positive device sample inside a fully enclosed
            // submission proves device execution during this CPU kernel invocation.
            const bool isEnclosed = left.StartNanoseconds <= right.StartNanoseconds &&
                                    right.EndNanoseconds <= left.EndNanoseconds && timing.DurationNanoseconds > 0;
            hasMeasuredOverlap = hasMeasuredOverlap == true || isEnclosed == true;
            SUCCEED("epoch=" << epoch << " worker=[" << left.StartNanoseconds << "," << left.EndNanoseconds
                             << "] queue=[" << right.StartNanoseconds << "," << right.EndNanoseconds
                             << "] GPU ns=" << timing.DurationNanoseconds << " enclosed=" << isEnclosed);
        }
    }
    if (hasPair == true)
    {
        REQUIRE(rhi::DestroyDevice(devices[1]) == rhi::DeviceStatus::Ready);
    }
    if (shouldMeasure == true)
    {
        REQUIRE(hasMeasuredOverlap == true);
    }
}

TEST_CASE("Concurrent CPU and GPU branches match serial history", "[graph-fork][gpu]")
{
    CompareFork(false, false);
}

TEST_CASE("Independent device queues feed a single ordered host join", "[graph-fork][gpu]")
{
    CompareFork(true, false);
}

TEST_CASE("Observe GPU execution within a CPU exposure kernel", "[.graph-fork-timing][gpu]")
{
    CompareFork(false, true);
}
} // namespace
} // namespace ludus::graphics::renderer::frame_tests
