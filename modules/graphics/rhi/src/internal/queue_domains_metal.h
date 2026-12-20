#pragma once
// Included only by rhi_metal.mm after raster_metal.h and gpu_scope_metal.h.
#include "graph_queue_plan.h"
#include "queue_domains.h"
#include "readback.h"
//
// R15b Metal queue domains (docs/architecture/rhi-gdi.md#schedule-comparison-for-r15). An
// asynchronous graph runs its asynchronous compute passes in a command buffer on a second
// MTLCommandQueue. Each queue signals its own MTLSharedEvent with increasing values, so a wait for
// value v on a queue's event means that queue reached the signal that issued v: Metal applies a
// signal only after the commands scheduled before it have finished
// (Apple, "encodeSignalEvent(_:value:)", MTLCommandBuffer documentation,
// https://developer.apple.com/documentation/metal/mtlcommandbuffer/encodesignalevent(_:value:)),
// and Metal does not order command buffers of different queues by itself
// (Apple, "Synchronizing events within a single device",
// https://developer.apple.com/documentation/metal/synchronizing-events-within-a-single-device).
//
// A program brackets the asynchronous work between two direct-queue points: the start signal,
// which orders it after every earlier submission, and the completion join, after which the frame's
// final command buffer, its completion ordinal and therefore all backing retirement follow both
// queues. The direct queue's commands before the join are submitted as their own command buffer,
// so each queue's completion is observable separately.
namespace ludus::graphics::rhi::backend
{
namespace
{
constexpr usize QUEUE_GRAPH_TRACE_CAPACITY = 8;
/// One recorded program and the command buffers that report its live state.
struct MetalQueueTraceRecord final
{
    MetalQueueGraphTrace Trace;
    id<MTLCommandBuffer> DirectOrNull = nil;
    id<MTLCommandBuffer> AsyncComputeOrNull = nil;
    id<MTLCommandBuffer> JoinOrNull = nil;
};
/// Asynchronous queue program state of one owner slot.
struct MetalQueueDomains final
{
    /// One event per GraphQueue; only that queue signals it. A raw array: ARC-qualified elements
    /// keep the struct assignable, which StaticArray does not provide for them.
    id<MTLSharedEvent> EventsOrNull[internal::GRAPH_QUEUE_COUNT]{};
    /// Last value each queue's event was asked to signal.
    StaticArray<uint64, internal::GRAPH_QUEUE_COUNT> EventValues{};
    /// Asynchronous command buffer of the active program.
    id<MTLCommandBuffer> AsyncCommandOrNull = nil;
    /// Direct frame command buffer parked while the asynchronous queue is selected.
    id<MTLCommandBuffer> DirectCommandOrNull = nil;
    GraphQueue Selected = GraphQueue::Direct;
    bool IsActive = false;
#if defined(LUDUS_RHI_TEST_READBACK)
    /// Test holds: a held program waits on HoldEventsOrNull[queue] until ReleaseMetalQueue.
    id<MTLSharedEvent> HoldEventsOrNull[internal::GRAPH_QUEUE_COUNT]{};
    StaticArray<uint64, internal::GRAPH_QUEUE_COUNT> HoldValues{};
    StaticArray<bool, internal::GRAPH_QUEUE_COUNT> IsHoldArmed{};
    StaticArray<MetalQueueTraceRecord, QUEUE_GRAPH_TRACE_CAPACITY> Records{};
    usize RecordCount = 0;
#endif
};
StaticArray<MetalQueueDomains, MAX_DEVICE_OWNERS> gMetalQueueDomains{};
MetalQueueDomains& GetQueueDomains() noexcept
{
    return gMetalQueueDomains[internal::GetBoundOwnerSlot()];
}
#if defined(LUDUS_RHI_TEST_READBACK)
MetalQueueTraceRecord* GetActiveTraceRecordOrNull() noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    return domains.RecordCount == 0 ? nullptr
                                    : &domains.Records[(domains.RecordCount - 1) % QUEUE_GRAPH_TRACE_CAPACITY];
}
MetalQueueSegment ObserveSegment(id<MTLCommandBuffer> commandOrNull) noexcept
{
    MetalQueueSegment segment;
    if (commandOrNull == nil)
    {
        return segment;
    }
    segment.IsCreated = true;
    segment.IsCompleted = commandOrNull.status == MTLCommandBufferStatusCompleted;
    segment.HasFailed = commandOrNull.status == MTLCommandBufferStatusError;
    if (segment.IsCompleted == true)
    {
        segment.GpuStartSeconds = commandOrNull.GPUStartTime;
        segment.GpuEndSeconds = commandOrNull.GPUEndTime;
    }
    return segment;
}
#endif
/// Index of a queue in per-queue arrays.
usize QueueSlot(GraphQueue queue) noexcept
{
    return internal::GetGraphQueueIndex(queue);
}
/// Keep a submitted program command buffer for error checks and teardown waits.
void TrackProgramCommand(id<MTLCommandBuffer> command) noexcept
{
    MetalCommandPrefixes& prefixes = GetMetal().CommandPrefixes[GetMetal().Slot];
    prefixes.CommandsOrNull[prefixes.Count++] = command;
}
/// Exchange the frame command buffer between the two queues; no encoder may be open.
void SwapSelectedCommand(GraphQueue queue) noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    PopScopeGroups();
    if (queue == GraphQueue::AsyncCompute)
    {
        domains.DirectCommandOrNull = GetMetal().Command;
        GetMetal().Command = domains.AsyncCommandOrNull;
    }
    else
    {
        GetMetal().Command = domains.DirectCommandOrNull;
        domains.DirectCommandOrNull = nil;
    }
    domains.Selected = queue;
    PushScopeGroups();
}
/// Signal the asynchronous queue's last work and submit it.
uint64 SubmitAsyncCommand() noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    const usize async = QueueSlot(GraphQueue::AsyncCompute);
    const uint64 join = ++domains.EventValues[async];
    [domains.AsyncCommandOrNull encodeSignalEvent:domains.EventsOrNull[async] value:join];
    [domains.AsyncCommandOrNull commit];
    TrackProgramCommand(domains.AsyncCommandOrNull);
    domains.AsyncCommandOrNull = nil;
    return join;
}
/// Create the asynchronous queue and the per-queue events when the session requested them.
/// Failure leaves the topology Unavailable; required admission then rejects the session.
void CreateMetalQueueDomains() noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    domains = {};
    GetMetal().AsyncQueueOrNull = nil;
    if (internal::IsAsyncComputeQueueRequested() == false || GetMetal().Device == nil)
    {
        return;
    }
    id<MTLCommandQueue> asyncOrNull = [GetMetal().Device newCommandQueue];
    for (__strong id<MTLSharedEvent>& event : domains.EventsOrNull)
    {
        event = [GetMetal().Device newSharedEvent];
    }
