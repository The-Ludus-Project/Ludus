#include "../device_frame.h"
#include "../device_player.h"

#include "launch_record.h"

#include "host_time.hpp"

#include <ludus/foundation/base/version.hpp>
#include <ludus/foundation/time/time.hpp>

#include "session.hpp"

#import <QuartzCore/CADisplayLink.h>
#import <QuartzCore/CAMetalLayer.h>
#import <UIKit/UIKit.h>

#include <new>
#include <string_view>
#include <unistd.h>

// Thanks to Apple, "Managing your app's life cycle", for scene-scoped callbacks. The lifecycle follows
// apps/mobile/ios/host.mm and shares its session.
// https://developer.apple.com/documentation/uikit/managing-your-app-s-life-cycle
namespace
{
using namespace ludus;
using namespace ludus::device_player;
using foundation::uint32;
using foundation::uint64;
using input::ContactKind;
using input::TouchPhase;
using mobile::State;
using mobile::WriteLaunchRecord;

/// The staged package, and the identity `mobile-deploy --demo` bound to this app.
NSString* const DEMO_DIRECTORY = @"demo";
NSString* const DEMO_IDENTITY_KEY = @"LudusDemoIdentity";
/// The record the deployment job reads (scripts/python/mobile_deploy.py, DEFAULT_RECORD).
NSString* const RECORD_NAME = @"ludus-m1.log";
constexpr NSUInteger MAX_RECORD_BYTES = 1024UL * 1024;
/// Set by `mobile-deploy --save-frame`: save the captured view's first image for a comparison with the Mac.
NSString* const EXPORT_VARIABLE = @"LUDUS_DEMO_EXPORT_FRAME";
constexpr CGFloat CONTROL_MARGIN = 20;
constexpr CGFloat MESSAGE_WIDTH_FRACTION = 0.8;

NSString* MakeString(std::string_view text) noexcept
{
    NSString* valueOrNull = [[NSString alloc] initWithBytes:text.data()
                                                     length:text.size()
                                                   encoding:NSUTF8StringEncoding];
    return valueOrNull == nil ? @"" : valueOrNull;
}

void RecordSessionEvent(const mobile::Event& event) noexcept
{
    WriteLaunchRecord([NSString stringWithFormat:@"LudusDemo event=%s pid=%d ms=%llu generation=%llu ticks=%llu\n",
                                                 event.Name,
                                                 getpid(),
                                                 mobile::ReadWallMilliseconds(),
                                                 event.AtEvent.Generation,
                                                 event.AtEvent.Ticks]);
}

/// Load on a worker: hashing and decoding a large World must not block UIKit.
struct LoadedPackage final
{
    foundation::core::UniquePtr<DevicePackage> PackageOrNull;
    PackageProblem Problem;
};

void LoadBundledPackage(LoadedPackage& outLoaded) noexcept
{
    NSURL* directory = [NSBundle.mainBundle.resourceURL URLByAppendingPathComponent:DEMO_DIRECTORY isDirectory:YES];
    id identityOrNull = NSBundle.mainBundle.infoDictionary[DEMO_IDENTITY_KEY];
    NSString* identity = [identityOrNull isKindOfClass:NSString.class] == YES ? (NSString*)identityOrNull : @"";
    const NSOperatingSystemVersion version = NSProcessInfo.processInfo.operatingSystemVersion;
#if TARGET_OS_SIMULATOR
    // The Simulator refuses libraries built for a device, so it compiles the package's source like a Mac does.
    constexpr ShaderSource SHADERS = ShaderSource::RuntimeSource;
#else
    constexpr ShaderSource SHADERS = ShaderSource::DeviceLibraries;
#endif
    const PackageHost host
    {
        .OsMajor = static_cast<uint32>(version.majorVersion),
        .OsMinor = static_cast<uint32>(version.minorVersion),
        .Shaders = SHADERS,
        .ExpectedIdentity = identity.UTF8String,
    };
    DevicePackage* packageOrNull = new (std::nothrow) DevicePackage;
    foundation::core::UniquePtr<DevicePackage> package{packageOrNull};
    if (package.Get() == nullptr)
    {
        outLoaded.Problem.Status = PackageStatus::OutOfMemory;
        return;
    }
    if (package->Load(directory.fileSystemRepresentation, host, outLoaded.Problem) == true)
    {
        outLoaded.PackageOrNull = foundation::Move(package);
    }
}
} // namespace

@interface LudusDemoView : UIView
@property(nonatomic) uint64 inputGeneration;
@property(nonatomic) DevicePlayer* playerOrNull;
@end

