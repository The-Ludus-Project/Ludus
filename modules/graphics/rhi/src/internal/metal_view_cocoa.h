#pragma once

// The borrowed AppKit view of one Metal surface (Objective-C++ only). metal_view_uikit.h gives
// the same operations for iOS and iPadOS; rhi_metal.mm includes the one its target needs.

#include <ludus/foundation/base/core.h>

#include <ludus/platform/native_window.h>

#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>

namespace ludus::graphics::rhi::backend
{
/// Current mode of the display showing a view, in seconds; zero when no display is known.
struct MetalDisplayRefresh final
{
    foundation::float64 MinimumSeconds = 0;
    foundation::float64 MaximumSeconds = 0;
};
/// @brief A Cocoa window's content view, presenting through a CAMetalLayer this type installs.
///
/// Disconnect restores the layer the view had before. Main thread only.
struct MetalViewTarget final
{
    CAMetalLayer* LayerOrNull = nil;
    CALayer* PreviousLayerOrNull = nil;
    NSView* __unsafe_unretained ViewOrNull = nil;
    NSWindow* __unsafe_unretained WindowOrNull = nil;
    BOOL PreviousWantsLayer = NO;

    /// Whether RHI can borrow the window's native view on this platform.
    [[nodiscard]] static bool IsValid(const platform::NativeWindowInfo& window) noexcept
    {
        if (window.System != platform::WindowSystem::Cocoa || window.CocoaWindow == nullptr ||
            window.CocoaView == nullptr)
        {
            return false;
        }
        NSWindow* nativeWindow = (__bridge NSWindow*)window.CocoaWindow;
        NSView* view = (__bridge NSView*)window.CocoaView;
        return view.window == nativeWindow && nativeWindow.contentView == view;
    }
    /// Install a presentation layer in a valid window's view. False when no layer can be created.
    [[nodiscard]] bool Connect(const platform::NativeWindowInfo& window) noexcept
    {
        CAMetalLayer* layerOrNull = [CAMetalLayer layer];
        if (layerOrNull == nil)
        {
            return false;
        }
        WindowOrNull = (__bridge NSWindow*)window.CocoaWindow;
        ViewOrNull = (__bridge NSView*)window.CocoaView;
        LayerOrNull = layerOrNull;
        PreviousWantsLayer = ViewOrNull.wantsLayer;
        PreviousLayerOrNull = ViewOrNull.layer;
        ViewOrNull.wantsLayer = YES;
        ViewOrNull.layer = layerOrNull;
        return true;
    }
    /// Restore the view's previous layer and drop every reference. Safe when not connected.
    void Disconnect() noexcept
    {
        if (ViewOrNull != nil && ViewOrNull.layer == LayerOrNull)
        {
            ViewOrNull.layer = PreviousLayerOrNull;
            ViewOrNull.wantsLayer = PreviousWantsLayer;
        }
        *this = {};
    }
    /// Whether the view left the window it was borrowed from; its surface is lost.
    [[nodiscard]] bool HasLeftWindow() const noexcept
    {
        return ViewOrNull != nil && (ViewOrNull.window != WindowOrNull || WindowOrNull.contentView != ViewOrNull);
    }
    /// Whether nothing the view presents can be seen, so a frame should be skipped.
    [[nodiscard]] bool IsHidden() const noexcept
    {
        return WindowOrNull != nil && (WindowOrNull.miniaturized == YES || WindowOrNull.visible == NO);
    }
    /// Fit the layer to the view before its size-bearing drawable is acquired.
    void Layout() noexcept
    {
        LayerOrNull.frame = ViewOrNull.bounds;
        LayerOrNull.contentsScale = WindowOrNull.backingScaleFactor;
    }
    /// Refresh intervals of the screen that shows the window.
    [[nodiscard]] MetalDisplayRefresh GetRefresh() const noexcept
    {
        NSScreen* screenOrNull = WindowOrNull.screen;
        return
        {
            .MinimumSeconds = screenOrNull.minimumRefreshInterval,
            .MaximumSeconds = screenOrNull.maximumRefreshInterval,
        };
    }
};
} // namespace ludus::graphics::rhi::backend
