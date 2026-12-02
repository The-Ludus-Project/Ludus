#include "traversal_trial.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

#import <AppKit/AppKit.h>

using namespace ludus::gameplay::traversal;
using namespace ludus::gameplay::traversal::fixture;
using namespace ludus::foundation;
using math::Vector2;

namespace
{
constexpr CGFloat WINDOW_WIDTH = 920;
constexpr CGFloat WINDOW_HEIGHT = 580;
constexpr CGFloat HUD_INSET = 18;
constexpr CGFloat HUD_HEIGHT = 116;
constexpr CGFloat TEXT_LINE_HEIGHT = 22;
constexpr CGFloat FONT_SIZE = 15;
constexpr CGFloat BACKGROUND_BRIGHTNESS = 0.09;
constexpr CGFloat LANDING_MARK_RADIUS = 8;
constexpr CGFloat CROSSHAIR_RADIUS = 5;
constexpr float64 NEAR_METRES = 0.04;
constexpr float64 DISPLAY_INTERVAL_SECONDS = 1.0 / 60.0;

struct ViewProjection final
{
    Vector3d EyeWorld;
    Vector3d ForwardWorld;
    Vector3d RightWorld;
    Vector3d UpWorld;
    NSRect Bounds;

    [[nodiscard]] NSPoint Project(Vector3d pointWorld) const noexcept
    {
        const Vector3d offsetWorld = pointWorld - EyeWorld;
        const float64 scale = Bounds.size.height * 0.5 / math::Dot(offsetWorld, ForwardWorld);
        return NSMakePoint(NSMidX(Bounds) + math::Dot(offsetWorld, RightWorld) * scale,
                           NSMidY(Bounds) + math::Dot(offsetWorld, UpWorld) * scale);
    }

    void DrawLine(Vector3d startWorld, Vector3d endWorld) const
    {
        const float64 startDepth = math::Dot(startWorld - EyeWorld, ForwardWorld);
        const float64 endDepth = math::Dot(endWorld - EyeWorld, ForwardWorld);
        if (startDepth < NEAR_METRES && endDepth < NEAR_METRES)
        {
            return;
        }
        if (startDepth < NEAR_METRES)
        {
            startWorld = startWorld + (endWorld - startWorld) * ((NEAR_METRES - startDepth) / (endDepth - startDepth));
        }
        if (endDepth < NEAR_METRES)
        {
            endWorld = endWorld + (startWorld - endWorld) * ((NEAR_METRES - endDepth) / (startDepth - endDepth));
        }
        [NSBezierPath strokeLineFromPoint:Project(startWorld) toPoint:Project(endWorld)];
    }
};

Vector3d Widen(Vector3 pointWorld) noexcept
{
    return {static_cast<float64>(pointWorld.X), static_cast<float64>(pointWorld.Y), static_cast<float64>(pointWorld.Z)};
}

NSString* DescribeCue(StepCue cue)
{
    switch (cue)
    {
        case StepCue::Hidden:
            return @"";
        case StepCue::Prompt:
            return @"E  Ask for a step up";
        case StepCue::LandingPreview:
            return @"E  Step up to the marked landing. Your hand is free and the helper is available.";
        case StepCue::NeedFreeHand:
            return @"Step up unavailable. Hand off the bag to free a hand (G).";
        case StepCue::NeedHelper:
            return @"Step up unavailable. Bring the helper back (H).";
        case StepCue::Obstructed:
            return @"Step up unavailable. The body cannot reach the marked landing. Use the side route.";
    }
    return @"";
}

NSString* DescribeStep(AssistedStepResult result, const Trial& trial)
{
    switch (result)
    {
        case AssistedStepResult::Ineligible:
            return trial.HasFreeHand() == false ? @"Hand off the bag to free a hand (G)."
                                                : @"Bring the helper back (H).";
        case AssistedStepResult::PathObstructed:
            return @"Step blocked by body clearance. Use the side route or try the shorter body.";
        case AssistedStepResult::LandingObstructed:
            return @"The intended landing is blocked or unsupported. Use the side route.";
        case AssistedStepResult::Unavailable:
            return @"Move closer to the ledge on solid ground and try again.";
        case AssistedStepResult::Completed:
            return @"Landed on the ledge.";
        case AssistedStepResult::None:
        case AssistedStepResult::Ready:
            return @"";
    }
    return @"";
}

void DrawText(NSString* text, CGFloat y)
{
    [text drawAtPoint:NSMakePoint(HUD_INSET, y)
        withAttributes:@{
            NSFontAttributeName : [NSFont systemFontOfSize:FONT_SIZE],
            NSForegroundColorAttributeName : [NSColor whiteColor],
        }];
}
} // namespace