@implementation LudusDemoView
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

// Thanks to Apple's UITouch reference for the per-touch identity and location contract. UIKit delivers these callbacks
// on the same thread as the display link.
// https://developer.apple.com/documentation/uikit/uitouch
- (void)ingest:(NSSet<UITouch*>*)touches phase:(TouchPhase)phase
{
    if (self.inputGeneration == 0 || self.playerOrNull == nullptr)
    {
        return;
    }
    const CGFloat scale = self.layer.contentsScale;
    for (UITouch* touch in touches)
    {
        if (touch.type != UITouchTypeDirect && touch.type != UITouchTypePencil)
        {
            continue;
        }
        const CGPoint location = [touch preciseLocationInView:self];
        self.playerOrNull->Ingest(
        {
            .Source = input::RecordSource::Native,
            .Phase = phase,
            .Kind = touch.type == UITouchTypePencil ? ContactKind::Stylus : ContactKind::Finger,
            .NativeContactKey = reinterpret_cast<uint64>(touch),
            .SurfaceGeneration = self.inputGeneration,
            .PositionPixel = {static_cast<foundation::float32>(location.x * scale),
                              static_cast<foundation::float32>(location.y * scale)},
            .HasNativeTime = true,
            .NativeTimeNanoseconds = static_cast<uint64>(
                touch.timestamp * static_cast<NSTimeInterval>(foundation::time::NANOSECONDS_PER_SECOND)),
        });
    }
}
- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
    (void)event;
    [self ingest:touches phase:TouchPhase::Began];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
    (void)event;
    [self ingest:touches phase:TouchPhase::Moved];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
    (void)event;
    [self ingest:touches phase:TouchPhase::Ended];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
    (void)event;
    [self ingest:touches phase:TouchPhase::Cancelled];
}
@end

@interface LudusDemoSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(strong, nonatomic) UIWindow* window;
- (void)endSession;
@end

@implementation LudusDemoSceneDelegate {
    mobile::Session mSession;
    DevicePlayer mPlayer;
    LudusDemoView* mView;
    UILabel* mMessage;
    UIButton* mAction;
    CADisplayLink* mDisplayLink;
    uint64 mGeneration;
    CGSize mLastSize;
    bool mHasLoaded;
    bool mHasOpened;
    bool mHasReportedFirstFrame;
    bool mHasReportedProblem;
    bool mWasAtCapturedView;
}

- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options
{
    (void)session;
    (void)options;
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene*)scene];
    UIViewController* controller = [[UIViewController alloc] init];
    mView = [[LudusDemoView alloc] init];
    mView.multipleTouchEnabled = YES;
    mView.backgroundColor = UIColor.blackColor;
    controller.view = mView;
    [self addControls];
    self.window.rootViewController = controller;
    [self.window makeKeyAndVisible];
    mobile::OpenLaunchRecord(RECORD_NAME, MAX_RECORD_BYTES);
    mobile::WriteDeploymentLaunch();
    mWasAtCapturedView = true;
    mSession.Start(mobile::BootMode::Normal);
    mGeneration = mSession.AttachSurface();
    mSession.Drain(RecordSessionEvent);
    mDisplayLink = [CADisplayLink displayLinkWithTarget:self selector:@selector(frame:)];
    mDisplayLink.paused = YES;
    [mDisplayLink addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    [self loadPackage];
}

- (void)addControls
{
    mMessage = [[UILabel alloc] init];
    mMessage.textColor = UIColor.whiteColor;
    mMessage.font = [UIFont preferredFontForTextStyle:UIFontTextStyleTitle3];
    mMessage.adjustsFontForContentSizeCategory = YES;
    mMessage.numberOfLines = 0;
    mMessage.textAlignment = NSTextAlignmentCenter;
    mMessage.text = @"Checking the demo…";
    mAction = [UIButton buttonWithConfiguration:UIButtonConfiguration.borderedProminentButtonConfiguration
                                  primaryAction:nil];
    [mAction addTarget:self action:@selector(runAction) forControlEvents:UIControlEventTouchUpInside];
    mAction.hidden = YES;
    for (UIView* control in @[ mMessage, mAction ])
    {
        control.translatesAutoresizingMaskIntoConstraints = NO;
        [mView addSubview:control];
    }
    UILayoutGuide* safe = mView.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [mMessage.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
        [mMessage.centerYAnchor constraintEqualToAnchor:safe.centerYAnchor],
        [mMessage.widthAnchor constraintLessThanOrEqualToAnchor:safe.widthAnchor multiplier:MESSAGE_WIDTH_FRACTION],
        [mAction.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-CONTROL_MARGIN],
        [mAction.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-CONTROL_MARGIN]
    ]];
}

