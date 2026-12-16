#pragma once

#include "../play_session.hpp"

#include <game-activity/native_app_glue/android_native_app_glue.h>

namespace ludus::mobile
{
// Bound only to the GameActivity loop thread for one Activity lifetime.
class AndroidRuntime final
{
public:
    void Attach(GameActivity& inoutActivity) noexcept;
    void Update(GameActivity& inoutActivity, PlaySession& inoutPlay) noexcept;
    bool ShouldPaceWithDisplay = false;
    bool IsMeasuring = false;
    bool ShouldRequestTwoImages = false;
    void Detach(GameActivity& inoutActivity) noexcept;

private:
    JNIEnv* mEnvironmentOrNull = nullptr;
    jmethodID mTakeEventsOrNull = nullptr;
    jmethodID mShowCaptionOrNull = nullptr;
    std::string_view mLastCaption;
    bool mShouldDetach = false;
};

[[nodiscard]] bool OpenAndroidPlay(GameActivity& inoutActivity, PlaySession& inoutPlay) noexcept;
[[nodiscard]] PlayGeometry
ReadAndroidPlayGeometry(android_app& inoutApplication, ANativeWindow* window, uint64 generation) noexcept;
void IngestAndroidMotion(const GameActivityMotionEvent& event, PlaySession& inoutPlay) noexcept;
} // namespace ludus::mobile
