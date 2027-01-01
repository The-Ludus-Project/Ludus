#include "../device_frame.h"
#include "../device_player.h"

#include "player_bridge.hpp"

#include "activity.hpp"
#include "launch_record.hpp"
#include "motion.hpp"

#include "host_time.hpp"

#include <ludus/foundation/base/version.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include "session.hpp"

#include <android/log.h>
#include <android/native_window.h>
#include <atomic>
#include <game-activity/native_app_glue/android_native_app_glue.h>
#include <new>
#include <string_view>

// Thanks to Google's "Get started with GameActivity" for the native_app_glue loop and command ownership. The lifecycle
// follows apps/mobile/android/host.cpp and shares its session, and the demo's states follow ios/host.mm.
// https://developer.android.com/games/agdk/game-activity/get-started
namespace
{
using namespace ludus;
using namespace ludus::device_player;
using foundation::int32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
using mobile::RecordLine;
using mobile::State;
using mobile::WriteLaunchRecord;

/// The record the deployment job reads (scripts/python/mobile_deploy_android.py, RECORD_NAME).
constexpr std::string_view RECORD_NAME = "ludus-player.log";
constexpr usize MAX_RECORD_BYTES = 1024UL * 1024;
constexpr uint32 RETAINED_ENGINE_LOGS = 3;
/// Short enough for a 120 Hz screen. The swapchain, not this wait, paces drawn frames.
constexpr int ACTIVE_WAIT_MILLISECONDS = 8;
constexpr int WAIT_FOR_COMMAND = -1;
constexpr std::string_view COPY_PROBLEM =
    "This device could not copy the demo out of the app. Free up storage and open the app again.";
constexpr std::string_view BRIDGE_PROBLEM =
    "The player's packaged code does not match its library. Build and deploy the player again.";

/// Copies, hashes and decodes the demo on a worker, because a large World must not block the lifecycle. It lives as
/// long as the process: a recreated Activity finds the same load still running, or finished.
class DemoLoader final
{
public:
    void Start(GameActivity& inoutActivity, const LaunchRequest& request) noexcept
    {
        if (mHasStarted == true)
        {
            return;
        }
        mHasStarted = true;
        mSystemMajor = request.SystemMajor;
        const bool hasIdentity = mIdentity.TryAppend(request.DemoIdentity.GetView()) == foundation::StringStatus::Ok;
        if (hasIdentity == false || mCopier.Connect(inoutActivity) == false ||
            mThread.Start(&runThread, this) != foundation::threading::ThreadStatus::Ok)
        {
            static_cast<void>(mProblem.Message.TryAppend(COPY_PROBLEM));
            mProblem.Status = PackageStatus::OutOfMemory;
            mIsComplete.store(true, std::memory_order_release);
        }
    }
    /// Hand a finished load to the player, once. @return Whether it did.
    [[nodiscard]] bool Deliver(DevicePlayer& inoutPlayer) noexcept
    {
        if (mHasDelivered == true || mIsComplete.load(std::memory_order_acquire) == false)
        {
            return false;
        }
        mHasDelivered = true;
        if (mThread.IsJoinable() == true)
        {
            static_cast<void>(mThread.Join());
        }
        if (mPackageOrNull.Get() != nullptr)
        {
            inoutPlayer.Adopt(foundation::Move(mPackageOrNull));
        }
        else
        {
            inoutPlayer.Reject(foundation::Move(mProblem));
        }
        return true;
    }
    [[nodiscard]] bool IsPending() const noexcept
    {
        return mHasStarted == true && mHasDelivered == false;
    }

private:
    static void runThread(void* contextOrNull) noexcept
    {
        DemoLoader& loader = *static_cast<DemoLoader*>(contextOrNull);
        loader.load(false);
        if (loader.mProblem.Status == PackageStatus::Damaged)
        {
            // The app still holds the demo it was deployed with, so replace the damaged private copy once.
            loader.load(true);
        }
        loader.mIsComplete.store(true, std::memory_order_release);
    }
    void load(bool shouldReplace) noexcept
    {
        mProblem.Status = PackageStatus::Ok;
        mProblem.Message.Clear();
        foundation::String directory;
        if (mCopier.Copy(shouldReplace, directory) == false)
        {
            mProblem.Status = PackageStatus::Missing;
            static_cast<void>(mProblem.Message.TryAppend(COPY_PROBLEM));
            return;
        }
        const PackageHost host
        {
            .Target = PackageTarget::AndroidVulkan,
            .OsMajor = mSystemMajor,
            .Shaders = ShaderSource::DevicePrograms,
            .ExpectedIdentity = mIdentity.GetView(),
        };
        DevicePackage* packageOrNull = new (std::nothrow) DevicePackage;
        foundation::core::UniquePtr<DevicePackage> package{packageOrNull};
        if (package.Get() == nullptr)
        {
            mProblem.Status = PackageStatus::OutOfMemory;
            return;
        }
        if (package->Load(directory.GetView(), host, mProblem) == true)
        {
            mPackageOrNull = foundation::Move(package);
        }
    }