- (void)loadPackage
{
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      LoadedPackage* loadedOrNull = new (std::nothrow) LoadedPackage;
      if (loadedOrNull != nullptr)
      {
          LoadBundledPackage(*loadedOrNull);
      }
      dispatch_async(dispatch_get_main_queue(), ^{
        LoadedPackage* resultOrNull = loadedOrNull;
        const foundation::core::UniquePtr<LoadedPackage> result{resultOrNull};
        [self acceptPackage:result.Get()];
      });
    });
}

- (void)acceptPackage:(LoadedPackage*)loadedOrNull
{
    if (mDisplayLink == nil)
    {
        return;
    }
    mHasLoaded = true;
    if (loadedOrNull != nullptr && loadedOrNull->PackageOrNull.Get() != nullptr)
    {
        mPlayer.Adopt(foundation::Move(loadedOrNull->PackageOrNull));
        const DevicePackage& package = *mPlayer.GetPackageOrNull();
        WriteLaunchRecord([NSString stringWithFormat:@"LudusDemo event=admitted pid=%d demo=%@ graph=%@\n",
                                                     getpid(),
                                                     MakeString(package.GetIdentity()),
                                                     MakeString(package.GetGeneration())]);
        mMessage.text = @"Preparing the demo…";
    }
    else
    {
        PackageProblem problem;
        problem.Status = PackageStatus::OutOfMemory;
        mPlayer.Reject(loadedOrNull == nullptr ? foundation::Move(problem) : foundation::Move(loadedOrNull->Problem));
    }
    [self showState];
}

/// Create the GPU device for the current view once the app may draw.
- (bool)openPlayer
{
    CAMetalLayer* layer = (CAMetalLayer*)mView.layer;
    [mView layoutIfNeeded];
    platform::NativeWindowInfo window;
    window.System = platform::WindowSystem::UIKit;
    window.MetalLayerOrNull = (__bridge void*)layer;
    window.Width = static_cast<uint32>(layer.drawableSize.width);
    window.Height = static_cast<uint32>(layer.drawableSize.height);
    window.Scale = static_cast<foundation::float32>(layer.contentsScale);
    mHasOpened = true;
    mHasReportedFirstFrame = false;
    mHasReportedProblem = false;
    return mPlayer.Open(window);
}

- (void)frame:(CADisplayLink*)link
{
    (void)link;
    mSession.Advance(foundation::time::Now());
    mSession.Drain(RecordSessionEvent);
    if (mSession.CanTick() == false || mHasLoaded == false)
    {
        return;
    }
    if (mHasOpened == false && mPlayer.GetState() == PlayerState::Preparing && [self openPlayer] == false)
    {
        [self showState];
        return;
    }
    const CGSize size = ((CAMetalLayer*)mView.layer).drawableSize;
    if (CGSizeEqualToSize(size, mLastSize) == false)
    {
        mLastSize = size;
        WriteLaunchRecord([NSString stringWithFormat:@"LudusDemo event=drawable pid=%d width=%.0f height=%.0f\n",
                                                     getpid(),
                                                     size.width,
                                                     size.height]);
    }
    static_cast<void>(mPlayer.Advance(static_cast<uint32>(size.width), static_cast<uint32>(size.height)));
    if (mPlayer.GetState() == PlayerState::Running && mHasReportedFirstFrame == false)
    {
        mHasReportedFirstFrame = true;
        [self reportFirstFrame:size];
    }
    if (mPlayer.IsAtCapturedView() != mWasAtCapturedView)
    {
        mWasAtCapturedView = mPlayer.IsAtCapturedView();
        WriteLaunchRecord([NSString stringWithFormat:@"LudusDemo event=%s pid=%d\n",
                                                     mWasAtCapturedView == true ? "view-captured" : "view-moved",
                                                     getpid()]);
    }
    [self showState];
}