@interface TraversalView : NSView <NSWindowDelegate>
- (void)resetRoom:(LandingLayout)layout shortBody:(BOOL)isShort atLedge:(BOOL)shouldStartAtLedge;
- (void)advance:(NSTimer*)timer;
- (void)verifyWindow;
@end

@implementation TraversalView {
    Trial _trial;
    NSString* _outcome;
    LandingLayout _layout;
    NSTimeInterval _lastUpdate;
    StanceRequest _stanceRequest;
    bool mIsForwardHeld;
    bool mIsBackHeld;
    bool mIsLeftHeld;
    bool mIsRightHeld;
    bool mIsStepHeld;
    bool mHasStepPress;
    bool mHasJumpPress;
}

- (BOOL)acceptsFirstResponder
{
    return YES;
}

- (void)clearControls
{
    mIsForwardHeld = false;
    mIsBackHeld = false;
    mIsLeftHeld = false;
    mIsRightHeld = false;
    mIsStepHeld = false;
    mHasStepPress = false;
    mHasJumpPress = false;
    _stanceRequest = StanceRequest::None;
}

- (void)resetRoom:(LandingLayout)layout shortBody:(BOOL)isShort atLedge:(BOOL)shouldStartAtLedge
{
    LUDUS_REQUIRE(_trial.Start(layout, isShort == YES, shouldStartAtLedge == YES) == true);
    _layout = layout;
    _outcome = @"";
    [self clearControls];
    [self setNeedsDisplay:YES];
}

- (void)applyLook:(Vector2)displacement
{
    if (_trial.ApplyLook(displacement) == true)
    {
        [self setNeedsDisplay:YES];
    }
}

- (void)mouseMoved:(NSEvent*)event
{
    const Vector2 displacement{static_cast<float32>(event.deltaX), static_cast<float32>(event.deltaY)};
    [self applyLook:displacement];
}

- (void)mouseDragged:(NSEvent*)event
{
    [self mouseMoved:event];
}

- (void)keyDown:(NSEvent*)event
{
    NSString* keys = event.charactersIgnoringModifiers.lowercaseString;
    if (keys.length == 0)
    {
        return;
    }
    const unichar key = [keys characterAtIndex:0];
    if (key == 'w' || key == 's' || key == 'a' || key == 'd' || key == 'e')
    {
        mIsForwardHeld = mIsForwardHeld == true || key == 'w';
        mIsBackHeld = mIsBackHeld == true || key == 's';
        mIsLeftHeld = mIsLeftHeld == true || key == 'a';
        mIsRightHeld = mIsRightHeld == true || key == 'd';
        if (key == 'e' && event.isARepeat == NO)
        {
            mIsStepHeld = true;
            mHasStepPress = true;
        }
        return;
    }
    if (event.isARepeat == YES)
    {
        return;
    }
    switch (key)
    {
        case '1':
            [self resetRoom:LandingLayout::Clear shortBody:NO atLedge:YES];
            break;
        case '2':
            [self resetRoom:LandingLayout::Lip shortBody:NO atLedge:YES];
            break;
        case '3':
            [self resetRoom:LandingLayout::Lip shortBody:YES atLedge:YES];
            break;
        case '4':
            [self resetRoom:LandingLayout::Clear shortBody:NO atLedge:NO];
            break;
        case '5':
            [self resetRoom:LandingLayout::Blocked shortBody:NO atLedge:YES];
            break;
        case 'c':
            _stanceRequest = StanceRequest::Crouch;
            break;
        case 'v':
            _stanceRequest = StanceRequest::Stand;
            break;
        case ' ':
            mHasJumpPress = true;
            break;
        case 'g':
            _trial.SetFreeHand(_trial.HasFreeHand() == false);
            break;
        case 'h':
            _trial.SetHelperAvailable(_trial.HasHelper() == false);
            break;
        case 'p':
            _trial.TogglePreview();
            break;
        case 'b': {
            const LandingLayout replacement =
                _layout == LandingLayout::Blocked ? LandingLayout::Clear : LandingLayout::Blocked;
            if (_trial.ReplaceLandingLayout(replacement) == true)
            {
                _layout = replacement;
            }
            break;
        }
        case '\033':
            _trial.DismissPreview();
            break;
        default:
            [super keyDown:event];
            break;
    }
    [self setNeedsDisplay:YES];
}

- (void)keyUp:(NSEvent*)event
{
    NSString* keys = event.charactersIgnoringModifiers.lowercaseString;
    if (keys.length == 0)
    {
        return;
    }
    const unichar key = [keys characterAtIndex:0];
    mIsForwardHeld = mIsForwardHeld == true && key != 'w';
    mIsBackHeld = mIsBackHeld == true && key != 's';
    mIsLeftHeld = mIsLeftHeld == true && key != 'a';
    mIsRightHeld = mIsRightHeld == true && key != 'd';
    mIsStepHeld = mIsStepHeld == true && key != 'e';
}

