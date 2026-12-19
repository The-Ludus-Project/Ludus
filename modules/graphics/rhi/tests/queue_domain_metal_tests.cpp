#include "internal/readback.h"
#include "queue_copy.h"
#include "queue_copy_slots.h"
#include "queue_quintuple.h"
#include "queue_retirement_ledger.h"
#include "queue_spin.h"
#include "queue_triple.h"
#include "raster_test_readiness.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#include <cstring>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

// R15b native evidence on Metal (docs/architecture/rhi-gdi.md#schedule-comparison-for-r15). Each
// scenario runs one authored pass list as the serial single-queue control and as the asynchronous
// candidate, compares the bytes, and reads the backend-private queue trace: every queue program's
// direct and asynchronous command buffers with their completion states and GPU times. Test holds
// delay one queue to observe completion order and backing retirement against an independent
// ledger (queue_retirement_ledger.h).
using namespace ludus::foundation;
using ludus::graphics::rhi::testing::RequireReady;
namespace rhi = ludus::graphics::rhi;
namespace backend = ludus::graphics::rhi::backend;
namespace testing = ludus::graphics::rhi::testing;
namespace
{
constexpr uint32 WIDTH = 16;
constexpr uint32 HEIGHT = 16;
constexpr usize ORDER_BUFFER_BYTES = 16;
constexpr uint32 ORDER_SEED = 2;
// ORDER_SEED through triple (x*3+1), copy (x+7), quintuple (x*5+2) twice, then copy again.
constexpr uint32 ORDER_A = 187;
constexpr uint32 ORDER_B = 194;
constexpr uint32 FOOTPRINT_FIRST_SEED = 4;
constexpr uint32 FOOTPRINT_SECOND_SEED = 9;
// Spin invocations: sixty-four per group, as queue_domains.lusl declares.
constexpr uint32 SPIN_GROUPS = 1024;
constexpr uint32 SPIN_GROUP_SIZE = 64;
constexpr usize SPIN_WORDS = usize{SPIN_GROUPS} * SPIN_GROUP_SIZE;
constexpr usize SPIN_BYTES = SPIN_WORDS * sizeof(uint32);
// Distinct backing sizes, so the retiring byte total identifies which backings remain.
constexpr usize SMALL_BACKING_BYTES = 256;
constexpr usize LARGE_BACKING_BYTES = usize{256} * 1024;
// A held queue stays held at least this long before the test inspects it.
constexpr uint64 HOLD_MILLISECONDS = 30;
constexpr uint64 POLL_SECONDS = 5;
constexpr float64 NANOSECONDS_PER_SECOND = 1e9;

struct DeviceOwner final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    bool HasAsyncComputeQueue = false;
    rhi::QueueCapabilities Queues;
    DeviceOwner()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.Compute = true;
        description.Preferred.HasAsyncComputeQueue = true;
        description.EnableGpuTiming = true;
        REQUIRE(rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, Device, Surface) ==
                rhi::DeviceStatus::Ready);
        rhi::DeviceInfo info;
        REQUIRE(rhi::GetDeviceInfo(Device, info) == rhi::DeviceStatus::Ready);
        HasAsyncComputeQueue = info.Enabled.HasAsyncComputeQueue;
        Queues = info.Profile.Queues;
        backend::ResetMetalQueueTrace();
    }
    DeviceOwner(const DeviceOwner&) = delete;
    DeviceOwner& operator=(const DeviceOwner&) = delete;
    ~DeviceOwner()
    {
        backend::ReleaseMetalQueue(rhi::GraphQueue::Direct);
        backend::ReleaseMetalQueue(rhi::GraphQueue::AsyncCompute);
        static_cast<void>(rhi::DestroyDevice(Device));
    }
};
// Release a held queue even when an assertion fails while it is held.
struct QueueHold final
{
    explicit QueueHold(rhi::GraphQueue queue) noexcept : Queue(queue)
    {
        backend::HoldMetalQueue(queue);
    }
    QueueHold(const QueueHold&) = delete;
    QueueHold& operator=(const QueueHold&) = delete;
    ~QueueHold()
    {
        backend::ReleaseMetalQueue(Queue);
    }
    rhi::GraphQueue Queue;
};
rhi::ComputeDispatch MakeDispatch(rhi::DeviceHandle device,
                                  const rhi::RasterShaderDescription& description,
                                  BorrowedView<const rhi::RasterBindingResource> resources)
{
    rhi::RasterShaderHandle shader;
    rhi::BindingLayoutHandle layout;
    rhi::ComputeDispatch dispatch;
    REQUIRE(rhi::CreateRasterShader(device, description, shader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(device, description.Bindings, layout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingSet(device, layout, resources, dispatch.Bindings) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateComputePipeline(device, {shader, layout}, dispatch.Pipeline) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, shader) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, layout) == rhi::RasterStatus::Ready);
    return dispatch;
}
void DestroyDispatch(rhi::DeviceHandle device, rhi::ComputeDispatch& inoutDispatch)
{
    REQUIRE(rhi::Destroy(device, inoutDispatch.Bindings) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, inoutDispatch.Pipeline) == rhi::RasterStatus::Ready);
}
rhi::ComputeDispatch MakeWordDispatch(rhi::DeviceHandle device,
                                      const rhi::RasterShaderDescription& description,
                                      rhi::BufferHandle buffer,
                                      usize offset)
{
    const rhi::RasterBindingResource binding{description.Bindings[0].Binding, buffer, offset, sizeof(uint32)};
    return MakeDispatch(device, description, {&binding, 1});
}
rhi::ComputeDispatch MakeCopyDispatch(rhi::DeviceHandle device,
                                      rhi::BufferHandle source,
                                      usize sourceOffset,
                                      rhi::BufferHandle destination,
                                      usize destinationOffset)
{
    namespace slots = ludus::shaders::queue_copy::slots;
    const StaticArray<rhi::RasterBindingResource, 2> bindings{{
        {slots::SOURCE, source, sourceOffset, sizeof(uint32)},
        {slots::DESTINATION, destination, destinationOffset, sizeof(uint32)},
    }};
    return MakeDispatch(device, ludus::shaders::queue_copy::Compute(), {bindings.GetData(), bindings.GetSize()});
}
rhi::BufferHandle CreateStorage(rhi::DeviceHandle device, usize size)
{
    Array<uint8> zeros;
    REQUIRE(zeros.TryResize(size) == true);
    std::memset(zeros.GetData(), 0, size);
    rhi::BufferHandle buffer;
    REQUIRE(rhi::CreateBuffer(device, {rhi::BufferRole::Storage, size}, {zeros.GetData(), size}, buffer) ==
            rhi::RasterStatus::Ready);
    return buffer;
}
void WriteWord(rhi::DeviceHandle device, rhi::BufferHandle buffer, usize offset, uint32 value)
{
    rhi::TransferTicket update;
    REQUIRE(rhi::RequestBufferUpdate(device,
                                     buffer,
                                     offset,
                                     reinterpret_cast<const uint8*>(&value),
                                     sizeof(value),
                                     update) == rhi::RasterStatus::Pending);
    RequireReady(device, update);
    REQUIRE(rhi::Release(device, update) == rhi::RasterStatus::Ready);
}
void ReadBytes(rhi::DeviceHandle device, rhi::BufferHandle buffer, usize offset, usize size, uint8* outBytes)
{
    rhi::ReadbackTicket readback;
    REQUIRE(rhi::RequestBufferReadback(device, buffer, offset, size, readback) == rhi::RasterStatus::Pending);
    RequireReady(device, readback);
    REQUIRE(rhi::CopyReadback(device, readback, outBytes, size) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, readback) == rhi::RasterStatus::Ready);
}
uint32 ReadWord(rhi::DeviceHandle device, rhi::BufferHandle buffer, usize offset)
{
    uint32 value = 0;
    ReadBytes(device, buffer, offset, sizeof(value), reinterpret_cast<uint8*>(&value));
    return value;
}
// Add one compute pass that declares a single use.
void AddPass(rhi::DeviceHandle device,
             rhi::OrderedGraph graph,
             const char* name,
             const rhi::ComputeDispatch& dispatch,
             BorrowedView<const rhi::GraphUse> uses,
             rhi::GraphQueue queue)
{
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = name,
                                  .Attachment = {},
                                  .Uses = uses.GetDataOrNull(),
                                  .UseCount = uses.GetSize(),
                                  .Dispatch = &dispatch,
                                  .Queue = queue,
                              }) == rhi::RasterStatus::Ready);
}
rhi::GraphUse Write(rhi::GraphVersion version, usize offset = 0, usize size = sizeof(uint32))
{
    return {version, rhi::GraphAccessMode::StorageReadWrite, offset, size, rhi::RasterVisibility::Compute};
}
rhi::GraphUse Read(rhi::GraphVersion version, usize offset = 0, usize size = sizeof(uint32))
{
    return {version, rhi::GraphAccessMode::StorageRead, offset, size, rhi::RasterVisibility::Compute};
}
rhi::GraphVersion Next(rhi::DeviceHandle device, rhi::OrderedGraph graph, rhi::GraphVersion version)
{
    rhi::GraphVersion next;
    REQUIRE(rhi::NextGraphVersion(device, graph, version, next) == rhi::RasterStatus::Ready);
    return next;
}
rhi::GraphCompileOptions MakeOptions(rhi::GraphQueueSchedule schedule)
{
    return { .Schedule = schedule };
}
template <typename Predicate>
bool WaitUntil(Predicate isDone)
{
    time::Deadline deadline;
    REQUIRE(deadline.Arm(time::Now(), time::Seconds(POLL_SECONDS)) == time::TimeStatus::Ok);
    while (isDone() == false)
    {
        if (deadline.IsExpired(time::Now()) == true)
        {
            return false;
        }
        threading::YieldThread();
    }
    return true;
}
bool IsReady(rhi::DeviceHandle device, rhi::SubmissionToken token)
{
    return rhi::GetStatus(device, token) == rhi::RasterStatus::Ready;
}
backend::MetalQueueGraphTrace GetLatestTrace()
{
    backend::MetalQueueGraphTrace trace;
    const usize count = backend::GetMetalQueueGraphCount();
    REQUIRE(count != 0);
    REQUIRE(backend::GetMetalQueueGraphTrace(count - 1, trace) == true);
    return trace;
}
rhi::AllocationTelemetry GetTelemetry(rhi::DeviceHandle device)
{
    rhi::AllocationTelemetry telemetry;
    REQUIRE(rhi::GetAllocationTelemetry(device, telemetry) == rhi::RasterStatus::Ready);
    REQUIRE(telemetry.ApiBytesAvailable == true);
    return telemetry;
}
float64 GetOverlapSeconds(const backend::MetalQueueSegment& a, const backend::MetalQueueSegment& b)
{
    const float64 start = a.GpuStartSeconds > b.GpuStartSeconds ? a.GpuStartSeconds : b.GpuStartSeconds;
    const float64 end = a.GpuEndSeconds < b.GpuEndSeconds ? a.GpuEndSeconds : b.GpuEndSeconds;
    return end > start ? end - start : 0;
}
// Count cross-queue wait entries by hazard; also check that every entry's dependency is reported.
struct WaitHazards final
{
    uint32 ReadAfterWrite = 0;
    uint32 WriteAfterRead = 0;
    uint32 WriteAfterWrite = 0;
    uint32 Encoded = 0;
};
WaitHazards CountWaitHazards(rhi::DeviceHandle device, rhi::OrderedGraph graph, const rhi::GraphReport& report)
{
    WaitHazards result;
    for (uint32 i = 0; i < report.QueueWaitCount; ++i)
    {
        rhi::GraphQueueWait wait;
        rhi::GraphDependency dependency;
        REQUIRE(rhi::GetGraphQueueWait(device, graph, i, wait) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::GetGraphDependency(device, graph, wait.Dependency, dependency) == rhi::RasterStatus::Ready);
        CHECK(dependency.Before == wait.Signal);
        CHECK(dependency.After == wait.Wait);
        CHECK(wait.SignalQueue != wait.WaitQueue);
        result.ReadAfterWrite += dependency.Hazard == rhi::GraphHazard::ReadAfterWrite ? 1 : 0;
        result.WriteAfterRead += dependency.Hazard == rhi::GraphHazard::WriteAfterRead ? 1 : 0;
        result.WriteAfterWrite += dependency.Hazard == rhi::GraphHazard::WriteAfterWrite ? 1 : 0;
        result.Encoded += wait.IsEncoded == true ? 1 : 0;
    }
    return result;
}

