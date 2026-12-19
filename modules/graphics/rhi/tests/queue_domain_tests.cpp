#include "internal/graph_queue_plan.h"
#include "internal/lifecycle.h"
#include "queue_retirement_ledger.h"
#include "reference_raster.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>

#include <catch2/catch_test_macros.hpp>

// R15b queue domains on the reference backend: the planner, the encoded queue program and the
// independent retirement ledger. Native Metal evidence is in queue_domain_metal_tests.cpp.
namespace ludus::graphics::rhi::backend
{
extern foundation::uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
} // namespace ludus::graphics::rhi::backend
using namespace ludus::foundation;
using namespace ludus::graphics::rhi;
namespace
{
constexpr uint32 EXTERNAL = GRAPH_EXTERNAL_INDEX;
constexpr usize BUFFER_BYTES = 16;

struct QueueSession final
{
    DeviceHandle Device;
    SurfaceHandle Surface;
    explicit QueueSession(bool isAsyncQueueAvailable)
    {
        Shutdown();
        reference::Reset();
        reference::IsAsyncQueueAvailable = isAsyncQueueAvailable;
        backend::ImmediateError = StartupError::None;
        backend::NextFrame = FrameStatus::Ready;
        backend::ActiveKind = Backend::WebGPU;
        DeviceDescription description;
        description.Required.Compute = true;
        description.Preferred.HasAsyncComputeQueue = true;
        REQUIRE(CreateDevice({}, {}, description, Device, Surface) == DeviceStatus::Pending);
        internal::Complete(backend::PendingToken, StartupError::None, {4096, 16384});
        DeviceInfo info;
        REQUIRE(GetDeviceInfo(Device, info) == DeviceStatus::Ready);
        REQUIRE(info.Enabled.HasAsyncComputeQueue == isAsyncQueueAvailable);
        REQUIRE(info.UnmetPreferences.HasAsyncComputeQueue == (isAsyncQueueAvailable == false));
    }
    QueueSession(const QueueSession&) = delete;
    QueueSession& operator=(const QueueSession&) = delete;
    ~QueueSession() noexcept
    {
        Shutdown();
    }
};
struct Kernel final
{
    BufferHandle Buffer;
    ComputeDispatch Dispatch;
    Kernel(DeviceHandle device, bool isWrite, BufferHandle existing = {})
    {
        const StaticArray<uint8, BUFFER_BYTES> bytes{};
        Buffer = existing;
        if (GetStatus(device, Buffer) == RasterStatus::InvalidHandle)
        {
            REQUIRE(
                CreateBuffer(device, {BufferRole::Storage, BUFFER_BYTES}, {bytes.GetData(), BUFFER_BYTES}, Buffer) ==
                RasterStatus::Ready);
        }
        const RasterBinding binding{0,
                                    isWrite ? RasterBindingKind::StorageReadWrite : RasterBindingKind::StorageRead,
                                    RasterVisibility::Compute,
                                    4};
        RasterShaderHandle shader;
        BindingLayoutHandle layout;
        RasterShaderDescription description;
        description.Artifact.Stage = ShaderStage::Compute;
        description.Artifact.Wgsl = "reference-only compute metadata";
        description.Artifact.WgslEntry = "computeMain";
        description.Bindings = {&binding, 1};
        REQUIRE(CreateRasterShader(device, description, shader) == RasterStatus::Ready);
        REQUIRE(CreateBindingLayout(device, {&binding, 1}, layout) == RasterStatus::Ready);
        const RasterBindingResource resource{ .Buffer = Buffer, .Size = BUFFER_BYTES };
        REQUIRE(CreateBindingSet(device, layout, {&resource, 1}, Dispatch.Bindings) == RasterStatus::Ready);
        REQUIRE(CreateComputePipeline(device, {shader, layout}, Dispatch.Pipeline) == RasterStatus::Ready);
    }
};
void AddDispatch(DeviceHandle device, OrderedGraph graph, const Kernel& kernel, GraphVersion version, GraphQueue queue)
{
    const GraphUse use{version, GraphAccessMode::StorageReadWrite, 0, BUFFER_BYTES, RasterVisibility::Compute};
    GraphPassDescription pass;
    pass.Name = queue == GraphQueue::AsyncCompute ? "async compute" : "direct compute";
    pass.Dispatch = &kernel.Dispatch;
    pass.Uses = &use;
    pass.UseCount = 1;
    pass.Queue = queue;
    REQUIRE(AddGraphPass(device, graph, pass) == RasterStatus::Ready);
}
void AddRead(DeviceHandle device, OrderedGraph graph, const Kernel& kernel, GraphVersion version, GraphQueue queue)
{
    const GraphUse use{version, GraphAccessMode::StorageRead, 0, BUFFER_BYTES, RasterVisibility::Compute};
    GraphPassDescription pass;
    pass.Name = "async read";
    pass.Dispatch = &kernel.Dispatch;
    pass.Uses = &use;
    pass.UseCount = 1;
    pass.Queue = queue;
    pass.SideEffect = true;
    REQUIRE(AddGraphPass(device, graph, pass) == RasterStatus::Ready);
}
// Direct write -> asynchronous read (RAW) -> direct overwrite (WAR, and WAW on the direct queue).
// The writer and reader roles are named at each call site.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
OrderedGraph BuildCrossQueueGraph(DeviceHandle device, const Kernel& writer, const Kernel& reader)
{
    OrderedGraph graph;
    REQUIRE(CreateOrderedGraph(device, graph) == RasterStatus::Ready);
    GraphVersion input;
    GraphVersion first;
    GraphVersion second;
    REQUIRE(ImportGraphBuffer(device, graph, writer.Buffer, input) == RasterStatus::Ready);
    REQUIRE(NextGraphVersion(device, graph, input, first) == RasterStatus::Ready);
    REQUIRE(NextGraphVersion(device, graph, first, second) == RasterStatus::Ready);
    AddDispatch(device, graph, writer, first, GraphQueue::Direct);
    AddRead(device, graph, reader, first, GraphQueue::AsyncCompute);
    AddDispatch(device, graph, writer, second, GraphQueue::Direct);
    REQUIRE(AddGraphRoot(device, graph, second, GraphRoot::History) == RasterStatus::Ready);
    return graph;
}
} // namespace

