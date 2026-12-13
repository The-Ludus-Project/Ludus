#include "route_drawable.h"

#include "internal/readback.h"
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/scalar.hpp>

#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
using graphics::rhi::backend::MetalFrameEvent;
LUDUS_DEFINE_LOG_CATEGORY(LOG_DRAWABLE, "RouteDrawable");
constexpr usize PIXEL_BYTES = content::scene_format::TEXEL_BYTES;
constexpr usize ROW_ALIGNMENT = 256;
constexpr usize RGB_CHANNELS = 3;
constexpr uint32 CHANNEL_BITS = 8;
id<MTLCommandBuffer> gCommandOrNull = nil;
id<MTLBuffer> gPixelsOrNull = nil;
usize gWidth = 0;
usize gHeight = 0;
usize gPitch = 0;

// Observe the very drawable scheduled by EndFrame. Append a copy after the final render encoder
// closes and before the player's command buffer commits. No second render or submission.
void Observe(void*, MetalFrameEvent event, void* objectOrNull) noexcept
{
    if (event == MetalFrameEvent::OpenCommand)
    {
        gCommandOrNull = (__bridge id<MTLCommandBuffer>)objectOrNull;
    }
    if (event != MetalFrameEvent::PresentDrawable)
    {
        return;
    }
    id<MTLTexture> texture = ((__bridge id<CAMetalDrawable>)objectOrNull).texture;
    gWidth = texture.width;
    gHeight = texture.height;
    gPitch = (gWidth * PIXEL_BYTES + ROW_ALIGNMENT - 1) / ROW_ALIGNMENT * ROW_ALIGNMENT;
    gPixelsOrNull = [texture.device newBufferWithLength:gPitch * gHeight options:MTLResourceStorageModeShared];
    if (gPixelsOrNull == nil || texture.pixelFormat != MTLPixelFormatBGRA8Unorm)
    {
        gPixelsOrNull = nil;
        return;
    }
    id<MTLBlitCommandEncoder> encoderOrNull = [gCommandOrNull blitCommandEncoder];
    if (encoderOrNull == nil)
    {
        gPixelsOrNull = nil;
        return;
    }
    [encoderOrNull copyFromTexture:texture
                       sourceSlice:0
                       sourceLevel:0
                      sourceOrigin:MTLOrigin{0, 0, 0}
                        sourceSize:MTLSize{gWidth, gHeight, 1}
                          toBuffer:gPixelsOrNull
                 destinationOffset:0
            destinationBytesPerRow:gPitch
          destinationBytesPerImage:gPitch * gHeight];
    [encoderOrNull endEncoding];
}
} // namespace

bool ObserveRouteDrawable(const platform::NativeWindowInfo& native) noexcept
{
    NSView* viewOrNull = (__bridge NSView*)native.CocoaView;
    if ([viewOrNull.layer isKindOfClass:[CAMetalLayer class]] == NO)
    {
        return false;
    }
    CAMetalLayer* layer = (CAMetalLayer*)viewOrNull.layer;
    layer.framebufferOnly = NO;
    graphics::rhi::backend::SetMetalFrameObserver(Observe, nullptr);
    return true;
}

bool ReportRouteDrawable(const platform::NativeWindowInfo& native, uint32 frame) noexcept
{
    if (gPixelsOrNull == nil || gCommandOrNull.status != MTLCommandBufferStatusCompleted || gWidth != native.Width ||
        gHeight != native.Height || gWidth == 0 || gHeight == 0)
    {
        return false;
    }
    const uint8* pixels = static_cast<const uint8*>(gPixelsOrNull.contents);
    uint32 maximum = 0;
    for (usize y = 0; y < gHeight; ++y)
    {
        for (usize x = 0; x < gWidth; ++x)
        {
            for (usize channel = 0; channel < RGB_CHANNELS; ++channel)
            {
                maximum = math::Max(maximum, static_cast<uint32>(pixels[y * gPitch + x * PIXEL_BYTES + channel]));
            }
        }
    }
    const uint8* center = pixels + (gHeight / 2) * gPitch + (gWidth / 2) * PIXEL_BYTES;
    const uint32 rgb = (static_cast<uint32>(center[2]) << (2 * CHANNEL_BITS)) |
                       (static_cast<uint32>(center[1]) << CHANNEL_BITS) | static_cast<uint32>(center[0]);
    LUDUS_LOG_INFO(LOG_DRAWABLE,
                   "Drawable {} extent {} {} scale {} rgb {} maximum {}",
                   frame,
                   gWidth,
                   gHeight,
                   native.Scale,
                   rgb,
                   maximum);
    gPixelsOrNull = nil;
    gCommandOrNull = nil;

    constexpr uint32 RESIZE_AFTER = 18;
    constexpr uint32 RESTORE_AFTER = 24;
    constexpr CGFloat EXTRA_POINTS = 37;
    if (frame == RESIZE_AFTER || frame == RESTORE_AFTER)
    {
        NSWindow* window = (__bridge NSWindow*)native.CocoaWindow;
        const NSSize size = window.contentView.bounds.size;
        const CGFloat delta = frame == RESIZE_AFTER ? EXTRA_POINTS : -EXTRA_POINTS;
        [window setContentSize:NSMakeSize(size.width + delta, size.height + delta)];
    }
    return true;
}
} // namespace ludus::first_person