struct OrderResult final
{
    uint32 A = 0;
    uint32 B = 0;
    rhi::GraphReport Report;
    WaitHazards Hazards;
};
// 0 D: A = A*3+1; 1 Q: B = A+7 (RAW on A); 2 D: A = A*5+2 (WAR on A after 1);
// 3 Q: A = A*5+2 (WAW on A after 2); 4 D: B = A+7 (RAW on A after 3, WAW on B after 1).
void RunOrder(const DeviceOwner& owner, rhi::GraphQueueSchedule schedule, OrderResult& outResult)
{
    const rhi::DeviceHandle device = owner.Device;
    rhi::BufferHandle a = CreateStorage(device, ORDER_BUFFER_BYTES);
    rhi::BufferHandle b = CreateStorage(device, ORDER_BUFFER_BYTES);
    WriteWord(device, a, 0, ORDER_SEED);
    rhi::ComputeDispatch triple = MakeWordDispatch(device, ludus::shaders::queue_triple::Compute(), a, 0);
    rhi::ComputeDispatch quintuple = MakeWordDispatch(device, ludus::shaders::queue_quintuple::Compute(), a, 0);
    rhi::ComputeDispatch copy = MakeCopyDispatch(device, a, 0, b, 0);
    constexpr rhi::GraphQueue Q = rhi::GraphQueue::AsyncCompute;
    constexpr rhi::GraphQueue D = rhi::GraphQueue::Direct;
    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
    rhi::GraphVersion aVersion;
    rhi::GraphVersion bVersion;
    REQUIRE(rhi::ImportGraphBuffer(device, graph, a, aVersion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, b, bVersion) == rhi::RasterStatus::Ready);
    aVersion = Next(device, graph, aVersion);
    const rhi::GraphUse first = Write(aVersion);
    AddPass(device, graph, "triple A", triple, {&first, 1}, D);
    bVersion = Next(device, graph, bVersion);
    const StaticArray<rhi::GraphUse, 2> copyFirst{{Read(aVersion), Write(bVersion)}};
    AddPass(device, graph, "copy A to B", copy, {copyFirst.GetData(), copyFirst.GetSize()}, Q);
    aVersion = Next(device, graph, aVersion);
    const rhi::GraphUse second = Write(aVersion);
    AddPass(device, graph, "quintuple A", quintuple, {&second, 1}, D);
    aVersion = Next(device, graph, aVersion);
    const rhi::GraphUse third = Write(aVersion);
    AddPass(device, graph, "quintuple A again", quintuple, {&third, 1}, Q);
    bVersion = Next(device, graph, bVersion);
    const StaticArray<rhi::GraphUse, 2> copySecond{{Read(aVersion), Write(bVersion)}};
    AddPass(device, graph, "copy A to B again", copy, {copySecond.GetData(), copySecond.GetSize()}, D);
    REQUIRE(rhi::AddGraphRoot(device, graph, aVersion, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::AddGraphRoot(device, graph, bVersion, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CompileOrderedGraph(device, graph, outResult.Report, MakeOptions(schedule)) ==
            rhi::RasterStatus::Ready);
    outResult.Hazards = CountWaitHazards(device, graph, outResult.Report);
    rhi::SubmissionToken token;
    REQUIRE(rhi::ExecuteOrderedGraph(device, owner.Surface, graph, token) == rhi::RasterStatus::Ready);
    REQUIRE(WaitUntil([&] { return IsReady(device, token); }) == true);
    outResult.A = ReadWord(device, a, 0);
    outResult.B = ReadWord(device, b, 0);
    DestroyDispatch(device, triple);
    DestroyDispatch(device, quintuple);
    DestroyDispatch(device, copy);
    REQUIRE(rhi::Destroy(device, a) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, b) == rhi::RasterStatus::Ready);
}

struct FootprintResult final
{
    uint32 First = 0;
    uint32 Second = 0;
    uint32 Copied = 0;
    rhi::GraphReport Report;
    WaitHazards Hazards;
};
// Footprints after Vasanth Balasundaram and Ken Kennedy, "A Technique for Summarizing Data Access and
// Its Use in Parallelism Enhancing Transformations", PLDI '89, pp. 41-53
// (https://doi.org/10.1145/73141.74822): their access summaries decide task independence; here the
// declared ranges stand in for them. A direct write and an asynchronous read touch declared ranges of one storage
// buffer. Pass 0 triples word 0 through a use of [0, 4) (disjoint) or [0, stride + 4) (partially
// overlapping); pass 1 copies the word at stride into a second buffer through a read of
// [stride, stride + 4). Each word starts from a distinct sentinel.
void RunFootprint(const DeviceOwner& owner,
                  rhi::GraphQueueSchedule schedule,
                  bool isOverlapping,
                  FootprintResult& outResult)
{
    const rhi::DeviceHandle device = owner.Device;
    rhi::ComputeCapabilities capabilities;
    REQUIRE(rhi::GetComputeCapabilities(device, capabilities) == rhi::RasterStatus::Ready);
    const usize stride =
        capabilities.StorageOffsetAlignment > sizeof(uint32) ? capabilities.StorageOffsetAlignment : sizeof(uint32);
    rhi::BufferHandle buffer = CreateStorage(device, stride * 2);
    rhi::BufferHandle copied = CreateStorage(device, ORDER_BUFFER_BYTES);
    WriteWord(device, buffer, 0, FOOTPRINT_FIRST_SEED);
    WriteWord(device, buffer, stride, FOOTPRINT_SECOND_SEED);
    const usize firstSize = isOverlapping == true ? stride + sizeof(uint32) : sizeof(uint32);
    const rhi::RasterShaderDescription tripleShader = ludus::shaders::queue_triple::Compute();
    const rhi::RasterBindingResource firstBinding{tripleShader.Bindings[0].Binding, buffer, 0, firstSize};
    rhi::ComputeDispatch first = MakeDispatch(device, tripleShader, {&firstBinding, 1});
    rhi::ComputeDispatch second = MakeCopyDispatch(device, buffer, stride, copied, 0);
    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
    rhi::GraphVersion version;
    rhi::GraphVersion copiedVersion;
    REQUIRE(rhi::ImportGraphBuffer(device, graph, buffer, version) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, copied, copiedVersion) == rhi::RasterStatus::Ready);
    version = Next(device, graph, version);
    const rhi::GraphUse firstUse = Write(version, 0, firstSize);
    AddPass(device, graph, "triple word 0", first, {&firstUse, 1}, rhi::GraphQueue::Direct);
    copiedVersion = Next(device, graph, copiedVersion);
    const StaticArray<rhi::GraphUse, 2> secondUses{{Read(version, stride, sizeof(uint32)), Write(copiedVersion)}};
    AddPass(device,
            graph,
            "copy word at stride",
            second,
            {secondUses.GetData(), secondUses.GetSize()},
            rhi::GraphQueue::AsyncCompute);
    REQUIRE(rhi::AddGraphRoot(device, graph, version, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::AddGraphRoot(device, graph, copiedVersion, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CompileOrderedGraph(device, graph, outResult.Report, MakeOptions(schedule)) ==
            rhi::RasterStatus::Ready);
    outResult.Hazards = CountWaitHazards(device, graph, outResult.Report);
    rhi::SubmissionToken token;
    REQUIRE(rhi::ExecuteOrderedGraph(device, owner.Surface, graph, token) == rhi::RasterStatus::Ready);
    REQUIRE(WaitUntil([&] { return IsReady(device, token); }) == true);
    outResult.First = ReadWord(device, buffer, 0);
    outResult.Second = ReadWord(device, buffer, stride);
    outResult.Copied = ReadWord(device, copied, 0);
    DestroyDispatch(device, first);
    DestroyDispatch(device, second);
    REQUIRE(rhi::Destroy(device, buffer) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, copied) == rhi::RasterStatus::Ready);
}

struct SpinResult final
{
    Array<uint8> First;
    Array<uint8> Second;
    StaticArray<uint8, 4> Clear{};
    rhi::GraphReport Report;
    time::Duration EncodeCpu;
    time::Duration TailCpu;
    rhi::GpuPassTimings Timings;
    backend::MetalQueueGraphTrace Trace;
    uint64 PeakApiBytes = 0;
};
// Pettineo: 0 D spins, 1 D clears an attachment (a graphics pass), 2 spins on the selected queue.
// The control switches compute -> graphics -> compute on the direct queue; the candidate moves the
// second spin to the asynchronous queue. Overlap is counted from each queue's own command-buffer
// timeline, not from pass timestamps.
void RunSpin(const DeviceOwner& owner, rhi::GraphQueueSchedule schedule, SpinResult& outResult)
{
    const rhi::DeviceHandle device = owner.Device;
    rhi::BufferHandle first = CreateStorage(device, SPIN_BYTES);
    rhi::BufferHandle second = CreateStorage(device, SPIN_BYTES);
    const rhi::RasterShaderDescription spinShader = ludus::shaders::queue_spin::Compute();
    const rhi::RasterBindingResource firstBinding{spinShader.Bindings[0].Binding, first, 0, SPIN_BYTES};
    const rhi::RasterBindingResource secondBinding{spinShader.Bindings[0].Binding, second, 0, SPIN_BYTES};
    rhi::ComputeDispatch firstSpin = MakeDispatch(device, spinShader, {&firstBinding, 1});
    rhi::ComputeDispatch secondSpin = MakeDispatch(device, spinShader, {&secondBinding, 1});
    firstSpin.Groups[0] = SPIN_GROUPS;
    secondSpin.Groups[0] = SPIN_GROUPS;
    rhi::TextureHandle target;
    REQUIRE(rhi::CreateTexture(device, { .Width = WIDTH, .Height = HEIGHT, .Attachment = true }, {}, target) ==
            rhi::RasterStatus::Ready);
    rhi::RasterTextureState targetState;
    REQUIRE(rhi::GetTextureState(device, target, targetState) == rhi::RasterStatus::Ready);

    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
    rhi::GraphVersion firstVersion;
    rhi::GraphVersion secondVersion;
    rhi::GraphVersion targetVersion;
    REQUIRE(rhi::ImportGraphBuffer(device, graph, first, firstVersion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, second, secondVersion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphTexture(device,
                                    graph,
                                    target,
                                    targetState,
                                    rhi::RasterTextureUse::ColorAttachment,
                                    targetVersion) == rhi::RasterStatus::Ready);
    firstVersion = Next(device, graph, firstVersion);
    const rhi::GraphUse firstUse = Write(firstVersion, 0, SPIN_BYTES);
    AddPass(device, graph, "spin direct", firstSpin, {&firstUse, 1}, rhi::GraphQueue::Direct);
    targetVersion = Next(device, graph, targetVersion);
    const rhi::GraphUse clearUse{targetVersion, rhi::GraphAccessMode::ColorWrite};
    rhi::RasterPassDescription attachment;
    attachment.Color = target;
    attachment.Clear[1] = 1;
    REQUIRE(rhi::AddGraphPass(device,
                              graph,
                              {
                                  .Name = "clear attachment",
                                  .Attachment = attachment,
                                  .Uses = &clearUse,
                                  .UseCount = 1,
                              }) == rhi::RasterStatus::Ready);
    secondVersion = Next(device, graph, secondVersion);
    const rhi::GraphUse secondUse = Write(secondVersion, 0, SPIN_BYTES);
    AddPass(device, graph, "spin asynchronous", secondSpin, {&secondUse, 1}, rhi::GraphQueue::AsyncCompute);
    REQUIRE(rhi::AddGraphRoot(device, graph, firstVersion, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::AddGraphRoot(device, graph, secondVersion, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::AddGraphRoot(device, graph, targetVersion, rhi::GraphRoot::Readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CompileOrderedGraph(device, graph, outResult.Report, MakeOptions(schedule)) ==
            rhi::RasterStatus::Ready);

    const rhi::RasterStatus armed = rhi::ArmGpuPassTimings(device);
    REQUIRE((armed == rhi::RasterStatus::Ready || armed == rhi::RasterStatus::Unsupported));
    rhi::SubmissionToken token;
    const time::Timestamp start = time::Now();
    REQUIRE(rhi::ExecuteOrderedGraph(device, owner.Surface, graph, token) == rhi::RasterStatus::Ready);
    const time::Timestamp encoded = time::Now();
    REQUIRE(WaitUntil([&] { return IsReady(device, token); }) == true);
    const time::Timestamp ready = time::Now();
    REQUIRE(time::TryElapsed(start, encoded, outResult.EncodeCpu) == time::TimeStatus::Ok);
    REQUIRE(time::TryElapsed(encoded, ready, outResult.TailCpu) == time::TimeStatus::Ok);
    if (armed == rhi::RasterStatus::Ready)
    {
        REQUIRE(rhi::GetGpuPassTimings(device, outResult.Timings) == rhi::RasterStatus::Ready);
    }
    if (schedule == rhi::GraphQueueSchedule::Asynchronous)
    {
        outResult.Trace = GetLatestTrace();
    }
    outResult.PeakApiBytes = GetTelemetry(device).PeakObservedApiBytes;
    REQUIRE(outResult.First.TryResize(SPIN_BYTES) == true);
    REQUIRE(outResult.Second.TryResize(SPIN_BYTES) == true);
    ReadBytes(device, first, 0, SPIN_BYTES, outResult.First.GetData());
    ReadBytes(device, second, 0, SPIN_BYTES, outResult.Second.GetData());
    rhi::ReadbackTicket pixel;
    REQUIRE(rhi::RequestTextureReadback(device, target, {0, 0, 0, 1, 1}, outResult.Clear.GetSize(), pixel) ==
            rhi::RasterStatus::Pending);
    RequireReady(device, pixel);
    REQUIRE(rhi::CopyReadback(device, pixel, outResult.Clear.GetData(), outResult.Clear.GetSize()) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, pixel) == rhi::RasterStatus::Ready);
    DestroyDispatch(device, firstSpin);
    DestroyDispatch(device, secondSpin);
    REQUIRE(rhi::Destroy(device, first) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, second) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, target) == rhi::RasterStatus::Ready);
}
float64 SumGpuNanoseconds(const rhi::GpuPassTimings& timings)
{
    float64 sum = 0;
    for (usize i = 0; i < timings.Count; ++i)
    {
        if (timings.Passes[i].Timing.State == rhi::GpuTimingState::Available)
        {
            sum += timings.Passes[i].Timing.DurationNanoseconds;
        }
    }
    return sum;
}
// Skip, with the ledger's capability marker, when the session created no second queue.
void RequireAsyncComputeQueue(const DeviceOwner& owner)
{
    if (owner.HasAsyncComputeQueue == false)
    {
        SKIP("[capability-unavailable:async-compute-queue] this Metal session created no second command queue");
    }
}
} // namespace

TEST_CASE("R15b Metal asynchronous compute matches the serial control across RAW WAR and WAW",
          "[rhi][gpu][metal][r15b]")
{
    const DeviceOwner owner;
    RequireAsyncComputeQueue(owner);
    CHECK(owner.Queues.AsyncComputeTopology == rhi::QueueTopology::SeparateQueue);
    CHECK(owner.Queues.Direct.IsCreated == true);
    CHECK(owner.Queues.AsyncCompute.IsCreated == true);
    OrderResult control;
    OrderResult candidate;
    RunOrder(owner, rhi::GraphQueueSchedule::Serial, control);
    backend::ResetMetalQueueTrace();
    RunOrder(owner, rhi::GraphQueueSchedule::Asynchronous, candidate);
    CHECK(control.A == ORDER_A);
    CHECK(control.B == ORDER_B);
    CHECK(candidate.A == control.A);
    CHECK(candidate.B == control.B);
    CHECK(control.Report.QueueWaitCount == 0);
    CHECK(candidate.Report.AsyncComputePasses == 2);
    CHECK(candidate.Report.HasCompletionJoin == true);
    CHECK(candidate.Hazards.ReadAfterWrite != 0);
    CHECK(candidate.Hazards.WriteAfterRead != 0);
    CHECK(candidate.Hazards.WriteAfterWrite != 0);
    // Each of passes 1-4 waits for the other queue exactly once, plus the start wait and the join.
    CHECK(candidate.Report.EncodedQueueWaits == 6);
    CHECK(candidate.Hazards.Encoded == 4);
    REQUIRE(backend::GetMetalQueueGraphCount() == 1);
    const backend::MetalQueueGraphTrace trace = GetLatestTrace();
    CHECK(trace.WaitCount == 4);
    CHECK(trace.SignalCount == 4);
    CHECK(trace.JoinValue != 0);
    CHECK(trace.Direct.IsCompleted == true);
    CHECK(trace.AsyncCompute.IsCompleted == true);
    CHECK(trace.Join.IsCompleted == true);
    CHECK(trace.Direct.HasFailed == false);
    CHECK(trace.AsyncCompute.HasFailed == false);
    // The joined frame finishes after both queues.
    CHECK(trace.Join.GpuEndSeconds >= trace.AsyncCompute.GpuEndSeconds);
    CHECK(trace.Join.GpuEndSeconds >= trace.Direct.GpuEndSeconds);
}

TEST_CASE("R15b Metal keeps the whole-resource schedule for disjoint and overlapping footprints",
          "[rhi][gpu][metal][r15b]")
{
    const DeviceOwner owner;
    RequireAsyncComputeQueue(owner);
    constexpr uint32 TRIPLED_FIRST = FOOTPRINT_FIRST_SEED * 3 + 1;
    constexpr uint32 COPIED_SECOND = FOOTPRINT_SECOND_SEED + 7;
    for (const bool isOverlapping : {false, true})
    {
        CAPTURE(isOverlapping);
        FootprintResult control;
        FootprintResult candidate;
        RunFootprint(owner, rhi::GraphQueueSchedule::Serial, isOverlapping, control);
        RunFootprint(owner, rhi::GraphQueueSchedule::Asynchronous, isOverlapping, candidate);
        CHECK(control.First == TRIPLED_FIRST);
        CHECK(control.Second == FOOTPRINT_SECOND_SEED);
        CHECK(control.Copied == COPIED_SECOND);
        CHECK(candidate.First == control.First);
        CHECK(candidate.Second == control.Second);
        CHECK(candidate.Copied == control.Copied);
        // Metal has no range-aware candidate: one buffer is one hazard, so the disjoint footprint
        // keeps the conservative RAW wait that the overlapping footprint needs.
        CHECK(candidate.Report.WholeBufferHazards == true);
        CHECK(candidate.Report.QueueWaitCount == 1);
        CHECK(candidate.Hazards.ReadAfterWrite == 1);
        CHECK(candidate.Hazards.Encoded == 1);
    }
}

TEST_CASE("R15b Metal backing survives every participating queue and the ledger agrees at each completion",
          "[rhi][gpu][metal][r15b][ledger]")
{
    const DeviceOwner owner;
    RequireAsyncComputeQueue(owner);
    const rhi::DeviceHandle device = owner.Device;
    const uint64 baselineRetiring = GetTelemetry(device).RetiringApiBytes;
    REQUIRE(baselineRetiring == 0);
    // Pass 0 always runs on the asynchronous queue; pass 1 on the direct queue.
    const bool isDependent = GENERATE(false, true);
    const rhi::GraphQueue held = GENERATE(rhi::GraphQueue::Direct, rhi::GraphQueue::AsyncCompute);
    CAPTURE(isDependent);
    CAPTURE(static_cast<uint32>(held));
    const uint64 apiBefore = GetTelemetry(device).ApiBytes;
    rhi::BufferHandle produced = CreateStorage(device, SMALL_BACKING_BYTES);
    const uint64 producedBytes = GetTelemetry(device).ApiBytes - apiBefore;
    rhi::BufferHandle consumed = CreateStorage(device, LARGE_BACKING_BYTES);
    const uint64 consumedBytes = GetTelemetry(device).ApiBytes - apiBefore - producedBytes;
    REQUIRE(producedBytes != consumedBytes);
    WriteWord(device, produced, 0, ORDER_SEED);
    WriteWord(device, consumed, 0, ORDER_SEED);
    rhi::ComputeDispatch producer = MakeWordDispatch(device, ludus::shaders::queue_triple::Compute(), produced, 0);
    rhi::ComputeDispatch consumer =
        isDependent == true ? MakeCopyDispatch(device, produced, 0, consumed, 0)
                            : MakeWordDispatch(device, ludus::shaders::queue_quintuple::Compute(), consumed, 0);
    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
    rhi::GraphVersion producedVersion;
    rhi::GraphVersion consumedVersion;
    REQUIRE(rhi::ImportGraphBuffer(device, graph, produced, producedVersion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, consumed, consumedVersion) == rhi::RasterStatus::Ready);
    producedVersion = Next(device, graph, producedVersion);
    const rhi::GraphUse produceUse = Write(producedVersion);
    AddPass(device, graph, "produce", producer, {&produceUse, 1}, rhi::GraphQueue::AsyncCompute);
    consumedVersion = Next(device, graph, consumedVersion);
    const StaticArray<rhi::GraphUse, 2> consumeUses{{Read(producedVersion), Write(consumedVersion)}};
    AddPass(device,
            graph,
            "consume",
            consumer,
            {consumeUses.GetData() + (isDependent == true ? 0 : 1), isDependent == true ? usize{2} : usize{1}},
            rhi::GraphQueue::Direct);
    REQUIRE(rhi::AddGraphRoot(device, graph, producedVersion, rhi::GraphRoot::History) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::AddGraphRoot(device, graph, consumedVersion, rhi::GraphRoot::History) == rhi::RasterStatus::Ready);
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, report, MakeOptions(rhi::GraphQueueSchedule::Asynchronous)) ==
            rhi::RasterStatus::Ready);
    CHECK(report.QueueWaitCount == (isDependent == true ? 1U : 0U));

    // The ledger's view: the produced backing is reached by the asynchronous producer and, when
    // dependent, by the direct consumer; the consumed backing only by the direct consumer.
    testing::RetirementLedger ledger;
    const usize producedBacking = ledger.AddBacking();
    const usize consumedBacking = ledger.AddBacking();
    const testing::LedgerSubmission producedAccess = ledger.Admit(producedBacking, isDependent, true);
    const testing::LedgerSubmission consumedAccess = ledger.Admit(consumedBacking, true, false);
    // The implementation's view: a backing is reusable once its bytes leave RetiringApiBytes.
    const auto observe = [&]() {
        const uint64 retiring = GetTelemetry(device).RetiringApiBytes;
        const bool isProducedRetiring = retiring == producedBytes || retiring == producedBytes + consumedBytes;
        const bool isConsumedRetiring = retiring == consumedBytes || retiring == producedBytes + consumedBytes;
        CHECK(ledger.Observe(producedBacking, isProducedRetiring == false) == true);
        CHECK(ledger.Observe(consumedBacking, isConsumedRetiring == false) == true);
    };
    rhi::SubmissionToken token;
    {
        const QueueHold hold(held);
        REQUIRE(rhi::ExecuteOrderedGraph(device, owner.Surface, graph, token) == rhi::RasterStatus::Ready);
        ledger.Submit(producedAccess);
        ledger.Submit(consumedAccess);
        // Destroy the public identities and binding sets: the backings must now survive every
        // participating queue through the submission's leases alone.
        DestroyDispatch(device, producer);
        DestroyDispatch(device, consumer);
        REQUIRE(rhi::Destroy(device, produced) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Destroy(device, consumed) == rhi::RasterStatus::Ready);
        CHECK(GetTelemetry(device).RetiringApiBytes == producedBytes + consumedBytes);
        observe();
        threading::SleepFor(time::Milliseconds(HOLD_MILLISECONDS));
        backend::MetalQueueGraphTrace trace = GetLatestTrace();
        const bool isHeldTraced = held == rhi::GraphQueue::Direct ? trace.IsDirectHeld : trace.IsAsyncComputeHeld;
        CHECK(isHeldTraced == true);
        CHECK(trace.Join.IsCompleted == false);
        CHECK(rhi::GetStatus(device, token) == rhi::RasterStatus::Pending);
        if (held == rhi::GraphQueue::Direct)
        {
            // The producer completes while the direct queue, and any dependent consumer, is in flight.
            REQUIRE(WaitUntil([&] { return GetLatestTrace().AsyncCompute.IsCompleted; }) == true);
            CHECK(GetLatestTrace().Direct.IsCompleted == false);
            ledger.Complete(producedAccess, rhi::GraphQueue::AsyncCompute);
        }
        else if (isDependent == false)
        {
            // Independent uses complete in the other order: the direct queue first.
            REQUIRE(WaitUntil([&] { return GetLatestTrace().Direct.IsCompleted; }) == true);
            CHECK(GetLatestTrace().AsyncCompute.IsCompleted == false);
            ledger.Complete(consumedAccess, rhi::GraphQueue::Direct);
        }
        else
        {
            // Delayed producer: the dependent direct consumer cannot start, let alone complete.
            CHECK(GetLatestTrace().Direct.IsCompleted == false);
            CHECK(GetLatestTrace().AsyncCompute.IsCompleted == false);
        }
        CHECK(rhi::GetStatus(device, token) == rhi::RasterStatus::Pending);
        observe();
        CHECK(GetTelemetry(device).RetiringApiBytes == producedBytes + consumedBytes);
    }
    // Joined completion eventually permits reuse of both backings.
    REQUIRE(WaitUntil([&] { return IsReady(device, token); }) == true);
    const backend::MetalQueueGraphTrace trace = GetLatestTrace();
    CHECK(trace.Direct.IsCompleted == true);
    CHECK(trace.AsyncCompute.IsCompleted == true);
    CHECK(trace.Join.IsCompleted == true);
    ledger.Complete(producedAccess, rhi::GraphQueue::AsyncCompute);
    ledger.Complete(producedAccess, rhi::GraphQueue::Direct);
    ledger.Complete(consumedAccess, rhi::GraphQueue::Direct);
    REQUIRE(WaitUntil([&] { return GetTelemetry(device).RetiringApiBytes == 0; }) == true);
    observe();
    CHECK(ledger.GetViolationCount() == 0);
    CHECK(ledger.IsReusable(producedBacking) == true);
    CHECK(ledger.IsReusable(consumedBacking) == true);
}