#if defined(LUDUS_RHI_TEST_READBACK)
    for (__strong id<MTLSharedEvent>& event : domains.HoldEventsOrNull)
    {
        event = [GetMetal().Device newSharedEvent];
    }
#endif
    for (id<MTLSharedEvent> eventOrNull : domains.EventsOrNull)
    {
        if (eventOrNull == nil)
        {
            asyncOrNull = nil;
        }
    }
    if (asyncOrNull != nil)
    {
        asyncOrNull.label = @"Ludus/AsyncCompute";
    }
    GetMetal().AsyncQueueOrNull = asyncOrNull;
}
void ReleaseMetalQueueDomains() noexcept
{
    GetQueueDomains() = {};
    GetMetal().AsyncQueueOrNull = nil;
}
/// Close an interrupted program before teardown waits: submit the asynchronous buffer, restore the
/// direct buffer, release test holds and, after a fault, satisfy every wait that a failed producer
/// may never signal.
void ResetMetalQueueDomains() noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    if (domains.IsActive == true)
    {
        if (domains.Selected == GraphQueue::AsyncCompute)
        {
            SwapSelectedCommand(GraphQueue::Direct);
        }
        static_cast<void>(SubmitAsyncCommand());
        domains.IsActive = false;
    }
#if defined(LUDUS_RHI_TEST_READBACK)
    for (usize queue = 0; queue < internal::GRAPH_QUEUE_COUNT; ++queue)
    {
        domains.IsHoldArmed[queue] = false;
        domains.HoldEventsOrNull[queue].signaledValue = domains.HoldValues[queue];
    }