TEST_CASE("R15b planner waits once per pass on the latest required pass of the other queue", "[rhi][graph][r15b]")
{
    // 0 D writes X; 1 A reads X (RAW); 2 A writes Y; 3 D reads Y (RAW) and writes X (WAR after 1);
    // 4 D is culled; 5 A reads X (RAW after 3); 6 D writes Z after 5 (WAW); 7 D reads Y again
    // (RAW after 2, already ordered by the wait before 6). Imports feed 2; 6 feeds a final use.
    const StaticArray<internal::GraphQueuePass, 8> passes{{
        {true, GraphQueue::Direct},
        {true, GraphQueue::AsyncCompute},
        {true, GraphQueue::AsyncCompute},
        {true, GraphQueue::Direct},
        {false, GraphQueue::Direct},
        {true, GraphQueue::AsyncCompute},
        {true, GraphQueue::Direct},
        {true, GraphQueue::Direct},
    }};
    const StaticArray<GraphDependency, 10> dependencies{{
        {EXTERNAL, 2, 0, GraphHazard::ReadAfterWrite},
        {0, 1, 0, GraphHazard::ReadAfterWrite},
        {1, 3, 0, GraphHazard::WriteAfterRead},
        {2, 3, 1, GraphHazard::ReadAfterWrite},
        {3, 4, 0, GraphHazard::ReadAfterWrite},
        {3, 5, 0, GraphHazard::ReadAfterWrite},
        {5, 6, 2, GraphHazard::WriteAfterWrite},
        {2, 7, 1, GraphHazard::ReadAfterWrite},
        {0, 3, 0, GraphHazard::WriteAfterWrite},
        {6, EXTERNAL, 2, GraphHazard::ReadAfterWrite},
    }};
    StaticArray<internal::GraphQueuePassPlan, 8> plans{};
    StaticArray<GraphQueueWait, 10> waits{};
    internal::GraphQueuePlanSummary summary;
    REQUIRE(internal::PlanGraphQueues({passes.GetData(), passes.GetSize()},
                                      {dependencies.GetData(), dependencies.GetSize()},
                                      {plans.GetData(), plans.GetSize()},
                                      {waits.GetData(), waits.GetSize()},
                                      summary) == true);
    CHECK(summary.AsyncComputePasses == 3);
    CHECK(summary.JoinSignal == 5);
    // Encoded waits before 1, 3, 5 and 6, plus the start wait and the completion join.
    CHECK(summary.EncodedQueueWaits == 6);
    CHECK(plans[0].ShouldSignalAfter == true);
    CHECK(plans[1].WaitSignal == 0);
    CHECK(plans[1].ShouldSignalAfter == false);
    CHECK(plans[2].ShouldSignalAfter == true);
    CHECK(plans[3].WaitSignal == 2);
    CHECK(plans[3].ShouldSignalAfter == true);
    CHECK(plans[4].WaitSignal == EXTERNAL);
    CHECK(plans[5].WaitSignal == 3);
    CHECK(plans[6].WaitSignal == 5);
    CHECK(plans[7].WaitSignal == EXTERNAL);
    CHECK(plans[7].Latest[internal::GetGraphQueueIndex(GraphQueue::AsyncCompute)] == 2);
    // The culled pass never signals or waits, and its dependencies get no wait entries.
    CHECK(plans[4].ShouldSignalAfter == false);
    // Cross-queue entries in dependency order: EXT->2, 0->1, 1->3, 2->3, 3->5, 5->6, 2->7.
    REQUIRE(summary.QueueWaitCount == 7);
    const StaticArray<GraphQueueWait, 7> expected{{
        {0, EXTERNAL, 2, GraphQueue::Direct, GraphQueue::AsyncCompute, true},
        {1, 0, 1, GraphQueue::Direct, GraphQueue::AsyncCompute, true},
        {2, 1, 3, GraphQueue::AsyncCompute, GraphQueue::Direct, false},
        {3, 2, 3, GraphQueue::AsyncCompute, GraphQueue::Direct, true},
        {5, 3, 5, GraphQueue::Direct, GraphQueue::AsyncCompute, true},
        {6, 5, 6, GraphQueue::AsyncCompute, GraphQueue::Direct, true},
        {7, 2, 7, GraphQueue::AsyncCompute, GraphQueue::Direct, false},
    }};
    for (usize i = 0; i < expected.GetSize(); ++i)
    {
        CAPTURE(i);
        CHECK(waits[i].Dependency == expected[i].Dependency);
        CHECK(waits[i].Signal == expected[i].Signal);
        CHECK(waits[i].Wait == expected[i].Wait);
        CHECK(waits[i].SignalQueue == expected[i].SignalQueue);
        CHECK(waits[i].WaitQueue == expected[i].WaitQueue);
        CHECK(waits[i].IsEncoded == expected[i].IsEncoded);
    }
}

