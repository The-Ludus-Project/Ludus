#include "../host_mode.hpp"

#include "../host_record.hpp"

#include "metal_fixture.h"

#if LUDUS_MOBILE_PLAYABLE
#    include "../play_session.hpp"
#    import <AVFoundation/AVFoundation.h>
#    import <Metal/Metal.h>
#    include <mach/mach.h>
#    include <string_view>
#endif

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
#if LUDUS_MOBILE_PLAYABLE
using namespace ludus::mobile;
using ludus::foundation::uint32;
using ludus::input::ContactKind;
using ludus::input::TouchPhase;
PlaySession gPlay{WritePlayRecord, GetBuildStudy()};

bool OpenApplePlay() noexcept
{
    NSFileManager* manager = NSFileManager.defaultManager;
    NSError* errorOrNull = nil;
    NSURL* saves = [manager URLForDirectory:NSApplicationSupportDirectory
                                   inDomain:NSUserDomainMask
                          appropriateForURL:nil
                                     create:YES
                                      error:&errorOrNull];
    NSURL* cache = [manager URLForDirectory:NSCachesDirectory
                                   inDomain:NSUserDomainMask
                          appropriateForURL:nil
                                     create:YES
                                      error:&errorOrNull];
    filesystem::ProviderHandle package;
    const char* bundleOrNull = NSBundle.mainBundle.resourceURL.fileSystemRepresentation;
    if (saves == nil || cache == nil || bundleOrNull == nullptr ||
        filesystem::CreateDirectoryProvider(bundleOrNull, package).Succeeded() == false)
    {
        WritePlayRecord({"roots-error", 0, 0, 0, 0, ludus::foundation::time::Now().Nanoseconds});
        return false;
    }
    return gPlay.Open(
        package,
        { .SaveDirectory = saves.fileSystemRepresentation, .CacheDirectory = cache.fileSystemRepresentation });
}

void UpdateApplePlayGeometry(UIView* view, uint64 surface) noexcept
{
    const CAMetalLayer* layer = (CAMetalLayer*)view.layer;
    const UIEdgeInsets insets = view.safeAreaInsets;
    const CGFloat scale = layer.contentsScale;
    gPlay.SetGeometry({static_cast<float32>(layer.drawableSize.width),
                       static_cast<float32>(layer.drawableSize.height),
                       static_cast<float32>(scale),
                       static_cast<float32>(insets.left * scale),
                       static_cast<float32>(insets.top * scale),
                       static_cast<float32>(insets.right * scale),
                       static_cast<float32>(insets.bottom * scale),
                       surface});
}
#endif

void ReportGraphics(const ludus::graphics::rhi::mobile::GraphicsEvent& event) noexcept
{
#if LUDUS_MOBILE_PLAYABLE
    if (std::string_view{event.Name} == "play-submit")
    {
        gPlay.ReportSubmission(event.First);
        return;
    }
#endif
    ludus::mobile::WriteGraphicsRecord(event, gHostIdentity);
}
#if LUDUS_MOBILE_PLAYABLE
void SampleAppleProfile(UIView* view, uint64 generation) noexcept
{
    const UIScreen* screen = view.window.windowScene.screen;
    const CGSize pixels = screen.nativeBounds.size;
    constexpr CGFloat BRIGHTNESS_PARTS_PER_THOUSAND = 1000;
    ReportGraphics({"screen",
                    generation,
                    0,
                    "Native bounds, brightness per thousand, low power",
                    static_cast<uint64>(pixels.width),
                    static_cast<uint64>(pixels.height),
                    static_cast<uint64>(screen.brightness * BRIGHTNESS_PARTS_PER_THOUSAND),
                    NSProcessInfo.processInfo.lowPowerModeEnabled == YES ? 1ULL : 0ULL});

    task_vm_info_data_t memory{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&memory), &count) != KERN_SUCCESS ||
        count < TASK_VM_INFO_REV1_COUNT)
    {
        ReportGraphics({"memory-unavailable", generation, 0, "Capture the app footprint with Instruments."});
        return;
    }
    const CAMetalLayer* layer = (CAMetalLayer*)view.layer;
    ReportGraphics({"memory",
                    generation,
                    0,
                    "Resident, peak resident, footprint, Metal allocated bytes",
                    memory.resident_size,
                    memory.resident_size_peak,
                    memory.phys_footprint,
                    layer.device.currentAllocatedSize});
}
#endif
} // namespace