#endif
    const StartupState startup = internal::GetStartup().State;
    if (startup == StartupState::Failed || startup == StartupState::DeviceLost)
    {
        for (usize queue = 0; queue < internal::GRAPH_QUEUE_COUNT; ++queue)
        {
            domains.EventsOrNull[queue].signaledValue = domains.EventValues[queue];
        }
    }
}
} // namespace
QueueCapabilities QueueLimits() noexcept
{
    QueueCapabilities capabilities;
    // Metal command queues accept every encoder type and have no families or ownership.
    if (GetMetal().Queue != nil)
    {
        capabilities.Direct = { .IsCreated = true, .HasGraphics = true, .HasCompute = true, .HasTransfer = true };
    }
    if (GetMetal().Queue != nil && GetMetal().AsyncQueueOrNull != nil)
    {
        capabilities.AsyncComputeTopology = QueueTopology::SeparateQueue;
        capabilities.AsyncCompute = { .IsCreated = true, .HasGraphics = true, .HasCompute = true, .HasTransfer = true };
    }
    return capabilities;
}
RasterStatus QueuePrepareGraph() noexcept
{
    if (GetMetal().AsyncQueueOrNull == nil)
    {
        return RasterStatus::Unsupported;
    }
    // An open frame already holds earlier programs; a new frame starts empty.
    const MetalCommandPrefixes& prefixes = GetMetal().CommandPrefixes[GetMetal().Slot];
    const bool isFrameOpen = GetMetal().Command != nil;
    if (isFrameOpen == true && (GetMetal().QueueGraphCount == MAX_QUEUE_GRAPHS_PER_FRAME ||
                                MAX_FRAME_COMMAND_PREFIXES - prefixes.Count < PREFIXES_PER_QUEUE_GRAPH))
    {
        return RasterStatus::CapacityExceeded;
    }
    return RasterStatus::Ready;
}
RasterStatus QueueBeginGraph() noexcept
{
    @autoreleasepool
    {
        MetalQueueDomains& domains = GetQueueDomains();
        const MetalCommandPrefixes& prefixes = GetMetal().CommandPrefixes[GetMetal().Slot];
        if (domains.IsActive == true || GetMetal().Command == nil || GetMetal().AsyncQueueOrNull == nil ||
            GetMetal().QueueGraphCount == MAX_QUEUE_GRAPHS_PER_FRAME ||
            MAX_FRAME_COMMAND_PREFIXES - prefixes.Count < PREFIXES_PER_QUEUE_GRAPH)
        {
            return RasterStatus::InvalidState;
        }
        const usize direct = QueueSlot(GraphQueue::Direct);
        if (domains.EventValues[direct] == ~uint64{0} ||
            domains.EventValues[QueueSlot(GraphQueue::AsyncCompute)] == ~uint64{0})
        {
            return RasterStatus::IdentityExhausted;
        }
        id<MTLCommandBuffer> asyncOrNull = CreateMetalCommandBuffer(GetMetal().AsyncQueueOrNull);
        if (asyncOrNull == nil)
        {
            return RasterStatus::OutOfMemory;
        }
        asyncOrNull.label = @"Ludus/AsyncCompute";
        const uint64 start = ++domains.EventValues[direct];
        [GetMetal().Command encodeSignalEvent:domains.EventsOrNull[direct] value:start];
        [asyncOrNull encodeWaitForEvent:domains.EventsOrNull[direct] value:start];
        domains.AsyncCommandOrNull = asyncOrNull;
        domains.Selected = GraphQueue::Direct;
        domains.IsActive = true;
        ++GetMetal().QueueGraphCount;
        GetMetal().HasQueueDomainSplit = true;
#if defined(LUDUS_RHI_TEST_READBACK)
        MetalQueueTraceRecord& record = domains.Records[domains.RecordCount++ % QUEUE_GRAPH_TRACE_CAPACITY];
        record = {};
        record.Trace.StartValue = start;
        record.AsyncComputeOrNull = asyncOrNull;
        for (usize queue = 0; queue < internal::GRAPH_QUEUE_COUNT; ++queue)
        {
            if (domains.IsHoldArmed[queue] == false)
            {
                continue;
            }
            domains.IsHoldArmed[queue] = false;
            id<MTLCommandBuffer> heldCommand = queue == direct ? GetMetal().Command : asyncOrNull;
            [heldCommand encodeWaitForEvent:domains.HoldEventsOrNull[queue] value:++domains.HoldValues[queue]];
            (queue == direct ? record.Trace.IsDirectHeld : record.Trace.IsAsyncComputeHeld) = true;
        }
#endif
        return RasterStatus::Ready;
    }
}
RasterStatus QueueSelect(GraphQueue queue) noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    if (domains.IsActive == false || GetMetal().Encoder != nil)
    {
        return RasterStatus::InvalidState;
    }
    if (queue != domains.Selected)
    {
        SwapSelectedCommand(queue);
    }
    return RasterStatus::Ready;
}
RasterStatus QueueSignal(uint32, uint64& outValue) noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    const usize queue = QueueSlot(domains.Selected);
    if (domains.IsActive == false || GetMetal().Encoder != nil)
    {
        return RasterStatus::InvalidState;
    }
    // Reserve the join signal of the asynchronous queue.
    if (domains.EventValues[queue] >= ~uint64{0} - 1)
    {
        return RasterStatus::IdentityExhausted;
    }
    outValue = ++domains.EventValues[queue];
    [GetMetal().Command encodeSignalEvent:domains.EventsOrNull[queue] value:outValue];