TEST_CASE("R15b planner rejects malformed dependencies and plans nothing for one queue", "[rhi][graph][r15b]")
{
    const StaticArray<internal::GraphQueuePass, 2> passes{{
        {true, GraphQueue::Direct},
        {true, GraphQueue::Direct},
    }};
    StaticArray<internal::GraphQueuePassPlan, 2> plans{};
    StaticArray<GraphQueueWait, 2> waits{};
    internal::GraphQueuePlanSummary summary;
    const StaticArray<GraphDependency, 1> backward{{{1, 0, 0, GraphHazard::ReadAfterWrite}}};
    CHECK(internal::PlanGraphQueues({passes.GetData(), passes.GetSize()},
                                    {backward.GetData(), backward.GetSize()},
                                    {plans.GetData(), plans.GetSize()},
                                    {waits.GetData(), waits.GetSize()},
                                    summary) == false);
    const StaticArray<GraphDependency, 1> outside{{{0, 2, 0, GraphHazard::ReadAfterWrite}}};
    CHECK(internal::PlanGraphQueues({passes.GetData(), passes.GetSize()},
                                    {outside.GetData(), outside.GetSize()},
                                    {plans.GetData(), plans.GetSize()},
                                    {waits.GetData(), waits.GetSize()},
                                    summary) == false);
    const StaticArray<GraphDependency, 2> serial{{
        {EXTERNAL, 0, 0, GraphHazard::ReadAfterWrite},
        {0, 1, 0, GraphHazard::ReadAfterWrite},
    }};
    REQUIRE(internal::PlanGraphQueues({passes.GetData(), passes.GetSize()},
                                      {serial.GetData(), serial.GetSize()},
                                      {plans.GetData(), plans.GetSize()},
                                      {waits.GetData(), waits.GetSize()},
                                      summary) == true);
    CHECK(summary.QueueWaitCount == 0);
    CHECK(summary.EncodedQueueWaits == 0);
    CHECK(summary.AsyncComputePasses == 0);
    CHECK(summary.JoinSignal == EXTERNAL);
}