TEST_CASE("R15b Metal cancellation before submit encodes no queue program and releases backing",
          "[rhi][gpu][metal][r15b][ledger]")
{
    const DeviceOwner owner;
    RequireAsyncComputeQueue(owner);
    const rhi::DeviceHandle device = owner.Device;
    rhi::BufferHandle buffer = CreateStorage(device, SMALL_BACKING_BYTES);
    rhi::ComputeDispatch producer = MakeWordDispatch(device, ludus::shaders::queue_triple::Compute(), buffer, 0);
    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
    rhi::GraphVersion version;
    REQUIRE(rhi::ImportGraphBuffer(device, graph, buffer, version) == rhi::RasterStatus::Ready);
    version = Next(device, graph, version);
    const rhi::GraphUse use = Write(version);
    AddPass(device, graph, "cancelled producer", producer, {&use, 1}, rhi::GraphQueue::AsyncCompute);
    REQUIRE(rhi::AddGraphRoot(device, graph, version, rhi::GraphRoot::History) == rhi::RasterStatus::Ready);
    rhi::GraphReport report;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, report, MakeOptions(rhi::GraphQueueSchedule::Asynchronous)) ==
            rhi::RasterStatus::Ready);
    testing::RetirementLedger ledger;
    const usize backing = ledger.AddBacking();
    const testing::LedgerSubmission access = ledger.Admit(backing, false, true);
    REQUIRE(rhi::Destroy(device, buffer) == rhi::RasterStatus::Ready);
    DestroyDispatch(device, producer);
    // The compiled graph still leases the backing before it is cancelled.
    CHECK(ledger.Observe(backing, GetTelemetry(device).RetiringApiBytes == 0) == true);
    REQUIRE(rhi::DiscardOrderedGraph(device, graph) == rhi::RasterStatus::Ready);
    ledger.Cancel(access);
    CHECK(backend::GetMetalQueueGraphCount() == 0);
    REQUIRE(WaitUntil([&] { return GetTelemetry(device).RetiringApiBytes == 0; }) == true);
    CHECK(ledger.Observe(backing, true) == true);
    CHECK(ledger.GetViolationCount() == 0);
}

