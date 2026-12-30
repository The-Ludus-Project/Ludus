#include "internal/window_cocoa.hpp"
#include "internal/cocoa_keymap.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/input/keyboard_event.h>
#include <ludus/platform/keyboard_sink.h>
#include <ludus/platform/log_categories.h>
#include <ludus/platform/native_window.h>

#include <cmath>
#include <limits>
#include <new>

#import <AppKit/AppKit.h>
#import <CoreFoundation/CoreFoundation.h>
#import <CoreGraphics/CoreGraphics.h>

#if !defined(LUDUS_PLATFORM_COCOA) || !defined(LUDUS_PLATFORM_MACOS)
#    error "The Cocoa backend requires a macOS platform target"
#endif

// Thanks to Apple, Cocoa Event Handling Guide, "Event Architecture" and
// "Handling Key Events": use NSApplication's shared queue and responder routing,
// with native keyCode normalization rather than character/text interpretation.
// https://developer.apple.com/library/archive/documentation/Cocoa/Conceptual/EventOverview/EventArchitecture/EventArchitecture.html
// https://developer.apple.com/library/archive/documentation/Cocoa/Conceptual/EventOverview/HandlingKeyEvents/HandlingKeyEvents.html
// NSWindowDelegate notifications track focus/close/resize; all AppKit ownership
// stays here on the main thread. Metal layer creation belongs to RHI.
namespace ludus::platform::cocoa
{
class CocoaWindow;
} // namespace ludus::platform::cocoa

@interface LudusCocoaWindowDelegate : NSObject <NSWindowDelegate>
@property(nonatomic, assign) ludus::platform::cocoa::CocoaWindow* owner;
@end

@interface LudusCocoaView : NSView
@end

@interface LudusCocoaApplicationDelegate : NSObject <NSApplicationDelegate>
- (void)requestQuit:(id)sender;
@end

@interface LudusCocoaApplicationObserver : NSObject
- (void)didResignActive:(NSNotification*)notification;
- (void)didBecomeActive:(NSNotification*)notification;
@end

namespace ludus::platform::cocoa
{
using foundation::float32;
using foundation::float64;
using foundation::usize;
namespace
{
constexpr usize MAX_WINDOWS = 16;
constexpr uint32 MAX_CONTENT_EXTENT = 16384;
/// Longest window title, in UTF-8 bytes.
constexpr usize MAX_WINDOW_NAME_BYTES = 4096;
constexpr usize MAX_EVENTS_PER_PUMP = 256;
CocoaWindow* gWindows[MAX_WINDOWS] = {};
// Core Graphics cursor association has one owner across native windows.
CocoaWindow* gPointerOwnerOrNull = nullptr;
bool gInitialized = false;
bool gOwnsApplication = false;
// A host such as Qt may dispatch AppKit events without entering PumpEvents.
// Responder routing below covers that path; this pointer prevents duplicate
// physical records when our own pump already normalized the same event.
NSEvent* gNormalizedEvent = nil;
LudusCocoaApplicationDelegate* gApplicationDelegate = nil;
// NSNotificationCenter does not retain observers, so this strong ARC reference
// keeps the registered observer alive. It is written but never read, which
// Clang 23 reports as -Wunused-but-set-global.
[[maybe_unused]] LudusCocoaApplicationObserver* gApplicationObserver = nil;

bool MainThread() noexcept
{
    return [NSThread isMainThread];
}

uint32 PixelExtent(CGFloat value) noexcept
{
    if (std::isfinite(value) == false || value <= 0 || value > std::numeric_limits<uint32>::max())
    {
        return 0;
    }
    return static_cast<uint32>(std::ceil(value));
}

input::FocusBaseline CurrentBaseline(bool focused) noexcept
{
    input::FocusBaseline baseline;
    baseline.Focused = focused;
    if (focused)
    {
        for (uint32 code = 0; code < KEYCODE_COUNT; ++code)
        {
            const input::Key key = MapKeyCode(code);
            if (input::IsValidKey(key))
            {
                baseline.Keys[input::KeyIndex(key)] =
                    CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, static_cast<CGKeyCode>(code));
            }
        }
    }
    return baseline;
}

/// The running game's own name: its bundle's, or the executable's when it runs without a bundle.
NSString* GetApplicationName() noexcept
{
    for (NSString* key in @[ @"CFBundleDisplayName", @"CFBundleName" ])
    {
        id name = [NSBundle.mainBundle objectForInfoDictionaryKey:key];
        if ([name isKindOfClass:[NSString class]] == YES && [name length] != 0)
        {
            return name;
        }
    }
    return NSProcessInfo.processInfo.processName;
}
} // namespace

