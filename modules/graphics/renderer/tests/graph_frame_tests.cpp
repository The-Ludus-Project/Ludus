#include "graph_frame_fixture.hpp"
#include "internal/lifecycle.h"
#include "reference_raster.h"

namespace ludus::graphics::rhi::backend
{
extern foundation::uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
} // namespace ludus::graphics::rhi::backend

namespace ludus::graphics::renderer::frame_tests
{
namespace
{
void RunHost(const Frame& frame, GraphFrameRunner& inoutRunner)
{
    REQUIRE(frame.Begin(inoutRunner) == Status::Pending);
    const GraphFrameIdentity previous = inoutRunner.GetCommittedFrame();
    for (uint32 pass : frame.Plan.Order)
    {
        REQUIRE(inoutRunner.Poll(frame.Plan.Frame) == Status::Pending);
        CHECK(inoutRunner.GetReport().Pass == pass);
        CHECK(inoutRunner.GetCommittedFrame() == previous);
    }
    REQUIRE(inoutRunner.Poll(frame.Plan.Frame) == Status::Committed);
    CHECK(inoutRunner.GetReport().Transfers.StagedBytes == 0);
    CHECK(inoutRunner.GetReport().Submissions == 0);
}

TEST_CASE("Serial publication commits a complete generation across reset and resize", "[graph-frame]")
{
    Frame first;
    Frame second;
    Frame reset;
    Frame resized;
    GraphFrameRunner runner;
    first.Prepare(runner, 1, true);
    RunHost(first, runner);
    CheckResult(runner, {1, 1});
    second.Prepare(runner, 2, false);
    RunHost(second, runner);
    CheckResult(runner, {2, 2});
    reset.Prepare(runner, 3, true);
    RunHost(reset, runner);
    CheckResult(runner, {3, 1});
    resized.Prepare(runner, 4, true, RESIZED);
    RunHost(resized, runner);
    CheckResult(runner, {4, 1, RESIZED});
}

TEST_CASE("Serial rejection, cancellation and late notifications cannot publish pending history", "[graph-frame]")
{
    Frame first;
    Frame next;
    Frame recovery;
    GraphFrameRunner runner;
    first.Prepare(runner, 1, true);
    RunHost(first, runner);
    SECTION("late polling of an earlier frame cannot cancel its replacement")
    {
        next.Prepare(runner, 2, false);
        REQUIRE(next.Begin(runner) == Status::Pending);
        CHECK(runner.Poll(first.Plan.Frame) == Status::Stale);
        CHECK(runner.GetReport().Status == Status::Pending);
        CHECK(runner.GetReport().Completed == 0);
        CHECK(runner.Poll(next.Plan.Frame) == Status::Pending);
        CHECK(runner.Cancel() == Status::Cancelled);
    }
    SECTION("previous generation and backing must agree")
    {
        next.Prepare(runner, 2, false, WIDTH, {}, 42);
        CHECK(next.Begin(runner) == Status::Stale);
    }
    SECTION("an active output cannot overwrite the last drawable")
    {
        next.Prepare(runner, 2, false);
        next.Bindings[next.Plan.Uses[USE_COUNT - 1].Input] = GetVersion(runner, COLOR).Binding;
        CHECK(next.Begin(runner) == Status::Invalid);
    }
    SECTION("an absent implementation is rejected before the first pass")
    {
        next.Prepare(runner, 2, false);
        next.Programs[OUTPUT] = {};
        CHECK(next.Begin(runner) == Status::Invalid);
        CHECK(runner.GetReport().Pass == OUTPUT);
        CHECK(runner.GetReport().Completed == 0);
    }
    SECTION("shader failure after the history update")
    {
        next.Prepare(runner, 2, false);
        next.Programs[OUTPUT].RunOrNull = [](const GraphFramePass&) noexcept { return false; };
        REQUIRE(next.Begin(runner) == Status::Pending);
        REQUIRE(runner.Poll(next.Plan.Frame) == Status::Pending);
        REQUIRE(runner.Poll(next.Plan.Frame) == Status::Pending);
        CHECK(runner.Poll(next.Plan.Frame) == Status::Failed);
        CHECK(runner.GetReport().Completed == 2);
        CHECK(next.Begin(runner) == Status::Stale);
    }
    SECTION("settings change before the final commit")
    {
        next.Prepare(runner, 2, true);
        REQUIRE(next.Begin(runner) == Status::Pending);
        for (usize index = 0; index < PASS_COUNT; ++index)
        {
            REQUIRE(runner.Poll(next.Plan.Frame) == Status::Pending);
        }
        GraphFrameIdentity changed = next.Plan.Frame;
        ++changed.Settings;
        CHECK(runner.Poll(changed) == Status::Stale);
        CHECK(runner.Poll(next.Plan.Frame) == Status::Stale);
    }
    SECTION("a kernel can cancel while it still holds its slots")
    {
        next.Prepare(runner, 2, false);
        struct Request final
        {
            GraphFrameRunner& Runner;
            bool HasReturned = false;
        };
        Request request{runner};
        next.Programs[RESOLVE].ContextOrNull = &request;
        next.Programs[RESOLVE].RunOrNull = [](const GraphFramePass& pass) noexcept {
            if (pass.ContextOrNull == nullptr)
            {
                return false;
            }
            Request& context = *static_cast<Request*>(pass.ContextOrNull);
            if (context.Runner.Cancel() == Status::Draining && context.Runner.Poll(pass.Frame) == Status::Invalid)
            {
                context.HasReturned = ResolveBinary64(pass);
            }
            return true;
        };
        REQUIRE(next.Begin(runner) == Status::Pending);
        REQUIRE(runner.Poll(next.Plan.Frame) == Status::Pending);
        CHECK(runner.Poll(next.Plan.Frame) == Status::Cancelled);
        CHECK(request.HasReturned == true);
        CHECK(runner.GetReport().Completed == 1);
    }
    SECTION("explicit cancellation followed by a late poll")
    {
        next.Prepare(runner, 2, true);
        REQUIRE(next.Begin(runner) == Status::Pending);
        REQUIRE(runner.Poll(next.Plan.Frame) == Status::Pending);
        CHECK(runner.Cancel() == Status::Cancelled);
        CHECK(runner.Poll(next.Plan.Frame) == Status::Cancelled);
        CHECK(next.Begin(runner) == Status::Stale);
    }
    CheckResult(runner, {1, 1});
    recovery.Prepare(runner, 3, false);
    RunHost(recovery, runner);
    CheckResult(runner, {3, 2});
}

struct Session final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    StaticArray<rhi::RasterBinding, 2> Reflection{{
        {0, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, sizeof(uint32)},
        {1, rhi::RasterBindingKind::StorageReadWrite, rhi::RasterVisibility::Compute, sizeof(uint32)},
    }};
    rhi::RasterShaderDescription Visibility{};
    rhi::RasterShaderDescription Output{};

