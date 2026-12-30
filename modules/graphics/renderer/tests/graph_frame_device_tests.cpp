#include "graph_frame_fixture.hpp"
#include "graph_output.h"
#include "graph_visibility.h"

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
    DeviceSession()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.Compute = true;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus status =
            rhi::CreateDevice({}, { .Width = RESIZED, .Height = 1 }, description, Device, Surface, &failure);
        // A host without a Vulkan driver fails instance creation before any adapter is enumerated.
        if (status != rhi::DeviceStatus::Ready && (failure.Error == rhi::StartupError::AdapterUnavailable ||
                                                   failure.Error == rhi::StartupError::InstanceUnavailable))
        {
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

void RunFrame(const Frame& frame, GraphFrameRunner& inoutRunner)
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
} // namespace
} // namespace ludus::graphics::renderer::frame_tests