    foundation::threading::Thread mThread;
    DemoCopier mCopier;
    foundation::String mIdentity;
    foundation::core::UniquePtr<DevicePackage> mPackageOrNull;
    PackageProblem mProblem;
    uint32 mSystemMajor = 0;
    std::atomic<bool> mIsComplete = false;
    bool mHasStarted = false;
    bool mHasDelivered = false;
};

// Only GameActivity's native thread owns these. A replacement Activity reattaches after its predecessor's destroy
// handshake has completed, and finds the admitted demo and the moved view.
mobile::Session gSession;
DevicePlayer gPlayer;
DemoLoader gLoader;
LaunchRequest gRequest;
bool hasReportedLaunch = false;
/// Never repeats within a process, because the player outlives an Activity.
uint64 gInputGeneration = 0;

void RecordSessionEvent(const mobile::Event& event) noexcept
{
    RecordLine line{"LudusDemo", event.Name};
    WriteLaunchRecord(line.Add("ms", mobile::ReadWallMilliseconds())
                          .Add("generation", event.AtEvent.Generation)
                          .Add("ticks", event.AtEvent.Ticks));
}

/// One Activity's window, input and controls.
class PlayerHost final
{
public:
    explicit PlayerHost(android_app& inoutApplication) noexcept : mApplication(inoutApplication) {}

    void Run() noexcept;
    void ApplyCommand(int32 command) noexcept;

private:
    void start() noexcept;
    void attachWindow() noexcept;
    void retireWindow() noexcept;
    void acceptMotion() noexcept;
    void advance() noexcept;
    void openPlayer(uint32 width, uint32 height) noexcept;
    void reportFirstFrame(uint32 width, uint32 height) noexcept;
    void exportFrame() noexcept;
    void restartInput() noexcept;
    void showState() noexcept;
    void runAction(PlayerAction action) noexcept;