    Session()
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = rhi::Backend::WebGPU;
        rhi::DeviceDescription description;
        description.Required.Compute = true;
        REQUIRE(rhi::CreateDevice({}, {}, description, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});
        Visibility.Artifact.Stage = rhi::ShaderStage::Compute;
        Visibility.Artifact.Wgsl = "reference compute metadata";
        Visibility.Artifact.WgslEntry = "ComputeMain";
        Visibility.Bindings = {&Reflection[1], 1};
        Output = Visibility;
        Output.Bindings = Reflection;
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session()
    {
        rhi::Shutdown();
    }
    void Bind(Frame& inoutFrame) const
    {
        inoutFrame.Programs[VISIBILITY] =
        {
            .ComputeOrNull = &Visibility,
            .Surface = Surface,
            .Target = { .Width = WIDTH, .Height = 1, .ShouldPresentToSurface = false },
        };
        inoutFrame.Programs[OUTPUT] = inoutFrame.Programs[VISIBILITY];
        inoutFrame.Programs[OUTPUT].ComputeOrNull = &Output;
    }
};

TEST_CASE("GPU history clears a private seed and reports a lost committed owner", "[graph-frame]")
{
    Session session;
    constexpr Sha256Digest IDENTITY{{1}};
    constexpr GraphRequirements GPU_ONLY{ .TargetMask = ~uint32{0} };
    constexpr GraphPassRequirements PROGRAM
    {
        .Requirements = GPU_ONLY,
        .Operation = GraphOperation::Compute,
        .ArtifactMask = ~uint32{0},
    };
    GraphEligibility inventory;
    REQUIRE(DescribeGraphExecutors({IDENTITY, GPU_ONLY, {&PROGRAM, 1}},
                                   {
                                       .Devices = {&session.Device, 1},
                                   },
                                   inventory) == GraphEligibilityStatus::Ready);
    constexpr GraphStorageDescription HISTORY_BUFFER
    {
        .Name = {"history", 7},
        .Format = GraphStorage::Records,
        .Width = WIDTH,
        .ElementBytes = sizeof(uint32),
        .IsHistory = true,
    };
    constexpr GraphVersionUse UPDATE{0, 0, 0, 1};
    const GraphTopology topology
    {
        .Identity = IDENTITY,
        .Configuration = {"Default", 7},
        .Passes = {PASSES.GetData(), 1},
        .Resources = {&HISTORY_BUFFER, 1},
        .Uses = {&UPDATE, 1},
    };
    constexpr GraphOwnerLimits OWNER{ .Generation = 1, .Bytes = LIMIT_BYTES };
    const GraphScheduleRequest request
    {
        .Frame = {1, 1, 1, true},
        .DefaultOwner = 0,
        .Owners = {&OWNER, 1},
    };
    GraphSchedule plan;
    GraphPlanFailure failure;
    REQUIRE(PlanGraphSchedule(topology, inventory, request, plan, failure) == true);
    constexpr usize BYTES = WIDTH * sizeof(uint32);
    StaticArray<uint8, BYTES> bytes{};
    bytes[0] = 1;
    StaticArray<GraphTransferBinding, 2> bindings{};
    for (GraphTransferBinding& binding : bindings)
    {
        binding.Generation = 1;
        REQUIRE(rhi::CreateBuffer(session.Device, {rhi::BufferRole::Storage, BYTES}, bytes, binding.Buffer) ==
                rhi::RasterStatus::Ready);
    }
    const GraphFrameProgram program
    {
        .ComputeOrNull = &session.Output,
        .Surface = session.Surface,
        .Target = { .Width = WIDTH, .Height = 1, .ShouldPresentToSurface = false },
    };
    GraphFrameRunner runner;
    REQUIRE(runner.Begin(plan, {&program, 1}, bindings) == Status::Pending);
    REQUIRE(runner.Poll(plan.Frame) == Status::Pending);
    REQUIRE(rhi::reference::TransferOccupied[0][0] == true);
    CHECK(runner.GetReport().Submissions == 0);
    SECTION("cancel during reset")
    {
        REQUIRE(runner.Cancel() == Status::Draining);
        rhi::reference::Transfers[0][0] = rhi::RasterStatus::Ready;
        REQUIRE(runner.Poll(plan.Frame) == Status::Cancelled);
        CHECK(runner.GetPublished().IsEmpty() == true);
        CHECK(rhi::reference::TransferOccupied[0][0] == false);
    }
    SECTION("publish after compute and invalidate history on loss")
    {
        rhi::reference::Transfers[0][0] = rhi::RasterStatus::Ready;
        REQUIRE(runner.Poll(plan.Frame) == Status::Pending);
        REQUIRE(runner.GetReport().Submissions == 1);
        rhi::reference::Completed = rhi::reference::Submitted;
        REQUIRE(runner.Poll(plan.Frame) == Status::Pending);
        REQUIRE(runner.Poll(plan.Frame) == Status::Committed);
        REQUIRE(runner.GetPublished().GetSize() == 1);
        const GraphPublishedCopy& previous = runner.GetPublished()[0];
        CHECK(previous.Binding.Buffer == bindings[1].Buffer);
        CHECK(previous.DescribeInput().IsReady == true);
        rhi::internal::Fail(rhi::backend::PendingToken, rhi::StartupError::DeviceLost);
        CHECK(previous.DescribeInput().IsReady == false);
    }
}

TEST_CASE("A serial frame retires submitted owner work before accepting a retry", "[graph-frame]")
{
    Session session;
    Frame first;
    Frame next;
    GraphFrameRunner runner;
    first.Prepare(runner, 1, true);
    RunHost(first, runner);
    next.Prepare(runner, 2, false, WIDTH, session.Device);
    session.Bind(next);
    SECTION("invalid last dispatch is detected before submitting visibility")
    {
        next.Programs[OUTPUT].Groups[0] = 0;
        CHECK(next.Begin(runner) == Status::Invalid);
        CHECK(rhi::reference::Submitted == 0);
    }
    SECTION("submission cancellation retains its completion")
    {
        REQUIRE(next.Begin(runner) == Status::Pending);
        REQUIRE(runner.Poll(next.Plan.Frame) == Status::Pending);
        REQUIRE(runner.GetReport().Submissions == 1);
        REQUIRE(runner.Cancel() == Status::Draining);
        CHECK(next.Begin(runner) == Status::Invalid);
        CHECK(runner.Poll(next.Plan.Frame) == Status::Draining);
        rhi::reference::Completed = rhi::reference::Submitted;
        CHECK(runner.Poll(next.Plan.Frame) == Status::Cancelled);
        CHECK(next.Begin(runner) == Status::Stale);
    }
    SECTION("readback cancellation consumes no late data")
    {
        REQUIRE(next.Begin(runner) == Status::Pending);
        REQUIRE(runner.Poll(next.Plan.Frame) == Status::Pending);
        rhi::reference::Completed = rhi::reference::Submitted;
        REQUIRE(runner.Poll(next.Plan.Frame) == Status::Pending);
        REQUIRE(runner.Poll(next.Plan.Frame) == Status::Pending);
        REQUIRE(rhi::reference::TransferOccupied[1][0] == true);
        REQUIRE(runner.Cancel() == Status::Draining);
        rhi::reference::Transfers[1][0] = rhi::RasterStatus::Ready;
        CHECK(runner.Poll(next.Plan.Frame) == Status::Cancelled);
        CHECK(rhi::reference::TransferOccupied[1][0] == false);
        CHECK(runner.GetReport().Completed == 1);
    }
    SECTION("owner loss while visibility is outstanding")
    {
        REQUIRE(next.Begin(runner) == Status::Pending);
        REQUIRE(runner.Poll(next.Plan.Frame) == Status::Pending);
        rhi::internal::Fail(rhi::backend::PendingToken, rhi::StartupError::DeviceLost);
        CHECK(runner.Poll(next.Plan.Frame) == Status::DeviceLost);
        CHECK(runner.Poll(next.Plan.Frame) == Status::DeviceLost);
        CHECK(next.Begin(runner) == Status::Stale);
    }
    CheckResult(runner, {1, 1});
}
} // namespace
} // namespace ludus::graphics::renderer::frame_tests