class CocoaWindow final : public WindowBase
{
public:
    explicit CocoaWindow(const CreateInfo& info) noexcept : WindowBase(info) {}
    ~CocoaWindow() noexcept override;
    bool Open() noexcept;
    bool HandleEvent(const Event&) noexcept override;
    bool TryCaptureRelativePointer() noexcept override;
    void ReleaseRelativePointer() noexcept override;
    [[nodiscard]] bool ConsumePointerMotion(NSEvent* event) noexcept;
    void RefreshExtent() noexcept;
    void RefreshVisibility() noexcept;
    void FocusChanged(bool focused) noexcept;
    void Closed() noexcept;
    void SynchronizeSink() noexcept;
    void KeyEvent(NSEvent* event) noexcept;
    [[nodiscard]] NSWindow* NativeWindow() const noexcept
    {
        return mWindow;
    }

private:
    void Reset(input::ResetReason reason, bool focused) noexcept;
    NSWindow* mWindow = nil;
    LudusCocoaWindowDelegate* mDelegate = nil;
    KeyboardSink mSynchronizedSink{};
    float64 mPointerCaptureBeganSeconds = 0;
    bool mShouldRestoreMouseMoveEvents = false;
    bool mFocused = false;
    bool mClosed = false;
};

namespace
{
CocoaWindow* FindWindow(NSWindow* native) noexcept
{
    if (native != nil)
    {
        for (CocoaWindow* window : gWindows)
        {
            if (window != nullptr && window->NativeWindow() == native)
            {
                return window;
            }
        }
    }
    return nullptr;
}

void PumpEvents() noexcept
{
    @autoreleasepool
    {
        // Service ready run-loop sources/timers as well as queued NSEvents;
        // AppKit's asynchronous minimize/restore and activation use both.
        (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true);
        for (CocoaWindow* window : gWindows)
        {
            if (window != nullptr)
            {
                window->SynchronizeSink();
            }
        }
        for (usize count = 0; count < MAX_EVENTS_PER_PUMP; ++count)
        {
            NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                untilDate:[NSDate distantPast]
                                                   inMode:NSDefaultRunLoopMode
                                                  dequeue:YES];
            if (event == nil)
            {
                break;
            }
            if (gPointerOwnerOrNull != nullptr && gPointerOwnerOrNull->ConsumePointerMotion(event) == true)
            {
                continue;
            }
            if (event.type == NSEventTypeKeyDown || event.type == NSEventTypeKeyUp ||
                event.type == NSEventTypeFlagsChanged)
            {
                CocoaWindow* window = FindWindow(event.window);
                if (window != nullptr)
                {
                    // Normalize before dispatch so Command/menu shortcuts and
                    // AppKit's special key-up routing cannot leave held keys stuck.
                    window->KeyEvent(event);
                }
            }
            NSEvent* previous = gNormalizedEvent;
            gNormalizedEvent = event;
            [NSApp sendEvent:event];
            gNormalizedEvent = previous;
        }
        [NSApp updateWindows];
    }
}
} // namespace

void DispatchResponderKey(NSEvent* event) noexcept
{
    if (MainThread() == false || event == gNormalizedEvent)
    {
        return;
    }
    if (auto* window = FindWindow(event.window))
    {
        window->KeyEvent(event);
    }
}

