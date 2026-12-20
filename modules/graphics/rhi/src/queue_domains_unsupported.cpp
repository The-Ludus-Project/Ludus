#include "internal/queue_domains.h"

// Backends without an asynchronous compute queue (R15b): Vulkan, Direct3D 12, WebGPU and WebGL 2.
// They report QueueTopology::Unavailable, so CompileOrderedGraph rejects an asynchronous schedule
// before the encoder can reach these calls.
namespace ludus::graphics::rhi::backend
{
RasterStatus QueuePrepareGraph() noexcept
{
    return RasterStatus::Unsupported;
}
RasterStatus QueueBeginGraph() noexcept
{
    return RasterStatus::Unsupported;
}
RasterStatus QueueSelect(GraphQueue) noexcept
{
    return RasterStatus::Unsupported;
}
RasterStatus QueueSignal(foundation::uint32, foundation::uint64& outValue) noexcept
{
    outValue = 0;
    return RasterStatus::Unsupported;
}
RasterStatus QueueWait(GraphQueue, foundation::uint64, foundation::uint32) noexcept
{
    return RasterStatus::Unsupported;
}
RasterStatus QueueEndGraph() noexcept
{
    return RasterStatus::Ready;
}
} // namespace ludus::graphics::rhi::backend