@interface LudusDrawableView : UIView
#if LUDUS_MOBILE_PLAYABLE
@property(nonatomic) uint64 inputSurface;
#endif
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
    const CGFloat scale = self.traitCollection.displayScale *
                          ([NSUserDefaults.standardUserDefaults boolForKey:@"LudusHalfExtent"] == YES ? 0.5 : 1);
    const CGSize size = self.bounds.size;
    layer.contentsScale = scale;
    layer.drawableSize = CGSizeMake(size.width * scale, size.height * scale);
}

#if LUDUS_MOBILE_PLAYABLE
// Thanks to Apple's UITouch reference for the per-touch identity and location
// contract. UIKit delivers these callbacks on the same thread as the tick loop.
// https://developer.apple.com/documentation/uikit/uitouch
- (void)ingestTouches:(NSSet<UITouch*>*)touches phase:(TouchPhase)phase
{
    if (self.inputSurface == 0)
    {
        return;
    }
    [self layoutIfNeeded];
    UpdateApplePlayGeometry(self, self.inputSurface);
    const CGFloat scale = self.layer.contentsScale;
    for (UITouch* touch in touches)
    {
        const uint64 key = reinterpret_cast<uint64>(touch);
        if (touch.type != UITouchTypeDirect && touch.type != UITouchTypePencil)
        {
            WritePlayRecord({"ignored-pointer",
                             gPlay.GetGeneration(),
                             0,
                             key,
                             0,
                             ludus::foundation::time::Now().Nanoseconds,
                             {},
                             0,
                             static_cast<uint32>(touch.type)});
            continue;
        }
        const CGPoint points = [touch locationInView:self];
        const TouchPosition positionPixel{static_cast<float32>(points.x * scale),
                                          static_cast<float32>(points.y * scale)};
        const uint64 timeNanoseconds =
            static_cast<uint64>(touch.timestamp * ludus::foundation::time::NANOSECONDS_PER_SECOND);
        const ludus::input::TouchRecord record
        {
            .Source = ludus::input::RecordSource::Native,
            .Phase = phase,
            .Kind = touch.type == UITouchTypePencil ? ContactKind::Stylus : ContactKind::Finger,
            .NativeContactKey = key,
            .PositionPixel = positionPixel,
            .HasNativeTime = timeNanoseconds != 0,
            .NativeTimeNanoseconds = timeNanoseconds,
        };
        gPlay.Ingest(record);
    }
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
    (void)event;
    [self ingestTouches:touches phase:TouchPhase::Began];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
    (void)event;
    [self ingestTouches:touches phase:TouchPhase::Moved];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
    (void)event;
    [self ingestTouches:touches phase:TouchPhase::Ended];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event
{
    (void)event;
    [self ingestTouches:touches phase:TouchPhase::Cancelled];
}
#endif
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
#if LUDUS_MOBILE_PLAYABLE
    LudusDrawableView* _drawableView;
    UILabel* _instruction;
    std::string_view _caption;
    uint64 _profileStart;
    uint64 _lastProfileSample;
    bool mHasAudioSession;
    bool mIsInterrupted;
#endif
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
#if LUDUS_MOBILE_PLAYABLE
    view.multipleTouchEnabled = YES;
    _drawableView = view;
#endif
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
#if LUDUS_MOBILE_PLAYABLE
        if (gPlay.IsReady() == true || OpenApplePlay() == true)
        {
            _stop.hidden = YES;
            _instruction = [[UILabel alloc] init];
            _instruction.textColor = UIColor.whiteColor;
            _instruction.textAlignment = NSTextAlignmentCenter;
            _instruction.adjustsFontSizeToFitWidth = YES;
            _instruction.translatesAutoresizingMaskIntoConstraints = NO;
            [view addSubview:_instruction];
            UILayoutGuide* safe = view.safeAreaLayoutGuide;
            [NSLayoutConstraint activateConstraints:@[
                [_instruction.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
                [_instruction.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
                [_instruction.topAnchor constraintEqualToAnchor:safe.topAnchor]
            ]];
            NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
            [center addObserver:self
                       selector:@selector(handleAudio:)
                           name:AVAudioSessionInterruptionNotification
                         object:nil];
            [center addObserver:self
                       selector:@selector(handleAudio:)
                           name:AVAudioSessionRouteChangeNotification
                         object:nil];
            [center addObserver:self
                       selector:@selector(handleAudio:)
                           name:AVAudioSessionMediaServicesWereResetNotification
                         object:nil];
            [center addObserver:self
                       selector:@selector(handlePressure:)
                           name:UIApplicationDidReceiveMemoryWarningNotification
                         object:nil];
        }
        else
        {
            [_stop setTitle:@"Rebuild and reinstall the M3 bundle" forState:UIControlStateNormal];
        }
#endif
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
#if LUDUS_MOBILE_PLAYABLE
    const uint64 previousTick = _session.GetSnapshot().Ticks;
#endif
    _session.Advance(ludus::foundation::time::Now());
    if (_session.CanTick() == true)
    {
#if LUDUS_MOBILE_PLAYABLE
        const uint64 beginFrame = ludus::foundation::time::Now().Nanoseconds;
        UpdateApplePlayGeometry(_drawableView, _generation);
        gPlay.Advance(_session.GetSnapshot().Ticks - previousTick);
        const std::string_view caption = gPlay.GetCaption();
        if (_caption != caption)
        {
            _caption = caption;
            _instruction.text = [[NSString alloc] initWithBytes:caption.data()
                                                         length:caption.size()
                                                       encoding:NSUTF8StringEncoding];
        }
        [_graphics draw:&gPlay.BuildFrame()];
        if ([NSUserDefaults.standardUserDefaults boolForKey:@"LudusQualify"] == YES)
        {
            const NSProcessInfo* process = NSProcessInfo.processInfo;
            ReportGraphics({"cpu",
                            _generation,
                            0,
                            "UIKit",
                            beginFrame,
                            ludus::foundation::time::Now().Nanoseconds - beginFrame,
                            static_cast<uint64>(process.thermalState),
                            _session.GetSnapshot().Ticks});
            if (_profileStart == 0)
            {
                _profileStart = beginFrame;
            }
            constexpr uint64 SECOND = ludus::foundation::time::NANOSECONDS_PER_SECOND;
            if (_lastProfileSample == 0 || beginFrame - _lastProfileSample >= SECOND)
            {
                _lastProfileSample = beginFrame;
                SampleAppleProfile(_drawableView, _generation);
                const NSInteger limit = [NSUserDefaults.standardUserDefaults integerForKey:@"LudusQualifySeconds"];
                if (limit > 0 && (beginFrame - _profileStart) / SECOND >= static_cast<uint64>(limit))
                {
                    [self endSession];
                }
            }
        }
#else
        [_graphics draw:nullptr];
#endif
    }
    _session.Drain(ReportEvent);
}
#if LUDUS_MOBILE_PLAYABLE
- (void)handlePressure:(NSNotification*)notification
{
    (void)notification;
    gPlay.RaiseMemoryPressure(MemoryPressure::Warning);
}
- (void)activateAudio
{
    if (_session.CanTick() == false || mIsInterrupted == true || mHasAudioSession == true || gPlay.IsReady() == false)
    {
        return;
    }
    AVAudioSession* audio = AVAudioSession.sharedInstance;
    NSError* errorOrNull = nil;
    // Thanks to Apple, Audio Session Programming Guide, Table B-1, and AVAudioSession, mixWithOthers.
    // Playback follows media volume in Silent Mode. Keep mixing with other apps while the game is active.
    // https://developer.apple.com/library/archive/documentation/Audio/Conceptual/AudioSessionProgrammingGuide/AudioSessionCategoriesandModes/AudioSessionCategoriesandModes.html
    // https://developer.apple.com/documentation/avfaudio/avaudiosession/categoryoptions-swift.struct/mixwithothers
    mHasAudioSession = [audio setCategory:AVAudioSessionCategoryPlayback
                              withOptions:AVAudioSessionCategoryOptionMixWithOthers
                                    error:&errorOrNull] == YES &&
                       [audio setActive:YES error:&errorOrNull] == YES;
    if (mHasAudioSession == false)
    {
        WritePlayRecord({"audio-session-error",
                         gPlay.GetGeneration(),
                         0,
                         0,
                         static_cast<uint64>(errorOrNull.code),
                         ludus::foundation::time::Now().Nanoseconds});
    }
    gPlay.SetAudioPermission(mHasAudioSession);
}
- (void)handleAudio:(NSNotification*)notification
{
    // Route notifications can arrive off the UIKit owner thread.
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self->_session.GetSnapshot().Application == State::Terminating)
      {
          return;
      }
      if ([notification.name isEqualToString:AVAudioSessionInterruptionNotification] == YES)
      {
          const NSUInteger type = [notification.userInfo[AVAudioSessionInterruptionTypeKey] unsignedIntegerValue];
          if (type == AVAudioSessionInterruptionTypeBegan)
          {
              self->mIsInterrupted = true;
              self->mHasAudioSession = false;
              gPlay.SetAudioPermission(false);
              return;
          }
          self->mIsInterrupted = false;
          const NSUInteger options = [notification.userInfo[AVAudioSessionInterruptionOptionKey] unsignedIntegerValue];
          if ((options & AVAudioSessionInterruptionOptionShouldResume) != 0)
          {
              [self activateAudio];
          }
      }
      else if ([notification.name isEqualToString:AVAudioSessionMediaServicesWereResetNotification] == YES)
      {
          gPlay.SetAudioPermission(false);
          self->mHasAudioSession = false;
          [self activateAudio];
      }
      else
      {
          const NSUInteger reason = [notification.userInfo[AVAudioSessionRouteChangeReasonKey] unsignedIntegerValue];
          if (reason != AVAudioSessionRouteChangeReasonCategoryChange)
          {
              gPlay.SetAudioPermission(self->mHasAudioSession, true);
          }
      }
    });
}
#endif
- (void)updateState:(State)state
{
#if LUDUS_MOBILE_PLAYABLE
    if (state != State::Active)
    {
        _drawableView.inputSurface = 0;
        if (_session.GetSnapshot().Application == State::Active)
        {
            gPlay.Suspend();
            if (mHasAudioSession == true)
            {
                [AVAudioSession.sharedInstance setActive:NO error:nil];
                mHasAudioSession = false;
            }
        }
    }
#endif
    _session.SetState(state);
#if LUDUS_MOBILE_PLAYABLE
    if (_session.CanTick() == true && gPlay.IsReady() == true)
    {
        _drawableView.inputSurface = _generation;
        [self activateAudio];
    }
#endif
    _session.Drain(ReportEvent);
    _displayLink.paused = _session.CanTick() == false;
    if ([NSUserDefaults.standardUserDefaults boolForKey:@"LudusQualify"] == YES)
    {
        UIApplication.sharedApplication.idleTimerDisabled = _session.CanTick();
    }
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
    if (_displayLink == nil)
    {
        return;
    }
#if LUDUS_MOBILE_PLAYABLE
    [NSNotificationCenter.defaultCenter removeObserver:self];
#endif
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