void CloseAllWindows() noexcept
{
    for (CocoaWindow* window : gWindows)
    {
        if (window != nullptr)
        {
            window->Closed();
            [window->NativeWindow() close];
        }
    }
}

void ApplicationFocusChanged(bool active) noexcept
{
    for (CocoaWindow* window : gWindows)
    {
        if (window != nullptr)
        {
            window->FocusChanged(active && window->NativeWindow().keyWindow);
        }
    }
}

bool OnMainThread() noexcept
{
    return MainThread();
}

bool Initialize([[maybe_unused]] const WindowManager::InitializeInfo& info) noexcept
{
    if (MainThread() == false)
    {
        return false;
    }
    @autoreleasepool
    {
        if (gInitialized)
        {
            return true;
        }
        gOwnsApplication = gOwnsApplication || NSApp == nil;
        NSApplication* application = [NSApplication sharedApplication];
        if (application == nil || [NSScreen screens].count == 0)
        {
            return false;
        }
        LudusCocoaApplicationObserver* observer = [[LudusCocoaApplicationObserver alloc] init];
        if (observer == nil)
        {
            return false;
        }
        if (gOwnsApplication)
        {
            // A bundled GUI app already starts Regular. AppKit may return NO for that no-op.
            if (application.activationPolicy != NSApplicationActivationPolicyRegular &&
                [application setActivationPolicy:NSApplicationActivationPolicyRegular] == false)
            {
                return false;
            }
            gApplicationDelegate = [[LudusCocoaApplicationDelegate alloc] init];
            if (gApplicationDelegate == nil)
            {
                return false;
            }
            application.delegate = gApplicationDelegate;
            NSString* name = GetApplicationName();
            NSMenu* menu = [[NSMenu alloc] initWithTitle:name];
            NSMenuItem* applicationItem = [[NSMenuItem alloc] initWithTitle:name action:nullptr keyEquivalent:@""];
            NSMenu* applicationMenu = [[NSMenu alloc] initWithTitle:name];
            NSMenuItem* quit = [[NSMenuItem alloc] initWithTitle:[@"Quit " stringByAppendingString:name]
                                                          action:@selector(requestQuit:)
                                                   keyEquivalent:@"q"];
            if (menu == nil || applicationItem == nil || applicationMenu == nil || quit == nil)
            {
                application.delegate = nil;
                gApplicationDelegate = nil;
                return false;
            }
            quit.target = gApplicationDelegate;
            [applicationMenu addItem:quit];
            applicationItem.submenu = applicationMenu;
            [menu addItem:applicationItem];
            application.mainMenu = menu;
            [application finishLaunching];
        }
        gApplicationObserver = observer;
        NSNotificationCenter* notifications = [NSNotificationCenter defaultCenter];
        [notifications addObserver:observer
                          selector:@selector(didResignActive:)
                              name:NSApplicationDidResignActiveNotification
                            object:application];
        [notifications addObserver:observer
                          selector:@selector(didBecomeActive:)
                              name:NSApplicationDidBecomeActiveNotification
                            object:application];
        gInitialized = true;
        return true;
    }
}

foundation::UniquePtr<Window> CreateWindow(const Window::CreateInfo& info) noexcept
{
    if (MainThread() == false || gInitialized == false || info.Width == 0 || info.Height == 0 ||
        info.Width > MAX_CONTENT_EXTENT || info.Height > MAX_CONTENT_EXTENT || info.Name.size() > MAX_WINDOW_NAME_BYTES)
    {
        return nullptr;
    }
    for (CocoaWindow*& slot : gWindows)
    {
        if (slot == nullptr)
        {
            CocoaWindow* allocated = new (std::nothrow) CocoaWindow(info);
            foundation::UniquePtr<CocoaWindow> window(allocated);
            if (window.Get() == nullptr || window->Open() == false)
            {
                return nullptr;
            }
            slot = window.Get();
            Window* base = window.Release();
            return foundation::UniquePtr<Window>(base);
        }
    }
    return nullptr;
}

