#include <ludus/ui/cocoa_accessibility.h>

#import <AppKit/AppKit.h>

using ludus::ui::CocoaAccessibility;
using ludus::ui::EventKind;
using ludus::ui::Role;
using ludus::ui::WidgetId;

@class LudusRuntimeAccessibilityView;

@interface LudusRuntimeAccessibilityNode : NSAccessibilityElement
@property(nonatomic, weak) LudusRuntimeAccessibilityView* owner;
@property(nonatomic) WidgetId widget;
@property(nonatomic) Role role;
@end

@interface LudusRuntimeAccessibilityView : NSView {
@public
    CocoaAccessibility::RouteEvent RouteOrNull;
    void* ContextOrNull;
    WidgetId Focus;
    WidgetId TextField;
    NSView* NativeField;
    NSMutableDictionary<NSNumber*, LudusRuntimeAccessibilityNode*>* Nodes;
    NSArray* Roots;
}
- (BOOL)route:(LudusRuntimeAccessibilityNode*)node kind:(EventKind)kind;
@end

@implementation LudusRuntimeAccessibilityView
- (BOOL)isFlipped
{
    return YES;
}

- (BOOL)acceptsFirstResponder
{
    return YES;
}

- (BOOL)isAccessibilityElement
{
    return NO;
}

- (NSArray*)accessibilityChildren
{
    return Roots;
}

- (id)accessibilityFocusedUIElement
{
    if (Focus != 0 && Focus == TextField && NativeField.superview == self)
    {
        return NativeField;
    }
    return Nodes[@(Focus)];
}

- (NSView*)hitTest:(NSPoint)point
{
    NSView* hitOrNull = [super hitTest:point];
    return hitOrNull == self ? nil : hitOrNull;
}

- (BOOL)route:(LudusRuntimeAccessibilityNode*)node kind:(EventKind)kind
{
    if (RouteOrNull == nullptr || Nodes[@(node.widget)] != node ||
        (kind == EventKind::SemanticActivate && (node.role != Role::Button || node.isAccessibilityEnabled == NO)))
    {
        return NO;
    }
    return RouteOrNull(ContextOrNull, { .Kind = kind, .Target = node.widget }) ? YES : NO;
}
@end

@implementation LudusRuntimeAccessibilityNode
- (BOOL)accessibilityPerformPress
{
    return [self.owner route:self kind:EventKind::SemanticActivate];
}

- (BOOL)accessibilityPerformScrollToVisible
{
    return [self.owner route:self kind:EventKind::SemanticScrollIntoView];
}

- (void)setAccessibilityFocused:(BOOL)isFocused
{
    if (isFocused == YES)
    {
        (void)[self.owner route:self kind:EventKind::SemanticFocus];
    }
}

- (BOOL)isAccessibilityFocused
{
    LudusRuntimeAccessibilityView* ownerOrNull = self.owner;
    return ownerOrNull != nil && ownerOrNull->Focus == self.widget ? YES : NO;
}

- (BOOL)isAccessibilitySelectorAllowed:(SEL)selector
{
    if (selector == @selector(accessibilityPerformPress))
    {
        return self.role == Role::Button && self.isAccessibilityEnabled == YES ? YES : NO;
    }
    return [super isAccessibilitySelectorAllowed:selector];
}
@end