TEST_CASE("R15b ledger flags premature reuse at an intermediate completion", "[rhi][r15b][ledger]")
{
    testing::RetirementLedger ledger;
    const usize produced = ledger.AddBacking();
    const usize independent = ledger.AddBacking();
    const usize cancelled = ledger.AddBacking();
    // One two-queue graph: the asynchronous producer and the direct consumer both reach produced.
    const testing::LedgerSubmission graph = ledger.Admit(produced, true, true);
    const testing::LedgerSubmission other = ledger.Admit(independent, false, true);
    const testing::LedgerSubmission dropped = ledger.Admit(cancelled, true, false);
    REQUIRE(graph != testing::LEDGER_SUBMISSION_CAPACITY);
    ledger.Submit(graph);
    ledger.Submit(other);
    CHECK(ledger.IsReusable(produced) == false);
    // Cancellation before submit never reaches the queues.
    ledger.Cancel(dropped);
    CHECK(ledger.Observe(cancelled, true) == true);

    SECTION("Producer completes first while the dependent consumer is still in flight")
    {
        ledger.Complete(graph, GraphQueue::AsyncCompute);
        // Synthetic premature eligibility: a backend that retired at the producer's completion.
        // The final bytes would still match, because the consumer had already read them.
        CHECK(ledger.Observe(produced, true) == false);
        CHECK(ledger.GetViolationCount() == 1);
        ledger.Complete(graph, GraphQueue::Direct);
        CHECK(ledger.Observe(produced, true) == true);
    }
    SECTION("Consumer queue completes first; reuse waits for the joined completion")
    {
        ledger.Complete(graph, GraphQueue::Direct);
        CHECK(ledger.Observe(produced, false) == true);
        ledger.Complete(graph, GraphQueue::AsyncCompute);
        CHECK(ledger.Observe(produced, true) == true);
        CHECK(ledger.GetViolationCount() == 0);
    }
    SECTION("Withheld reuse is conservative, not a violation")
    {
        ledger.Complete(graph, GraphQueue::Direct);
        ledger.Complete(graph, GraphQueue::AsyncCompute);
        CHECK(ledger.Observe(produced, false) == true);
        CHECK(ledger.GetWithheldCount() == 1);
        CHECK(ledger.GetViolationCount() == 0);
    }
    CHECK(ledger.Observe(independent, false) == true);
    ledger.Complete(other, GraphQueue::AsyncCompute);
    CHECK(ledger.Observe(independent, true) == true);
}

