#include "capture.h"
#include "renderer_composite.h"
#include "renderer_flat.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/platform/base/window.h>

#import <AppKit/AppKit.h>

namespace raster_capture
{
namespace
{
namespace renderer = ludus::graphics::renderer;
namespace platform = ludus::platform;

struct Drawable final
{
    uint32 Width;
    uint32 Height;
};

constexpr usize SIZE_COUNT = 4;
constexpr StaticArray<Drawable, SIZE_COUNT> DRAWABLES{{{640, 480}, {1280, 960}, {854, 602}, {256, 200}}};

struct Frame final
{
    rhi::DeviceHandle Device;
    renderer::Renderer& Renderer;
    renderer::Presentation Surface;
    renderer::Presentation Mirror;
    rhi::TextureHandle Texture;

    ~Frame()
    {
        static_cast<void>(Renderer.Release(Mirror));
        static_cast<void>(Renderer.Release(Surface));
        static_cast<void>(rhi::Destroy(Device, Texture));
    }
};

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

// The drawable is framebuffer-only. Draw the same export through the same SDR compositor and
// mapping to a readable UNORM attachment in the same frame, without a CPU rescale or re-upload.
bool DrawGrid(Frame& inoutFrame,
              rhi::SurfaceHandle surface,
              rhi::TextureHandle source,
              renderer::VirtualScreen grid,
              const rhi::WindowInfo& window)
{
    const rhi::DeviceHandle device = inoutFrame.Device;
    const uint32 width = window.Width;
    const uint32 height = window.Height;
    renderer::ViewMapping mapping;
    if (renderer::ResolveViewMapping(grid, {0, 0, width, height}, width, height, mapping) != Status::Ready)
    {
        return false;
    }
    const rhi::RasterRectangle viewport = mapping.Viewport;
    qInfo() << "Scale" << window.Scale << "drawable" << width << height << "viewport" << viewport.X << viewport.Y
            << viewport.Width << viewport.Height << "fractional" << mapping.FractionalFallback;
    renderer::Renderer& compositor = inoutFrame.Renderer;
    const auto prepare = [&](rhi::RasterTarget target, renderer::Presentation& outPresentation) {
        const Status status = compositor.PrepareSdrPresentation(source,
                                                                mapping,
                                                                renderer::PresentationTransfer::Srgb,
                                                                target,
                                                                outPresentation);
        return IsAccepted(status) == true &&
               WaitFor(device, "SDR presentation", [&]() { return compositor.GetStatus(outPresentation); });
    };
    if (rhi::SetFrameTarget(device, surface, { .Width = width, .Height = height }) != rhi::DeviceStatus::Ready ||
        IsAccepted(
            rhi::CreateTexture(device, {width, height, rhi::RasterFormat::Rgba8Unorm, true}, {}, inoutFrame.Texture)) ==
            false ||
        WaitFor(device, "mirror attachment", [&]() { return rhi::GetStatus(device, inoutFrame.Texture); }) == false ||
        prepare(rhi::RasterTarget::Surface, inoutFrame.Surface) == false ||
        prepare(rhi::RasterTarget::Rgba8Unorm, inoutFrame.Mirror) == false ||
        rhi::BeginFrame(device, surface) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    // Magenta distinguishes the bars from the black background at every edge of the export.
    const rhi::RasterPassDescription display{ .Clear = {1, 0, 1, 1} };
    rhi::RasterPassDescription mirror = display;
    mirror.Color = inoutFrame.Texture;
    rhi::FrameInfo acquired;
    const bool hasDrawn = rhi::GetFrameInfo(device, surface, acquired) == rhi::DeviceStatus::Ready &&
                          acquired.Width == width && acquired.Height == height &&
                          compositor.DrawPresentation(inoutFrame.Mirror, mirror) == Status::Ready &&
                          compositor.DrawPresentation(inoutFrame.Surface, display) == Status::Ready;
    rhi::SubmissionToken completion;
    if (rhi::EndFrame(device, completion) != Status::Ready || hasDrawn == false ||
        WaitFor(device, "presentation", [&]() { return rhi::GetStatus(device, completion); }) == false)
    {
        return false;
    }
    return SaveTexture(device, inoutFrame.Texture, width, height, QStringLiteral("%1x%2.png").arg(width).arg(height));
}

bool ResizeAndDraw(rhi::DeviceHandle device,
                   rhi::SurfaceHandle surface,
                   platform::Window& inoutWindow,
                   rhi::TextureHandle source,
                   renderer::VirtualScreen grid)
{
    renderer::Renderer compositor;
    if (IsAccepted(compositor.Initialize(device,
                                         ludus::shaders::renderer_flat::Vertex(),
                                         ludus::shaders::renderer_flat::Fragment())) == false ||
        WaitFor(device, "renderer", [&]() { return compositor.Poll(); }) == false ||
        IsAccepted(compositor.InitializeViews(ludus::shaders::renderer_composite::Vertex(),
                                              ludus::shaders::renderer_composite::Fragment())) == false ||
        WaitFor(device, "views", [&]() { return compositor.PollViews(); }) == false)
    {
        return false;
    }
    NSWindow* native = (__bridge NSWindow*)inoutWindow.GetNativeWindowInfo().CocoaWindow;
    for (const Drawable size : DRAWABLES)
    {
        const CGFloat scale = native.backingScaleFactor;
        [native setContentSize:NSMakeSize(size.Width / scale, size.Height / scale)];
        if (inoutWindow.HandleEvent({}) == false)
        {
            return false;
        }
        const rhi::WindowInfo window = inoutWindow.GetNativeWindowInfo();
        Frame frame{device, compositor, {}, {}, {}};
        if (window.Width != size.Width || window.Height != size.Height ||
            DrawGrid(frame, surface, source, grid, window) == false)
        {
            qCritical() << "Could not present" << size.Width << size.Height << "backing pixels. Check the Cocoa window"
                        << "extent and Metal device. Received" << window.Width << window.Height;
            return false;
        }
    }
    return true;
}
} // namespace

bool PresentPixelGrid(rhi::DeviceHandle device, rhi::TextureHandle texture, uint32 width, uint32 height)
{
    @autoreleasepool
    {
        platform::WindowManager manager;
        core::UniquePtr<platform::Window> window;
        if (manager.Initialize({}) == false ||
            manager.CreateWindow({ .Name = "Pixel grid", .Width = width, .Height = height }, window) == false)
        {
            qCritical() << "Run the Metal pixel grid in a logged-in Cocoa session.";
            return false;
        }
        rhi::SurfaceHandle surface;
        if (rhi::CreateSurface(device, window->GetNativeWindowInfo(), surface) != rhi::DeviceStatus::Ready)
        {
            qCritical() << "Could not attach the Metal surface. Check that Cocoa is available.";
            return false;
        }
        const renderer::VirtualScreen grid{static_cast<float32>(width),
                                           static_cast<float32>(height),
                                           renderer::ScreenFit::IntegerFit};
        const bool hasDrawn = ResizeAndDraw(device, surface, *window, texture, grid);
        return rhi::DestroySurface(device, surface) == rhi::DeviceStatus::Ready && hasDrawn == true;
    }
}
} // namespace raster_capture
