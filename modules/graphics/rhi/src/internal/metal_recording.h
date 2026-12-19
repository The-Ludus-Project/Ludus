#pragma once

#include "raster.h"
#include "storage.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/worker_queue.hpp>

#import <Metal/Metal.h>

namespace ludus::graphics::rhi::backend
{
struct RasterMetalPipeline final
{
    id<MTLRenderPipelineState> Object = nil;
    id<MTLDepthStencilState> Depth = nil;
    internal::RasterPipelineInfo Info;
};

/// Only these stable, read-only tables are borrowed until the owner joins all workers.
struct MetalDrawResources final
{
    const internal::StorageTable<id<MTLBuffer>>& Buffers;
    const internal::StorageTable<id<MTLTexture>>& Views;
    const internal::StorageTable<id<MTLSamplerState>>& Samplers;
    const internal::StorageTable<internal::RasterSet>& Sets;
    const internal::StorageTable<RasterMetalPipeline>& Pipelines;
};
struct MetalRecordingEntry final
{
    id<MTLRenderCommandEncoder> EncoderOrNull = nil;
};
/// One bank per flight slot. Append while encoding, recycle only after the slot wait.
struct MetalRecordingPools final
{
    foundation::StaticArray<internal::StorageArray<MetalRecordingEntry>, internal::MAX_RECORDING_WORKERS> Workers;
    void Recycle() noexcept;
};
void EncodeMetalDraw(id<MTLRenderCommandEncoder> encoder,
                     const MetalDrawResources& resources,
                     const internal::RasterArea& area,
                     const internal::RasterPacket& packet) noexcept;
struct MetalRecordingWorkers final
{
    foundation::StaticArray<foundation::threading::WorkerQueue, internal::MAX_RECORDING_WORKERS> Queues;
    foundation::usize Count = 0;
    [[nodiscard]] RasterStatus Prepare(foundation::usize count) noexcept;
    void Shutdown() noexcept;
};
[[nodiscard]] RasterStatus EncodeMetalGroup(id<MTLCommandBuffer> command,
                                            MTLRenderPassDescriptor* descriptor,
                                            NSString* labelOrNull,
                                            const MetalDrawResources& resources,
                                            const internal::RasterArea& area,
                                            const internal::RecordingGroup& group,
                                            MetalRecordingWorkers& inoutWorkers,
                                            MetalRecordingPools& inoutPools) noexcept;
} // namespace ludus::graphics::rhi::backend
