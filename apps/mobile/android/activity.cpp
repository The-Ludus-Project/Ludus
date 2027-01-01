#include "activity.hpp"

namespace ludus::mobile
{
bool ApplyActivityCommand(foundation::int32 command, ActivityStages& inoutStages) noexcept
{
    switch (command)
    {
        case APP_CMD_START:
            inoutStages.IsStarted = true;
            return true;
        case APP_CMD_RESUME:
            inoutStages.IsStarted = true;
            inoutStages.IsResumed = true;
            return true;
        case APP_CMD_GAINED_FOCUS:
            inoutStages.IsFocused = true;
            return true;
        case APP_CMD_LOST_FOCUS:
            inoutStages.IsFocused = false;
            return true;
        case APP_CMD_PAUSE:
            inoutStages.IsResumed = false;
            return true;
        case APP_CMD_STOP:
            inoutStages.IsStarted = false;
            inoutStages.IsResumed = false;
            return true;
        default:
            return false;
    }
}

State GetActivityState(const ActivityStages& stages) noexcept
{
    if (stages.IsStarted == false)
    {
        return State::Background;
    }
    return stages.IsResumed == true && stages.IsFocused == true ? State::Active : State::Inactive;
}

// GameActivity consumes destroy on the native thread while the Activity object
// is still owned by the glue. Only an orderly finish ends the process session.
bool IsFinishing(GameActivity& inoutActivity) noexcept
{
    JNIEnv* environmentOrNull = nullptr;
    const int status = inoutActivity.vm->GetEnv(reinterpret_cast<void**>(&environmentOrNull), JNI_VERSION_1_6);
    const bool shouldAttach = status == JNI_EDETACHED;
    if ((shouldAttach == true && inoutActivity.vm->AttachCurrentThread(&environmentOrNull, nullptr) != JNI_OK) ||
        environmentOrNull == nullptr)
    {
        return true;
    }
    jclass typeOrNull = environmentOrNull->GetObjectClass(inoutActivity.javaGameActivity);
    jmethodID methodOrNull =
        typeOrNull == nullptr ? nullptr : environmentOrNull->GetMethodID(typeOrNull, "isFinishing", "()Z");
    bool isFinishing = methodOrNull == nullptr ||
                       environmentOrNull->CallBooleanMethod(inoutActivity.javaGameActivity, methodOrNull) == JNI_TRUE;
    if (environmentOrNull->ExceptionCheck() == JNI_TRUE)
    {
        environmentOrNull->ExceptionClear();
        isFinishing = true;
    }
    if (typeOrNull != nullptr)
    {
        environmentOrNull->DeleteLocalRef(typeOrNull);
    }
    if (shouldAttach == true)
    {
        inoutActivity.vm->DetachCurrentThread();
    }
    return isFinishing;
}
} // namespace ludus::mobile
