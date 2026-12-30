#include "graph_fork_fixture.hpp"
#include "internal/lifecycle.h"
#include "reference_raster.h"

#include <atomic>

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

    explicit Session(rhi::WindowInfo window = {})
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = rhi::Backend::WebGPU;
        rhi::DeviceDescription description;
        description.Required.Compute = true;
        REQUIRE(rhi::CreateDevice({}, window, description, Device, Surface) == rhi::DeviceStatus::Pending);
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
#if !defined(__EMSCRIPTEN__)
struct ForkSession final
{
    Session First;
    StaticArray<rhi::DeviceHandle, 2> Devices{First.Device};
    StaticArray<rhi::SurfaceHandle, 2> Surfaces{First.Surface};
    uint32 SecondToken = 0;

    ForkSession()
    {
        rhi::reference::OwnerLimit = Devices.GetSize();
        rhi::DeviceDescription description;
        description.Required.Compute = true;
        REQUIRE(rhi::CreateDevice({}, {}, description, Devices[1], Surfaces[1]) == rhi::DeviceStatus::Pending);
        SecondToken = rhi::backend::PendingToken;
        rhi::internal::Complete(SecondToken, rhi::StartupError::None, {4096, 16384});
    }
    ForkSession(const ForkSession&) = delete;
    ForkSession& operator=(const ForkSession&) = delete;
    ~ForkSession()
    {
        static_cast<void>(rhi::DestroyDevice(Devices[1]));
        static_cast<void>(rhi::DestroyDevice(Devices[0]));
        rhi::reference::OwnerLimit = 1;
    }
};

void WaitForSeed(GraphFrameRunner& inoutRunner, const ForkFrame& frame)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(5)) == time::TimeStatus::Ok);
    Status status = Status::Pending;
    while (status == Status::Pending && inoutRunner.GetReport().Completed == 0 &&
           deadline.IsExpired(time::Now()) == false)
    {
        status = inoutRunner.Poll(frame.Plan.Frame);
        threading::YieldThread();
    }
    REQUIRE(status == Status::Pending);
    REQUIRE(inoutRunner.GetReport().Completed == 1);
    REQUIRE(inoutRunner.GetIntervals()[SEED].Activity == GraphFrameActivity::Worker);
}

void CompleteOwner(usize slot)
{
    rhi::reference::OwnerProgress& owner = rhi::reference::Owners[slot];
    REQUIRE(owner.Submitted != 0);
    owner.Completed = owner.Submitted;
}

void FinishReadback(uint32 value)
{
    REQUIRE(rhi::reference::TransferOccupied[1][0] == true);
    // This backend records dispatch metadata. Supply distinct simulated branch outputs.
    for (usize x = 0; x < WIDTH; ++x)
    {
        std::memcpy(&rhi::reference::ReadbackBytes[0][x * sizeof(value)], &value, sizeof(value));
    }
    rhi::reference::Transfers[1][0] = rhi::RasterStatus::Ready;
}

enum class BranchScenario : uint8
{
    UploadFailure,
    LeftFirst,
    RightFirst,
    Cancel,
    Loss,
};

