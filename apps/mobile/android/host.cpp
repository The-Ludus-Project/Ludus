#include "../host_mode.hpp"

#include "../host_record.hpp"

#include <android/log.h>
#include <android/native_window.h>
#include <game-activity/native_app_glue/android_native_app_glue.h>

// Thanks to Google's "Get started with GameActivity", native_app_glue loop and
// command ownership. https://developer.android.com/games/agdk/game-activity/get-started
namespace
{
using namespace ludus;
using foundation::int32;
using foundation::uint64;
using mobile::State;
constexpr int ACTIVE_WAIT_MILLISECONDS = 16;
constexpr int WAIT_FOR_COMMAND = -1;

// Only GameActivity's native thread owns the session. A replacement Activity
// reattaches after its predecessor's destroy handshake has completed.
mobile::Session gSession;

using ludus::mobile::ReportEvent;

struct Attachment
{
    ANativeWindow* WindowOrNull = nullptr;
    uint64 Generation = 0;
    bool IsFocused = false;
    bool IsResumed = false;
    bool IsStarted = false;
};

void RetireWindow(Attachment& inoutAttachment) noexcept
{
    if (inoutAttachment.WindowOrNull != nullptr)
    {
        (void)gSession.RetireSurface(inoutAttachment.Generation);
        ANativeWindow_release(inoutAttachment.WindowOrNull);
        inoutAttachment.WindowOrNull = nullptr;
    }
}

void HandleCommand(android_app* application, int32 command) noexcept
{
    Attachment& attachment = *static_cast<Attachment*>(application->userData);
    switch (command)
    {
        case APP_CMD_START:
            attachment.IsStarted = true;
            break;
        case APP_CMD_RESUME:
            attachment.IsStarted = true;
            attachment.IsResumed = true;
            break;
        case APP_CMD_GAINED_FOCUS:
            attachment.IsFocused = true;
            break;
        case APP_CMD_LOST_FOCUS:
            attachment.IsFocused = false;
            break;
        case APP_CMD_PAUSE:
            attachment.IsResumed = false;
            break;
        case APP_CMD_STOP:
            attachment.IsStarted = false;
            attachment.IsResumed = false;
            break;
        case APP_CMD_INIT_WINDOW:
            RetireWindow(attachment);
            if (application->window != nullptr)
            {
                ANativeWindow_acquire(application->window);
                attachment.WindowOrNull = application->window;
                attachment.Generation = gSession.AttachSurface();
            }
            return;
        case APP_CMD_TERM_WINDOW:
            RetireWindow(attachment);
            return;
        default:
            return;
    }
    if (attachment.IsStarted == false)
    {
        gSession.SetState(State::Background);
    }
    else if (attachment.IsResumed == true && attachment.IsFocused == true)
    {
        gSession.SetState(State::Active);
    }
    else
    {
        gSession.SetState(State::Inactive);
    }
}

// GameActivity consumes destroy on the native thread while the Activity object
// is still owned by the glue. Only an orderly finish ends the process session.
bool IsFinishing(GameActivity* activity) noexcept
{
    JNIEnv* environmentOrNull = nullptr;
    const int status = activity->vm->GetEnv(reinterpret_cast<void**>(&environmentOrNull), JNI_VERSION_1_6);
    const bool shouldAttach = status == JNI_EDETACHED;
    if ((shouldAttach == true && activity->vm->AttachCurrentThread(&environmentOrNull, nullptr) != JNI_OK) ||
        environmentOrNull == nullptr)
    {
        return true;
    }
    jclass type = environmentOrNull->GetObjectClass(activity->javaGameActivity);
    jmethodID methodOrNull = type == nullptr ? nullptr : environmentOrNull->GetMethodID(type, "isFinishing", "()Z");
    bool isFinishing = methodOrNull == nullptr ||
                       environmentOrNull->CallBooleanMethod(activity->javaGameActivity, methodOrNull) == JNI_TRUE;
    if (environmentOrNull->ExceptionCheck() == JNI_TRUE)
    {
        environmentOrNull->ExceptionClear();
        isFinishing = true;
    }
    if (type != nullptr)
    {
        environmentOrNull->DeleteLocalRef(type);
    }
    if (shouldAttach == true)
    {
        activity->vm->DetachCurrentThread();
    }
    return isFinishing;
}
} // namespace

extern "C" void android_main(android_app* application)
{
    Attachment attachment;
    application->userData = &attachment;
    application->onAppCmd = HandleCommand;
    if (gSession.GetSnapshot().Application == State::Terminating)
    {
        gSession = mobile::Session{};
    }
    gSession.Start(ludus::mobile::MOBILE_BOOT_MODE);
    gSession.Drain(ReportEvent);
    while (application->destroyRequested == 0)
    {
        void* sourceOrNull = nullptr;
        const int result = ALooper_pollOnce(gSession.CanTick() == true ? ACTIVE_WAIT_MILLISECONDS : WAIT_FOR_COMMAND,
                                            nullptr,
                                            nullptr,
                                            &sourceOrNull);
        if (result == ALOOPER_POLL_ERROR)
        {
            __android_log_write(ANDROID_LOG_ERROR, "LudusM1", "Looper failed. Close and reopen the app.");
            GameActivity_finish(application->activity);
            break;
        }
        if (result == LOOPER_ID_MAIN && sourceOrNull != nullptr)
        {
            android_poll_source* source = static_cast<android_poll_source*>(sourceOrNull);
            source->process(application, source);
        }
        android_input_buffer* inputOrNull = android_app_swap_input_buffers(application);
        if (inputOrNull != nullptr)
        {
            android_app_clear_motion_events(inputOrNull);
            android_app_clear_key_events(inputOrNull);
        }
        if (application->destroyRequested == 0 && gSession.CanTick() == true)
        {
            gSession.Advance(foundation::time::Now());
        }
        gSession.Drain(ReportEvent);
    }
    RetireWindow(attachment);
    gSession.SetState(IsFinishing(application->activity) == true ? State::Terminating : State::Background);
    gSession.Drain(ReportEvent);
    application->userData = nullptr;
}
