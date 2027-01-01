#pragma once

#include "../session.hpp"

#include <game-activity/native_app_glue/android_native_app_glue.h>

// Activity lifecycle shared by the GameActivity hosts (apps/mobile, apps/device_player). Call on android_main's thread.
namespace ludus::mobile
{
/// What the operating system last reported for one Activity instance.
struct ActivityStages final
{
    bool IsFocused = false;
    bool IsResumed = false;
    bool IsStarted = false;
};

/// Apply a start, resume, focus, pause or stop command.
/// @return False for every other command; the stages are then unchanged.
[[nodiscard]] bool ApplyActivityCommand(foundation::int32 command, ActivityStages& inoutStages) noexcept;
/// Active only while started, resumed and focused; Background once stopped.
[[nodiscard]] State GetActivityState(const ActivityStages& stages) noexcept;
/// Whether the user or the system ends the app, rather than recreating this Activity. True when Java cannot answer.
[[nodiscard]] bool IsFinishing(GameActivity& inoutActivity) noexcept;
} // namespace ludus::mobile