void RunBranches(BranchScenario scenario)
{
    ForkSession session;
    ForkFrame frame;
    GraphFrameRunner runner;
    frame.Prepare(runner, 1, true, session.Devices, session.Surfaces, session.First.Output);
    REQUIRE(frame.Begin(runner) == Status::Pending);
    WaitForSeed(runner, frame);
    const GraphFrameIdentity identity = frame.Plan.Frame;
    REQUIRE(runner.Poll(identity) == Status::Pending);
    REQUIRE(runner.GetReport().Transfers.Uploads == 2);
    REQUIRE(runner.GetReport().Submissions == 0);
    REQUIRE(rhi::reference::TransferOccupied[0][0] == true);
    REQUIRE(rhi::reference::TransferOccupied[0][1] == true);
    if (scenario == BranchScenario::UploadFailure)
    {
        rhi::reference::Transfers[0][0] = rhi::RasterStatus::Failed;
        REQUIRE(runner.Poll(identity) == Status::Draining);
        REQUIRE(runner.GetReport().Submissions == 0);
        REQUIRE(rhi::reference::TransferOccupied[0][1] == true);
        rhi::reference::Transfers[0][1] = rhi::RasterStatus::Ready;
        REQUIRE(runner.Poll(identity) == Status::Failed);
        CHECK(rhi::reference::TransferOccupied[0][1] == false);
        CHECK(runner.GetPublished().IsEmpty() == true);
        return;
    }
    rhi::reference::Transfers[0][1] = rhi::RasterStatus::Ready;
    REQUIRE(runner.Poll(identity) == Status::Pending);
    REQUIRE(runner.GetReport().Submissions == 1);
    REQUIRE(runner.GetIntervals()[RIGHT].Activity == GraphFrameActivity::Queue);
    CHECK(runner.GetIntervals()[LEFT].Activity == GraphFrameActivity::None);
    rhi::reference::Transfers[0][0] = rhi::RasterStatus::Ready;
    REQUIRE(runner.Poll(identity) == Status::Pending);
    REQUIRE(runner.GetReport().Submissions == 2);
    REQUIRE(runner.GetReport().PeakInFlight == 2);
    REQUIRE(runner.Poll(identity) == Status::Pending);
    CHECK(runner.GetReport().Completed == 1);
    CHECK(runner.GetReport().Transfers.Readbacks == 0);
    CHECK(runner.GetReport().Submissions == 2);
    if (scenario == BranchScenario::Cancel)
    {
        REQUIRE(runner.Cancel() == Status::Draining);
        CompleteOwner(0);
        REQUIRE(runner.Poll(identity) == Status::Draining);
        CHECK(frame.Begin(runner) == Status::Invalid);
        CompleteOwner(1);
        REQUIRE(runner.Poll(identity) == Status::Cancelled);
        CHECK(runner.GetReport().Transfers.Readbacks == 0);
        CHECK(runner.GetPublished().IsEmpty() == true);
        return;
    }
    if (scenario == BranchScenario::Loss)
    {
        rhi::internal::Fail(session.SecondToken, rhi::StartupError::DeviceLost);
        REQUIRE(runner.Poll(identity) == Status::Draining);
        CompleteOwner(0);
        REQUIRE(runner.Poll(identity) == Status::DeviceLost);
        CHECK(runner.GetPublished().IsEmpty() == true);
        return;
    }
    const bool isLeftFirst = scenario == BranchScenario::LeftFirst;
    constexpr uint64 BRANCH_BYTES = WIDTH * sizeof(uint32);
    constexpr uint32 FIRST_VALUE = 11;
    constexpr uint32 SECOND_VALUE = 29;
    CompleteOwner(isLeftFirst == true ? 0 : 1);
    REQUIRE(runner.Poll(identity) == Status::Pending);
    REQUIRE(runner.GetReport().Completed == 2);
    REQUIRE(runner.GetReport().Transfers.Readbacks == 1);
    CHECK(runner.GetIntervals()[isLeftFirst == true ? LEFT : RIGHT].EndNanoseconds != 0);
    CHECK(runner.GetIntervals()[isLeftFirst == true ? RIGHT : LEFT].EndNanoseconds == 0);
    FinishReadback(isLeftFirst == true ? FIRST_VALUE : SECOND_VALUE);
    REQUIRE(runner.Poll(identity) == Status::Pending);
    REQUIRE(runner.Poll(identity) == Status::Pending);
    REQUIRE(runner.GetReport().Transfers.LogicalBytes == 3 * BRANCH_BYTES);
    CompleteOwner(isLeftFirst == true ? 1 : 0);
    REQUIRE(runner.Poll(identity) == Status::Pending);
    REQUIRE(runner.GetReport().Completed == 3);
    REQUIRE(runner.GetReport().Transfers.Readbacks == 2);
    REQUIRE(runner.Poll(identity) == Status::Pending);
    CHECK(runner.GetPublished().IsEmpty() == true);
    FinishReadback(isLeftFirst == true ? SECOND_VALUE : FIRST_VALUE);
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(5)) == time::TimeStatus::Ok);
    Status result = Status::Pending;
    while (result == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        result = runner.Poll(identity);
        threading::YieldThread();
    }
    REQUIRE(result == Status::Committed);
    CHECK(runner.GetReport().Completed == PASS_COUNT);
    CHECK(runner.GetReport().Transfers.LogicalBytes == 4 * BRANCH_BYTES);
    const GraphPublishedCopy& output = GetVersion(runner, JOIN);
    for (usize x = 0; x < WIDTH; ++x)
    {
        CHECK(Read<uint32>(output.Binding.Host, x) == LEFT_WEIGHT * FIRST_VALUE + SECOND_VALUE);
    }
    CHECK(runner.GetIntervals()[JOIN].StartNanoseconds >= runner.GetIntervals()[RIGHT].EndNanoseconds);
    CHECK(runner.GetIntervals()[JOIN].StartNanoseconds >= runner.GetIntervals()[LEFT].EndNanoseconds);
}

TEST_CASE("Two device branches release independently and join in binding order", "[graph-frame][graph-fork]")
{
    SECTION("one failed upload drains the other before storage reuse")
    {
        RunBranches(BranchScenario::UploadFailure);
    }
    SECTION("left before right")
    {
        RunBranches(BranchScenario::LeftFirst);
    }
    SECTION("right before left")
    {
        RunBranches(BranchScenario::RightFirst);
    }
    SECTION("cancel with both devices outstanding")
    {
        RunBranches(BranchScenario::Cancel);
    }
    SECTION("loss drains the surviving owner")
    {
        RunBranches(BranchScenario::Loss);
    }
}