TEST_CASE("R15b asynchronous schedules need the capability and keep the serial control", "[rhi][graph][r15b]")
{
    QueueSession session(false);
    DeviceInfo info;
    REQUIRE(GetDeviceInfo(session.Device, info) == DeviceStatus::Ready);
    CHECK(info.Profile.Queues.AsyncComputeTopology == QueueTopology::Unavailable);
    CHECK(info.Profile.Queues.Direct.IsCreated == true);
    Kernel writer(session.Device, true);
    Kernel reader(session.Device, false, writer.Buffer);
    OrderedGraph graph = BuildCrossQueueGraph(session.Device, writer, reader);
    GraphReport report;
    report.LivePasses = 99;
    CHECK(CompileOrderedGraph(session.Device, graph, report, { .Schedule = GraphQueueSchedule::Asynchronous }) ==
          RasterStatus::Unsupported);
    CHECK(report.LivePasses == 99);
    CHECK(CompileOrderedGraph(session.Device, graph, report, { .Schedule = static_cast<GraphQueueSchedule>(7) }) ==
          RasterStatus::InvalidDescription);
    // The serial control compiles the same authored list onto the direct queue.
    REQUIRE(CompileOrderedGraph(session.Device, graph, report) == RasterStatus::Ready);
    CHECK(report.Schedule == GraphQueueSchedule::Serial);
    CHECK(report.AsyncComputePasses == 0);
    CHECK(report.QueueWaitCount == 0);
    CHECK(report.HasCompletionJoin == false);
    CHECK(report.DirectQueueKindSwitches == 0);
    GraphPassDiagnostic pass;
    REQUIRE(GetGraphPassDiagnostic(session.Device, graph, 1, pass) == RasterStatus::Ready);
    CHECK(pass.Queue == GraphQueue::Direct);
    GraphQueueWait wait;
    CHECK(GetGraphQueueWait(session.Device, graph, 0, wait) == RasterStatus::InvalidDescription);
    SubmissionToken token;
    REQUIRE(ExecuteOrderedGraph(session.Device, session.Surface, graph, token) == RasterStatus::Ready);
    CHECK(reference::Dispatches == 3);
    CHECK(reference::QueueEventCount == 0);
}

TEST_CASE("R15b graph passes reject invalid queue domains before compilation", "[rhi][graph][r15b]")
{
    QueueSession session(true);
    Kernel writer(session.Device, true);
    OrderedGraph graph;
    REQUIRE(CreateOrderedGraph(session.Device, graph) == RasterStatus::Ready);
    GraphVersion input;
    GraphVersion output;
    REQUIRE(ImportGraphBuffer(session.Device, graph, writer.Buffer, input) == RasterStatus::Ready);
    REQUIRE(NextGraphVersion(session.Device, graph, input, output) == RasterStatus::Ready);
    const GraphUse use{output, GraphAccessMode::StorageReadWrite, 0, BUFFER_BYTES, RasterVisibility::Compute};
    GraphPassDescription pass;
    pass.Name = "invalid queue";
    pass.Dispatch = &writer.Dispatch;
    pass.Uses = &use;
    pass.UseCount = 1;
    pass.Queue = static_cast<GraphQueue>(7);
    CHECK(AddGraphPass(session.Device, graph, pass) == RasterStatus::InvalidDescription);
    pass.Queue = GraphQueue::AsyncCompute;
    CHECK(AddGraphPass(session.Device, graph, pass) == RasterStatus::Ready);
}

