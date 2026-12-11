#include <ludus/ui/cocoa_accessibility.h>

#include <catch2/catch_test_macros.hpp>

#import <AppKit/AppKit.h>

@interface LudusAccessibilityTestHost : NSView
@end

@implementation LudusAccessibilityTestHost
- (BOOL)acceptsFirstResponder
{
    return YES;
}
@end

namespace
{
using namespace ludus::ui;

struct Surface final
{
    Context Ui;
    WidgetId LastActivated = 0;

    static bool Route(void* contextOrNull, Event event) noexcept
    {
        if (contextOrNull == nullptr)
        {
            return false;
        }
        Surface& surface = *static_cast<Surface*>(contextOrNull);
        const InputResult routed = surface.Ui.Route(event);
        surface.LastActivated = routed.Activated;
        return routed.Activated != 0 || routed.Focused == event.Target;
    }
};

Element MakeElement(WidgetId id, Role role, ludus::foundation::BorrowedView<const char> name) noexcept
{
    Element element;
    element.Id = id;
    element.SemanticRole = role;
    element.Name = name;
    element.Placement.Width = {1, Unit::Fraction};
    element.Placement.Height = {1, Unit::Fraction};
    return element;
}
} // namespace

TEST_CASE("Cocoa publishes stable accessible controls and retires stale actions", "[ui][cocoa]")
{
    @autoreleasepool
    {
        constexpr WidgetId OPEN = 11;
        constexpr WidgetId DIALOG = 12;
        constexpr WidgetId FIELD = 13;
        constexpr WidgetId CANCEL = 14;
        constexpr usize ELEMENT_COUNT = 4;
        constexpr Viewport VIEWPORT{{0, 0, 300, 200}};
        constexpr char OPEN_NAME[] = "Open";
        constexpr char DIALOG_NAME[] = "Test modal";
        constexpr char FIELD_NAME[] = "Message";
        constexpr char CANCEL_NAME[] = "Cancel";
        Surface surface;
        REQUIRE(surface.Ui.TryInitialize(ELEMENT_COUNT) == Status::Ok);
        Element elements[ELEMENT_COUNT] = {
            MakeElement(OPEN, Role::Button, {OPEN_NAME, sizeof(OPEN_NAME) - 1}),
            MakeElement(DIALOG, Role::Dialog, {DIALOG_NAME, sizeof(DIALOG_NAME) - 1}),
            MakeElement(FIELD, Role::TextField, {FIELD_NAME, sizeof(FIELD_NAME) - 1}),
            MakeElement(CANCEL, Role::Button, {CANCEL_NAME, sizeof(CANCEL_NAME) - 1}),
        };
        elements[1].Visible = false;
        elements[2].Parent = 1;
        elements[3].Parent = 1;
        elements[3].Enabled = false;
        REQUIRE(surface.Ui.TrySetDocument(elements, VIEWPORT) == Status::Ok);
        REQUIRE(surface.Ui.TryFocus(OPEN));
        (void)NSApplication.sharedApplication;
        const NSRect frame = NSMakeRect(0, 0, 300, 200);
        NSWindow* window = [[NSWindow alloc] initWithContentRect:frame
                                                       styleMask:NSWindowStyleMaskTitled
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        NSView* view = [[LudusAccessibilityTestHost alloc] initWithFrame:frame];
        window.contentView = view;
        REQUIRE([window makeFirstResponder:view] == YES);
        CocoaAccessibility bridge;
        REQUIRE(bridge.TryAttach((__bridge void*)view, Surface::Route, &surface) == Status::Ok);
        bridge.Publish(surface.Ui);

        NSView* child = view.subviews.firstObject;
        NSArray* roots = child.accessibilityChildren;
        REQUIRE(roots.count == 1);
        NSAccessibilityElement* opener = roots.firstObject;
        CHECK([opener.accessibilityLabel isEqualToString:@"Open"] == YES);
        CHECK(opener.accessibilityRole == NSAccessibilityButtonRole);
        CHECK(child.accessibilityFocusedUIElement == opener);
        CHECK(window.firstResponder == child);
        CHECK(child.nextResponder == view);
        CHECK(window.accessibilityFocusedUIElement == opener);
        CHECK(opener.accessibilityPerformPress == YES);
        CHECK(surface.LastActivated == OPEN);
        bridge.Publish(surface.Ui);
        CHECK(child.accessibilityChildren.firstObject == opener);

        NSTextView* field = [[NSTextView alloc] initWithFrame:NSZeroRect];
        field.string = @"cafe\u0301";
        field.selectedRange = NSMakeRange(0, field.string.length);
        bridge.BindTextField(FIELD, (__bridge void*)field);
        elements[1].Visible = true;
        REQUIRE(surface.Ui.TrySetDocument(elements,
                                          VIEWPORT,
                                          {
                                              .Modal = DIALOG,
                                              .InitialFocus = FIELD,
                                          }) == Status::Ok);
        bridge.Publish(surface.Ui);
        REQUIRE(child.accessibilityChildren.count == 1);
        NSAccessibilityElement* dialog = child.accessibilityChildren.firstObject;
        CHECK(dialog.accessibilitySubrole == NSAccessibilityDialogSubrole);
        REQUIRE(dialog.accessibilityChildren.count == 2);
        CHECK(dialog.accessibilityChildren.firstObject == field);
        CHECK(child.accessibilityFocusedUIElement == field);
        CHECK(window.firstResponder == field);
        CHECK(window.accessibilityFocusedUIElement == field);
        CHECK([field.accessibilityLabel isEqualToString:@"Message"] == YES);
        CHECK([field.accessibilitySelectedText isEqualToString:@"cafe\u0301"] == YES);
        NSAccessibilityElement* cancel = dialog.accessibilityChildren.lastObject;
        CHECK(cancel.accessibilityEnabled == NO);
        CHECK(cancel.accessibilityPerformPress == NO);
        CHECK(opener.accessibilityPerformPress == NO);

        elements[1].Visible = false;
        REQUIRE(surface.Ui.TrySetDocument(elements, VIEWPORT) == Status::Ok);
        bridge.Publish(surface.Ui);
        CHECK(field.superview == nil);
        id restored = child.accessibilityChildren.firstObject;
        CHECK(child.accessibilityFocusedUIElement == restored);
        CHECK(window.firstResponder == child);
        CHECK(window.accessibilityFocusedUIElement == restored);

        NSView* other = [[LudusAccessibilityTestHost alloc] initWithFrame:NSZeroRect];
        [view addSubview:other];
        REQUIRE([window makeFirstResponder:other] == YES);
        bridge.Publish(surface.Ui);
        CHECK(window.firstResponder == other);
        [other removeFromSuperview];
        REQUIRE([window makeFirstResponder:child] == YES);
        bridge.Detach();
        CHECK(window.firstResponder == view);
        CHECK(view.subviews.count == 0);
    }
}