/// The first frame whose GPU work completed, with the identities the deployment job and the evidence compare.
- (void)reportFirstFrame:(CGSize)size
{
    const DevicePackage& package = *mPlayer.GetPackageOrNull();
    WriteLaunchRecord(
        [NSString stringWithFormat:
                      @"LudusM2 event=first-present pid=%d ms=%llu demo=%@ graph=%@ width=%.0f height=%.0f build=%s\n",
                      getpid(),
                      mobile::ReadWallMilliseconds(),
                      MakeString(package.GetIdentity()),
                      MakeString(package.GetGeneration()),
                      size.width,
                      size.height,
                      foundation::git_revision().data()]);
    if (NSProcessInfo.processInfo.environment[EXPORT_VARIABLE] != nil)
    {
        [self exportFrame];
    }
}

- (void)exportFrame
{
    DeviceFrame frame;
    if (mPlayer.IsAtCapturedView() == false || mPlayer.ReadFrame(frame) == false)
    {
        WriteLaunchRecord(@"LudusDemo event=export-failed\n");
        return;
    }
    const DevicePackage& package = *mPlayer.GetPackageOrNull();
    NSURL* documents =
        [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    const bool isWritten = WriteDeviceFrame(documents.fileSystemRepresentation, package, frame);
    WriteLaunchRecord([NSString stringWithFormat:@"LudusDemo event=%s pid=%d width=%u height=%u\n",
                                                 isWritten == true ? "exported" : "export-failed",
                                                 getpid(),
                                                 frame.Width,
                                                 frame.Height]);
}

- (void)showState
{
    const PlayerState state = mPlayer.GetState();
    const bool hasProblem = state == PlayerState::Rejected || state == PlayerState::Failed;
    if (hasProblem == true)
    {
        mMessage.text = MakeString(mPlayer.GetProblem());
        if (mHasReportedProblem == false)
        {
            mHasReportedProblem = true;
            const std::string_view status = state == PlayerState::Rejected
                                                ? DescribePackageStatus(mPlayer.GetPackageStatus())
                                                : std::string_view{"graphics-failed"};
            WriteLaunchRecord([NSString stringWithFormat:@"LudusDemo event=stopped pid=%d status=%@ detail=%@\n",
                                                         getpid(),
                                                         MakeString(status),
                                                         mMessage.text]);
        }
    }
    mMessage.hidden = state == PlayerState::Running;
    // A rejected package cannot improve on this device. A stopped GPU can: open the retained package again.
    mAction.hidden = state != PlayerState::Failed && mPlayer.IsAtCapturedView() == true;
    [mAction setTitle:state == PlayerState::Failed ? @"Try Again" : @"Reset View" forState:UIControlStateNormal];
}

- (void)runAction
{
    if (mPlayer.GetState() == PlayerState::Failed)
    {
        mMessage.text = @"Preparing the demo…";
        static_cast<void>([self openPlayer]);
    }
    else
    {
        mPlayer.ResetView();
    }
    [self showState];
}

- (void)updateState:(State)state
{
    mSession.SetState(state);
    const bool canTick = mSession.CanTick();
    const uint64 inputGeneration = canTick == true ? mGeneration : 0;
    if (mView.inputGeneration != inputGeneration)
    {
        // Each activation starts with no held contacts, so a gesture cut off by the system never resumes.
        mView.inputGeneration = inputGeneration;
        mPlayer.SetInputGeneration(inputGeneration);
    }
    mView.playerOrNull = &mPlayer;
    mDisplayLink.paused = canTick == false;
    mSession.Drain(RecordSessionEvent);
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
    // iOS ends an app that submits GPU work in the background, so finish the last frame now.
    mPlayer.Suspend();
}

- (void)endSession
{
    if (mDisplayLink == nil)
    {
        return;
    }
    [mDisplayLink invalidate];
    mDisplayLink = nil;
    [self updateState:State::Inactive];
    mView.playerOrNull = nullptr;
    // The RHI borrows the view's layer, so release the device before UIKit releases the view.
    mPlayer.Close();
    (void)mSession.RetireSurface(mGeneration);
    mSession.SetState(State::Terminating);
    mSession.Drain(RecordSessionEvent);
    mobile::CloseLaunchRecord();
}
- (void)sceneDidDisconnect:(UIScene*)scene
{
    (void)scene;
    [self endSession];
    self.window = nil;
}
@end

@interface LudusDemoAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation LudusDemoAppDelegate
- (void)applicationWillTerminate:(UIApplication*)application
{
    for (UIScene* scene in application.connectedScenes)
    {
        [(LudusDemoSceneDelegate*)scene.delegate endSession];
    }
}
@end

int main(int argumentCount, char* arguments[])
{
    @autoreleasepool
    {
        return UIApplicationMain(argumentCount, arguments, nil, NSStringFromClass(LudusDemoAppDelegate.class));
    }
}