#if defined(LUDUS_RHI_TEST_READBACK)
    ++GetActiveTraceRecordOrNull()->Trace.SignalCount;
#endif
    return RasterStatus::Ready;
}
RasterStatus QueueWait(GraphQueue signalQueue, uint64 value, uint32) noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    if (domains.IsActive == false || signalQueue == domains.Selected || value == 0 ||
        value > domains.EventValues[QueueSlot(signalQueue)])
    {
        return RasterStatus::InvalidState;
    }
    [GetMetal().Command encodeWaitForEvent:domains.EventsOrNull[QueueSlot(signalQueue)] value:value];
#if defined(LUDUS_RHI_TEST_READBACK)
    ++GetActiveTraceRecordOrNull()->Trace.WaitCount;
#endif
    return RasterStatus::Ready;
}
RasterStatus QueueEndGraph() noexcept
{
    @autoreleasepool
    {
        MetalQueueDomains& domains = GetQueueDomains();
        if (domains.IsActive == false)
        {
            return RasterStatus::Ready;
        }
        if (domains.Selected == GraphQueue::AsyncCompute)
        {
            SwapSelectedCommand(GraphQueue::Direct);
        }
        const uint64 join = SubmitAsyncCommand();
        domains.IsActive = false;
        // Submit the direct work so far on its own, then join in the frame's next command buffer.
        // Without a new buffer the join wait still precedes the frame's completion in this one.
        id<MTLCommandBuffer> directOrNull = GetMetal().Command;
        id<MTLCommandBuffer> nextOrNull = CreateMetalCommandBuffer(GetMetal().Queue);
        if (nextOrNull != nil)
        {
            nextOrNull.label = @"Ludus/Frame";
            PopScopeGroups();
            [directOrNull commit];
            TrackProgramCommand(directOrNull);
            GetMetal().Command = nextOrNull;
            PushScopeGroups();
        }
        [GetMetal().Command encodeWaitForEvent:domains.EventsOrNull[QueueSlot(GraphQueue::AsyncCompute)] value:join];
#if defined(LUDUS_RHI_TEST_READBACK)
        MetalQueueTraceRecord* recordOrNull = GetActiveTraceRecordOrNull();
        recordOrNull->Trace.JoinValue = join;
        recordOrNull->DirectOrNull = directOrNull;
        recordOrNull->JoinOrNull = GetMetal().Command;
#endif
        return RasterStatus::Ready;
    }
}
#if defined(LUDUS_RHI_TEST_READBACK)
void HoldMetalQueue(GraphQueue queue) noexcept
{
    GetQueueDomains().IsHoldArmed[QueueSlot(queue)] = true;
}
void ReleaseMetalQueue(GraphQueue queue) noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    domains.IsHoldArmed[QueueSlot(queue)] = false;
    domains.HoldEventsOrNull[QueueSlot(queue)].signaledValue = domains.HoldValues[QueueSlot(queue)];
}
usize GetMetalQueueGraphCount() noexcept
{
    const usize count = GetQueueDomains().RecordCount;
    return count < QUEUE_GRAPH_TRACE_CAPACITY ? count : QUEUE_GRAPH_TRACE_CAPACITY;
}
bool GetMetalQueueGraphTrace(usize index, MetalQueueGraphTrace& outTrace) noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    const usize kept = GetMetalQueueGraphCount();
    if (index >= kept)
    {
        return false;
    }
    const usize oldest = domains.RecordCount - kept;
    const MetalQueueTraceRecord& record = domains.Records[(oldest + index) % QUEUE_GRAPH_TRACE_CAPACITY];
    outTrace = record.Trace;
    outTrace.Direct = ObserveSegment(record.DirectOrNull);
    outTrace.AsyncCompute = ObserveSegment(record.AsyncComputeOrNull);
    outTrace.Join = ObserveSegment(record.JoinOrNull);
    return true;
}
void ResetMetalQueueTrace() noexcept
{
    MetalQueueDomains& domains = GetQueueDomains();
    for (MetalQueueTraceRecord& record : domains.Records)
    {
        record = {};
    }
    domains.RecordCount = 0;
}
#endif
} // namespace ludus::graphics::rhi::backend
