#pragma once

#include "../play_session.hpp"

#include <game-activity/native_app_glue/android_native_app_glue.h>

namespace ludus::mobile
{
[[nodiscard]] bool OpenAndroidPlay(GameActivity& inoutActivity, PlaySession& inoutPlay) noexcept;
[[nodiscard]] PlayGeometry
ReadAndroidPlayGeometry(android_app& inoutApplication, ANativeWindow* window, uint64 generation) noexcept;
void IngestAndroidMotion(const GameActivityMotionEvent& event, PlaySession& inoutPlay) noexcept;
} // namespace ludus::mobile
