#pragma once
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/types.h>

#include <ludus/graphics/rhi/graph.h>

#include <span>
namespace ludus::graphics::rhi::internal
{
struct RasterSet;
}
namespace ludus::graphics::rhi::backend
{
void SetNativePipelinePreparationPaused(bool isPaused) noexcept;
ludus::foundation::uint32 GetNativePreparationStarted() noexcept;
// Test-only offscreen readback. Not installed; no backend handle is exported.
bool ReadHeadlessPixels(std::span<ludus::foundation::uint8> pixels) noexcept;
#if defined(LUDUS_PLATFORM_MACOS) || defined(LUDUS_PLATFORM_IOS)
struct RasterMetalPipeline;
struct MetalBindingInput final
{
    const RasterMetalPipeline* PipelineOrNull = nullptr;
    const internal::RasterSet* SetOrNull = nullptr;
};
/// Test instrumentation is borrowed through one synchronous graph execution.
struct MetalRecordingTrace final
{
    foundation::uint64 Start[2]{};
    foundation::uint64 Finish[2]{};
    foundation::uint64 Dispatch[2]{};
    foundation::uint64 Thread[2]{};
    foundation::uint64 JoinStart = 0;
    foundation::uint64 JoinEnd = 0;
    foundation::uint64 Submit = 0;
    foundation::uint64 Setup = 0;
    foundation::uint64 CopyTicks = 0;
    foundation::uint64 RecordingStart = 0;
    foundation::uint64 RecordingEnd = 0;
    foundation::BorrowedView<MetalBindingInput> Compact;
    foundation::uint64 DelayMicroseconds[2]{};
    foundation::usize PoolBytes = 0;
    foundation::usize Groups = 0;
    foundation::usize Recycled = 0;
    bool ShouldReverse = false;
    bool ShouldFail = false;
    bool ShouldLoseDevice = false;
};
void SetMetalRecordingTrace(MetalRecordingTrace* traceOrNull) noexcept;
MetalRecordingTrace* GetMetalRecordingTraceOrNull() noexcept;

/// Native depth cache allocations of the active Metal surface, for tests.
struct MetalSurfaceDepthAllocations final
{
    /// Bytes allocated by the memoryless depth texture; 0 when it is absent.
    ludus::foundation::usize MemorylessBytes = 0;
    /// Bytes allocated by the private depth texture; 0 when it is absent.
    ludus::foundation::usize PrivateBytes = 0;
    /// Whether the surface has a memoryless depth texture.
    bool HasMemorylessTexture = false;
};
/// Inspect the active surface's native depth caches.
[[nodiscard]] MetalSurfaceDepthAllocations GetMetalSurfaceDepthAllocations() noexcept;

/// Synchronous observation points for test-owned completion gates and drawable inspection.
enum class MetalFrameEvent : ludus::foundation::uint8
{
    WaitForSlot,
    AcquireDrawable,
    OpenCommand,
    PresentDrawable,
};
using MetalFrameObserver = void (*)(void* contextOrNull, MetalFrameEvent event, void* objectOrNull) noexcept;
/// Install an observer on the bound owner. The event borrows a command buffer or the acquired drawable.
void SetMetalFrameObserver(MetalFrameObserver observerOrNull, void* contextOrNull) noexcept;

/// R15b: live state of one native command buffer of a queue program, polled without waiting.
struct MetalQueueSegment final
{
    /// The program created this command buffer.
    bool IsCreated = false;
    /// The command buffer reached MTLCommandBufferStatusCompleted.
    bool IsCompleted = false;
    /// The command buffer reported MTLCommandBufferStatusError.
    bool HasFailed = false;
    /// Host-time seconds at which the GPU started the buffer; zero until it completes.
    ludus::foundation::float64 GpuStartSeconds = 0;
    /// Host-time seconds at which the GPU finished the buffer; zero until it completes.
    ludus::foundation::float64 GpuEndSeconds = 0;
};
/// R15b: one Metal queue program (one asynchronous graph execution) on the bound owner.
struct MetalQueueGraphTrace final
{
    /// Direct-queue event value signaled before the asynchronous queue's first command.
    ludus::foundation::uint64 StartValue = 0;
    /// Asynchronous-queue event value the completion join waits for.
    ludus::foundation::uint64 JoinValue = 0;
    /// Per-pass signals encoded on either queue, excluding the start signal and the join signal.
    ludus::foundation::uint32 SignalCount = 0;
    /// Per-pass waits encoded on either queue, excluding the start wait and the join wait.
    ludus::foundation::uint32 WaitCount = 0;
    /// The direct queue's commands through the end of the graph, submitted at the join.
    MetalQueueSegment Direct;
    /// The asynchronous queue's commands of the graph.
    MetalQueueSegment AsyncCompute;
    /// The direct-queue command buffer that starts with the join wait; the frame's later work
    /// and its completion follow in it unless another split occurs.
    MetalQueueSegment Join;
    /// The program held the direct queue after the start signal until ReleaseMetalQueue.
    bool IsDirectHeld = false;
    /// The program held the asynchronous queue after its start wait until ReleaseMetalQueue.
    bool IsAsyncComputeHeld = false;
};
/// Make the next queue program hold queue's commands until ReleaseMetalQueue (a delayed queue).
void HoldMetalQueue(GraphQueue queue) noexcept;
/// Release a hold; device reset releases every hold as well.
void ReleaseMetalQueue(GraphQueue queue) noexcept;
/// Queue programs recorded since ResetMetalQueueTrace; the trace keeps the most recent eight.
[[nodiscard]] ludus::foundation::usize GetMetalQueueGraphCount() noexcept;
/// Copy a recorded program counted from the oldest kept one, with live segment states.
[[nodiscard]] bool GetMetalQueueGraphTrace(ludus::foundation::usize index, MetalQueueGraphTrace& outTrace) noexcept;
/// Forget every recorded program.
void ResetMetalQueueTrace() noexcept;
#endif
} // namespace ludus::graphics::rhi::backend
