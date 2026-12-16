#include "../host_mode.hpp"

#include "../host_record.hpp"

#include "vulkan_fixture.hpp"

#if LUDUS_MOBILE_PLAYABLE
#    include "play_host.hpp"
#    include <android/choreographer.h>
#endif

#include <android/log.h>
#include <android/native_window.h>
#include <game-activity/native_app_glue/android_native_app_glue.h>
#include <string_view>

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
uint64 gHostIdentity = 0;
#if LUDUS_MOBILE_PLAYABLE
mobile::PlaySession gPlay{mobile::WritePlayRecord, mobile::GetBuildStudy()};

// The callback runs on the native looper. A pending wake can outlive
// android_main, so it must never reference a stack object or a window.
thread_local bool isFramePending = false;
constexpr int DISPLAY_TIMEOUT_MILLISECONDS = 100;

// Thanks to Google, Android NDK reference, "Choreographer", for the
// single-shot native looper wake. Keep Vulkan presentation in the fixture.
// https://developer.android.com/ndk/reference/group/choreographer
void WakeFrame(foundation::int64, void*) noexcept
{
    isFramePending = false;
}
#endif

void ReportGraphics(const graphics::rhi::mobile::GraphicsEvent& event) noexcept
{
#if LUDUS_MOBILE_PLAYABLE
    if (std::string_view{event.Name} == "play-submit")
    {
        gPlay.ReportSubmission(event.First);
        return;
    }
#endif
    mobile::WriteGraphicsRecord(event, event.Host == 0 ? gHostIdentity : event.Host);
}

graphics::rhi::mobile::VulkanFixture gGraphics{ReportGraphics};

using ludus::mobile::ReportEvent;

struct Attachment
{
    ANativeWindow* WindowOrNull = nullptr;
    uint64 Generation = 0;
    bool HasGraphics = false;
    bool IsFocused = false;
    bool IsResumed = false;
    bool IsStarted = false;
#if LUDUS_MOBILE_PLAYABLE
    bool ShouldDiscardMotion = true;
#endif
};

void RetireWindow(Attachment& inoutAttachment) noexcept
{
    if (inoutAttachment.WindowOrNull != nullptr)
    {
#if LUDUS_MOBILE_PLAYABLE
        gPlay.Suspend();
        inoutAttachment.ShouldDiscardMotion = true;
#endif
        gGraphics.Detach(inoutAttachment.Generation);
        (void)gSession.RetireSurface(inoutAttachment.Generation);
        ANativeWindow_release(inoutAttachment.WindowOrNull);
        inoutAttachment.WindowOrNull = nullptr;
        inoutAttachment.Generation = 0;
        inoutAttachment.HasGraphics = false;
    }
}

void HandleCommand(android_app* application, int32 command) noexcept
{
    Attachment& attachment = *static_cast<Attachment*>(application->userData);
    const char* nameOrNull = nullptr;
    switch (command)
    {
        case APP_CMD_START:
            nameOrNull = "START";
            break;
        case APP_CMD_RESUME:
            nameOrNull = "RESUME";
            break;
        case APP_CMD_GAINED_FOCUS:
            nameOrNull = "GAINED_FOCUS";
            break;
        case APP_CMD_LOST_FOCUS:
            nameOrNull = "LOST_FOCUS";
            break;
        case APP_CMD_PAUSE:
            nameOrNull = "PAUSE";
            break;
        case APP_CMD_STOP:
            nameOrNull = "STOP";
            break;
        case APP_CMD_INIT_WINDOW:
            nameOrNull = "INIT_WINDOW";
            break;
        case APP_CMD_TERM_WINDOW:
            nameOrNull = "TERM_WINDOW";
            break;
        case APP_CMD_WINDOW_RESIZED:
            nameOrNull = "WINDOW_RESIZED";
            break;
        case APP_CMD_CONFIG_CHANGED:
            nameOrNull = "CONFIG_CHANGED";
            break;
        case APP_CMD_DESTROY:
            nameOrNull = "DESTROY";
            break;
        default:
            break;
    }
    if (nameOrNull != nullptr)
    {
        ReportGraphics({"command", attachment.Generation, 0, nameOrNull});
    }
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
        case APP_CMD_WINDOW_RESIZED:
        case APP_CMD_CONFIG_CHANGED:
#if LUDUS_MOBILE_PLAYABLE
            attachment.ShouldDiscardMotion = true;
#endif
            gGraphics.Resize(attachment.Generation);
            return;
#if LUDUS_MOBILE_PLAYABLE
        case APP_CMD_LOW_MEMORY:
            gPlay.RaiseMemoryPressure(mobile::MemoryPressure::Critical);
            return;
        case APP_CMD_WINDOW_INSETS_CHANGED:
            attachment.ShouldDiscardMotion = true;
#endif
            return;
        case APP_CMD_TERM_WINDOW:
            RetireWindow(attachment);
            return;
        default:
            return;
    }
#if LUDUS_MOBILE_PLAYABLE
    if (attachment.IsStarted == false || attachment.IsFocused == false || attachment.IsResumed == false)
    {
        if (gSession.GetSnapshot().Application == State::Active)
        {
            gPlay.Suspend();
            attachment.ShouldDiscardMotion = true;
        }
    }