namespace ludus::ui
{
namespace
{
NSString* MakeNativeString(foundation::BorrowedView<const char> text) noexcept
{
    return text.IsEmpty() == true ? @""
                                  : [[NSString alloc] initWithBytes:text.GetDataOrNull()
                                                             length:text.GetSize()
                                                           encoding:NSUTF8StringEncoding];
}

NSAccessibilityRole GetNativeRole(Role role) noexcept
{
    switch (role)
    {
        case Role::Button:
            return NSAccessibilityButtonRole;
        case Role::TextField:
            return NSAccessibilityTextFieldRole;
        case Role::Text:
        case Role::Status:
            return NSAccessibilityStaticTextRole;
        case Role::Dialog:
        case Role::Group:
        case Role::Decoration:
            return NSAccessibilityGroupRole;
    }
}

// Thanks to Apple, NSAccessibilityElement and Accessibility Notifications (AppKit documentation):
// the bridge uses native element state and application-level announcements for the retained game document.
} // namespace

CocoaAccessibility::~CocoaAccessibility() noexcept
{
    Detach();
}

Status CocoaAccessibility::TryAttach(void* viewOrNull, RouteEvent routeOrNull, void* contextOrNull) noexcept
{
    if (mContainerOrNull != nullptr)
    {
        return Status::InvalidState;
    }
    if (viewOrNull == nullptr || routeOrNull == nullptr)
    {
        return Status::InvalidDescription;
    }
    NSView* view = (__bridge NSView*)viewOrNull;
    LudusRuntimeAccessibilityView* containerOrNull = [[LudusRuntimeAccessibilityView alloc] initWithFrame:view.bounds];
    if (containerOrNull == nil)
    {
        return Status::OutOfMemory;
    }
    containerOrNull.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    containerOrNull->RouteOrNull = routeOrNull;
    containerOrNull->ContextOrNull = contextOrNull;
    containerOrNull->Nodes = [NSMutableDictionary dictionary];
    containerOrNull->Roots = @[];
    [view addSubview:containerOrNull];
    mContainerOrNull = (__bridge_retained void*)containerOrNull;
    return Status::Ok;
}

void CocoaAccessibility::Detach() noexcept
{
    if (mContainerOrNull == nullptr)
    {
        return;
    }
    LudusRuntimeAccessibilityView* container = (__bridge_transfer LudusRuntimeAccessibilityView*)mContainerOrNull;
    mContainerOrNull = nullptr;
    container->RouteOrNull = nullptr;
    container->Nodes = nil;
    container->Roots = nil;
    NSWindow* windowOrNull = container.window;
    NSResponder* responderOrNull = windowOrNull.firstResponder;
    if (responderOrNull != nil && (responderOrNull == container || responderOrNull == container->NativeField))
    {
        [windowOrNull makeFirstResponder:container.superview];
    }
    [container->NativeField removeFromSuperview];
    container->NativeField = nil;
    [container removeFromSuperview];
}

void CocoaAccessibility::BindTextField(WidgetId id, void* viewOrNull) noexcept
{
    if (mContainerOrNull == nullptr)
    {
        return;
    }
    LudusRuntimeAccessibilityView* container = (__bridge LudusRuntimeAccessibilityView*)mContainerOrNull;
    NSView* viewOrNullNative = (__bridge NSView*)viewOrNull;
    if (container->NativeField != viewOrNullNative)
    {
        [container->NativeField removeFromSuperview];
        container->NativeField = viewOrNullNative;
    }
    container->TextField = id;
}

void CocoaAccessibility::Publish(const Context& context) noexcept
{
    if (mContainerOrNull == nullptr)
    {
        return;
    }
    LudusRuntimeAccessibilityView* container = (__bridge LudusRuntimeAccessibilityView*)mContainerOrNull;
    NSWindow* windowOrNull = container.window;
    NSView* hostOrNull = container.superview;
    NSResponder* responderOrNull = windowOrNull.firstResponder;
    const bool hasSurfaceResponder =
        responderOrNull != nil &&
        (responderOrNull == hostOrNull || responderOrNull == container || responderOrNull == container->NativeField);
    NSArray* previousRoots = container->Roots;
    NSMutableDictionary<NSNumber*, LudusRuntimeAccessibilityNode*>* previousNodes = container->Nodes;
    NSMutableDictionary<NSNumber*, LudusRuntimeAccessibilityNode*>* nextNodes = [NSMutableDictionary dictionary];
    NSMutableDictionary<NSNumber*, NSMutableArray*>* children = [NSMutableDictionary dictionary];
    NSMutableArray* roots = [NSMutableArray array];
    NSMutableArray<NSString*>* announcements = [NSMutableArray array];
    bool hasNativeField = false;
    bool hasChangedStructure = false;
    for (const SemanticNode& node : context.GetSemanticNodes())
    {
        NSNumber* key = @(node.Id);
        LudusRuntimeAccessibilityNode* elementOrNull = previousNodes[key];
        const bool hasNewElement = elementOrNull == nil || elementOrNull.role != node.SemanticRole;
        if (hasNewElement == true)
        {
            elementOrNull = [[LudusRuntimeAccessibilityNode alloc] init];
            elementOrNull.owner = container;
            elementOrNull.widget = node.Id;
            elementOrNull.role = node.SemanticRole;
            elementOrNull.accessibilityIdentifier = key.stringValue;
            elementOrNull.accessibilityRole = GetNativeRole(node.SemanticRole);
            elementOrNull.accessibilityElement = YES;
            if (node.SemanticRole == Role::Dialog)
            {
                elementOrNull.accessibilitySubrole = NSAccessibilityDialogSubrole;
            }
            hasChangedStructure = true;
        }
        nextNodes[key] = elementOrNull;
        const Rect bounds = node.Bounds;
        const NSRect frame = NSMakeRect(static_cast<CGFloat>(bounds.X),
                                        static_cast<CGFloat>(bounds.Y),
                                        static_cast<CGFloat>(bounds.Width),
                                        static_cast<CGFloat>(bounds.Height));
        const NSRect screenFrame = windowOrNull == nil
                                       ? NSZeroRect
                                       : [windowOrNull convertRectToScreen:[container convertRect:frame toView:nil]];
        NSString* name = MakeNativeString(node.Name);
        NSString* value = MakeNativeString(node.Value);
        if (node.SemanticRole == Role::Status && hasNewElement == false && value.length != 0 &&
            [value isEqualToString:elementOrNull.accessibilityValue] == NO)
        {
            [announcements addObject:value];
        }
        elementOrNull.accessibilityLabel = name;
        if ([value isEqualToString:elementOrNull.accessibilityValue] == NO)
        {
            elementOrNull.accessibilityValue = value;
        }
        const BOOL isEnabled = node.IsEnabled ? YES : NO;
        if (elementOrNull.accessibilityEnabled != isEnabled)
        {
            elementOrNull.accessibilityEnabled = isEnabled;
            hasChangedStructure = true;
        }
        elementOrNull.accessibilityFrame = screenFrame;
        id parent = node.Parent == 0 ? container : nextNodes[@(node.Parent)];
        elementOrNull.accessibilityParent = parent;
        id child = elementOrNull;
        if (node.SemanticRole == Role::TextField && node.Id == container->TextField && container->NativeField != nil &&
            NSIsEmptyRect(frame) == NO)
        {
            NSView* nativeField = container->NativeField;
            if (nativeField.superview != container)
            {
                [container addSubview:nativeField];
            }
            nativeField.frame = frame;
            nativeField.accessibilityLabel = name;
            nativeField.accessibilityIdentifier = key.stringValue;
            nativeField.accessibilityParent = parent;
            child = nativeField;
            hasNativeField = true;
        }
        if (node.Parent == 0)
        {
            [roots addObject:child];
        }
        else
        {
            NSNumber* parentKey = @(node.Parent);
            NSMutableArray* siblingsOrNull = children[parentKey];
            if (siblingsOrNull == nil)
            {
                siblingsOrNull = [NSMutableArray array];
                children[parentKey] = siblingsOrNull;
            }
            [siblingsOrNull addObject:child];
        }
    }
    if (hasNativeField == false)
    {
        [container->NativeField removeFromSuperview];
    }
    for (NSNumber* key in nextNodes)
    {
        LudusRuntimeAccessibilityNode* node = nextNodes[key];
        NSArray* nextChildrenOrNull = children[key];
        NSArray* nextChildren = nextChildrenOrNull == nil ? @[] : nextChildrenOrNull;
        if ([nextChildren isEqualToArray:node.accessibilityChildren] == NO)
        {
            hasChangedStructure = true;
        }
        node.accessibilityChildren = nextChildren;
    }
    container->Nodes = nextNodes;
    container->Roots = roots;
    const bool hasFocusChanged = context.GetFocused() != container->Focus;
    container->Focus = context.GetFocused();
    id focusedElementOrNull = container.accessibilityFocusedUIElement;
    if (hasSurfaceResponder == true)
    {
        // AppKit resolves window accessibility focus through the first responder. The child view lets
        // AppKit find a retained control without exposing a decorative wrapper in the semantic tree.
        NSView* nextResponderOrNull = hostOrNull;
        if (focusedElementOrNull != nil)
        {
            nextResponderOrNull = focusedElementOrNull == container->NativeField ? container->NativeField : container;
        }
        if (windowOrNull.firstResponder != nextResponderOrNull)
        {
            [windowOrNull makeFirstResponder:nextResponderOrNull];
        }
    }
    if (hasChangedStructure == true || [roots isEqualToArray:previousRoots] == NO)
    {
        NSAccessibilityPostNotification(container, NSAccessibilityLayoutChangedNotification);
    }
    if (hasFocusChanged == true && focusedElementOrNull != nil)
    {
        NSAccessibilityPostNotification(focusedElementOrNull, NSAccessibilityFocusedUIElementChangedNotification);
    }
    for (NSString* announcement in announcements)
    {
        NSAccessibilityPostNotificationWithUserInfo(
            NSApp,
            NSAccessibilityAnnouncementRequestedNotification,
            @{
                NSAccessibilityAnnouncementKey : announcement,
                NSAccessibilityPriorityKey : @(NSAccessibilityPriorityMedium)
            });
    }
}
} // namespace ludus::ui