// The last pass has no data edge to the host work. Presentation must still wait
// for it, and a cancellation must retain the worker's borrowed context.
TEST_CASE("An independent presentation cannot escape a failed host branch", "[graph-frame][graph-fork]")
{
    uint8 view = 0;
    const rhi::WindowInfo window
    {
        .System = platform::WindowSystem::Cocoa,
        .Width = WIDTH,
        .Height = 1,
        .CocoaView = &view,
    };
    Session session(window);
    constexpr Sha256Digest IDENTITY{{1}};
    constexpr GraphRequirements PORTABLE{ .CanRunOnCpu = true, .TargetMask = ~uint32{0} };
    constexpr StaticArray<GraphPassRequirements, 2> REQUIREMENTS{{
        { .Requirements = PORTABLE },
        { .Requirements = PORTABLE, .Operation = GraphOperation::Present },
    }};
    const GraphExecutorRequest allowed
    {
        .IsCpuAllowed = true,
        .Devices = {&session.Device, 1},
        .Presentation = session.Surface,
    };
    GraphEligibility inventory;
    REQUIRE(DescribeGraphExecutors({IDENTITY, PORTABLE, REQUIREMENTS}, allowed, inventory) ==
            GraphEligibilityStatus::Ready);
    constexpr StaticArray<GraphPassIdentity, 2> NAMES{{
        { .Name = {"host", 4} },
        { .Name = {"present", 7}, .IsOutput = true },
    }};
    const GraphTopology topology{ .Identity = IDENTITY, .Configuration = {"Default", 7}, .Passes = NAMES };
    constexpr StaticArray<GraphOwnerLimits, 2> OWNERS{{
        { .Generation = 1, .Bytes = LIMIT_BYTES },
        { .Generation = 2, .Bytes = LIMIT_BYTES },
    }};
    const GraphPin pin{NAMES[1].Name, GPU};
    const GraphScheduleRequest request
    {
        .Frame = {1, 1, 1, true},
        .DefaultOwner = HOST,
        .CanOverlap = true,
        .Pins = {&pin, 1},
        .Owners = OWNERS,
    };
    GraphSchedule plan;
    GraphPlanFailure failure;
    REQUIRE(PlanGraphSchedule(topology, inventory, request, plan, failure) == true);
    struct Gate final
    {
        std::atomic<bool> HasStarted{false};
        std::atomic<bool> CanFinish{false};
        bool HasEncoded = false;
    } gate;
    const auto run = [](const GraphFramePass& pass) noexcept {
        Gate& control = *static_cast<Gate*>(pass.ContextOrNull);
        control.HasStarted.store(true);
        const uint64 start = time::NowTicks();
        while (control.CanFinish.load() == false && time::NowTicks() - start < time::Seconds(5).Nanoseconds)
        {
            threading::YieldThread();
        }
        return false;
    };
    const auto encode = [](const GraphFramePass& pass, rhi::OrderedGraph) noexcept {
        static_cast<Gate*>(pass.ContextOrNull)->HasEncoded = true;
        return rhi::RasterStatus::Failed;
    };
    StaticArray<GraphFrameProgram, 2> programs{{
        { .RunOrNull = run, .ContextOrNull = &gate },
        {
            .EncodeOrNull = encode,
            .Surface = session.Surface,
            .Target = { .Width = WIDTH, .Height = 1, .ShouldPresentToSurface = true },
            .ContextOrNull = &gate,
        },
    }};
    GraphFrameRunner runner;
    {
        programs[1].Surface = {};
        CHECK(runner.Begin(plan, programs, {nullptr, 0}) == Status::Invalid);
        REQUIRE(gate.HasStarted.load() == false);
        programs[1].Surface = session.Surface;
    }
    REQUIRE(runner.Begin(plan, programs, {nullptr, 0}) == Status::Pending);
    REQUIRE(runner.Poll(plan.Frame) == Status::Pending);
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(5)) == time::TimeStatus::Ok);
    while (gate.HasStarted.load() == false && deadline.IsExpired(time::Now()) == false)
    {
        threading::YieldThread();
    }
    REQUIRE(gate.HasStarted.load() == true);
    REQUIRE(runner.Poll(plan.Frame) == Status::Pending);
    CHECK(gate.HasEncoded == false);
    Status expected = Status::Failed;
    SECTION("explicit cancellation drains the worker")
    {
        REQUIRE(runner.Cancel() == Status::Draining);
        REQUIRE(runner.Poll(plan.Frame) == Status::Draining);
        expected = Status::Cancelled;
    }
    SECTION("worker failure aborts presentation")
    {
        expected = Status::Failed;
    }
    gate.CanFinish.store(true);
    Status status = runner.GetReport().Status;
    while ((status == Status::Pending || status == Status::Draining) && deadline.IsExpired(time::Now()) == false)
    {
        status = runner.Poll(plan.Frame);
        threading::YieldThread();
    }
    CHECK(status == expected);
    CHECK(runner.GetIntervals()[0].Activity == GraphFrameActivity::Worker);
    CHECK(gate.HasEncoded == false);
    CHECK(runner.GetReport().Submissions == 0);
    CHECK(runner.GetCommittedFrame().Frame == 0);
}
#endif
} // NAMESpace
} // NAMESpace ludus::graphics::renderer::frame_tests
