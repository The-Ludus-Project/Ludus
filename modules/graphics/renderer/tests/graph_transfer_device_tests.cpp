#include "graph_transfer_fixture.hpp"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/rhi.h>

#include <cstring>

namespace ludus::graphics::renderer::transfer_tests
{
namespace
{
constexpr uint32 EXTENT = 16;
constexpr uint64 TIMEOUT_SECONDS = 20;
constexpr usize PATTERN_COUNT = 4;
constexpr StaticArray<uint64, PATTERN_COUNT> PATTERNS{0x8000000000000000ULL,
                                                      0x7ff8000012345678ULL,
                                                      0x0000000000000001ULL,
                                                      0x3ff0000000000001ULL};
constexpr GraphStorageDescription RECORDS{{"records", 7}, GraphStorage::Records, 34, ROW_COUNT, sizeof(float64)};
constexpr GraphStorageDescription COLOR{{"color", 5}, GraphStorage::Rgba8, 69, ROW_COUNT, sizeof(uint32)};
constexpr usize OWNER_COUNT = 2;
using Devices = StaticArray<rhi::DeviceHandle, OWNER_COUNT>;
using Status = GraphTransferStatus;

struct Owners final
{
    Devices Handles{};
    Owners()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.Storage.TransferBytes = SLICE_BYTES;
        description.Storage.TransferSlices = 1;
        for (rhi::DeviceHandle& device : Handles)
        {
            rhi::SurfaceHandle surface;
            rhi::StartupInfo failure;
            const rhi::DeviceStatus status =
                rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, description, device, surface, &failure);
            // A host without a Vulkan driver fails instance creation before any adapter is enumerated.
            if (status != rhi::DeviceStatus::Ready && (failure.Error == rhi::StartupError::AdapterUnavailable ||
                                                       failure.Error == rhi::StartupError::InstanceUnavailable))
            {
                SKIP("[capability-unavailable:graph-transfers] No native adapter");
            }
            REQUIRE(status == rhi::DeviceStatus::Ready);
        }
    }
    Owners(const Owners&) = delete;
    Owners& operator=(const Owners&) = delete;
    ~Owners()
    {
        for (rhi::DeviceHandle device : Handles)
        {
            static_cast<void>(rhi::DestroyDevice(device));
        }
        rhi::Shutdown();
    }
};

GraphTransferBinding MakeBacking(rhi::DeviceHandle device, const GraphResidentCopy& copy)
{
    GraphTransferBinding binding{ .Generation = copy.Generation };
    Array<uint8> empty;
    REQUIRE(empty.TryResize(static_cast<usize>(copy.Bytes)) == true);
    std::memset(empty.GetData(), 0, empty.GetSize());
    rhi::RasterStatus status;
    if (copy.Format == GraphStorage::Rgba8)
    {
        const rhi::TextureDescription description
        {
            .Width = static_cast<uint32>(copy.Width),
            .Height = static_cast<uint32>(copy.Height),
        };
        status = rhi::CreateTexture(device,
                                    description,
                                    {{empty.GetData(), empty.GetSize()}, static_cast<usize>(copy.RowPitch)},
                                    binding.Texture);
    }
    else
    {
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Vertex, empty.GetSize()},
                                   {empty.GetData(), empty.GetSize()},
                                   binding.Buffer);
    }
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(TIMEOUT_SECONDS)) == time::TimeStatus::Ok);
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        REQUIRE(rhi::PollLifetime(device) == rhi::RasterStatus::Ready);
        status = copy.Format == GraphStorage::Rgba8 ? rhi::GetStatus(device, binding.Texture)
                                                    : rhi::GetStatus(device, binding.Buffer);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    return binding;
}

