#pragma once

#include <ludus/foundation/strings/string.hpp>

#include <game-activity/GameActivity.h>
#include <string_view>

// The native half of PlayerActivity.java. Java owns the controls and the private copy of the demo; C++ owns the player.
namespace ludus::device_player
{
/// What the button on the demo does. The values mirror PlayerActivity.java.
enum class PlayerAction : foundation::int32
{
    None = 0,
    ResetView = 1,
    TryAgain = 2,
};

/// Values that one launch of the app reads once.
struct LaunchRequest final
{
    foundation::String BuildIdentity;   ///< Stamped by the deployment job; empty for an app it did not stage.
    foundation::String DemoIdentity;    ///< Identity of the demo staged with this app; empty for the same reason.
    foundation::String Launch;          ///< Per-launch nonce; empty when opened from the Home screen.
    bool ShouldExportFrame = false;     ///< Save the captured view's first image (mobile-deploy --save-frame).
    foundation::uint32 SystemMajor = 0; ///< Android release, such as 17.
};

/// Calls one Activity instance. Bound to android_main's thread between Attach and Detach. Every call tolerates a Java
/// failure: it clears the exception and returns an empty result.
class PlayerBridge final
{
public:
    /// @return False when the packaged Java code does not match this library.
    [[nodiscard]] bool Attach(GameActivity& inoutActivity) noexcept;
    void Detach(GameActivity& inoutActivity) noexcept;
    void ReadLaunch(GameActivity& inoutActivity, LaunchRequest& outRequest) noexcept;
    /// Show a message, or hide it when empty, and offer one action.
    void ShowState(GameActivity& inoutActivity, std::string_view message, PlayerAction action) noexcept;
    /// The action the person chose since the last call.
    [[nodiscard]] PlayerAction TakeAction(GameActivity& inoutActivity) noexcept;

private:
    [[nodiscard]] foundation::String readText(GameActivity& inoutActivity, jmethodID method) noexcept;

    JNIEnv* mEnvironmentOrNull = nullptr;
    jmethodID mGetBuildIdentityOrNull = nullptr;
    jmethodID mGetDemoIdentityOrNull = nullptr;
    jmethodID mGetLaunchOrNull = nullptr;
    jmethodID mShouldExportFrameOrNull = nullptr;
    jmethodID mGetSystemMajorOrNull = nullptr;
    jmethodID mShowStateOrNull = nullptr;
    jmethodID mTakeActionOrNull = nullptr;
    bool mShouldDetach = false;
};

/// Copies the demo out of the APK on a worker thread. It keeps the application context, never an Activity, so a
/// recreated Activity does not interrupt it.
class DemoCopier final
{
public:
    /// Call on android_main's thread, once per process. @return False when Java refused.
    [[nodiscard]] bool Connect(GameActivity& inoutActivity) noexcept;
    /// Any thread. Blocks while the files are copied.
    /// @param shouldReplace Copy again even when this demo is already there, after a check found it damaged.
    /// @param outDirectory The private copy. An app without a demo names a directory that does not exist.
    /// @return False when the copy failed, for example because the storage is full.
    [[nodiscard]] bool Copy(bool shouldReplace, foundation::String& outDirectory) const noexcept;

private:
    JavaVM* mMachineOrNull = nullptr;
    jobject mContextOrNull = nullptr;
    jclass mStoreOrNull = nullptr;
    jmethodID mPrepareOrNull = nullptr;
};
} // namespace ludus::device_player
