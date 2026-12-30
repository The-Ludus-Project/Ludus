#include "graph_transfer_fixture.hpp"
#include "internal/lifecycle.h"
#include "reference_raster.h"

#include <ludus/graphics/rhi/lifetime.h>

namespace ludus::graphics::rhi::backend
{
extern foundation::uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
} // namespace ludus::graphics::rhi::backend

namespace ludus::graphics::renderer::transfer_tests
{
namespace
{
using Status = GraphTransferStatus;
constexpr usize PITCH = 16;
constexpr usize BYTES = PITCH * ROW_COUNT;
constexpr usize PAYLOAD = DEPTH_WIDTH * ROW_COUNT * sizeof(float32);

struct Session final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    rhi::BufferHandle Buffer{};
    StaticArray<uint8, BYTES> Data{};
    GraphSchedule Plan;
    GraphTransferQueue Queue;
    Bindings Endpoints{};

    explicit Session(Route route = {FIRST, HOST})
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = rhi::Backend::WebGPU;
        rhi::DeviceDescription description;
        description.Storage.TransferBytes = SLICE_BYTES;
        description.Storage.TransferSlices = 1;
        REQUIRE(rhi::CreateDevice({}, {}, description, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});
        PlanTransfer({&Device, 1}, DEPTH, route, Plan);
        for (usize i = 0; i < BYTES; ++i)
        {
            Data[i] = static_cast<uint8>(i + 1);
        }
        REQUIRE(rhi::CreateBuffer(Device, {rhi::BufferRole::Vertex, BYTES}, Data, Buffer) == rhi::RasterStatus::Ready);
        Endpoints[route.From == HOST ? SOURCE : REPLICA] = { .Generation = 1, .Host = Data };
        Endpoints[route.From == HOST ? REPLICA : SOURCE] = { .Generation = 2, .Buffer = Buffer };
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session()
    {
        Queue.Cancel();
        static_cast<void>(rhi::Destroy(Device, Buffer));
        rhi::Shutdown();
    }
    void Start()
    {
        REQUIRE(Queue.Begin(Plan, Endpoints) == Status::Pending);
        REQUIRE(Queue.Poll() == Status::Pending);
        CHECK(Queue.GetReport().Readbacks == 0);
        REQUIRE(Queue.CompletePass(0, ObservePass(Plan, Queue, 0)) == true);
        REQUIRE(Queue.Poll() == Status::Pending);
        CHECK(Queue.IsReady(1) == false);
    }
};

TEST_CASE("A single owner needs no transfer bindings, staging or tickets", "[graph-transfer]")
{
    GraphSchedule plan;
    PlanTransfer({nullptr, 0}, DEPTH, {HOST, HOST}, plan, false);
    GraphTransferQueue queue;
    REQUIRE(queue.Begin(plan, {nullptr, 0}) == Status::Ready);
    CHECK(queue.IsReady(1) == false);
    for (uint32 pass : plan.Order)
    {
        REQUIRE(queue.CompletePass(pass, ObservePass(plan, queue, pass)) == true);
    }
    CHECK(queue.CanPublish(FRAME) == true);
    CHECK(queue.GetReport().LogicalBytes == 0);
    CHECK(queue.GetReport().StagedBytes == 0);
    CHECK(queue.GetReport().Readbacks == 0);
    CHECK(queue.GetReport().Uploads == 0);
}

TEST_CASE("Graph transfers keep delayed padded depth private and join both readers", "[graph-transfer]")
{
    Session session;
    session.Data = {};
    session.Start();
    GraphTransferQueue& queue = session.Queue;
    CHECK(queue.CanRelease(SOURCE) == false);
    CHECK(queue.Poll() == Status::Pending);
    CHECK(queue.GetProgress(REPLICA).SourceCompletion == 0);
    for (usize row = 0; row < ROW_COUNT; ++row)
    {
        CHECK(queue.GetReport().Readbacks == row + 1);
        REQUIRE(rhi::reference::TransferOccupied[1][0] == true);
        rhi::reference::Transfers[1][0] = rhi::RasterStatus::Ready;
        REQUIRE(queue.Poll() == Status::Pending);
        CHECK(session.Data[0] == 0);
        if (row + 1 < ROW_COUNT)
        {
            REQUIRE(queue.Poll() == Status::Pending);
        }
    }
    CHECK(queue.GetProgress(REPLICA).SourceCompletion == 2);
    CHECK(queue.GetProgress(REPLICA).Completion == 0);
    CHECK(queue.IsReady(1) == false);
    REQUIRE(queue.Poll() == Status::Ready);
    CHECK(queue.GetProgress(REPLICA).Completion == 1);
    CHECK(queue.GetReport().LogicalBytes == PAYLOAD);
    CHECK(queue.GetReport().StagedBytes == PAYLOAD);
    CHECK(queue.CanRelease(SOURCE) == true);
    for (usize index = 0; index < BYTES; ++index)
    {
        const usize expected = index % PITCH < DEPTH_WIDTH * sizeof(float32) ? index + 1 : 0;
        CHECK(session.Data[index] == expected);
    }
    GraphCompletion stale = ObservePass(session.Plan, queue, 2);
    stale.Ordinal = queue.GetLastOrdinal(HOST);
    CHECK(queue.CompletePass(2, stale) == false);
    CHECK(queue.CanRelease(REPLICA) == false);
    REQUIRE(queue.CompletePass(2, ObservePass(session.Plan, queue, 2)) == true);
    CHECK(queue.CanRelease(REPLICA) == false);
    CHECK(queue.CanPublish(FRAME) == false);
    REQUIRE(queue.CompletePass(1, ObservePass(session.Plan, queue, 1)) == true);
    CHECK(queue.CanRelease(REPLICA) == true);
    CHECK(queue.CanPublish(FRAME) == true);
    CHECK(queue.Poll() == Status::Ready);
    CHECK(queue.GetReport().Readbacks == ROW_COUNT);
}

TEST_CASE("Graph readback ring backpressure does not consume or replace another ticket", "[graph-transfer]")
{
    Session session;
    rhi::ReadbackTicket occupied;
    REQUIRE(rhi::RequestBufferReadback(session.Device, session.Buffer, 0, BYTES, occupied) ==
            rhi::RasterStatus::Pending);
    GraphTransferQueue& queue = session.Queue;
    REQUIRE(queue.Begin(session.Plan, session.Endpoints) == Status::Pending);
    REQUIRE(queue.CompletePass(0, ObservePass(session.Plan, queue, 0)) == true);
    CHECK(queue.Poll() == Status::Busy);
    CHECK(queue.GetReport().Readbacks == 0);
    CHECK(queue.GetReport().Copy == REPLICA);
    CHECK(queue.IsReady(1) == false);
    REQUIRE(rhi::Release(session.Device, occupied) == rhi::RasterStatus::Ready);
    rhi::reference::Transfers[1][0] = rhi::RasterStatus::Ready;
    REQUIRE(rhi::PollLifetime(session.Device) == rhi::RasterStatus::Ready);
    REQUIRE(queue.Poll() == Status::Pending);
    CHECK(queue.GetReport().Readbacks == 1);
    queue.Cancel();
    rhi::reference::Transfers[1][0] = rhi::RasterStatus::Ready;
    REQUIRE(rhi::PollLifetime(session.Device) == rhi::RasterStatus::Ready);
    CHECK(queue.Poll() == Status::Cancelled);
    CHECK(queue.CanPublish(FRAME) == false);
    CHECK(queue.GetReport().LogicalBytes == 0);
    CHECK(rhi::reference::TransferOccupied[1][0] == false);
}

TEST_CASE("Graph preflight validates every binding before accepting work", "[graph-transfer]")
{
    Session session;
    GraphTransferQueue& queue = session.Queue;
    Bindings invalid = session.Endpoints;
    invalid[REPLICA].Generation = 2;
    CHECK(queue.Begin(session.Plan, invalid) == Status::Invalid);
    invalid = session.Endpoints;
    invalid[REPLICA].Host = {session.Data.GetData(), BYTES - 1};
    CHECK(queue.Begin(session.Plan, invalid) == Status::Invalid);
    invalid = session.Endpoints;
    invalid[SOURCE].Buffer = {};
    CHECK(queue.Begin(session.Plan, invalid) == Status::Invalid);
    rhi::BufferHandle small;
    REQUIRE(
        rhi::CreateBuffer(session.Device, {rhi::BufferRole::Vertex, PITCH}, {session.Data.GetData(), PITCH}, small) ==
        rhi::RasterStatus::Ready);
    invalid[SOURCE].Buffer = small;
    CHECK(queue.Begin(session.Plan, invalid) == Status::Invalid);
    REQUIRE(rhi::Destroy(session.Device, small) == rhi::RasterStatus::Ready);
    CHECK(queue.Begin(session.Plan, invalid) == Status::Invalid);
    CHECK(queue.GetReport().DeviceStatus == rhi::RasterStatus::InvalidHandle);
    CHECK(rhi::reference::TransferOccupied[1][0] == false);
    session.Start();
    CHECK(queue.Begin(session.Plan, session.Endpoints) == Status::Invalid);
    CHECK(queue.GetReport().Readbacks == 1);
}

TEST_CASE("Graph transfers cancel on owner loss and never publish a partial snapshot", "[graph-transfer]")
{
    Session session;
    session.Data = {};
    session.Start();
    rhi::internal::Fail(rhi::backend::PendingToken, rhi::StartupError::DeviceLost);
    CHECK(session.Queue.Poll() == Status::DeviceLost);
    CHECK(session.Queue.IsReady(1) == false);
    CHECK(session.Queue.CanPublish(FRAME) == false);
    CHECK(session.Data[0] == 0);
    CHECK(session.Queue.GetReport().LogicalBytes == 0);
}

TEST_CASE("Graph uploads hold the source through the destination completion and can cancel", "[graph-transfer]")
{
    Session session({HOST, FIRST});
    session.Start();
    GraphTransferQueue& queue = session.Queue;
    CHECK(queue.GetProgress(REPLICA).SourceCompletion == 2);
    REQUIRE(queue.Poll() == Status::Pending);
    CHECK(queue.GetReport().Uploads == 1);
    REQUIRE(rhi::reference::TransferOccupied[0][0] == true);
    CHECK(queue.CanRelease(SOURCE) == false);
    CHECK(queue.IsReady(1) == false);
    queue.Cancel();
    CHECK(queue.GetProgress(REPLICA).Completion == 0);
    CHECK(queue.CanPublish(FRAME) == false);
    rhi::reference::Transfers[0][0] = rhi::RasterStatus::Ready;
    REQUIRE(rhi::PollLifetime(session.Device) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::TransferOccupied[0][0] == false);
}
} // namespace
} // namespace ludus::graphics::renderer::transfer_tests