- (void)windowDidResignKey:(NSNotification*)notification
{
    static_cast<void>(notification);
    [self clearControls];
    _trial.DismissPreview();
}

- (void)windowWillClose:(NSNotification*)notification
{
    static_cast<void>(notification);
    [NSApp terminate:nil];
}

- (WalkingUpdate)advanceSeconds:(float64)seconds
{
    const Vector2 movement{
        static_cast<float32>(mIsRightHeld) - static_cast<float32>(mIsLeftHeld),
        static_cast<float32>(mIsForwardHeld) - static_cast<float32>(mIsBackHeld),
    };
    const WalkingUpdate update = _trial.Advance(
        {
            .VelocityWorld = _trial.ComputeVelocityWorld(movement),
            .Stance = _stanceRequest,
            .ShouldJump = mHasJumpPress,
            .IsAssistedStepHeld = mIsStepHeld == true || mHasStepPress == true,
        },
        seconds);
    _stanceRequest = StanceRequest::None;
    mHasJumpPress = false;
    mHasStepPress = false;
    if (update.AssistedStep != AssistedStepResult::None)
    {
        _outcome = DescribeStep(update.AssistedStep, _trial);
    }
    else if (update.StanceChange == StanceResult::InsufficientClearance)
    {
        _outcome = @"Stay crouched until you clear the ceiling. Then press V.";
    }
    else if (update.StanceChange == StanceResult::Applied)
    {
        _outcome = update.Stance == WalkingStance::Standing ? @"Standing." : @"Crouched.";
    }
    [self setNeedsDisplay:YES];
    return update;
}

- (void)advance:(NSTimer*)timer
{
    static_cast<void>(timer);
    const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    const NSTimeInterval elapsed = _lastUpdate > 0 ? now - _lastUpdate : DISPLAY_INTERVAL_SECONDS;
    _lastUpdate = now;
    [self advanceSeconds:elapsed];
}

- (void)drawRect:(NSRect)dirty
{
    [[NSColor colorWithWhite:BACKGROUND_BRIGHTNESS alpha:1] setFill];
    NSRectFill(dirty);
    const Vector3 forwardDirectionWorld = _trial.GetForwardWorld();
    Vector3 rightDirectionWorld = math::Cross(forwardDirectionWorld, {0, 1, 0});
    if (math::TryNormalize(rightDirectionWorld, rightDirectionWorld) != math::MathStatus::Success)
    {
        return;
    }
    const Vector3d forwardWorld = Widen(forwardDirectionWorld);
    const Vector3d rightWorld = Widen(rightDirectionWorld);
    const NSRect bounds = self.bounds;
    const ViewProjection projection{_trial.GetUpdate().EyeWorld,
                                    forwardWorld,
                                    rightWorld,
                                    math::Cross(rightWorld, forwardWorld),
                                    bounds};
    for (const Surface& surface : _trial.GetRoom().GetSurfaces())
    {
        constexpr usize LAST_VERTEX = QUAD_VERTEX_COUNT - 1;
        NSColor* color = surface[0].Y >= LEDGE_Y ? [NSColor systemOrangeColor] : [NSColor systemTealColor];
        [color setStroke];
        projection.DrawLine(Widen(surface[0]), Widen(surface[1]));
        projection.DrawLine(Widen(surface[1]), Widen(surface[LAST_VERTEX]));
        projection.DrawLine(Widen(surface[LAST_VERTEX]), Widen(surface[2]));
        projection.DrawLine(Widen(surface[2]), Widen(surface[0]));
    }

    const StepCue cue = _trial.GetCue();
    const bool hasLandingMarker = cue != StepCue::Hidden && cue != StepCue::Prompt;
    if (hasLandingMarker == true && math::Dot(LANDING_PROBE_WORLD - projection.EyeWorld, forwardWorld) >= NEAR_METRES)
    {
        const NSPoint point = projection.Project(LANDING_PROBE_WORLD);
        NSColor* marker = cue == StepCue::LandingPreview ? [NSColor systemGreenColor] : [NSColor systemRedColor];
        [marker setFill];
        [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(point.x - LANDING_MARK_RADIUS,
                                                           point.y - LANDING_MARK_RADIUS,
                                                           2 * LANDING_MARK_RADIUS,
                                                           2 * LANDING_MARK_RADIUS)] fill];
    }
    [[NSColor whiteColor] setStroke];
    [NSBezierPath strokeLineFromPoint:NSMakePoint(NSMidX(bounds) - CROSSHAIR_RADIUS, NSMidY(bounds))
                              toPoint:NSMakePoint(NSMidX(bounds) + CROSSHAIR_RADIUS, NSMidY(bounds))];
    [NSBezierPath strokeLineFromPoint:NSMakePoint(NSMidX(bounds), NSMidY(bounds) - CROSSHAIR_RADIUS)
                              toPoint:NSMakePoint(NSMidX(bounds), NSMidY(bounds) + CROSSHAIR_RADIUS)];

    [[NSColor blackColor] setFill];
    const CGFloat hudBottom = NSMaxY(bounds) - HUD_HEIGHT;
    NSRectFill(NSMakeRect(0, hudBottom, NSWidth(bounds), HUD_HEIGHT));
    CGFloat line = NSMaxY(bounds) - TEXT_LINE_HEIGHT;
    DrawText(@"WASD Walk   Mouse Look   Space Jump   C Crouch   V Stand   P Preview   Esc Dismiss", line);
    line -= TEXT_LINE_HEIGHT;
    DrawText(@"1 Clear ledge   2 Tall under lip   3 Short under lip   4 Tunnel and stair   5 Blocked ledge", line);
    line -= TEXT_LINE_HEIGHT;
    DrawText(@"H Toggle helper   G Toggle bag handoff   B Toggle landing obstruction", line);
    line -= TEXT_LINE_HEIGHT;
    DrawText(DescribeCue(cue), line);
    DrawText(_outcome, line - TEXT_LINE_HEIGHT);
}