    android_app& mApplication;
    PlayerBridge mBridge;
    mobile::ActivityStages mStages;
    ANativeWindow* mWindowOrNull = nullptr;
    uint64 mGeneration = 0;
    uint64 mInputGeneration = 0;
    uint32 mWidth = 0;
    uint32 mHeight = 0;
    std::string_view mShownMessage;
    PlayerAction mShownAction = PlayerAction::None;
    bool mHasBridge = false;
    bool mHasShownState = false;
    bool mHasOpened = false;
    bool mHasReportedFirstFrame = false;
    bool mHasReportedProblem = false;
    bool mWasAtCapturedView = true;
};

void HandleCommand(android_app* application, int32 command) noexcept
{
    static_cast<PlayerHost*>(application->userData)->ApplyCommand(command);
}

void PlayerHost::start() noexcept
{
    GameActivity& activity = *mApplication.activity;
    mHasBridge = mBridge.Attach(activity);
    if (hasReportedLaunch == true)
    {
        mWasAtCapturedView = gPlayer.IsAtCapturedView();
        return;
    }
    hasReportedLaunch = true;
    const std::string_view files =
        activity.internalDataPath == nullptr ? std::string_view{} : std::string_view{activity.internalDataPath};
    foundation::logging::LogConfig config;
    config.EnableConsole = false;
    config.Directory = files;
    config.RetainedSessions = RETAINED_ENGINE_LOGS;
    static_cast<void>(foundation::logging::LogSystem::Initialize(config));
    mobile::OpenLaunchRecord(files, RECORD_NAME, MAX_RECORD_BYTES);
    if (mHasBridge == false)
    {
        __android_log_print(ANDROID_LOG_ERROR,
                            "LudusPlayer",
                            "%.*s",
                            static_cast<int>(BRIDGE_PROBLEM.size()),
                            BRIDGE_PROBLEM.data());
        return;
    }
    mBridge.ReadLaunch(activity, gRequest);
    mobile::WriteDeploymentLaunch(gRequest.BuildIdentity.GetView(), gRequest.Launch.GetView());
    gLoader.Start(activity, gRequest);
}

void PlayerHost::restartInput() noexcept
{
    // Contacts from before an activation or a rotation mean other places now, so a cut-off gesture never resumes.
    mInputGeneration = gSession.CanTick() == true ? ++gInputGeneration : 0;
    gPlayer.SetInputGeneration(mInputGeneration);
}

void PlayerHost::attachWindow() noexcept
{
    retireWindow();
    if (mApplication.window != nullptr)
    {
        ANativeWindow_acquire(mApplication.window);
        mWindowOrNull = mApplication.window;
        mGeneration = gSession.AttachSurface();
    }
}

void PlayerHost::retireWindow() noexcept
{
    if (mWindowOrNull == nullptr)
    {
        return;
    }
    // Android frees the surface when this command returns, so release the device that presents to it first.
    gPlayer.Close();
    static_cast<void>(gSession.RetireSurface(mGeneration));
    ANativeWindow_release(mWindowOrNull);
    mWindowOrNull = nullptr;
    mGeneration = 0;
    mWidth = 0;
    mHeight = 0;
    mHasOpened = false;
}

void PlayerHost::ApplyCommand(int32 command) noexcept
{
    const bool wasTicking = gSession.CanTick();
    if (mobile::ApplyActivityCommand(command, mStages) == true)
    {
        const State state = mobile::GetActivityState(mStages);
        gSession.SetState(state);
        if (state != State::Active)
        {
            gPlayer.Suspend();
        }
    }
    else if (command == APP_CMD_INIT_WINDOW)
    {
        attachWindow();
    }
    else if (command == APP_CMD_TERM_WINDOW)
    {
        retireWindow();
    }
    if (wasTicking != gSession.CanTick())
    {
        restartInput();
    }
    gSession.Drain(RecordSessionEvent);
}

void PlayerHost::acceptMotion() noexcept
{
    android_input_buffer* inputOrNull = android_app_swap_input_buffers(&mApplication);
    if (inputOrNull == nullptr)
    {
        return;
    }
    for (uint64 event = 0; event < inputOrNull->motionEventsCount && mInputGeneration != 0; ++event)
    {
        mobile::MotionBatch batch;
        if (mobile::TranslateMotion(inputOrNull->motionEvents[event], batch) != mobile::MotionResult::Pointers)
        {
            restartInput();
            continue;
        }
        for (usize index = 0; index < batch.Count; ++index)
        {
            mobile::MotionPointer& pointer = batch.Pointers[index];
            if (pointer.IsTouch == true)
            {
                pointer.Record.SurfaceGeneration = mInputGeneration;
                gPlayer.Ingest(pointer.Record);
            }
        }
    }
    android_app_clear_motion_events(inputOrNull);
    android_app_clear_key_events(inputOrNull);
}

void PlayerHost::openPlayer(uint32 width, uint32 height) noexcept
{
    platform::NativeWindowInfo window;
    window.System = platform::WindowSystem::Android;
    window.AndroidWindowOrNull = mWindowOrNull;
    window.Width = width;
    window.Height = height;
    mHasOpened = true;
    mHasReportedFirstFrame = false;
    mHasReportedProblem = false;
    if (gPlayer.Open(window) == false)
    {
        return;
    }
    graphics::rhi::AdapterInfo adapter;
    if (gPlayer.GetAdapter(adapter) == true)
    {
        RecordLine device{"LudusDemo", "adapter"};
        WriteLaunchRecord(device.Add("vendor", adapter.VendorId)
                              .Add("device", adapter.DeviceId)
                              .Add("driver-id", adapter.Driver.NativeId)
                              .Add("driver-version", adapter.DriverVersion)
                              .Add("name", adapter.Name.GetView()));
        RecordLine driver{"LudusDemo", "driver"};
        WriteLaunchRecord(driver.Add("info", adapter.Driver.Info.GetView()));
    }
}

void PlayerHost::advance() noexcept
{
    gSession.Advance(foundation::time::Now());
    if (mWindowOrNull == nullptr || gPlayer.GetPackageOrNull() == nullptr)
    {
        return;
    }
    const int32 nativeWidth = ANativeWindow_getWidth(mWindowOrNull);
    const int32 nativeHeight = ANativeWindow_getHeight(mWindowOrNull);
    if (nativeWidth <= 0 || nativeHeight <= 0)
    {
        return;
    }
    const uint32 width = static_cast<uint32>(nativeWidth);
    const uint32 height = static_cast<uint32>(nativeHeight);
    if (width != mWidth || height != mHeight)
    {
        mWidth = width;
        mHeight = height;
        restartInput();
        RecordLine line{"LudusDemo", "drawable"};
        WriteLaunchRecord(line.Add("width", width).Add("height", height));
    }
    if (mHasOpened == false && gPlayer.GetState() == PlayerState::Preparing)
    {
        openPlayer(width, height);
    }
    static_cast<void>(gPlayer.Advance(width, height));
    if (gPlayer.GetState() == PlayerState::Running && mHasReportedFirstFrame == false)
    {
        mHasReportedFirstFrame = true;
        reportFirstFrame(width, height);
    }
    if (gPlayer.IsAtCapturedView() != mWasAtCapturedView)
    {
        mWasAtCapturedView = gPlayer.IsAtCapturedView();
        WriteLaunchRecord({"LudusDemo", mWasAtCapturedView == true ? "view-captured" : "view-moved"});
    }
}

/// The first frame whose GPU work completed, with the identities the deployment job and the evidence compare.
void PlayerHost::reportFirstFrame(uint32 width, uint32 height) noexcept
{
    const DevicePackage& package = *gPlayer.GetPackageOrNull();
    RecordLine line{"LudusM2", "first-present"};
    WriteLaunchRecord(line.Add("ms", mobile::ReadWallMilliseconds())
                          .Add("demo", package.GetIdentity())
                          .Add("graph", package.GetGeneration())
                          .Add("width", width)
                          .Add("height", height)
                          .Add("build", foundation::git_revision()));
    if (gRequest.ShouldExportFrame == true)
    {
        gRequest.ShouldExportFrame = false;
        exportFrame();
    }
}

void PlayerHost::exportFrame() noexcept
{
    DeviceFrame frame;
    const char* directoryOrNull = mApplication.activity->internalDataPath;
    if (directoryOrNull == nullptr || gPlayer.IsAtCapturedView() == false || gPlayer.ReadFrame(frame) == false)
    {
        WriteLaunchRecord({"LudusDemo", "export-failed"});
        return;
    }
    const bool isWritten = WriteDeviceFrame(directoryOrNull, *gPlayer.GetPackageOrNull(), frame);
    RecordLine line{"LudusDemo", isWritten == true ? "exported" : "export-failed"};
    WriteLaunchRecord(line.Add("width", frame.Width).Add("height", frame.Height));
}

void PlayerHost::showState() noexcept
{
    const PlayerState state = gPlayer.GetState();
    std::string_view message = "Checking the demo…";
    PlayerAction action = PlayerAction::None;
    if (state == PlayerState::Rejected || state == PlayerState::Failed)
    {
        message = gPlayer.GetProblem();
        if (mHasReportedProblem == false)
        {
            mHasReportedProblem = true;
            RecordLine line{"LudusDemo", "stopped"};
            WriteLaunchRecord(line.Add("status",
                                       state == PlayerState::Rejected
                                           ? DescribePackageStatus(gPlayer.GetPackageStatus())
                                           : std::string_view{"graphics-failed"})
                                  .Add("detail", message));
        }
        // A rejected package cannot improve on this device. A stopped GPU can: open the retained package again.
        action = state == PlayerState::Failed ? PlayerAction::TryAgain : PlayerAction::None;
    }
    else if (state != PlayerState::Empty)
    {
        message = state == PlayerState::Running ? std::string_view{} : std::string_view{"Preparing the demo…"};
        action = gPlayer.IsAtCapturedView() == true ? PlayerAction::None : PlayerAction::ResetView;
    }
    if (mHasShownState == true && message == mShownMessage && action == mShownAction)
    {
        return;
    }
    mHasShownState = true;
    // Every message is a constant or belongs to the player, which outlives this host.
    mShownMessage = message;
    mShownAction = action;
    mBridge.ShowState(*mApplication.activity, message, action);
}

void PlayerHost::runAction(PlayerAction action) noexcept
{
    if (action == PlayerAction::TryAgain && gPlayer.GetState() == PlayerState::Failed && mWidth != 0)
    {
        openPlayer(mWidth, mHeight);
    }
    else if (action == PlayerAction::ResetView)
    {
        gPlayer.ResetView();
    }
}

void PlayerHost::Run() noexcept
{
    mApplication.userData = this;
    mApplication.onAppCmd = HandleCommand;
    android_app_set_motion_event_filter(&mApplication, nullptr);
    start();
    gSession.Start(mobile::BootMode::Normal);
    gSession.Drain(RecordSessionEvent);
    while (mApplication.destroyRequested == 0)
    {
        void* sourceOrNull = nullptr;
        const int wait =
            gSession.CanTick() == true || gLoader.IsPending() == true ? ACTIVE_WAIT_MILLISECONDS : WAIT_FOR_COMMAND;
        const int result = ALooper_pollOnce(wait, nullptr, nullptr, &sourceOrNull);
        if (result == ALOOPER_POLL_ERROR)
        {
            __android_log_write(ANDROID_LOG_ERROR, "LudusPlayer", "Looper failed. Close and reopen the app.");
            GameActivity_finish(mApplication.activity);
            break;
        }
        if (result == LOOPER_ID_MAIN && sourceOrNull != nullptr)
        {
            android_poll_source* source = static_cast<android_poll_source*>(sourceOrNull);
            source->process(&mApplication, source);
        }
        acceptMotion();
        if (mApplication.destroyRequested != 0 || mHasBridge == false)
        {
            continue;
        }
        if (gLoader.Deliver(gPlayer) == true && gPlayer.GetPackageOrNull() != nullptr)
        {
            const DevicePackage& package = *gPlayer.GetPackageOrNull();
            RecordLine line{"LudusDemo", "admitted"};
            WriteLaunchRecord(line.Add("demo", package.GetIdentity()).Add("graph", package.GetGeneration()));
        }
        if (gSession.CanTick() == true)
        {
            runAction(mBridge.TakeAction(*mApplication.activity));
            advance();
        }
        showState();
        gSession.Drain(RecordSessionEvent);
    }
    retireWindow();
    const bool isFinishing = mobile::IsFinishing(*mApplication.activity);
    if (isFinishing == true)
    {
        // The process can outlive a closed app. Opening it again starts at the captured view.
        gPlayer.ResetView();
    }
    gSession.SetState(isFinishing == true ? State::Terminating : State::Background);
    gSession.Drain(RecordSessionEvent);
    mBridge.Detach(*mApplication.activity);
    mApplication.userData = nullptr;
}
} // namespace

extern "C" void android_main(android_app* application)
{
    PlayerHost host{*application};
    host.Run();
}