bool CocoaWindow::Open() noexcept
{
    @autoreleasepool
    {
        NSString* title = [[NSString alloc] initWithBytes:mName.data()
                                                   length:mName.size()
                                                 encoding:NSUTF8StringEncoding];
        if (title == nil)
        {
            return false;
        }
        const NSRect rectangle = NSMakeRect(0, 0, mNativeWindowInfo.Width, mNativeWindowInfo.Height);
        mWindow = [[NSWindow alloc] initWithContentRect:rectangle
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
        // ARC owns the window even if a later delegate/view allocation fails.
        mWindow.releasedWhenClosed = NO;
        mDelegate = [[LudusCocoaWindowDelegate alloc] init];
        LudusCocoaView* view = [[LudusCocoaView alloc] initWithFrame:rectangle];
        if (mWindow == nil || mDelegate == nil || view == nil)
        {
            return false;
        }
        mDelegate.owner = this;
        mWindow.delegate = mDelegate;
        mWindow.title = title;
        mWindow.contentView = view;
        view.wantsLayer = YES;
        [mWindow makeFirstResponder:view];
        [mWindow center];
        mNativeWindowInfo.System = WindowSystem::Cocoa;
        mNativeWindowInfo.CocoaWindow = (__bridge void*)mWindow;
        mNativeWindowInfo.CocoaView = (__bridge void*)view;
        [mWindow makeKeyAndOrderFront:nil];
        [NSApp activate];
        FocusChanged(mWindow.keyWindow && NSApp.active);
        RefreshExtent();
        return true;
    }
}

CocoaWindow::~CocoaWindow() noexcept
{
    LUDUS_REQUIRE(MainThread(), "Cocoa windows must be destroyed on the main thread");
    @autoreleasepool
    {
        for (CocoaWindow*& slot : gWindows)
        {
            if (slot == this)
            {
                slot = nullptr;
            }
        }
        Closed();
        mDelegate.owner = nullptr;
        mWindow.delegate = nil;
        [mWindow close];
        mWindow = nil;
        mDelegate = nil;
    }
}

bool CocoaWindow::HandleEvent([[maybe_unused]] const Event& event) noexcept
{
    if (MainThread() == false || mClosed)
    {
        return false;
    }
    PumpEvents();
    RefreshExtent();
    return mClosed == false;
}

void CocoaWindow::RefreshExtent() noexcept
{
    if (mClosed)
    {
        return;
    }
    const NSRect backing = [mWindow.contentView convertRectToBacking:mWindow.contentView.bounds];
    const bool minimized = mWindow.miniaturized;
    mNativeWindowInfo.Width = minimized ? 0 : PixelExtent(backing.size.width);
    mNativeWindowInfo.Height = minimized ? 0 : PixelExtent(backing.size.height);
    // Thanks to Tobias Persson, "DPI-aware IMGUI", Our Machinery, "Windows API":
    // publish the current per-window scale beside the backing extent. AppKit
    // still converts the view bounds for the exact drawable dimensions.
    // https://ruby0x1.github.io/machinery_blog_archive/post/dpi-aware-imgui/index.html#windows-api
    mNativeWindowInfo.Scale = static_cast<foundation::float32>(mWindow.backingScaleFactor);
    RefreshVisibility();
}

void CocoaWindow::RefreshVisibility() noexcept
{
    if (mClosed)
    {
        return;
    }
    // Thanks to Apple, AppKit Release Notes for OS X 10.9 Mavericks, "Application and
    // Window Occlusion": occlusionState is a bitfield tested with NSWindowOcclusionStateVisible;
    // a window is occluded when fully covered by opaque windows, ordered off screen,
    // minimized or on another Space, and partial occlusion counts as visible. Ludus
    // reports minimization separately because the published extent is then zero.
    // https://developer.apple.com/library/archive/releasenotes/AppKit/RN-AppKitOlderNotes/index.html
    if (mWindow.miniaturized == YES)
    {
        mVisibility = WindowVisibility::Minimized;
    }
    else if ((mWindow.occlusionState & NSWindowOcclusionStateVisible) == 0)
    {
        mVisibility = WindowVisibility::Occluded;
    }
    else
    {
        mVisibility = WindowVisibility::Visible;
    }
}

bool CocoaWindow::TryCaptureRelativePointer() noexcept
{
    if (MainThread() == false || mClosed == true || mFocused == false || mWindow.keyWindow == NO || NSApp.active == NO)
    {
        return false;
    }
    if (gPointerOwnerOrNull == this)
    {
        return true;
    }
    // Thanks to Apple, CGAssociateMouseAndMouseCursorPosition, for relative input without cursor warps.
    // https://developer.apple.com/documentation/coregraphics/cgassociatemouseandmousecursorposition(_:)
    if (gPointerOwnerOrNull != nullptr || CGAssociateMouseAndMouseCursorPosition(false) != kCGErrorSuccess)
    {
        return false;
    }
    gPointerOwnerOrNull = this;
    mShouldRestoreMouseMoveEvents = mWindow.acceptsMouseMovedEvents == YES;
    mWindow.acceptsMouseMovedEvents = YES;
    mPointerCaptureBeganSeconds = NSProcessInfo.processInfo.systemUptime;
    [NSCursor hide];
    return true;
}

void CocoaWindow::ReleaseRelativePointer() noexcept
{
    LUDUS_REQUIRE(MainThread(), "Cocoa pointer capture must be released on the main thread");
    mRelativePointerMotion = {};
    if (gPointerOwnerOrNull == this)
    {
        gPointerOwnerOrNull = nullptr;
        if (CGAssociateMouseAndMouseCursorPosition(true) != kCGErrorSuccess)
        {
            LUDUS_LOG_TEXT(
                LOG_PLATFORM,
                Warning,
                "Could not restore cursor association. Bring the game window to the foreground and recapture.");
        }
        [NSCursor unhide];
        mWindow.acceptsMouseMovedEvents = mShouldRestoreMouseMoveEvents == true ? YES : NO;
    }
}

bool CocoaWindow::ConsumePointerMotion(NSEvent* event) noexcept
{
    const NSEventType type = event.type;
    if (type != NSEventTypeMouseMoved && type != NSEventTypeLeftMouseDragged && type != NSEventTypeRightMouseDragged &&
        type != NSEventTypeOtherMouseDragged)
    {
        return false;
    }
    if (event.timestamp >= mPointerCaptureBeganSeconds)
    {
        mRelativePointerMotion.Horizontal += static_cast<float32>(event.deltaX);
        mRelativePointerMotion.Vertical += static_cast<float32>(event.deltaY);
    }
    return true;
}

void CocoaWindow::Reset(input::ResetReason reason, bool focused) noexcept
{
    const input::FocusBaseline baseline = CurrentBaseline(focused);
    const KeyboardSink sink = GetKeyboardSink();
    if (sink.OnReset != nullptr)
    {
        sink.OnReset(sink.UserData, reason, baseline);
    }
}

void CocoaWindow::SynchronizeSink() noexcept
{
    const KeyboardSink sink = GetKeyboardSink();
    if (sink.UserData != mSynchronizedSink.UserData || sink.OnRecord != mSynchronizedSink.OnRecord ||
        sink.OnReset != mSynchronizedSink.OnReset)
    {
        mSynchronizedSink = sink;
        Reset(mFocused ? input::ResetReason::FocusEntered : input::ResetReason::FocusLost, mFocused);
    }
}

void CocoaWindow::FocusChanged(bool focused) noexcept
{
    if (mClosed || mFocused == focused)
    {
        return;
    }
    mFocused = focused;
    if (focused == false)
    {
        ReleaseRelativePointer();
    }
    Reset(focused ? input::ResetReason::FocusEntered : input::ResetReason::FocusLost, focused);
}

void CocoaWindow::Closed() noexcept
{
    if (mClosed == false)
    {
        mClosed = true;
        mFocused = false;
        ReleaseRelativePointer();
        mNativeWindowInfo.CocoaWindow = nullptr;
        mNativeWindowInfo.CocoaView = nullptr;
        mNativeWindowInfo.Width = 0;
        mNativeWindowInfo.Height = 0;
        mNativeWindowInfo.Scale = 1;
        mVisibility = WindowVisibility::Occluded;
        Reset(input::ResetReason::WindowClosed, false);
    }
}

void CocoaWindow::KeyEvent(NSEvent* event) noexcept
{
    if (mFocused == false || mClosed)
    {
        return;
    }
    const input::Key key = MapKeyCode(event.keyCode);
    if (input::IsValidKey(key) == false)
    {
        return;
    }
    bool down = event.type == NSEventTypeKeyDown;
    if (event.type == NSEventTypeFlagsChanged)
    {
        const uint64 mask = ModifierMask(key);
        if (mask == 0)
        {
            return;
        }
        down = (static_cast<uint64>(event.modifierFlags) & mask) != 0;
    }
    input::KeyboardRecord record;
    record.Source = input::RecordSource::Native;
    record.PhysicalKey = key;
    record.Transition = down ? input::KeyTransition::Down : input::KeyTransition::Up;
    record.Repeat = event.type == NSEventTypeKeyDown && event.ARepeat;
    const KeyboardSink sink = GetKeyboardSink();
    if (sink.OnRecord != nullptr)
    {
        sink.OnRecord(sink.UserData, record);
    }
}
} // namespace ludus::platform::cocoa