#endif
    if (attachment.IsStarted == false)
    {
        gSession.SetState(State::Background);
    }
    else if (attachment.IsResumed == true && attachment.IsFocused == true)
    {
        if (gSession.GetSnapshot().Application != State::Active)
        {
            gGraphics.Resume();
        }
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
    if (gHostIdentity == 0 || gSession.GetSnapshot().Application == State::Terminating)
    {
        ++gHostIdentity;
    }
    bool shouldPollRetired = gGraphics.CollectRetired();
    gSession.Start(ludus::mobile::MOBILE_BOOT_MODE);
#if LUDUS_MOBILE_PLAYABLE
    android_app_set_motion_event_filter(application, nullptr);
    if (gSession.GetSnapshot().IsReady == true && gPlay.IsReady() == false)
    {
        (void)mobile::OpenAndroidPlay(*application->activity, gPlay);
    }
    mobile::AndroidRuntime runtime;
    runtime.Attach(*application->activity);
    AChoreographer* choreographerOrNull = nullptr;
    bool hasTriedDisplayPacing = false;
#endif
    gSession.Drain(ReportEvent);
    while (application->destroyRequested == 0)
    {
        void* sourceOrNull = nullptr;
        int wait =
            (gSession.CanTick() == true || shouldPollRetired == true) ? ACTIVE_WAIT_MILLISECONDS : WAIT_FOR_COMMAND;
#if LUDUS_MOBILE_PLAYABLE
        if (gSession.CanTick() == true && runtime.ShouldPaceWithDisplay == true)
        {
            if (hasTriedDisplayPacing == false)
            {
                hasTriedDisplayPacing = true;
                choreographerOrNull = AChoreographer_getInstance();
                ReportGraphics(
                    {"pacing", attachment.Generation, 0, choreographerOrNull == nullptr ? "poll" : "display"});
            }
            if (choreographerOrNull != nullptr)
            {
                if (isFramePending == false)
                {
                    isFramePending = true;
                    AChoreographer_postFrameCallback64(choreographerOrNull, WakeFrame, nullptr);
                }
                wait = shouldPollRetired == true ? ACTIVE_WAIT_MILLISECONDS : DISPLAY_TIMEOUT_MILLISECONDS;
            }
        }
#endif
        const int result = ALooper_pollOnce(wait, nullptr, nullptr, &sourceOrNull);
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
#if LUDUS_MOBILE_PLAYABLE
        if (gSession.CanTick() == true && attachment.WindowOrNull != nullptr)
        {
            const uint64 oldGeneration = gPlay.GetGeneration();
            gPlay.SetGeometry(
                mobile::ReadAndroidPlayGeometry(*application, attachment.WindowOrNull, attachment.Generation));
            attachment.ShouldDiscardMotion =
                attachment.ShouldDiscardMotion == true || oldGeneration != gPlay.GetGeneration();
        }
#endif
        android_input_buffer* inputOrNull = android_app_swap_input_buffers(application);
        if (inputOrNull != nullptr)
        {
#if LUDUS_MOBILE_PLAYABLE
            if (gSession.CanTick() == true && attachment.ShouldDiscardMotion == false)
            {
                for (uint64 index = 0; index < inputOrNull->motionEventsCount; ++index)
                {
                    mobile::IngestAndroidMotion(inputOrNull->motionEvents[index], gPlay);
                }
            }
#endif
            android_app_clear_motion_events(inputOrNull);
            android_app_clear_key_events(inputOrNull);
        }
#if LUDUS_MOBILE_PLAYABLE
        attachment.ShouldDiscardMotion = false;
#endif
        gSession.Drain(ReportEvent);
        shouldPollRetired = gGraphics.CollectRetired();
#if LUDUS_MOBILE_PLAYABLE
        // Always service input and lifecycle commands. Only a display wake
        // advances the measured frame unless display callbacks stop arriving.
        if (isFramePending == true && choreographerOrNull != nullptr)
        {
            if (result != ALOOPER_POLL_TIMEOUT || wait != DISPLAY_TIMEOUT_MILLISECONDS)
            {
                continue;
            }
            choreographerOrNull = nullptr;
            ReportGraphics({"pacing", attachment.Generation, 0, "timeout-poll"});
        }
#endif
        if (application->destroyRequested == 0 && gSession.CanTick() == true)
        {
#if LUDUS_MOBILE_PLAYABLE
            const uint64 previousTick = gSession.GetSnapshot().Ticks;
#endif
            gSession.Advance(foundation::time::Now());
            if (attachment.HasGraphics == false && attachment.WindowOrNull != nullptr)
            {
                attachment.HasGraphics =
                    gGraphics.Attach(attachment.WindowOrNull, attachment.Generation, gHostIdentity);
            }
#if LUDUS_MOBILE_PLAYABLE
            runtime.Update(*application->activity, gPlay);
            gPlay.Advance(gSession.GetSnapshot().Ticks - previousTick);
            if (runtime.IsMeasuring == true)
            {
                const uint64 start = foundation::time::Now().Nanoseconds;
                const graphics::rhi::mobile::PlayFrame& frame = gPlay.BuildFrame();
                gGraphics.Measure(frame, foundation::time::Now().Nanoseconds - start, runtime.ShouldRequestTwoImages);
            }
            else
            {
                gGraphics.Draw(&gPlay.BuildFrame());
            }
#else
            gGraphics.Draw();
#endif
        }
        gSession.Drain(ReportEvent);
    }
    RetireWindow(attachment);
#if LUDUS_MOBILE_PLAYABLE
    gPlay.Suspend();
    runtime.Detach(*application->activity);
#endif
    const bool isFinishing = IsFinishing(application->activity);
    if (isFinishing == true)
    {
        gGraphics.Finish();
    }
    gSession.SetState(isFinishing == true ? State::Terminating : State::Background);
    gSession.Drain(ReportEvent);
    application->userData = nullptr;
}