TEST_CASE("R15b Metal measures per-queue overlap, tail time and direct-queue kind switches",
          "[rhi][gpu][metal][r15b][timing]")
{
    const DeviceOwner owner;
    RequireAsyncComputeQueue(owner);
    SpinResult control;
    SpinResult candidate;
    RunSpin(owner, rhi::GraphQueueSchedule::Serial, control);
    backend::ResetMetalQueueTrace();
    RunSpin(owner, rhi::GraphQueueSchedule::Asynchronous, candidate);
    REQUIRE(candidate.First.GetSize() == control.First.GetSize());
    CHECK(std::memcmp(candidate.First.GetData(), control.First.GetData(), SPIN_BYTES) == 0);
    CHECK(std::memcmp(candidate.Second.GetData(), control.Second.GetData(), SPIN_BYTES) == 0);
    CHECK(std::memcmp(candidate.Clear.GetData(), control.Clear.GetData(), control.Clear.GetSize()) == 0);
    CHECK(control.Report.DirectQueueKindSwitches == 2);
    CHECK(candidate.Report.DirectQueueKindSwitches == 1);
    CHECK(candidate.Report.AsyncComputePasses == 1);
    CHECK(candidate.Report.QueueWaitCount == 0);
    const backend::MetalQueueGraphTrace& trace = candidate.Trace;
    REQUIRE(trace.Direct.IsCompleted == true);
    REQUIRE(trace.AsyncCompute.IsCompleted == true);
    const float64 overlapSeconds = GetOverlapSeconds(trace.Direct, trace.AsyncCompute);
    const float64 directSeconds = trace.Direct.GpuEndSeconds - trace.Direct.GpuStartSeconds;
    const float64 asyncSeconds = trace.AsyncCompute.GpuEndSeconds - trace.AsyncCompute.GpuStartSeconds;
    const float64 earliest = trace.Direct.GpuStartSeconds < trace.AsyncCompute.GpuStartSeconds
                                 ? trace.Direct.GpuStartSeconds
                                 : trace.AsyncCompute.GpuStartSeconds;
    const float64 spanSeconds = trace.Join.GpuEndSeconds - earliest;
    CHECK(overlapSeconds >= 0);
    // Evidence only: one run on one adapter; compare medians over repeated runs before adopting.
    WARN("R15B control queues=1 kind_switches="
         << control.Report.DirectQueueKindSwitches << " encode_cpu_ns=" << control.EncodeCpu.Nanoseconds
         << " tail_cpu_ns=" << control.TailCpu.Nanoseconds
         << " gpu_state=" << static_cast<uint32>(control.Timings.State)
         << " gpu_pass_ns=" << SumGpuNanoseconds(control.Timings) << " peak_api_bytes=" << control.PeakApiBytes);
    WARN("R15B candidate queues=2 kind_switches="
         << candidate.Report.DirectQueueKindSwitches << " encode_cpu_ns=" << candidate.EncodeCpu.Nanoseconds
         << " tail_cpu_ns=" << candidate.TailCpu.Nanoseconds << " gpu_state="
         << static_cast<uint32>(candidate.Timings.State) << " direct_gpu_ns=" << directSeconds * NANOSECONDS_PER_SECOND
         << " async_gpu_ns=" << asyncSeconds * NANOSECONDS_PER_SECOND << " overlap_gpu_ns="
         << overlapSeconds * NANOSECONDS_PER_SECOND << " joined_span_gpu_ns=" << spanSeconds * NANOSECONDS_PER_SECOND
         << " peak_api_bytes=" << candidate.PeakApiBytes);
}
