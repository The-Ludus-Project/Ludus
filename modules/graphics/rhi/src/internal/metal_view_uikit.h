#pragma once

// The borrowed UIKit layer of one Metal surface (Objective-C++ only), for iOS and iPadOS.
// metal_view_cocoa.h gives the same operations for macOS.

#include <ludus/foundation/base/core.h>

#include <ludus/platform/native_window.h>

#import <QuartzCore/CAMetalLayer.h>

namespace ludus::graphics::rhi::backend
{
/// Current mode of the display showing a view, in seconds; zero when no display is known.
struct MetalDisplayRefresh final
{
    foundation::float64 MinimumSeconds = 0;
    foundation::float64 MaximumSeconds = 0;
};
/// @brief The CAMetalLayer that backs an application's UIView.
///
/// Thanks to Apple, "CAMetalLayer" and "UIView.layerClass", for presenting through a view's own backing layer:
/// https://developer.apple.com/documentation/quartzcore/cametallayer
/// https://developer.apple.com/documentation/uikit/uiview/layerclass
/// UIKit creates that layer with the view and lays it out, so RHI configures it and never replaces or resizes it.
/// The application's lifecycle decides when a frame may be drawn. Main thread only.
struct MetalViewTarget final
{
    CAMetalLayer* LayerOrNull = nil;

    /// Whether RHI can borrow the window's native layer on this platform.
    [[nodiscard]] static bool IsValid(const platform::NativeWindowInfo& window) noexcept
    {
        return window.System == platform::WindowSystem::UIKit && window.MetalLayerOrNull != nullptr &&
               [(__bridge id)window.MetalLayerOrNull isKindOfClass:CAMetalLayer.class] == YES;
    }
    /// Borrow a valid window's layer.
    [[nodiscard]] bool Connect(const platform::NativeWindowInfo& window) noexcept
    {
        LayerOrNull = (__bridge CAMetalLayer*)window.MetalLayerOrNull;
        return true;
    }
    /// Release the layer's device, so a later session can configure it again. Safe when not connected.
    void Disconnect() noexcept
    {
        LayerOrNull.device = nil;
        *this = {};
    }
    /// A backing layer lives as long as its view.
    [[nodiscard]] bool HasLeftWindow() const noexcept
    {
        return false;
    }
    /// The application stops drawing when its scene leaves the foreground.
    [[nodiscard]] bool IsHidden() const noexcept
    {
        return false;
    }
    /// UIKit lays out a backing layer.
    void Layout() noexcept {}
    /// A layer does not name its screen.
    [[nodiscard]] MetalDisplayRefresh GetRefresh() const noexcept
    {
        return {};
    }
};
} // namespace ludus::graphics::rhi::backend
