#include "internal/adapter.h"
#include "internal/backend.h"
#include "internal/gpu_scope_backend.h"
#include "internal/graphics_capture.h"
#include "internal/graphics_capture_metal.h"
#include "internal/hosted_metal.h"
#include "internal/lifecycle.h"
#include "internal/measurement.h"
#include "internal/metal_compile_retry.h"
#include "internal/metal_encoder_diagnostics.h"

#include <ludus/graphics/rhi/lifetime.h>

#include "internal/native_interop.h"
#include "internal/native_preparation.h"
#include "internal/owner.h"
#include "internal/presentation.h"
#include "internal/raster.h"
#include "internal/ray_backend.h"
#include "internal/resources.h"
#include "internal/spatial_upscale_backend.h"
#include "internal/surface.h"
#include <atomic>
#include <climits>
#if defined(LUDUS_RHI_TEST_READBACK)
#    include "internal/readback.h"
#endif

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/platform/hosted_surface.h>
#include <ludus/platform/native_window.h>

#include <cstring>
#include <span>

// Apple's SDK 26 Metal umbrella (imported by MTLCommandQueue) references
// INFINITY without including its defining header. Keep the compatibility macro
// inside the SDK import boundary; RHI does not acquire a math-header dependency.
#if !defined(INFINITY)
#    define INFINITY (__builtin_inff())
#    define LUDUS_METAL_LOCAL_INFINITY 1
#endif

#import <AppKit/AppKit.h>
#import <Availability.h>
#import <Metal/MTLAccelerationStructure.h>
#import <Metal/MTLAccelerationStructureCommandEncoder.h>
#import <Metal/MTLBlitCommandEncoder.h>
#import <Metal/MTLBuffer.h>
#import <Metal/MTLCommandBuffer.h>
#import <Metal/MTLCommandQueue.h>
#import <Metal/MTLComputeCommandEncoder.h>
#import <Metal/MTLComputePass.h>
#import <Metal/MTLComputePipeline.h>
#import <Metal/MTLCounters.h>
#import <Metal/MTLDepthStencil.h>
#import <Metal/MTLDevice.h>
#import <Metal/MTLLibrary.h>
#import <Metal/MTLRenderPipeline.h>
#import <Metal/MTLSampler.h>
#import <Metal/MTLVertexDescriptor.h>
#import <QuartzCore/CABase.h>
#import <QuartzCore/CAMetalLayer.h>
#if defined(LUDUS_METAL_LOCAL_INFINITY)
#    undef INFINITY
#    undef LUDUS_METAL_LOCAL_INFINITY
#endif

#if !defined(LUDUS_PLATFORM_MACOS)
#    error "The Metal backend requires macOS"
#endif

// One ARC lifetime per request. The handler can outlive the window, owner and history slot.
// No callback captures the drawable, device or surface.
@interface LudusPresentationObservation : NSObject {
@public
    std::atomic<ludus::foundation::float64> Seconds;
    ludus::foundation::uint64 Before;
    ludus::foundation::uint64 Host;
    ludus::foundation::uint64 After;
}
@end
@implementation LudusPresentationObservation
@end