void RunTransfer(const GraphSchedule& plan, const Bindings& bindings, uint64 staged)
{
    GraphTransferQueue queue;
    REQUIRE(queue.Begin(plan, bindings) == Status::Pending);
    REQUIRE(queue.CompletePass(0, ObservePass(plan, queue, 0)) == true);
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(TIMEOUT_SECONDS)) == time::TimeStatus::Ok);
    Status status = queue.Poll();
    while ((status == Status::Pending || status == Status::Busy) && deadline.IsExpired(time::Now()) == false)
    {
        REQUIRE(queue.IsReady(1) == false);
        threading::SleepFor(time::Microseconds(100));
        status = queue.Poll();
    }
    const GraphTransferReport report = queue.GetReport();
    CAPTURE(report.DeviceStatus, report.Readbacks, report.Uploads);
    REQUIRE(status == Status::Ready);
    CHECK(report.LogicalBytes == plan.Copies[SOURCE].LogicalBytes);
    CHECK(report.StagedBytes == staged);
    CHECK((report.Readbacks > 0) == (plan.Copies[SOURCE].Owner != HOST));
    CHECK((report.Uploads > 0) == (plan.Copies[REPLICA].Owner != HOST));
    CHECK(queue.GetProgress(REPLICA).SourceCompletion == 2);
    CHECK(queue.GetProgress(REPLICA).Completion == 1);
    for (uint32 pass = 1; pass < PASS_COUNT; ++pass)
    {
        REQUIRE(queue.CompletePass(pass, ObservePass(plan, queue, pass)) == true);
    }
    CHECK(queue.CanPublish(FRAME) == true);
}

void CheckRoundTrip(const Devices& devices, const GraphStorageDescription& resource)
{
    GraphSchedule upload;
    GraphSchedule staged;
    GraphSchedule readback;
    PlanTransfer(devices, resource, {HOST, FIRST}, upload, false);
    PlanTransfer(devices, resource, {FIRST, SECOND}, staged);
    PlanTransfer(devices, resource, {SECOND, HOST}, readback, false);
    const GraphTransferBinding first = MakeBacking(devices[0], staged.Copies[SOURCE]);
    const GraphTransferBinding second = MakeBacking(devices[1], staged.Copies[REPLICA]);
    GraphTransferBinding foreign = first;
    foreign.Generation = second.Generation;
    const Bindings wrong{first, foreign};
    GraphTransferQueue rejected;
    CHECK(rejected.Begin(staged, wrong) == Status::Invalid);
    CHECK(rejected.GetReport().DeviceStatus == rhi::RasterStatus::InvalidHandle);
    CHECK(rejected.GetReport().StagedBytes == 0);

    const GraphResidentCopy& host = upload.Copies[SOURCE];
    const usize pitch = static_cast<usize>(host.RowPitch);
    const usize row = static_cast<usize>(host.LogicalBytes / host.Height);
    Array<uint8> data;
    Array<uint8> expected;
    REQUIRE(data.TryResize(static_cast<usize>(host.Bytes)) == true);
    REQUIRE(expected.TryResize(data.GetSize()) == true);
    std::memset(data.GetData(), 0xcd, data.GetSize());
    std::memset(expected.GetData(), 0, expected.GetSize());
    for (usize y = 0; y < ROW_COUNT; ++y)
    {
        for (usize x = 0; x < row; ++x)
        {
            data[y * pitch + x] = static_cast<uint8>(x + y + 1);
        }
        if (resource.Format == GraphStorage::Records)
        {
            std::memcpy(&data[y * pitch], PATTERNS.GetData(), PATTERN_COUNT * sizeof(uint64));
        }
        std::memcpy(&expected[y * pitch], &data[y * pitch], row);
    }
    const GraphTransferBinding cpu{ .Generation = host.Generation, .Host = {data.GetData(), data.GetSize()} };
    const uint64 leg = resource.Format == GraphStorage::Rgba8 ? 2 * SLICE_BYTES * ROW_COUNT : host.LogicalBytes;
    RunTransfer(upload, {cpu, first}, leg);
    std::memset(data.GetData(), 0xee, data.GetSize());
    RunTransfer(staged, {first, second}, 2 * leg);
    RunTransfer(readback, {second, cpu}, leg);
    CHECK(std::memcmp(data.GetData(), expected.GetData(), data.GetSize()) == 0);
}

TEST_CASE("Graph transfers round trip through two independent device owners", "[graph-transfer][gpu]")
{
    const Owners owners;
    SECTION("depth rows use different pitches")
    {
        CheckRoundTrip(owners.Handles, DEPTH);
    }
    SECTION("binary64 bit patterns cross slice boundaries")
    {
        CheckRoundTrip(owners.Handles, RECORDS);
    }
    SECTION("RGBA8 texture rows split into padded rectangles")
    {
        CheckRoundTrip(owners.Handles, COLOR);
    }
}
} // namespace
} // namespace ludus::graphics::renderer::transfer_tests
