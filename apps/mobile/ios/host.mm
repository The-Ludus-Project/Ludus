#include "../host_mode.hpp"

#include "../host_record.hpp"

#import <QuartzCore/CADisplayLink.h>
#import <UIKit/UIKit.h>

// Thanks to Apple, “Managing your app's life cycle”, for scene-scoped callbacks.
// https://developer.apple.com/documentation/uikit/managing-your-app-s-life-cycle
namespace
{
using ludus::mobile::ReportEvent;
using ludus::mobile::Session;
using ludus::mobile::State;
} // namespace

@interface LudusSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow* window;
- (void)endSession;
@end

@implementation LudusSceneDelegate {
    Session _session;
    CADisplayLink* _displayLink;
    ludus::foundation::uint64 _generation;
    UIButton* _stop;
}
- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options
{
    (void)session;
    (void)options;
    UIWindowScene* windowScene = (UIWindowScene*)scene;
    self.window = [[UIWindow alloc] initWithWindowScene:windowScene];
    UIViewController* controller = [[UIViewController alloc] init];
    controller.view.backgroundColor = UIColor.systemBackgroundColor;
    UIButton* stop = [UIButton buttonWithType:UIButtonTypeSystem];
    [stop setTitle:@"Ludus M1 · End session" forState:UIControlStateNormal];
    [stop addTarget:self action:@selector(endSession) forControlEvents:UIControlEventTouchUpInside];
    stop.translatesAutoresizingMaskIntoConstraints = NO;
    _stop = stop;
    [controller.view addSubview:stop];
    [NSLayoutConstraint activateConstraints:@[
        [stop.centerXAnchor constraintEqualToAnchor:controller.view.centerXAnchor],
        [stop.centerYAnchor constraintEqualToAnchor:controller.view.centerYAnchor]
    ]];
    self.window.rootViewController = controller;
    [self.window makeKeyAndVisible];
    ludus::mobile::ReportShell();
    _session.Start(ludus::mobile::MOBILE_BOOT_MODE);
    _generation = _session.AttachSurface();
    _session.Drain(ReportEvent);
    _displayLink = [CADisplayLink displayLinkWithTarget:self selector:@selector(frame:)];
    _displayLink.paused = YES;
    [_displayLink addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
}
- (void)frame:(CADisplayLink*)link
{
    (void)link;
    _session.Advance(ludus::foundation::time::Now());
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
}
- (void)endSession
{
    [_displayLink invalidate];
    _displayLink = nil;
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