@implementation LudusCocoaWindowDelegate
- (void)windowDidBecomeKey:(NSNotification*)notification
{
    (void)notification;
    if (self.owner != nullptr)
    {
        self.owner->FocusChanged(true);
    }
}
- (void)windowDidResignKey:(NSNotification*)notification
{
    (void)notification;
    if (self.owner != nullptr)
    {
        self.owner->FocusChanged(false);
    }
}
- (void)windowWillClose:(NSNotification*)notification
{
    (void)notification;
    if (self.owner != nullptr)
    {
        self.owner->Closed();
    }
}
- (void)windowDidResize:(NSNotification*)notification
{
    (void)notification;
    if (self.owner != nullptr)
    {
        self.owner->RefreshExtent();
    }
}
- (void)windowDidChangeBackingProperties:(NSNotification*)notification
{
    [self windowDidResize:notification];
}
- (void)windowDidMiniaturize:(NSNotification*)notification
{
    [self windowDidResize:notification];
}
- (void)windowDidDeminiaturize:(NSNotification*)notification
{
    [self windowDidResize:notification];
}
- (void)windowDidChangeOcclusionState:(NSNotification*)notification
{
    (void)notification;
    if (self.owner != nullptr)
    {
        self.owner->RefreshVisibility();
    }
}
@end

@implementation LudusCocoaView
- (BOOL)acceptsFirstResponder
{
    return YES;
}
- (void)keyDown:(NSEvent*)event
{
    ludus::platform::cocoa::DispatchResponderKey(event);
}
- (void)keyUp:(NSEvent*)event
{
    ludus::platform::cocoa::DispatchResponderKey(event);
}
- (void)flagsChanged:(NSEvent*)event
{
    ludus::platform::cocoa::DispatchResponderKey(event);
}
@end

@implementation LudusCocoaApplicationDelegate
- (void)requestQuit:(id)sender
{
    (void)sender;
    ludus::platform::cocoa::CloseAllWindows();
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)sender
{
    [self requestQuit:sender];
    // The engine owns teardown; do not let AppKit terminate the process here.
    return NSTerminateCancel;
}
@end

@implementation LudusCocoaApplicationObserver
- (void)didResignActive:(NSNotification*)notification
{
    (void)notification;
    ludus::platform::cocoa::ApplicationFocusChanged(false);
}
- (void)didBecomeActive:(NSNotification*)notification
{
    (void)notification;
    ludus::platform::cocoa::ApplicationFocusChanged(true);
}
@end