// Thanks to Apple, "Graphics Rendering: Render Command Encoder", Metal
// Programming Guide, for the drawable/command-buffer presentation sequence:
// https://developer.apple.com/library/archive/documentation/Miscellaneous/Conceptual/MetalProgrammingGuide/Render-Ctx/Render-Ctx.html
// Two bounded frame slots fence uniform reuse; completion is inspected on the
// calling thread rather than mutating the facade from Metal callback threads.
namespace ludus::graphics::rhi::backend
{
static void ReleaseFrameResources() noexcept;
void RasterFrameExtent() noexcept;
void RecycleMetalRecording() noexcept;
void TimingBegin() noexcept;
void TimingEnd() noexcept;
void BeginPassTimingFrame() noexcept;
void SubmitPassTimings() noexcept;
void ClosePassLabels() noexcept;
void OpenScopeEncoderGroups() noexcept;
namespace
{
using namespace foundation;
constexpr logging::LogCategory LOG_RHI{"RHI"};
constexpr usize FRAMES = 2;
/// The compatibility fullscreen draw is one triangle that covers the target.
constexpr usize FULLSCREEN_VERTEX_COUNT = 3;
constexpr uint32 MAX_DIMENSION = 16384;
// Thanks to Apple, "MTLPipelineOption", Metal documentation, for the reflection
// flags: https://developer.apple.com/documentation/metal/mtlpipelineoption
// SDK 15+ provides BindingInfo; retain the legacy name for older SDKs.
// Both names request the same reflection bit.
#if defined(__MAC_15_0)
constexpr MTLPipelineOption BINDING_INFO = MTLPipelineOptionBindingInfo;
#else
constexpr MTLPipelineOption BINDING_INFO = MTLPipelineOptionArgumentInfo;
#endif
struct Shader final
{
    id<MTLFunction> Function = nil;
    usize UniformSize = 0;
};
struct Uniform final
{
    id<MTLBuffer> Buffers[FRAMES]{};
    uint8 Bytes[internal::UNIFORM_CAPACITY]{};
    usize Size = 0;
};
struct Pipeline final
{
    id<MTLRenderPipelineState> Object = nil;
    usize UniformSlot = 0;
};
constexpr usize PREFIXES_PER_NATIVE_COMPUTE = 3;
constexpr usize MAX_NATIVE_COMPUTE_PREFIXES = MAX_NATIVE_COMPUTE_PASSES_PER_FRAME * PREFIXES_PER_NATIVE_COMPUTE;
/// R15b: asynchronous graph executions one frame can hold; each submits a direct and an asynchronous buffer.
constexpr usize MAX_QUEUE_GRAPHS_PER_FRAME = 8;
constexpr usize PREFIXES_PER_QUEUE_GRAPH = 2;
constexpr usize MAX_FRAME_COMMAND_PREFIXES =
    MAX_NATIVE_COMPUTE_PREFIXES + MAX_QUEUE_GRAPHS_PER_FRAME * PREFIXES_PER_QUEUE_GRAPH;
/// Command buffers a frame submitted before its final one, kept for error checks and teardown waits.
struct MetalCommandPrefixes final
{
    id<MTLCommandBuffer> CommandsOrNull[MAX_FRAME_COMMAND_PREFIXES]{};
    usize Count = 0;
};
/// @brief Presentation record of one surface (R14b): its borrowed target, drawable layer or
/// hosted producer, offscreen and depth attachments, frame target and completion counters.
///
/// Slot 0 is the primary surface. Every record of a session shares MetalState::SurfaceFormat, so the
/// pipelines created for the primary surface draw to all of them.
struct MetalSurface final
{
    CAMetalLayer* LayerOrNull = nil;
    CALayer* PreviousLayerOrNull = nil;
    NSView* __unsafe_unretained ViewOrNull = nil;
    NSWindow* __unsafe_unretained WindowOrNull = nil;
    BOOL PreviousWantsLayer = NO;
    /// Producer of a hosted window's surface; connected only for WindowSystem::Hosted.
    HostedProducerMetal Hosted;
    /// Color attachment of a headless surface, resized on presented frames.
    id<MTLTexture> HeadlessOrNull = nil;
    id<MTLTexture> PrivateDepthOrNull = nil;
    id<MTLTexture> MemorylessDepthOrNull = nil;
    FrameTarget Target{};
    /// This surface's committed frames not yet observed complete.
    StaticArray<id<MTLCommandBuffer>, FRAMES> PendingOrNull{};
    StaticArray<LudusPresentationObservation*, PRESENTATION_HISTORY_SIZE> ObservationsOrNull{};
    uint64 RenderedFrames = 0;
    uint64 PresentedFrames = 0;
    bool IsConnected = false;
};
/// @brief Native device, queue, surfaces and frame state of one Metal device owner (R14c).
///
/// Each owner creates its own MTLDevice and command queue, so one owner's submission,
/// loss or teardown never touches another owner's commands or presentation.
struct MetalState final
{
    id<MTLDevice> Device = nil;
    id<MTLCommandQueue> Queue = nil;
    id<MTLCommandBuffer> Submitted[FRAMES]{};
    MetalCommandPrefixes CommandPrefixes[FRAMES]{};
    bool HasNativeComputeSplit = false;
    /// R15b: second command queue for asynchronous compute; created only when the session requested it.
    id<MTLCommandQueue> AsyncQueueOrNull = nil;
    /// The open frame submitted a queue program's direct prefix.
    bool HasQueueDomainSplit = false;
    /// Queue programs of the open frame.
    usize QueueGraphCount = 0;
    id<MTLCommandBuffer> Command = nil;
    id<MTLRenderCommandEncoder> Encoder = nil;
    StaticArray<MetalSurface, MAX_DEVICE_SURFACES> Surfaces{};
    /// Surface routed SetTarget/Begin/End; see backend::SelectSurface.
    usize ActiveSurface = 0;
    id<CAMetalDrawable> Drawable = nil;
    /// Color format of every frame target: BGRA8 drawables, or RGBA8 hosted images.
    MTLPixelFormat SurfaceFormat = MTLPixelFormatBGRA8Unorm;
    /// Color attachment of the open frame: drawable, hosted image or headless texture.
    id<MTLTexture> SurfaceTexture = nil;
    Shader Shaders[internal::RESOURCE_CAPACITY];
    Uniform Uniforms[internal::RESOURCE_CAPACITY];
    Pipeline Pipelines[internal::RESOURCE_CAPACITY];
    FrameInfo Frame{};
    usize Slot = 0;
    uint32 Token = 0;
    bool IsConnected = false;
    bool IsRendering = false;
#if defined(LUDUS_RHI_TEST_READBACK)
    MetalFrameObserver FrameObserverOrNull = nullptr;
    void* FrameObserverContextOrNull = nullptr;
#endif
};
StaticArray<MetalState, MAX_DEVICE_OWNERS> gMetalStates{};
/// The Metal device state of the bound owner slot.
MetalState& GetMetal() noexcept
{
    return gMetalStates[internal::GetBoundOwnerSlot()];
}
// R15b queue domains, defined in queue_domains_metal.h.
void CreateMetalQueueDomains() noexcept;
void ReleaseMetalQueueDomains() noexcept;
void ResetMetalQueueDomains() noexcept;
#if defined(LUDUS_RHI_TEST_READBACK)
void ObserveFrame(MetalFrameEvent event, id objectOrNull) noexcept
{
    if (GetMetal().FrameObserverOrNull != nullptr)
    {
        GetMetal().FrameObserverOrNull(GetMetal().FrameObserverContextOrNull, event, (__bridge void*)objectOrNull);
    }
}
#endif

// A compiler service failure reports only "Compilation failed", unlike a source error, whose description carries
// the program_source log. The domain, code and underlying error tell the two apart in CI logs.
void LogError(NSError* errorOrNull) noexcept
{
    if (errorOrNull == nil)
    {
        LUDUS_LOG_ERROR(LOG_RHI, "Metal: operation failed without an error");
        return;
    }
    const char* messageOrNull = errorOrNull.localizedDescription.UTF8String;
    const char* domainOrNull = errorOrNull.domain.UTF8String;
    LUDUS_LOG_ERROR(LOG_RHI,
                    "Metal: {} [{} {}]",
                    messageOrNull != nullptr ? messageOrNull : "operation failed",
                    domainOrNull != nullptr ? domainOrNull : "unknown domain",
                    static_cast<int64>(errorOrNull.code));
    NSError* underlyingOrNull = errorOrNull.userInfo[NSUnderlyingErrorKey];
    const char* underlyingMessageOrNull = underlyingOrNull != nil ? underlyingOrNull.description.UTF8String : nullptr;
    if (underlyingMessageOrNull != nullptr)
    {
        LUDUS_LOG_ERROR(LOG_RHI, "Metal: caused by {}", underlyingMessageOrNull);
    }
}
// Runs the Metal compiler step `step` names (for example "compiling a library") through
// internal::RetryMetalCompile, waiting longer before each repeated attempt. Returns nil with the last error in
// *outError.
template <typename Object, typename Compile>
Object RunMetalCompilerStep(const char* step, Compile&& compile, NSError** outError) noexcept
{
    return internal::RetryMetalCompile<Object>(
        Forward<Compile>(compile),
        [step](uint32 attempts) {
            LUDUS_LOG_WARN(LOG_RHI,
                           "Metal: the compiler service failed internally {} (attempt {} of {}); trying again",
                           step,
                           attempts,
                           internal::METAL_COMPILE_ATTEMPTS);
            threading::SleepFor(time::Milliseconds(internal::METAL_COMPILE_RETRY_DELAY_MILLISECONDS * attempts));
        },
        outError);
}
// Compiles `source` with `options` on `device`. Returns nil with the last error in *outError.
id<MTLLibrary>
CompileMetalLibrary(id<MTLDevice> device, NSString* source, MTLCompileOptions* options, NSError** outError) noexcept
{
    return RunMetalCompilerStep<id<MTLLibrary>>(
        "compiling a library",
        [&](NSError** outAttemptError) {
            return [device newLibraryWithSource:source options:options error:outAttemptError];
        },
        outError);
}
// Creates a compute pipeline state for `descriptor`, compiling its GPU binary. Returns nil with the last error in
// *outError; *outReflection holds the last attempt's reflection.
id<MTLComputePipelineState> CreateMetalComputePipeline(id<MTLDevice> device,
                                                       MTLComputePipelineDescriptor* descriptor,
                                                       MTLPipelineOption options,
                                                       MTLComputePipelineReflection** outReflection,
                                                       NSError** outError) noexcept
{
    return RunMetalCompilerStep<id<MTLComputePipelineState>>(
        "creating a compute pipeline",
        [&](NSError** outAttemptError) {
            return [device newComputePipelineStateWithDescriptor:descriptor
                                                         options:options
                                                      reflection:outReflection
                                                           error:outAttemptError];
        },
        outError);
}
// Creates a render pipeline state for `descriptor`, compiling its GPU binaries. Returns nil with the last error in
// *outError; *outReflection holds the last attempt's reflection.
id<MTLRenderPipelineState> CreateMetalRenderPipeline(id<MTLDevice> device,
                                                     MTLRenderPipelineDescriptor* descriptor,
                                                     MTLPipelineOption options,
                                                     MTLRenderPipelineReflection** outReflection,
                                                     NSError** outError) noexcept
{
    return RunMetalCompilerStep<id<MTLRenderPipelineState>>(
        "creating a render pipeline",
        [&](NSError** outAttemptError) {
            return [device newRenderPipelineStateWithDescriptor:descriptor
                                                        options:options
                                                     reflection:outReflection
                                                          error:outAttemptError];
        },
        outError);
}
id<MTLCommandBuffer> CreateMetalCommandBuffer(id<MTLCommandQueue> queue) noexcept
{
#if defined(LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS) && (defined(LUDUS_BUILD_DEBUG) || defined(LUDUS_BUILD_DEVELOPMENT))
    // Thanks to Apple, “Debug GPU-side errors in Metal” (WWDC20): opt in to
    // encoder execution status before recording to recover labels from NSError.
    // https://developer.apple.com/videos/play/wwdc2020/10616/
    MTLCommandBufferDescriptor* descriptor = [[MTLCommandBufferDescriptor alloc] init];
    descriptor.errorOptions = MTLCommandBufferErrorOptionEncoderExecutionStatus;
    return [queue commandBufferWithDescriptor:descriptor];
#else
    return [queue commandBuffer];
#endif
}

#if defined(LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS) && (defined(LUDUS_BUILD_DEBUG) || defined(LUDUS_BUILD_DEVELOPMENT))
internal::MetalEncoderState GetMetalEncoderState(MTLCommandEncoderErrorState state) noexcept
{
    switch (state)
    {
        case MTLCommandEncoderErrorStateCompleted:
            return internal::MetalEncoderState::Completed;
        case MTLCommandEncoderErrorStateAffected:
            return internal::MetalEncoderState::Affected;
        case MTLCommandEncoderErrorStatePending:
            return internal::MetalEncoderState::Pending;
        case MTLCommandEncoderErrorStateFaulted:
            return internal::MetalEncoderState::Faulted;
        case MTLCommandEncoderErrorStateUnknown:
            return internal::MetalEncoderState::Unknown;
    }
    return internal::MetalEncoderState::Unknown;
}

[[nodiscard]] GpuFaultPass ReportMetalEncoderFault(NSError* errorOrNull) noexcept
{
    NSArray<id<MTLCommandBufferEncoderInfo>>* encodersOrNull =
        errorOrNull.userInfo[MTLCommandBufferEncoderInfoErrorKey];
    const usize available = encodersOrNull.count;
    const usize count = internal::CountMetalEncoderRecords(available);
    // Keep the last log slot for a faulted encoder beyond the bounded prefix.
    const usize prefix = count < available ? count - 1 : count;
    usize logged = 0;
    GpuFaultPass faultPass;
    for (usize index = 0; index < available; ++index)
    {
        const bool isBeyondPrefix = index >= prefix;
        if (isBeyondPrefix == true && faultPass.Name.Text[0] != '\0')
        {
            break;
        }
        id<MTLCommandBufferEncoderInfo> encoder = encodersOrNull[index];
        const internal::MetalEncoderState state = GetMetalEncoderState(encoder.errorState);
        if (isBeyondPrefix == true && state != internal::MetalEncoderState::Faulted)
        {
            continue;
        }
        NSString* labelOrNull = encoder.label;
        StaticArray<char, GPU_SCOPE_NAME_BYTES> text{};
        NSUInteger length = 0;
        NSRange remaining{};
        if (labelOrNull.length != 0)
        {
            [labelOrNull getBytes:text.GetData()
                        maxLength:text.GetSize() - 1
                       usedLength:&length
                         encoding:NSUTF8StringEncoding
                          options:0
                            range:NSMakeRange(0, labelOrNull.length)
                   remainingRange:&remaining];
        }
        const internal::MetalEncoderRecord record =
            internal::FormatMetalEncoderRecord(state, {text.GetData(), length}, remaining.length != 0);
        if (isBeyondPrefix == true && record.Label.Text[0] == '\0')
        {
            continue;
        }
        LUDUS_LOG_ERROR(LOG_RHI, "{}", record.Message.GetView());
        ++logged;
        if (state == internal::MetalEncoderState::Faulted && faultPass.Name.Text[0] == '\0')
        {
            faultPass.Name = record.Label;
        }
    }
    if (logged == 0 || logged < available)
    {
        LUDUS_LOG_ERROR(LOG_RHI, "Metal encoder records logged {}/{}", logged, available);
    }
    return faultPass;
}
#endif

bool CheckCommand(id<MTLCommandBuffer> command) noexcept
{
    if (command.status != MTLCommandBufferStatusError)
    {
        return true;
    }
    LogError(command.error);
#if defined(LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS) && (defined(LUDUS_BUILD_DEBUG) || defined(LUDUS_BUILD_DEVELOPMENT))
    internal::RecordGpuFaultPass(GetMetal().Token, ReportMetalEncoderFault(command.error));
#endif
    const StartupError error = command.error.code == MTLCommandBufferErrorDeviceRemoved
                                   ? StartupError::DeviceLost
                                   : StartupError::RenderingUnavailable;
    if (internal::Current(GetMetal().Token))
    {
        internal::Fail(GetMetal().Token, error);
    }
    else
    {
        ReleaseFrameResources();
    }
    return false;
}
bool ValidChannel(float64 value) noexcept
{
    // Ordered comparisons reject NaN as well as values outside the clear range.
    return value >= 0 && value <= 1;
}
bool ValidWindow(const WindowInfo& window) noexcept
{
    if (window.System == platform::WindowSystem::Headless)
    {
        return true;
    }
    if (window.System == platform::WindowSystem::Hosted)
    {
        return window.HostedSurfaceOrNull != nullptr;
    }
    if (window.System != platform::WindowSystem::Cocoa || window.CocoaWindow == nullptr || window.CocoaView == nullptr)
    {
        return false;
    }
    NSWindow* nativeWindow = (__bridge NSWindow*)window.CocoaWindow;
    NSView* view = (__bridge NSView*)window.CocoaView;
    return view.window == nativeWindow && nativeWindow.contentView == view;
}
bool BindingsFit(NSArray<id<MTLBinding>>* bindings, usize declaredSize, usize bufferSize) noexcept
{
    for (id<MTLBinding> binding in bindings)
    {
        if (binding.used == false)
        {
            continue;
        }
        if (binding.type != MTLBindingTypeBuffer || binding.index != 0 || binding.access != MTLBindingAccessReadOnly)
        {
            return false;
        }
        id<MTLBufferBinding> buffer = (id<MTLBufferBinding>)binding;
        if (buffer.bufferDataSize > declaredSize || buffer.bufferDataSize > bufferSize)
        {
            return false;
        }
    }
    return true;
}
FrameStatus FrameFailure() noexcept
{
    if (internal::Current(GetMetal().Token))
    {
        internal::Fail(GetMetal().Token, StartupError::RenderingUnavailable);
    }
    else
    {
        ReleaseFrameResources();
    }
    return FrameStatus::Failed;
}
MetalSurface& GetActiveSurface() noexcept
{
    return GetMetal().Surfaces[GetMetal().ActiveSurface];
}
using MetalTexture = id<MTLTexture>;
MetalTexture CreateSurfaceDepthOrNull(MetalTexture colorOrNull, MTLStorageMode mode) noexcept
{
    // Depth matches the acquired color extent; without a color texture there is no extent to size it.
    if (colorOrNull == nil)
    {
        return nil;
    }
    @autoreleasepool
    {
        MTLTextureDescriptor* description =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                               width:colorOrNull.width
                                                              height:colorOrNull.height
                                                           mipmapped:NO];
        description.usage = MTLTextureUsageRenderTarget;
        description.storageMode = mode;
        return [GetMetal().Device newTextureWithDescriptor:description];
    }
}
MetalTexture GetSurfaceDepthOrNull(MetalTexture color, RasterLoad load, RasterStore store) noexcept
{
    MetalSurface& surface = GetActiveSurface();
    // Apple's “Choosing a resource storage mode for Apple GPUs” describes depth kept in tile memory
    // for a single render pass. A depth load or store across encoder boundaries needs private backing.
    // https://developer.apple.com/documentation/metal/choosing-a-resource-storage-mode-for-apple-gpus
    if (load != RasterLoad::Load && store == RasterStore::Discard &&
        [GetMetal().Device supportsFamily:MTLGPUFamilyApple2] == YES)
    {
        if (surface.MemorylessDepthOrNull == nil)
        {
            surface.MemorylessDepthOrNull = CreateSurfaceDepthOrNull(color, MTLStorageModeMemoryless);
        }
        if (surface.MemorylessDepthOrNull != nil)
        {
            return surface.MemorylessDepthOrNull;
        }
    }
    if (surface.PrivateDepthOrNull == nil)
    {
        surface.PrivateDepthOrNull = CreateSurfaceDepthOrNull(color, MTLStorageModePrivate);
    }
    return surface.PrivateDepthOrNull;
}
MTLPixelFormat GetSurfaceFormat(const WindowInfo& window) noexcept
{
    // The editor presents hosted images as RGBA8 (docs/architecture/editor-gui-systems.md).
    return window.System == platform::WindowSystem::Hosted ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatBGRA8Unorm;
}
/// Count this surface's completed frames without waiting.
void RefreshSurface(MetalSurface& inoutSurface) noexcept
{
    for (id<MTLCommandBuffer> __strong& commandOrNull : inoutSurface.PendingOrNull)
    {
        if (commandOrNull == nil)
        {
            continue;
        }
        const MTLCommandBufferStatus status = commandOrNull.status;
        if (status == MTLCommandBufferStatusCompleted)
        {
            ++inoutSurface.RenderedFrames;
            commandOrNull = nil;
        }
        else if (status == MTLCommandBufferStatusError)
        {
            // Session failure is reported by CheckCommand; an errored frame never rendered.
            commandOrNull = nil;
        }
    }
}
/// Record a committed frame of this surface for render-completion reporting.
void TrackSurfaceFrame(MetalSurface& inoutSurface, id<MTLCommandBuffer> command) noexcept
{
    RefreshSurface(inoutSurface);
    for (id<MTLCommandBuffer> __strong& pendingOrNull : inoutSurface.PendingOrNull)
    {
        if (pendingOrNull == nil)
        {
            pendingOrNull = command;
            return;
        }
    }
    // Device frame slots bound the frames in flight; wait for the oldest only if every entry is still pending.
    [inoutSurface.PendingOrNull[0] waitUntilCompleted];
    RefreshSurface(inoutSurface);
    inoutSurface.PendingOrNull[0] = command;
}
/// Borrow a validated target into an empty record; the record keeps the window's extent as its target.
bool ConnectSurface(MetalSurface& outSurface, const WindowInfo& window) noexcept
{
    if (window.System == platform::WindowSystem::Cocoa)
    {
        CAMetalLayer* layerOrNull = [CAMetalLayer layer];
        if (layerOrNull == nil)
        {
            return false;
        }
        outSurface.WindowOrNull = (__bridge NSWindow*)window.CocoaWindow;
        outSurface.ViewOrNull = (__bridge NSView*)window.CocoaView;
        outSurface.LayerOrNull = layerOrNull;
        layerOrNull.device = GetMetal().Device;
        layerOrNull.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layerOrNull.framebufferOnly = YES;
        layerOrNull.maximumDrawableCount = FRAMES;
        layerOrNull.allowsNextDrawableTimeout = YES;
        outSurface.PreviousWantsLayer = outSurface.ViewOrNull.wantsLayer;
        outSurface.PreviousLayerOrNull = outSurface.ViewOrNull.layer;
        outSurface.ViewOrNull.wantsLayer = YES;
        outSurface.ViewOrNull.layer = layerOrNull;
    }
    if (window.System == platform::WindowSystem::Hosted)
    {
        outSurface.Hosted.Connect(GetMetal().Device, *window.HostedSurfaceOrNull);
    }
    outSurface.Target = { .Width = window.Width, .Height = window.Height };
    outSurface.RenderedFrames = 0;
    outSurface.PresentedFrames = 0;
    outSurface.IsConnected = true;
    return true;
}
/// @brief Retire one surface's presentation resources and restore its borrowed view.
///
/// Waits for this surface's committed frames first. Completion counters are kept, so a
/// lost surface still reports what it rendered; ConnectSurface clears them for a new surface.
void DisconnectSurface(MetalSurface& inoutSurface) noexcept
{
    for (id<MTLCommandBuffer> commandOrNull : inoutSurface.PendingOrNull)
    {
        [commandOrNull waitUntilCompleted];
    }
    RefreshSurface(inoutSurface);
    inoutSurface.ObservationsOrNull = {};
    inoutSurface.Hosted.Disconnect();
    if (inoutSurface.ViewOrNull != nil && inoutSurface.ViewOrNull.layer == inoutSurface.LayerOrNull)
    {
        inoutSurface.ViewOrNull.layer = inoutSurface.PreviousLayerOrNull;
        inoutSurface.ViewOrNull.wantsLayer = inoutSurface.PreviousWantsLayer;
    }
    inoutSurface.ViewOrNull = nil;
    inoutSurface.WindowOrNull = nil;
    inoutSurface.LayerOrNull = nil;
    inoutSurface.PreviousLayerOrNull = nil;
    inoutSurface.PreviousWantsLayer = NO;
    inoutSurface.HeadlessOrNull = nil;
    inoutSurface.PrivateDepthOrNull = nil;
    inoutSurface.MemorylessDepthOrNull = nil;
    inoutSurface.Target = {};
    inoutSurface.IsConnected = false;
}
/// Disconnect every surface, the primary included, and route frames back to the primary.
void DisconnectSurfaces() noexcept
{
    for (MetalSurface& surface : GetMetal().Surfaces)
    {
        DisconnectSurface(surface);
    }
    GetMetal().ActiveSurface = 0;
    GetMetal().SurfaceFormat = MTLPixelFormatBGRA8Unorm;
}
/// @brief A created surface stopped accepting frames (its view left its window or its hosted
/// consumer failed). Retire only its presentation resources and report it lost; the device
/// and other surfaces keep working. Opens no frame.
FrameStatus LoseActiveSurface() noexcept
{
    DisconnectSurface(GetActiveSurface());
    internal::LoseSurface(GetMetal().ActiveSurface);
    return FrameStatus::Skipped;
}
/// Announce completed hosted frames of every surface; a failed created surface is lost.
/// @return false when the primary surface's hosted consumer failed.
bool PollHostedSurfaces() noexcept
{
    for (usize slot = 0; slot < GetMetal().Surfaces.GetSize(); ++slot)
    {
        MetalSurface& surface = GetMetal().Surfaces[slot];
        if (surface.Hosted.IsConnected() == false || surface.Hosted.Poll() == true)
        {
            continue;
        }
        if (slot == 0)
        {
            return false;
        }
        DisconnectSurface(surface);
        internal::LoseSurface(slot);
    }
    return true;
}
bool OpenFrameCommand() noexcept
{
    GetMetal().Command = CreateMetalCommandBuffer(GetMetal().Queue);
    if (GetMetal().Command == nil)
    {
        return false;
    }
    GetMetal().Command.label = @"Ludus/Frame";
#if defined(LUDUS_RHI_TEST_READBACK)
    ObserveFrame(MetalFrameEvent::OpenCommand, GetMetal().Command);
#endif
    BeginPassTimingFrame();
    RasterFrameExtent();
    return true;
}
// R14a adapter catalog. Thanks to Apple, "MTLCopyAllDevices()" and "registryID",
// Metal documentation, for enumerating adapters and their stable identities:
// https://developer.apple.com/documentation/metal/mtlcopyalldevices()
// https://developer.apple.com/documentation/metal/mtldevice/registryid
// The raw edge claims follow Apple's "Metal Feature Set Tables": Mac2 and Apple3
// and later support 16384-texel 2D textures, earlier Apple families 8192.
constexpr uint32 EARLY_APPLE_TEXTURE_DIMENSION = 8192;
bool MeetsMetalBaseline(id<MTLDevice> device) noexcept
{
    return [device supportsFamily:MTLGPUFamilyMac2] == true || [device supportsFamily:MTLGPUFamilyApple4] == true;
}
AdapterIdentity GetMetalIdentity(id<MTLDevice> device) noexcept
{
    AdapterIdentity identity{ .Api = Backend::Metal };
    const bool isWritten = TryWriteLittleEndian<uint64>(device.registryID, {identity.Bytes.GetData(), sizeof(uint64)});
    LUDUS_REQUIRE(isWritten == true);
    return identity;
}
void DescribeMetalAdapter(id<MTLDevice> device, AdapterInfo& outAdapter) noexcept
{
    outAdapter = {};
    outAdapter.Identity = GetMetalIdentity(device);
    const char* nameOrNull = device.name.UTF8String;
    if (nameOrNull != nullptr)
    {
        internal::AssignAdapterName(nameOrNull, outAdapter.Name);
    }
    outAdapter.Kind =
        device.hasUnifiedMemory == YES || device.isLowPower == YES ? AdapterKind::Integrated : AdapterKind::Discrete;
    outAdapter.LocalMemoryBytes = device.recommendedMaxWorkingSetSize;
    outAdapter.MaxTextureDimension2D =
        [device supportsFamily:MTLGPUFamilyMac2] == true || [device supportsFamily:MTLGPUFamilyApple3] == true
            ? MAX_DIMENSION
            : EARLY_APPLE_TEXTURE_DIMENSION;
    outAdapter.HasBackendBaseline = MeetsMetalBaseline(device);
}
/// The requested catalog adapter, or nil when no system device has its identity.
id<MTLDevice> FindMetalDeviceOrNil(const AdapterIdentity& adapter) noexcept
{
    NSArray<id<MTLDevice>>* devices = MTLCopyAllDevices();
    for (id<MTLDevice> device in devices)
    {
        if (GetMetalIdentity(device) == adapter)
        {
            return device;
        }
    }
    return nil;
}
} // namespace
Backend Kind() noexcept
{
    return Backend::Metal;
}
AdapterStatus EnumerateAdapters(AdapterCatalog& outCatalog) noexcept
{
    @autoreleasepool
    {
        NSArray<id<MTLDevice>>* devices = MTLCopyAllDevices();
        if (devices == nil)
        {
            return AdapterStatus::Failed;
        }
        outCatalog = { .Api = Backend::Metal };
        for (id<MTLDevice> device in devices)
        {
            AdapterInfo* entryOrNull = internal::ReserveCatalogEntryOrNull(outCatalog);
            if (entryOrNull != nullptr)
            {
                DescribeMetalAdapter(device, *entryOrNull);
            }
        }
        return AdapterStatus::Ready;
    }
}
bool GetSelectedAdapter(AdapterInfo& outAdapter) noexcept
{
    @autoreleasepool
    {
        if (GetMetal().Device == nil)
        {
            return false;
        }
        DescribeMetalAdapter(GetMetal().Device, outAdapter);
        return true;
    }
}
bool Supports(BackendSelection selection) noexcept
{
    return selection == BackendSelection::Auto;
}
static bool InitializeDevice() noexcept;
static bool ConnectPrimarySurface(const WindowInfo& window) noexcept;
static bool InitializeFrameResources() noexcept;

