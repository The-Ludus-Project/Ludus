#pragma once
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/types.h>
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
#if defined(LUDUS_PLATFORM_MACOS)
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
#endif
} // namespace ludus::graphics::rhi::backend