- (void)verifyWindow
{
    LUDUS_REQUIRE(self.window.isVisible == YES);
    [self resetRoom:LandingLayout::Lip shortBody:NO atLedge:YES];
    const Vector3 beforeWorld = _trial.GetForwardWorld();
    constexpr Vector2 DISPLACEMENT{7, 4};
    [self applyLook:DISPLACEMENT];
    const Vector3 afterWorld = _trial.GetForwardWorld();
    LUDUS_REQUIRE(afterWorld != beforeWorld);
    mHasStepPress = true;
    const WalkingUpdate denied = [self advanceSeconds:TICK_SECONDS];
    LUDUS_REQUIRE(denied.AssistedStep == AssistedStepResult::PathObstructed);
    LUDUS_REQUIRE(denied.EyeWorld == LEDGE_APPROACH_EYE_WORLD && _trial.GetForwardWorld() == afterWorld);
    LUDUS_REQUIRE(_outcome.length > 0);
    [self applyLook:DISPLACEMENT];
    LUDUS_REQUIRE(_trial.GetForwardWorld() != afterWorld);
    [self displayIfNeeded];

    [self resetRoom:LandingLayout::Lip shortBody:YES atLedge:YES];
    [self applyLook:DISPLACEMENT];
    mHasStepPress = true;
    const WalkingUpdate accepted = [self advanceSeconds:TICK_SECONDS];
    LUDUS_REQUIRE(accepted.AssistedStep == AssistedStepResult::Completed);
    LUDUS_REQUIRE(_trial.GetForwardWorld() == afterWorld && _trial.GetCompletedSteps() == 1);
    LUDUS_REQUIRE(_outcome.length > 0);
    [self applyLook:DISPLACEMENT];
    LUDUS_REQUIRE(_trial.GetForwardWorld() != afterWorld);
    [self displayIfNeeded];
}
@end

int main()
{
    @autoreleasepool
    {
        NSApplication* application = NSApplication.sharedApplication;
        [application setActivationPolicy:NSApplicationActivationPolicyRegular];
        [application finishLaunching];
        const NSRect frame = NSMakeRect(0, 0, WINDOW_WIDTH, WINDOW_HEIGHT);
        NSWindow* window = [[NSWindow alloc]
            initWithContentRect:frame
                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
                        backing:NSBackingStoreBuffered
                          defer:NO];
        TraversalView* view = [[TraversalView alloc] initWithFrame:frame];
        [view resetRoom:LandingLayout::Clear shortBody:NO atLedge:YES];
        window.releasedWhenClosed = NO;
        window.contentView = view;
        window.delegate = view;
        window.title = @"Ludus SDK Traversal Fixture";
        window.acceptsMouseMovedEvents = YES;
        [window center];
        [window makeFirstResponder:view];
        [window makeKeyAndOrderFront:nil];
        [application activate];
        if ([NSProcessInfo.processInfo.arguments containsObject:@"--verify-window"] == YES)
        {
            [view verifyWindow];
            window.delegate = nil;
            [window close];
            return 0;
        }
        [NSTimer scheduledTimerWithTimeInterval:DISPLAY_INTERVAL_SECONDS
                                         target:view
                                       selector:@selector(advance:)
                                       userInfo:nil
                                        repeats:YES];
        [application run];
    }
    return 0;
}