StartupError Start(const ApplicationInfo&, const WindowInfo& window, uint32 token, BackendSelection) noexcept
{
    @autoreleasepool
    {
        if ([NSThread isMainThread] == false || ValidWindow(window) == false)
        {
            return StartupError::InvalidWindow;
        }
        GetMetal().Token = token;
        if (InitializeDevice() == false)
        {
            return GetMetal().Device == nil ? StartupError::AdapterUnavailable : StartupError::DeviceUnavailable;
        }
        if (ConnectPrimarySurface(window) == false)
        {
            return StartupError::SurfaceUnavailable;
        }
        if (InitializeFrameResources() == false)
        {
            return StartupError::RenderingUnavailable;
        }
        // Capture enablement is read from the live session; tools are never discovered here.
        RegisterMetalCaptureAdapter(GetMetal().Device);
        internal::Complete(token, StartupError::None, {MAX_DIMENSION, GetMetal().Device.maxBufferLength});
        return StartupError::None;
    }
}
static bool InitializeDevice() noexcept
{
    @autoreleasepool
    {
        if ([NSThread isMainThread] == false)
        {
            return false;
        }
        if (GetMetal().Device != nil)
        {
            return GetMetal().Queue != nil;
        }
        const auto* imported = internal::NativeDeviceRequest();
        if (imported != nullptr)
        {
            GetMetal().Device = (__bridge id<MTLDevice>)imported->Identity.Device.GetObject();
            GetMetal().Queue = (__bridge id<MTLCommandQueue>)imported->Identity.CommandQueue.GetObject();
            if (GetMetal().Queue.device != GetMetal().Device)
            {
                GetMetal().Queue = nil;
                GetMetal().Device = nil;
                return false;
            }
        }
        else
        {
            const AdapterIdentity* requestedOrNull = internal::GetRequestedAdapterOrNull();
            GetMetal().Device =
                requestedOrNull != nullptr ? FindMetalDeviceOrNil(*requestedOrNull) : MTLCreateSystemDefaultDevice();
        }
        // Thanks to Apple's "Metal Feature Set Tables" (resource limits),
        // https://developer.apple.com/metal/Metal-Feature-Set-Tables.pdf:
        // Mac2 / Apple4 and later guarantee the conservative 16384 texture limit.
        if (GetMetal().Device == nil || MeetsMetalBaseline(GetMetal().Device) == false)
        {
            GetMetal().Device = nil;
            return false;
        }
        if (GetMetal().Queue == nil)
        {
            GetMetal().Queue = [GetMetal().Device newCommandQueue];
        }
        if (GetMetal().Queue != nil)
        {
            CreateMetalQueueDomains();
        }
        return GetMetal().Queue != nil;
    }
}
static bool ConnectPrimarySurface(const WindowInfo& window) noexcept
{
    @autoreleasepool
    {
        if ([NSThread isMainThread] == false || GetMetal().Device == nil || GetMetal().IsConnected ||
            ValidWindow(window) == false || window.Width > MAX_DIMENSION || window.Height > MAX_DIMENSION)
        {
            return false;
        }
        if (ConnectSurface(GetMetal().Surfaces[0], window) == false)
        {
            return false;
        }
        GetMetal().SurfaceFormat = GetSurfaceFormat(window);
        GetMetal().ActiveSurface = 0;
        GetMetal().IsConnected = true;
        return true;
    }
}
static bool InitializeFrameResources() noexcept
{
    GetMetal().IsRendering = GetMetal().Queue != nil && GetMetal().IsConnected;
    return GetMetal().IsRendering;
}
static void ReleaseFrameResources() noexcept
{
    @autoreleasepool
    {
        ClosePassLabels();
        [GetMetal().Encoder endEncoding];
        GetMetal().Encoder = nil;
        GetMetal().Command = nil;
        GetMetal().Drawable = nil;
        for (__strong id<MTLCommandBuffer>& command : GetMetal().Submitted)
        {
            [command waitUntilCompleted];
            command = nil;
        }
        for (MetalSurface& surface : GetMetal().Surfaces)
        {
            surface.Hosted.Cancel();
            RefreshSurface(surface);
            surface.HeadlessOrNull = nil;
            surface.PrivateDepthOrNull = nil;
            surface.MemorylessDepthOrNull = nil;
        }
        GetMetal().SurfaceTexture = nil;
        GetMetal().Frame = {};
        GetMetal().Slot = 0;
        GetMetal().IsRendering = false;
    }
}
void Shutdown() noexcept
{
    @autoreleasepool
    {
        ReleaseMetalCaptureAdapter();
        ReleaseFrameResources();
        DisconnectSurfaces();
        ReleaseMetalQueueDomains();
        GetMetal().Queue = nil;
        GetMetal().Device = nil;
        GetMetal().IsConnected = false;
        GetMetal().Token = 0;
#if defined(LUDUS_RHI_TEST_READBACK)
        SetMetalFrameObserver(nullptr, nullptr);
#endif
    }
}
// R14c: every owner slot keeps its own MetalState, command queue and native tables.
usize GetDeviceOwnerLimit(bool) noexcept
{
    return MAX_DEVICE_OWNERS;
}
usize AdditionalSurfaceLimit() noexcept
{
    return GetMetal().IsRendering == true ? MAX_DEVICE_SURFACES - 1 : 0;
}
StartupError CreateSurface(usize slot, const WindowInfo& window) noexcept
{
    @autoreleasepool
    {
        if ([NSThread isMainThread] == false || GetMetal().IsRendering == false || slot == 0 ||
            slot >= GetMetal().Surfaces.GetSize() || GetMetal().Surfaces[slot].IsConnected == true ||
            ValidWindow(window) == false || window.Width > MAX_DIMENSION || window.Height > MAX_DIMENSION)
        {
            return StartupError::InvalidWindow;
        }
        // Pipelines target the session surface format, so every surface of a session shares it.
        if (GetSurfaceFormat(window) != GetMetal().SurfaceFormat)
        {
            return StartupError::BackendUnavailable;
        }
        return ConnectSurface(GetMetal().Surfaces[slot], window) == true ? StartupError::None
                                                                         : StartupError::SurfaceUnavailable;
    }
}
void DestroySurface(usize slot) noexcept
{
    @autoreleasepool
    {
        if (slot != 0 && slot < GetMetal().Surfaces.GetSize())
        {
            DisconnectSurface(GetMetal().Surfaces[slot]);
            GetMetal().ActiveSurface = GetMetal().ActiveSurface == slot ? 0 : GetMetal().ActiveSurface;
        }
    }
}
void SelectSurface(usize slot) noexcept
{
    GetMetal().ActiveSurface = slot < GetMetal().Surfaces.GetSize() ? slot : 0;
}
SurfaceCompletion GetSurfaceCompletion(usize slot) noexcept
{
    if (slot >= GetMetal().Surfaces.GetSize())
    {
        return {};
    }
    MetalSurface& surface = GetMetal().Surfaces[slot];
    RefreshSurface(surface);
    if (surface.Hosted.IsConnected() == true)
    {
        // Announce completed hosted frames without opening a frame, so an owner draining its
        // submissions (GameHost's Stop) observes them. A failed poll is reported by BeginFrame.
        static_cast<void>(surface.Hosted.Poll());
    }
    return
    {
        .RenderedFrames = GetMetal().Surfaces[slot].RenderedFrames,
        .PresentedFrames = GetMetal().Surfaces[slot].PresentedFrames,
    };
}
FrameStatus SetTarget(const FrameTarget& target) noexcept
{
    if (GetMetal().Command != nil)
    {
        return FrameStatus::InvalidState;
    }
    if (target.Width > MAX_DIMENSION || target.Height > MAX_DIMENSION || ValidChannel(target.Red) == false ||
        ValidChannel(target.Green) == false || ValidChannel(target.Blue) == false ||
        ValidChannel(target.Alpha) == false)
    {
        return FrameStatus::Failed;
    }
    GetActiveSurface().Target = target;
    return FrameStatus::Ready;
}
FrameStatus Begin() noexcept
{
    @autoreleasepool
    {
        if (GetMetal().IsRendering == false)
        {
            return FrameStatus::NotReady;
        }
        if (GetMetal().Command != nil)
        {
            return FrameStatus::InvalidState;
        }
        GetMetal().Frame = {};
        for (id<MTLCommandBuffer> command : GetMetal().Submitted)
        {
            if (command != nil && CheckCommand(command) == false)
            {
                return FrameStatus::Failed;
            }
        }
        if (PollHostedSurfaces() == false)
        {
            return FrameFailure();
        }
        MetalSurface& surface = GetActiveSurface();
        if (GetMetal().ActiveSurface != 0 && surface.IsConnected == false)
        {
            // Lost earlier, for example while another surface polled its hosted consumer.
            return FrameStatus::Skipped;
        }
        // A created Cocoa surface is lost once its view leaves the window it was borrowed from.
        if (GetMetal().ActiveSurface != 0 && surface.ViewOrNull != nil &&
            (surface.ViewOrNull.window != surface.WindowOrNull ||
             surface.WindowOrNull.contentView != surface.ViewOrNull))
        {
            return LoseActiveSurface();
        }
        const FrameTarget& target = surface.Target;
        if (target.Width == 0 || target.Height == 0 ||
            (target.ShouldPresentToSurface == true && surface.WindowOrNull != nil &&
             (surface.WindowOrNull.miniaturized == YES || surface.WindowOrNull.visible == NO)))
        {
            return FrameStatus::Skipped;
        }
#if defined(LUDUS_RHI_TEST_READBACK)
        ObserveFrame(MetalFrameEvent::WaitForSlot, GetMetal().Submitted[GetMetal().Slot]);
#endif
        [GetMetal().Submitted[GetMetal().Slot] waitUntilCompleted];
        (void)RasterCompleted();
        if (GetMetal().Submitted[GetMetal().Slot] != nil &&
            CheckCommand(GetMetal().Submitted[GetMetal().Slot]) == false)
        {
            return FrameStatus::Failed;
        }
        RecycleMetalRecording();
        GetMetal().Submitted[GetMetal().Slot] = nil;
        GetMetal().CommandPrefixes[GetMetal().Slot] = {};
        GetMetal().HasNativeComputeSplit = false;
        GetMetal().HasQueueDomainSplit = false;
        GetMetal().QueueGraphCount = 0;
        if (target.ShouldPresentToSurface == false)
        {
            if (OpenFrameCommand() == false)
            {
                return FrameFailure();
            }
            GetMetal().Frame = {target.Width, target.Height, SurfaceEncoding::Unorm};
            return FrameStatus::Ready;
        }
        id<MTLTexture> texture = nil;
        if (surface.Hosted.IsConnected() == true)
        {
            const HostedAcquireStatus acquired = surface.Hosted.Acquire(target.Width, target.Height, texture);
            if (acquired == HostedAcquireStatus::Skipped)
            {
                return FrameStatus::Skipped;
            }
            if (acquired == HostedAcquireStatus::Failed)
            {
                return GetMetal().ActiveSurface != 0 ? LoseActiveSurface() : FrameFailure();
            }
        }
        else if (surface.LayerOrNull != nil)
        {
            surface.LayerOrNull.frame = surface.ViewOrNull.bounds;
            surface.LayerOrNull.contentsScale = surface.WindowOrNull.backingScaleFactor;
            surface.LayerOrNull.drawableSize = CGSizeMake(target.Width, target.Height);
            GetMetal().Drawable = [surface.LayerOrNull nextDrawable];
#if defined(LUDUS_RHI_TEST_READBACK)
            ObserveFrame(MetalFrameEvent::AcquireDrawable, GetMetal().Drawable);
#endif
            if (GetMetal().Drawable == nil)
            {
                return FrameStatus::Skipped;
            }
            texture = GetMetal().Drawable.texture;
        }
        else
        {
            if (surface.HeadlessOrNull == nil || surface.HeadlessOrNull.width != target.Width ||
                surface.HeadlessOrNull.height != target.Height)
            {
                MTLTextureDescriptor* description =
                    [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                       width:target.Width
                                                                      height:target.Height
                                                                   mipmapped:NO];
                description.usage = MTLTextureUsageRenderTarget;
                description.storageMode = MTLStorageModePrivate;
                surface.HeadlessOrNull = [GetMetal().Device newTextureWithDescriptor:description];
            }
            texture = surface.HeadlessOrNull;
        }
        if (texture == nil)
        {
            return FrameFailure();
        }
        if (surface.PrivateDepthOrNull.width != texture.width || surface.PrivateDepthOrNull.height != texture.height)
        {
            surface.PrivateDepthOrNull = nil;
        }
        if (surface.MemorylessDepthOrNull.width != texture.width ||
            surface.MemorylessDepthOrNull.height != texture.height)
        {
            surface.MemorylessDepthOrNull = nil;
        }
        id<MTLTexture> depthOrNull = GetSurfaceDepthOrNull(texture, RasterLoad::Clear, RasterStore::Discard);
        if (depthOrNull == nil || OpenFrameCommand() == false)
        {
            surface.Hosted.Cancel();
            return FrameFailure();
        }
        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.depthAttachment.texture = depthOrNull;
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.storeAction = MTLStoreActionDontCare;
        pass.depthAttachment.clearDepth = 1;
        pass.colorAttachments[0].texture = texture;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(target.Red, target.Green, target.Blue, target.Alpha);
        GetMetal().Encoder = [GetMetal().Command renderCommandEncoderWithDescriptor:pass];
        if (GetMetal().Encoder == nil)
        {
            surface.Hosted.Cancel();
            return FrameFailure();
        }
        GetMetal().SurfaceTexture = texture;
        // Extent comes from the acquired texture, bounded by the target above.
        GetMetal().Frame = {static_cast<uint32>(texture.width),
                            static_cast<uint32>(texture.height),
                            SurfaceEncoding::Unorm};
        return FrameStatus::Ready;
    }
}
// Thanks to Apple, Metal, MTLDrawable.presentedTime and addPresentedHandler(_:)
// https://developer.apple.com/documentation/metal/mtldrawable/presentedtime
// Core Animation, CACurrentMediaTime(), uses Mach absolute time. Pair it with
// NowTicks per request because the latter includes system sleep. Zero has
// drop semantics only after the presented handler runs. AppKit's NSScreen
// minimumRefreshInterval and maximumRefreshInterval describe the current mode.
static uint64 ConvertHostSeconds(float64 seconds) noexcept
{
    constexpr float64 EXCLUSIVE_NANOSECOND_LIMIT = 0x1p64;
    const float64 ticks = seconds * static_cast<float64>(time::NANOSECONDS_PER_SECOND);
    return ticks > 0 && ticks < EXCLUSIVE_NANOSECOND_LIMIT ? static_cast<uint64>(ticks) : 0;
}
static void ObserveDrawable(MetalSurface& inoutSurface, usize slot) noexcept
{
    const uint64 submission = internal::GetSurfaceSubmittedFrames(slot) + 1;
    PresentationFeedback& record = internal::GetPresentationHistory(slot).Begin(submission);
    NSScreen* screenOrNull = inoutSurface.WindowOrNull.screen;
    record.RefreshInterval.Nanoseconds = ConvertHostSeconds(screenOrNull.minimumRefreshInterval);
    record.IsVariableRefresh = screenOrNull.maximumRefreshInterval > screenOrNull.minimumRefreshInterval;
    LudusPresentationObservation* observationOrNull = [LudusPresentationObservation new];
    inoutSurface.ObservationsOrNull[submission % PRESENTATION_HISTORY_SIZE] = observationOrNull;
    if (observationOrNull == nil)
    {
        record.State = PresentationState::Failed;
        return;
    }
    observationOrNull->Before = time::NowTicks();
    observationOrNull->Host = ConvertHostSeconds(CACurrentMediaTime());
    observationOrNull->After = time::NowTicks();
    observationOrNull->Seconds.store(-1);
    [GetMetal().Drawable
        addPresentedHandler:^(id<MTLDrawable> drawable) { observationOrNull->Seconds.store(drawable.presentedTime); }];
}
void PollPresentation(usize slot) noexcept
{
    MetalSurface& surface = GetMetal().Surfaces[slot];
    for (PresentationFeedback& record : internal::GetPresentationHistory(slot).Records)
    {
        if (record.State != PresentationState::Pending)
        {
            continue;
        }
        LudusPresentationObservation* __strong& observationOrNull =
            surface.ObservationsOrNull[record.Submission % PRESENTATION_HISTORY_SIZE];
        if (observationOrNull == nil)
        {
            record.State = PresentationState::Failed;
            continue;
        }
        const float64 seconds = observationOrNull->Seconds.load();
        if (seconds == -1)
        {
            continue;
        }
        const uint64 displayed = internal::MapPresentationTime(observationOrNull->Before,
                                                               observationOrNull->Host,
                                                               observationOrNull->After,
                                                               ConvertHostSeconds(seconds));
        observationOrNull = nil;
        internal::GetPresentationHistory(slot).Resolve(record.Submission,
                                                       {displayed},
                                                       seconds == 0 ? PresentationState::Dropped
                                                                    : PresentationState::Failed);
    }
}
FrameStatus End() noexcept
{
    @autoreleasepool
    {
        if (GetMetal().Command == nil)
        {
            return FrameStatus::InvalidState;
        }
        if (GetMetal().Encoder != nil)
        {
            ClosePassLabels();
            [GetMetal().Encoder endEncoding];
        }
        GetMetal().Encoder = nil;
        MetalSurface& surface = GetActiveSurface();
        bool isPresented = false;
        if (GetMetal().Drawable != nil)
        {
            if (internal::IsPresentationRequested() == true)
            {
                ObserveDrawable(surface, GetMetal().ActiveSurface);
            }
            [GetMetal().Command presentDrawable:GetMetal().Drawable];
#if defined(LUDUS_RHI_TEST_READBACK)
            ObserveFrame(MetalFrameEvent::PresentDrawable, GetMetal().Drawable);
#endif
            isPresented = true;
        }
        TimingEnd();
        SubmitPassTimings();
#if defined(LUDUS_RHI_TEST_READBACK)
        MetalRecordingTrace* traceOrNull = GetMetalRecordingTraceOrNull();
        const uint64 submitStart = traceOrNull == nullptr ? 0 : time::NowTicks();
#endif
        [GetMetal().Command commit];
#if defined(LUDUS_RHI_TEST_READBACK)
        if (traceOrNull != nullptr)
        {
            traceOrNull->Submit = time::NowTicks() - submitStart;
        }
#endif
        if (surface.Target.ShouldPresentToSurface == true && surface.Hosted.IsConnected() == true)
        {
            // Announced with Present once the command buffer completes (CPU fence).
            surface.Hosted.Submit(GetMetal().Command);
            internal::RecordHostedSubmission(
            {
                .Generation = surface.Hosted.GetRing().GetLastSubmittedGeneration(),
                .Sequence = surface.Hosted.GetRing().GetLastSubmittedSequence(),
            });
            static_cast<void>(surface.Hosted.Poll());
            isPresented = true;
        }
        TrackSurfaceFrame(surface, GetMetal().Command);
        surface.PresentedFrames += isPresented == true ? 1 : 0;
        GetMetal().SurfaceTexture = nil;
        GetMetal().Submitted[GetMetal().Slot] = GetMetal().Command;
        GetMetal().Command = nil;
        GetMetal().Drawable = nil;
        GetMetal().Frame = {};
        GetMetal().Slot = (GetMetal().Slot + 1) % FRAMES;
        return FrameStatus::Ready;
    }
}
ResourceStatus CreateShader(usize slot, const ShaderDescription& description, uint32) noexcept
{
    @autoreleasepool
    {
        NSString* source = [[NSString alloc] initWithBytes:description.Msl.data()
                                                    length:description.Msl.size()
                                                  encoding:NSUTF8StringEncoding];
        NSString* entry = [[NSString alloc] initWithBytes:description.MslEntry.data()
                                                   length:description.MslEntry.size()
                                                 encoding:NSUTF8StringEncoding];
        if (source == nil || entry == nil)
        {
            return ResourceStatus::Failed;
        }
        NSError* error = nil;
        MTLCompileOptions* options = [MTLCompileOptions new];
        options.languageVersion = MTLLanguageVersion2_3;
        id<MTLLibrary> library = CompileMetalLibrary(GetMetal().Device, source, options, &error);
        if (library == nil)
        {
            LogError(error);
            return ResourceStatus::Failed;
        }
        id<MTLFunction> function = [library newFunctionWithName:entry];
        const MTLFunctionType type =
            description.Stage == ShaderStage::Vertex ? MTLFunctionTypeVertex : MTLFunctionTypeFragment;
        if (function == nil || function.functionType != type)
        {
            return ResourceStatus::Failed;
        }
        GetMetal().Shaders[slot] = {function, description.UniformSize};
        return ResourceStatus::Ready;
    }
}
ResourceStatus CreateUniform(usize slot, const UniformDescription& description, uint32) noexcept
{
    @autoreleasepool
    {
        Uniform& uniform = GetMetal().Uniforms[slot];
        uniform.Size = description.Size;
        for (auto& buffer : uniform.Buffers)
        {
            buffer = [GetMetal().Device newBufferWithLength:uniform.Size options:MTLResourceStorageModeShared];
            if (buffer == nil || buffer.contents == nullptr)
            {
                return ResourceStatus::Failed;
            }
        }
        return ResourceStatus::Ready;
    }
}
ResourceStatus CreatePipeline(usize slot, const PipelineResources& resources, uint32) noexcept
{
    @autoreleasepool
    {
        MTLRenderPipelineDescriptor* description = [MTLRenderPipelineDescriptor new];
        description.vertexFunction = GetMetal().Shaders[resources.Vertex].Function;
        description.fragmentFunction = GetMetal().Shaders[resources.Fragment].Function;
        description.colorAttachments[0].pixelFormat = GetMetal().SurfaceFormat;
        description.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        NSError* error = nil;
        MTLRenderPipelineReflection* reflection = nil;
        id<MTLRenderPipelineState> pipeline = CreateMetalRenderPipeline(GetMetal().Device,
                                                                        description,
                                                                        BINDING_INFO | MTLPipelineOptionBufferTypeInfo,
                                                                        &reflection,
                                                                        &error);
        if (pipeline == nil)
        {
            LogError(error);
            return ResourceStatus::Failed;
        }
        const usize size = GetMetal().Uniforms[resources.Uniform].Size;
        if (reflection == nil ||
            BindingsFit(reflection.vertexBindings, GetMetal().Shaders[resources.Vertex].UniformSize, size) == false ||
            BindingsFit(reflection.fragmentBindings, GetMetal().Shaders[resources.Fragment].UniformSize, size) == false)
        {
            return ResourceStatus::Failed;
        }
        GetMetal().Pipelines[slot] = {pipeline, resources.Uniform};
        return ResourceStatus::Ready;
    }
}
void DestroyShader(usize slot) noexcept
{
    GetMetal().Shaders[slot] = {};
}
void DestroyUniform(usize slot) noexcept
{
    GetMetal().Uniforms[slot] = {};
}
void DestroyPipeline(usize slot) noexcept
{
    GetMetal().Pipelines[slot] = {};
}
void UpdateUniform(usize slot, ludus::foundation::BorrowedView<const uint8> bytes) noexcept
{
    std::memcpy(GetMetal().Uniforms[slot].Bytes, bytes.GetDataOrNull(), bytes.GetSize());
}
FrameInfo GetFrameInfo() noexcept
{
    return GetMetal().Frame;
}
ResourceStatus Draw(usize slot) noexcept
{
    if (GetActiveSurface().Target.ShouldPresentToSurface == false)
    {
        return ResourceStatus::InvalidState;
    }
    Pipeline& pipeline = GetMetal().Pipelines[slot];
    Uniform& uniform = GetMetal().Uniforms[pipeline.UniformSlot];
    id<MTLBuffer> buffer = uniform.Buffers[GetMetal().Slot];
    std::memcpy(buffer.contents, uniform.Bytes, uniform.Size);
    OpenScopeEncoderGroups();
    [GetMetal().Encoder setRenderPipelineState:pipeline.Object];
    [GetMetal().Encoder setVertexBuffer:buffer offset:0 atIndex:0];
    [GetMetal().Encoder setFragmentBuffer:buffer offset:0 atIndex:0];
    [GetMetal().Encoder setViewport:MTLViewport{0,
                                                0,
                                                static_cast<float64>(GetMetal().Frame.Width),
                                                static_cast<float64>(GetMetal().Frame.Height),
                                                0,
                                                1}];
    [GetMetal().Encoder setCullMode:MTLCullModeNone];
    [GetMetal().Encoder setTriangleFillMode:MTLTriangleFillModeFill];
    [GetMetal().Encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:FULLSCREEN_VERTEX_COUNT];
    return ResourceStatus::Ready;
}
#if defined(LUDUS_RHI_TEST_READBACK)
void SetMetalFrameObserver(MetalFrameObserver observerOrNull, void* contextOrNull) noexcept
{
    GetMetal().FrameObserverOrNull = observerOrNull;
    GetMetal().FrameObserverContextOrNull = contextOrNull;
}
MetalSurfaceDepthAllocations GetMetalSurfaceDepthAllocations() noexcept
{
    const MetalSurface& surface = GetActiveSurface();
    const MetalSurfaceDepthAllocations allocations
    {
        .MemorylessBytes = surface.MemorylessDepthOrNull.allocatedSize,
        .PrivateBytes = surface.PrivateDepthOrNull.allocatedSize,
        .HasMemorylessTexture = surface.MemorylessDepthOrNull.storageMode == MTLStorageModeMemoryless,
    };
    return allocations;
}
bool ReadHeadlessPixels(std::span<uint8> pixels) noexcept
{
    @autoreleasepool
    {
        id<MTLTexture> headlessOrNull = GetActiveSurface().HeadlessOrNull;
        if (GetMetal().IsRendering == false || GetActiveSurface().LayerOrNull != nil || GetMetal().Command != nil ||
            headlessOrNull == nil)
        {
            return false;
        }
        const usize width = headlessOrNull.width;
        const usize height = headlessOrNull.height;
        if (pixels.size() != width * height * 4)
        {
            return false;
        }
        for (id<MTLCommandBuffer> command : GetMetal().Submitted)
        {
            [command waitUntilCompleted];
            if (command != nil && CheckCommand(command) == false)
            {
                return false;
            }
        }
        const usize pitch = (width * 4 + 255) / 256 * 256;
        id<MTLBuffer> buffer = [GetMetal().Device newBufferWithLength:pitch * height
                                                              options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> command = CreateMetalCommandBuffer(GetMetal().Queue);
        id<MTLBlitCommandEncoder> encoder = [command blitCommandEncoder];
        if (buffer == nil || encoder == nil)
        {
            [encoder endEncoding];
            return false;
        }
        [encoder copyFromTexture:headlessOrNull
                         sourceSlice:0
                         sourceLevel:0
                        sourceOrigin:MTLOrigin{0, 0, 0}
                          sourceSize:MTLSize{width, height, 1}
                            toBuffer:buffer
                   destinationOffset:0
              destinationBytesPerRow:pitch
            destinationBytesPerImage:pitch * height];
        [encoder endEncoding];
        [command commit];
        [command waitUntilCompleted];
        if (CheckCommand(command) == false)
        {
            return false;
        }
        const auto* bytes = static_cast<const uint8*>(buffer.contents);
        for (usize y = 0; y < height; ++y)
        {
            for (usize x = 0; x < width; ++x)
            {
                const usize source = y * pitch + x * 4, target = (y * width + x) * 4;
                pixels[target] = bytes[source + 2];
                pixels[target + 1] = bytes[source + 1];
                pixels[target + 2] = bytes[source];
                pixels[target + 3] = bytes[source + 3];
            }
        }
        return true;
    }
}
#endif
} // namespace ludus::graphics::rhi::backend

#include "internal/gpu_scope_metal.h"
#include "internal/queue_domains_metal.h"
#include "internal/raster_metal.h"
#include "internal/spatial_upscale_metal.h"

#include "internal/lifetime_metal.h"

#include "internal/ray_metal.h"

#include "internal/measurement_metal.h"

#include "internal/native_interop_metal.h"

namespace ludus::graphics::rhi::backend
{
id<MTLDevice> GetSpatialUpscaleMetalDevice() noexcept
{
    return GetMetal().Device;
}
id<MTLTexture> GetSpatialUpscaleMetalTexture(foundation::usize slot) noexcept
{
    return GetRasterMetal().Textures[slot];
}
id<MTLCommandBuffer> GetSpatialUpscaleMetalCommandBuffer() noexcept
{
    return GetMetal().Command;
}
} // namespace ludus::graphics::rhi::backend