TEST_CASE("R15b asynchronous graphs encode the planned queue program and join before completion", "[rhi][graph][r15b]")
{
    QueueSession session(true);
    DeviceInfo info;
    REQUIRE(GetDeviceInfo(session.Device, info) == DeviceStatus::Ready);
    REQUIRE(info.Profile.Queues.AsyncComputeTopology == QueueTopology::SeparateQueue);
    Kernel writer(session.Device, true);
    Kernel reader(session.Device, false, writer.Buffer);
    OrderedGraph graph = BuildCrossQueueGraph(session.Device, writer, reader);
    GraphReport report;
    // R15a worker recording is not combined with queue overlap.
    CHECK(CompileOrderedGraph(session.Device,
                              graph,
                              report,
                              { .Schedule = GraphQueueSchedule::Asynchronous, .RecordingWorkers = 1 }) ==
          RasterStatus::Unsupported);
    REQUIRE(CompileOrderedGraph(session.Device, graph, report, { .Schedule = GraphQueueSchedule::Asynchronous }) ==
            RasterStatus::Ready);
    CHECK(report.Schedule == GraphQueueSchedule::Asynchronous);
    CHECK(report.AsyncComputePasses == 1);
    CHECK(report.HasCompletionJoin == true);
    // Waits before passes 1 and 2, the start wait and the join.
    CHECK(report.EncodedQueueWaits == 4);
    REQUIRE(report.QueueWaitCount == 2);
    GraphQueueWait raw;
    GraphQueueWait war;
    REQUIRE(GetGraphQueueWait(session.Device, graph, 0, raw) == RasterStatus::Ready);
    REQUIRE(GetGraphQueueWait(session.Device, graph, 1, war) == RasterStatus::Ready);
    GraphDependency rawDependency;
    GraphDependency warDependency;
    REQUIRE(GetGraphDependency(session.Device, graph, raw.Dependency, rawDependency) == RasterStatus::Ready);
    REQUIRE(GetGraphDependency(session.Device, graph, war.Dependency, warDependency) == RasterStatus::Ready);
    CHECK(rawDependency.Hazard == GraphHazard::ReadAfterWrite);
    CHECK(raw.Signal == 0);
    CHECK(raw.Wait == 1);
    CHECK(raw.WaitQueue == GraphQueue::AsyncCompute);
    CHECK(raw.IsEncoded == true);
    CHECK(warDependency.Hazard == GraphHazard::WriteAfterRead);
    CHECK(war.Signal == 1);
    CHECK(war.Wait == 2);
    CHECK(war.WaitQueue == GraphQueue::Direct);
    CHECK(war.IsEncoded == true);
    GraphResourceDiagnostic resource;
    REQUIRE(GetGraphResourceDiagnostic(session.Device, graph, 0, resource) == RasterStatus::Ready);
    CHECK(resource.FirstQueue == GraphQueue::Direct);
    CHECK(resource.LastQueue == GraphQueue::Direct);
    CHECK(resource.QueueHandoffs == 2);

    SubmissionToken token;
    REQUIRE(ExecuteOrderedGraph(session.Device, session.Surface, graph, token) == RasterStatus::Ready);
    using Kind = reference::QueueEventKind;
    const StaticArray<reference::QueueEvent, 9> expected{{
        {Kind::Begin, GraphQueue::Direct, EXTERNAL, 1},
        {Kind::Dispatch, GraphQueue::Direct, EXTERNAL, 0},
        {Kind::Signal, GraphQueue::Direct, 0, 2},
        {Kind::Wait, GraphQueue::AsyncCompute, 1, 2},
        {Kind::Dispatch, GraphQueue::AsyncCompute, EXTERNAL, 0},
        {Kind::Signal, GraphQueue::AsyncCompute, 1, 1},
        {Kind::Wait, GraphQueue::Direct, 2, 1},
        {Kind::Dispatch, GraphQueue::Direct, EXTERNAL, 0},
        {Kind::End, GraphQueue::Direct, EXTERNAL, 2},
    }};
    REQUIRE(reference::QueueEventCount == expected.GetSize());
    for (usize i = 0; i < expected.GetSize(); ++i)
    {
        CAPTURE(i);
        CHECK(reference::QueueEvents[i].Kind == expected[i].Kind);
        CHECK(reference::QueueEvents[i].Queue == expected[i].Queue);
        CHECK(reference::QueueEvents[i].Pass == expected[i].Pass);
        CHECK(reference::QueueEvents[i].Value == expected[i].Value);
    }
    CHECK(reference::IsQueueProgramActive == false);
    // One token covers both queues: it completes with the frame after the join.
    CHECK(GetStatus(session.Device, token) == RasterStatus::Pending);
    reference::Completed = reference::Submitted;
    CHECK(GetStatus(session.Device, token) == RasterStatus::Ready);
}

TEST_CASE("R15b a failed queue program start faults without leaving a queue selected", "[rhi][graph][r15b]")
{
    QueueSession session(true);
    Kernel writer(session.Device, true);
    Kernel reader(session.Device, false, writer.Buffer);
    OrderedGraph graph = BuildCrossQueueGraph(session.Device, writer, reader);
    GraphReport report;
    REQUIRE(CompileOrderedGraph(session.Device, graph, report, { .Schedule = GraphQueueSchedule::Asynchronous }) ==
            RasterStatus::Ready);
    reference::QueueBeginResult = RasterStatus::OutOfMemory;
    SubmissionToken token;
    CHECK(ExecuteOrderedGraph(session.Device, session.Surface, graph, token) == RasterStatus::OutOfMemory);
    CHECK(reference::Dispatches == 0);
    CHECK(reference::IsQueueProgramActive == false);
    CHECK(reference::SelectedQueue == GraphQueue::Direct);
}
