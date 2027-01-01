#pragma once

#include <ludus/foundation/base/types.h>

struct ANativeWindow;
struct wl_display;
struct wl_surface;

namespace ludus::platform
{
class HostedSurfaceChannel;
class HostedRecordingChannel;
class HostedCaptureChannel;

enum class WindowSystem : ludus::foundation::uint8
{
    Headless,
    Wayland,
    WebCanvas,
    /// Native macOS window and content view, owned by the Cocoa platform backend.
    Cocoa,
    /// @brief Window whose events come from a host channel (HOSTED_WINDOW_ENVIRONMENT_VARIABLE).
    ///
    /// It has no native handles. RHI renders into the hosted surface reached through
    /// NativeWindowInfo::HostedSurfaceOrNull; see docs/architecture/editor-gui-systems.md,
    /// "The hosted surface and frame ownership".
    Hosted,
    /// @brief Native Windows top-level window, owned by the Win32 platform backend.
    ///
    /// NativeWindowInfo::Win32WindowOrNull carries its HWND; Width/Height are client-area pixels.
    Win32,
    /// @brief Metal layer of a UIKit view, owned by an iOS or iPadOS application.
    ///
    /// UIKit owns the run loop and the window, so no WindowManager creates this system. The application fills
    /// NativeWindowInfo::MetalLayerOrNull and the drawable extent itself.
    UIKit,
    /// @brief Native window of an Android Activity, owned by the Android application.
    ///
    /// The Activity owns the looper and the window, so no WindowManager creates this system. The application fills
    /// NativeWindowInfo::AndroidWindowOrNull and the window extent itself.
    Android,
};

/// Borrowed handles. The platform window must outlive its RHI connection.
struct NativeWindowInfo final
{
    WindowSystem System = WindowSystem::Headless;
    ::wl_display* Display = nullptr;
    ::wl_surface* Surface = nullptr;
    ludus::foundation::uint32 Width = 800;
    ludus::foundation::uint32 Height = 600;
    /// @brief WebCanvas: borrowed selector owned by the platform window.
    ///
    /// The matching DOM canvas and window must both outlive the RHI connection. Keep the selector identifying
    /// that same canvas until window destruction. No GPU handle.
    const char* CanvasSelector = nullptr;
    /// Borrowed NSWindow on macOS; nullptr for other backends or a closed window.
    /// Access only on the main thread while the owning Ludus window remains alive.
    void* CocoaWindow = nullptr;
    /// Borrowed NSView for attaching the Metal presentation layer; no GPU object is created here.
    /// Main-thread access only; lifetime matches CocoaWindow. Cocoa Width/Height are backing pixels.
    void* CocoaView = nullptr;
    /// @brief Borrowed HWND of a Win32 window; nullptr for other backends or a closed window.
    ///
    /// Use it only on the thread that created and pumps the owning Ludus window, while that
    /// window remains alive. No GPU object is created here.
    void* Win32WindowOrNull = nullptr;
    /// @brief UIKit only: borrowed CAMetalLayer that backs a UIView; nullptr for other systems.
    ///
    /// Keep its view alive until the RHI surface is destroyed, and use it only on the main thread. RHI configures
    /// the layer's device, format and drawable size; UIKit keeps laying it out. Width/Height are drawable pixels.
    void* MetalLayerOrNull = nullptr;
    /// @brief Android only: borrowed ANativeWindow of the Activity's surface; nullptr for other systems.
    ///
    /// Hold an ANativeWindow_acquire reference and destroy the RHI device before the Activity reports the window's
    /// termination (APP_CMD_TERM_WINDOW); a later window needs a new device. Use it on the thread that owns the RHI.
    /// Width/Height are the window's pixels in its current orientation. RHI leaves rotation to the compositor.
    ::ANativeWindow* AndroidWindowOrNull = nullptr;
    /// @brief Backing pixels per logical point.
    ///
    /// Hosted windows publish the scale their host sent with each resize. Win32 windows
    /// publish their monitor DPI over 96. Cocoa windows publish the AppKit backing scale
    /// on the main thread, including while minimized, and return to 1 on close.
    /// Wayland publishes the preferred fractional scale with viewporter, otherwise the integer
    /// buffer scale. Width and Height are the resulting backing pixels after pumping events.
    /// Headless and WebCanvas publish 1 here, and a UIKit application publishes its layer's contents scale. An Android
    /// application publishes its display density over 160. For WebCanvas, use `Window::GetBrowserState` to read the
    /// browser device pixel ratio and framebuffer extent.
    ludus::foundation::float32 Scale = 1.0F;
    /// @brief Hosted only: the window's surface channel, borrowed from the hosted window.
    ///
    /// Valid while that window lives; null for every other backend. RHI publishes its
    /// hosted images and frames through it. Use it on the thread that pumps the window.
    HostedSurfaceChannel* HostedSurfaceOrNull = nullptr;
    /// @brief Hosted only: the window's recording channel, borrowed from the hosted window.
    ///
    /// Valid while that window lives; null for every other backend. A game's recorder
    /// receives the editor's recording requests and returns its samples through it. Use
    /// it on the thread that pumps the window; see docs/architecture/editor-gui-systems.md,
    /// "Hosted recording".
    HostedRecordingChannel* HostedRecordingOrNull = nullptr;
    /// Hosted only: the window's capture channel, valid while the window lives. A game's
    /// capture bridge receives the editor's capture requests and returns its reports through
    /// it. Use it on the thread that pumps the window; see docs/architecture/editor-gui-systems.md,
    /// "Hosted capture".
    HostedCaptureChannel* HostedCaptureOrNull = nullptr;
};
} // namespace ludus::platform
