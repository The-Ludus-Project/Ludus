#include "../host_mode.hpp"

#include "../host_record.hpp"

#include "metal_fixture.h"

#import <QuartzCore/CADisplayLink.h>
#import <UIKit/UIKit.h>

// Thanks to Apple, “Managing your app's life cycle”, for scene-scoped callbacks.
// https://developer.apple.com/documentation/uikit/managing-your-app-s-life-cycle
namespace
{
using ludus::foundation::uint64;
using ludus::mobile::ReportEvent;
using ludus::mobile::Session;
using ludus::mobile::State;
uint64 gHostIdentity = 0;

void ReportGraphics(const ludus::graphics::rhi::mobile::GraphicsEvent& event) noexcept
{
    ludus::mobile::WriteGraphicsRecord(event, gHostIdentity);
}
} // namespace

@interface LudusDrawableView : UIView
@end

@implementation LudusDrawableView
+ (Class)layerClass
{
    return CAMetalLayer.class;
}

- (void)layoutSubviews
{
    [super layoutSubviews];
    CAMetalLayer* layer = (CAMetalLayer*)self.layer;
    const CGFloat scale = self.traitCollection.displayScale;
    const CGSize size = self.bounds.size;
    layer.contentsScale = scale;
    layer.drawableSize = CGSizeMake(size.width * scale, size.height * scale);
}
@end

@interface LudusSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow* window;
- (void)endSession;
@end

@implementation LudusSceneDelegate {
    Session _session;
    CADisplayLink* _displayLink;
    ludus::foundation::uint64 _generation;
    UIButton* _stop;
    LudusMetalFixture* _graphics;
}
- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options
{
    (void)session;
    (void)options;
    UIWindowScene* windowScene = (UIWindowScene*)scene;
    self.window = [[UIWindow alloc] initWithWindowScene:windowScene];
    UIViewController* controller = [[UIViewController alloc] init];
    LudusDrawableView* view = [[LudusDrawableView alloc] init];
    controller.view = view;
    controller.view.backgroundColor = UIColor.systemBackgroundColor;
    UIButton* stop = [UIButton buttonWithConfiguration:UIButtonConfiguration.borderedProminentButtonConfiguration
                                         primaryAction:nil];
    [stop setTitle:@"Ludus M1 · End session" forState:UIControlStateNormal];
    [stop addTarget:self action:@selector(endSession) forControlEvents:UIControlEventTouchUpInside];
    stop.translatesAutoresizingMaskIntoConstraints = NO;
    _stop = stop;
    [controller.view addSubview:stop];
    [NSLayoutConstraint activateConstraints:@[
        [stop.centerXAnchor constraintEqualToAnchor:controller.view.centerXAnchor],
        [stop.bottomAnchor constraintEqualToAnchor:controller.view.safeAreaLayoutGuide.bottomAnchor]
    ]];
    self.window.rootViewController = controller;
    [self.window makeKeyAndVisible];
    ++gHostIdentity;
    ludus::mobile::ReportShell();
    _session.Start(ludus::mobile::MOBILE_BOOT_MODE);
    _generation = _session.AttachSurface();
    if (_session.GetSnapshot().IsReady == true)
    {
        _graphics = [[LudusMetalFixture alloc] initWithLayer:(CAMetalLayer*)view.layer
                                                  generation:_generation
                                                      report:ReportGraphics];
    }
    _session.Drain(ReportEvent);
    _displayLink = [CADisplayLink displayLinkWithTarget:self selector:@selector(frame:)];
    _displayLink.paused = YES;
    [_displayLink addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
}
- (void)frame:(CADisplayLink*)link
{
    (void)link;
    _session.Advance(ludus::foundation::time::Now());
    if (_session.CanTick() == true)
    {
        [_graphics draw];
    }
    _session.Drain(ReportEvent);
}
- (void)updateState:(State)state
{
    _session.SetState(state);
    _session.Drain(ReportEvent);
    _displayLink.paused = _session.CanTick() == false;
}
- (void)sceneWillEnterForeground:(UIScene*)scene
{
    (void)scene;
    [self updateState:State::Inactive];
}
- (void)sceneDidBecomeActive:(UIScene*)scene
{
    (void)scene;
    [self updateState:State::Active];
}
- (void)sceneWillResignActive:(UIScene*)scene
{
    (void)scene;
    [self updateState:State::Inactive];
}
- (void)sceneDidEnterBackground:(UIScene*)scene
{
    (void)scene;
    [self updateState:State::Background];
    [_graphics suspend];
}
- (void)endSession
{
    [_displayLink invalidate];
    _displayLink = nil;
    [_graphics retire];
    _graphics = nil;
    (void)_session.RetireSurface(_generation);
    [self updateState:State::Terminating];
    [_stop setTitle:@"Ludus M1 · Session ended" forState:UIControlStateNormal];
    _stop.enabled = NO;
}
- (void)sceneDidDisconnect:(UIScene*)scene
{
    (void)scene;
    [self endSession];
    self.window = nil;
}
@end

@interface LudusAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation LudusAppDelegate
- (void)applicationWillTerminate:(UIApplication*)application
{
    for (UIScene* scene in application.connectedScenes)
    {
        [(LudusSceneDelegate*)scene.delegate endSession];
    }
}
@end

int main(int argumentCount, char* arguments[])
{
    @autoreleasepool
    {
        return UIApplicationMain(argumentCount, arguments, nil, NSStringFromClass(LudusAppDelegate.class));
    }
}
