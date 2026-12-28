#include "internal/metal_recording.h"
#include "internal/texture.h"

#include <ludus/foundation/base/core.h>

#if defined(LUDUS_RHI_TEST_READBACK)
#    include "internal/readback.h"
#    include <atomic>
#    include <ludus/foundation/threading/thread.hpp>
#    include <ludus/foundation/time/time.hpp>
#endif

namespace ludus::graphics::rhi::backend
{
using namespace foundation;

static void EncodeBoundDraw(id<MTLRenderCommandEncoder> encoder,
                            const MetalDrawResources& resources,
                            const internal::RasterArea& area,
                            const internal::RasterPacket& packet,
                            const RasterMetalPipeline& pipeline,
                            const internal::RasterSet& set) noexcept
{
    const internal::RasterLayout& layout = set.Description;
    [encoder setRenderPipelineState:pipeline.Object];
    [encoder setDepthStencilState:pipeline.Depth];
    [encoder setStencilReferenceValue:pipeline.Info.StencilReference];
    [encoder setFrontFacingWinding:MTLWindingCounterClockwise];
    for (usize i = 0; i < layout.DescriptorCount; ++i)
    {
        const RasterBinding& entry = layout.GetDescriptorBinding(i);
        const uint32 textureIndex = entry.Binding + layout.GetArrayElement(i);
        const bool isVertex = (static_cast<uint8>(entry.Visibility) & 1) != 0;
        const bool isFragment = (static_cast<uint8>(entry.Visibility) & 2) != 0;
        if (entry.Kind == RasterBindingKind::UniformBuffer || entry.Kind == RasterBindingKind::StorageRead ||
            entry.Kind == RasterBindingKind::StorageReadWrite)
        {
            if (isVertex == true)
            {
                [encoder
                    setVertexBuffer:resources.Buffers[set.Slots[i]]
                             offset:set.Offsets[i] + internal::GetBindingOffset(packet.BindingOffsets, entry.Binding)
                            atIndex:textureIndex];
            }
            if (isFragment == true)
            {
                [encoder
                    setFragmentBuffer:resources.Buffers[set.Slots[i]]
                               offset:set.Offsets[i] + internal::GetBindingOffset(packet.BindingOffsets, entry.Binding)
                              atIndex:textureIndex];
            }
        }
        else if (internal::ViewBinding(entry.Kind) == true)
        {
            if (isVertex == true)
            {
                [encoder setVertexTexture:resources.Views[set.Slots[i]] atIndex:textureIndex];
            }
            if (isFragment == true)
            {
                [encoder setFragmentTexture:resources.Views[set.Slots[i]] atIndex:textureIndex];
            }
        }
        else
        {
            if (isVertex == true)
            {
                [encoder setVertexSamplerState:resources.Samplers[set.Slots[i]] atIndex:textureIndex];
            }
            if (isFragment == true)
            {
                [encoder setFragmentSamplerState:resources.Samplers[set.Slots[i]] atIndex:textureIndex];
            }
        }
    }
    for (usize i = 0; i < pipeline.Info.StreamCount; ++i)
    {
        [encoder setVertexBuffer:resources.Buffers[packet.Vertices[i]]
                          offset:packet.Offsets[i]
                         atIndex:RASTER_BINDING_COUNT + i];
    }
    [encoder setCullMode:MTLCullModeNone];
    // Encoder state outlives the draw, so every packet states its own fill mode.
    [encoder setTriangleFillMode:pipeline.Info.FillMode == RasterFillMode::Lines ? MTLTriangleFillModeLines
                                                                                 : MTLTriangleFillModeFill];
    if (area.Empty == true)
    {
        return;
    }
    const RasterRectangle& v = area.Viewport;
    const RasterRectangle& c = area.Scissor;
    [encoder setViewport:MTLViewport{static_cast<float64>(v.X),
                                     static_cast<float64>(v.Y),
                                     static_cast<float64>(v.Width),
                                     static_cast<float64>(v.Height),
                                     0,
                                     1}];
    [encoder setScissorRect:MTLScissorRect{c.X, c.Y, c.Width, c.Height}];
    if (packet.Indirect != internal::RASTER_INVALID)
    {
        // R12a: ordered single commands; native multi-draw is outside this profile.
        for (uint32 command = 0; command < packet.IndirectCount; ++command)
        {
            const usize offset = packet.IndirectOffset + usize{command} * packet.IndirectStride;
            if (packet.Indices == internal::RASTER_INVALID)
            {
                [encoder drawPrimitives:MTLPrimitiveTypeTriangle
                          indirectBuffer:resources.Buffers[packet.Indirect]
                    indirectBufferOffset:offset];
            }
            else
            {
                [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                                     indexType:packet.Index32 == true ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                                   indexBuffer:resources.Buffers[packet.Indices]
                             indexBufferOffset:packet.IndexOffset
                                indirectBuffer:resources.Buffers[packet.Indirect]
                          indirectBufferOffset:offset];
            }
        }
    }
    else
    {
        [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                            indexCount:packet.IndexCount
                             indexType:packet.Index32 == true ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                           indexBuffer:resources.Buffers[packet.Indices]
                     indexBufferOffset:packet.IndexOffset
                         instanceCount:packet.InstanceCount];
    }
}

void EncodeMetalDraw(id<MTLRenderCommandEncoder> encoder,
                     const MetalDrawResources& resources,
                     const internal::RasterArea& area,
                     const internal::RasterPacket& packet) noexcept
{
    EncodeBoundDraw(encoder, resources, area, packet, resources.Pipelines[packet.Pipeline], resources.Sets[packet.Set]);
}

#if defined(LUDUS_RHI_TEST_READBACK)
static thread_local MetalRecordingTrace* gTraceOrNull = nullptr;
void SetMetalRecordingTrace(MetalRecordingTrace* traceOrNull) noexcept
{
    gTraceOrNull = traceOrNull;
}
MetalRecordingTrace* GetMetalRecordingTraceOrNull() noexcept
{
    return gTraceOrNull;
}
#endif

void MetalRecordingPools::Recycle() noexcept
{
    for (internal::StorageArray<MetalRecordingEntry>& worker : Workers)
    {
#if defined(LUDUS_RHI_TEST_READBACK)
        if (gTraceOrNull != nullptr)
        {
            gTraceOrNull->Recycled += worker.GetSize();
        }
#endif
        LUDUS_REQUIRE(worker.TryResize(0) == true);
    }
}

RasterStatus MetalRecordingWorkers::Prepare(usize count) noexcept
{
    while (Count < count)
    {
        const threading::WorkerQueueStatus status = Queues[Count].Initialize();
        if (status != threading::WorkerQueueStatus::Ready)
        {
            return status == threading::WorkerQueueStatus::OutOfMemory ? RasterStatus::OutOfMemory
                                                                       : RasterStatus::Failed;
        }
        ++Count;
    }
    return RasterStatus::Ready;
}
void MetalRecordingWorkers::Shutdown() noexcept
{
    while (Count != 0)
    {
        --Count;
        LUDUS_REQUIRE(Queues[Count].Shutdown() == threading::WorkerQueueStatus::Ready);
    }
}

namespace
{
struct Partition final
{
    const MetalDrawResources* ResourcesOrNull = nullptr;
    const internal::RecordingGroup* GroupOrNull = nullptr;
    internal::RasterArea Area;
    id<MTLRenderCommandEncoder> EncoderOrNull = nil;
    usize First = 0;
    usize End = 0;
#if defined(LUDUS_RHI_TEST_READBACK)
    usize Index = 0;
    MetalRecordingTrace* TraceOrNull = nullptr;
    std::atomic<bool>* GateOrNull = nullptr;
#endif
};
void RecordPartition(void* contextOrNull) noexcept
{
    LUDUS_REQUIRE(contextOrNull != nullptr);
    const Partition& part = *static_cast<Partition*>(contextOrNull);
    @autoreleasepool
    {
#if defined(LUDUS_RHI_TEST_READBACK)
        if (part.GateOrNull != nullptr && part.Index == 0)
        {
            part.GateOrNull->wait(false);
        }
        if (part.TraceOrNull != nullptr)
        {
            part.TraceOrNull->Thread[part.Index] = threading::GetCallingThreadId().Value;
            part.TraceOrNull->Start[part.Index] = time::NowTicks();
            const uint64 delay = part.TraceOrNull->DelayMicroseconds[part.Index];
            if (delay != 0)
            {
                threading::SleepFor(time::Microseconds(delay));
            }
        }
#endif
        const internal::RecordingGroup& group = *part.GroupOrNull;
        for (const internal::RecordingPass& pass : group.Passes)
        {
            const usize first = pass.FirstDraw - group.Passes[0].FirstDraw;
            const usize end = first + pass.DrawCount;
            if (first >= part.End)
            {
                break;
            }
            if (end <= part.First || pass.DrawCount == 0)
            {
                continue;
            }
            NSString* labelOrNull = group.Passes.GetSize() > 1 && pass.NameOrNull != nullptr
                                        ? [NSString stringWithUTF8String:pass.NameOrNull]
                                        : nil;
            if (labelOrNull != nil)
            {
                [part.EncoderOrNull pushDebugGroup:labelOrNull];
            }
            for (usize draw = first < part.First ? part.First : first; draw < end && draw < part.End; ++draw)
            {
#if defined(LUDUS_RHI_TEST_READBACK)
                if (part.TraceOrNull != nullptr && part.TraceOrNull->Compact.IsEmpty() == false)
                {
                    const MetalBindingInput& input = part.TraceOrNull->Compact[draw];
                    EncodeBoundDraw(part.EncoderOrNull,
                                    *part.ResourcesOrNull,
                                    part.Area,
                                    group.Draws[draw],
                                    *input.PipelineOrNull,
                                    *input.SetOrNull);
                    continue;
                }
#endif
                EncodeMetalDraw(part.EncoderOrNull, *part.ResourcesOrNull, part.Area, group.Draws[draw]);
            }
            if (labelOrNull != nil)
            {
                [part.EncoderOrNull popDebugGroup];
            }
        }
        [part.EncoderOrNull endEncoding];
#if defined(LUDUS_RHI_TEST_READBACK)
        if (part.TraceOrNull != nullptr)
        {
            part.TraceOrNull->Finish[part.Index] = time::NowTicks();
        }
        if (part.GateOrNull != nullptr && part.Index == 1)
        {
            part.GateOrNull->store(true);
            part.GateOrNull->notify_one();
        }
#endif
    }
}
void CompletePartition(void*) noexcept {}
} // namespace

// Thanks to Apple, Metal Programming Guide, "Graphics Rendering: Render Command Encoder",
// https://developer.apple.com/library/archive/documentation/Miscellaneous/Conceptual/MetalProgrammingGuide/Render-Ctx/Render-Ctx.html
// Child creation order fixes GPU order. Only the parent owns attachment actions.
// See docs/architecture/rhi-gdi.md#schedule-comparison-for-r15.
RasterStatus EncodeMetalGroup(id<MTLCommandBuffer> command,
                              MTLRenderPassDescriptor* descriptor,
                              NSString* labelOrNull,
                              const MetalDrawResources& resources,
                              const internal::RasterArea& area,
                              const internal::RecordingGroup& group,
                              MetalRecordingWorkers& inoutWorkers,
                              MetalRecordingPools& inoutPools) noexcept
{
#if defined(LUDUS_RHI_TEST_READBACK)
    const uint64 setup = time::NowTicks();
    std::atomic<bool> gate{false};
    if (gTraceOrNull != nullptr && gTraceOrNull->Compact.IsEmpty() == false)
    {
        LUDUS_REQUIRE(group.Draws.GetSize() <= gTraceOrNull->Compact.GetSize());
        for (usize draw = 0; draw < group.Draws.GetSize(); ++draw)
        {
            const internal::RasterPacket& packet = group.Draws[draw];
            gTraceOrNull->Compact[draw] = {&resources.Pipelines[packet.Pipeline], &resources.Sets[packet.Set]};
        }
        gTraceOrNull->CopyTicks = time::NowTicks() - setup;
    }
#endif
    LUDUS_ASSERT(group.WorkerCount <= inoutWorkers.Count);
    for (usize index = 0; index < group.WorkerCount; ++index)
    {
        internal::StorageArray<MetalRecordingEntry>& pool = inoutPools.Workers[index];
        if (pool.GetSize() >= pool.GetCapacity() || pool.TryResize(pool.GetSize() + 1) == false)
        {
            return RasterStatus::CapacityExceeded;
        }
    }
    id<MTLParallelRenderCommandEncoder> parentOrNull = [command parallelRenderCommandEncoderWithDescriptor:descriptor];
    if (parentOrNull == nil)
    {
        return RasterStatus::Failed;
    }
    parentOrNull.label = labelOrNull;
    StaticArray<Partition, internal::MAX_RECORDING_WORKERS> partitions{};
    usize dispatched = 0;
    for (usize index = 0; index < group.WorkerCount; ++index)
    {
        Partition& part = partitions[index];
        part.ResourcesOrNull = &resources;
        part.GroupOrNull = &group;
        part.Area = area;
        part.First = group.Draws.GetSize() * index / group.WorkerCount;
        part.End = group.Draws.GetSize() * (index + 1) / group.WorkerCount;
        part.EncoderOrNull = [parentOrNull renderCommandEncoder];
        if (part.EncoderOrNull == nil)
        {
            break;
        }
        internal::StorageArray<MetalRecordingEntry>& pool = inoutPools.Workers[index];
        pool[pool.GetSize() - 1].EncoderOrNull = part.EncoderOrNull;
        part.EncoderOrNull.label = labelOrNull;
#if defined(LUDUS_RHI_TEST_READBACK)
        if (gTraceOrNull != nullptr)
        {
            part.TraceOrNull = gTraceOrNull;
            part.Index = index;
            part.GateOrNull = gTraceOrNull->ShouldReverse == true && group.WorkerCount == 2 ? &gate : nullptr;
            gTraceOrNull->Dispatch[index] = time::NowTicks();
            if (gTraceOrNull->ShouldFail == true && index == 1)
            {
                [part.EncoderOrNull endEncoding];
                break;
            }
        }
#endif
        if (inoutWorkers.Queues[index].Submit(RecordPartition, CompletePartition, &part) !=
            threading::WorkerQueueStatus::Ready)
        {
            [part.EncoderOrNull endEncoding];
            break;
        }
        ++dispatched;
    }
#if defined(LUDUS_RHI_TEST_READBACK)
    if (dispatched != group.WorkerCount)
    {
        gate.store(true);
        gate.notify_one();
    }
    if (gTraceOrNull != nullptr)
    {
        ++gTraceOrNull->Groups;
        gTraceOrNull->JoinStart = time::NowTicks();
        gTraceOrNull->Setup = gTraceOrNull->JoinStart - setup;
    }
#endif
    // Also drain a partially launched group before the owner faults or drops the frame.
    for (usize index = 0; index < dispatched; ++index)
    {
        LUDUS_REQUIRE(inoutWorkers.Queues[index].WaitForCompletion() == true);
    }
#if defined(LUDUS_RHI_TEST_READBACK)
    if (gTraceOrNull != nullptr)
    {
        gTraceOrNull->JoinEnd = time::NowTicks();
    }
#endif
    [parentOrNull endEncoding];
    return dispatched == group.WorkerCount ? RasterStatus::Ready : RasterStatus::Failed;
}
} // namespace ludus::graphics::rhi::backend
