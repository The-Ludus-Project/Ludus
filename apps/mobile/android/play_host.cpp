#include "play_host.hpp"

#include <ludus/foundation/math/scalar.hpp>

#include <android/asset_manager.h>
#include <android/configuration.h>
#include <android/log.h>
#include <android/native_window.h>
#include <ludus/foundation/base/types.h>
#include <unistd.h>

namespace ludus::mobile
{
namespace
{
using foundation::float64;
using foundation::uint8;
using foundation::usize;
using foundation::math::Max;
using input::ContactKind;
using input::TouchPhase;

filesystem::Result ReadPack(AAssetManager* manager, filesystem::ProviderHandle& outPackage) noexcept
{
    LUDUS_ASSERT(manager != nullptr);
    AAsset* assetOrNull = AAssetManager_open(manager, PLAY_PACK_NAME, AASSET_MODE_STREAMING);
    if (assetOrNull == nullptr)
    {
        return {filesystem::Status::NotFound};
    }
    foundation::core::StaticArray<uint8, MAX_PLAY_PACK_BYTES> bytes{};
    const off64_t length = AAsset_getLength64(assetOrNull);
    if (length <= 0 || static_cast<uint64>(length) > bytes.GetSize())
    {
        AAsset_close(assetOrNull);
        return {filesystem::Status::LimitExceeded};
    }
    const usize size = static_cast<usize>(length);
    usize filled = 0;
    while (filled < size)
    {
        const int count = AAsset_read(assetOrNull, bytes.GetData() + filled, size - filled);
        if (count <= 0)
        {
            AAsset_close(assetOrNull);
            return {filesystem::Status::IoError};
        }
        filled += static_cast<usize>(count);
    }
    AAsset_close(assetOrNull);
    const filesystem::MemoryEntry entry{PLAY_PACK_NAME, {bytes.GetData(), size}};
    return filesystem::CreateMemoryProvider({&entry, 1}, outPackage);
}

bool OpenRoots(GameActivity& inoutActivity, const filesystem::ProviderHandle& package, PlaySession& inoutPlay) noexcept
{
    if (inoutActivity.internalDataPath == nullptr)
    {
        return false;
    }
    JNIEnv* environmentOrNull = nullptr;
    if (inoutActivity.vm->AttachCurrentThread(&environmentOrNull, nullptr) != JNI_OK || environmentOrNull == nullptr)
    {
        return false;
    }
    JNIEnv& environment = *environmentOrNull;
    bool isOpen = false;
    constexpr jint LOCAL_REFERENCE_CAPACITY = 8;
    if (environment.PushLocalFrame(LOCAL_REFERENCE_CAPACITY) == JNI_OK)
    {
        jclass activityClassOrNull = environment.GetObjectClass(inoutActivity.javaGameActivity);
        jmethodID cacheMethodOrNull =
            activityClassOrNull == nullptr
                ? nullptr
                : environment.GetMethodID(activityClassOrNull, "getCacheDir", "()Ljava/io/File;");
        jobject cacheOrNull = cacheMethodOrNull == nullptr
                                  ? nullptr
                                  : environment.CallObjectMethod(inoutActivity.javaGameActivity, cacheMethodOrNull);
        jclass fileClassOrNull = cacheOrNull == nullptr ? nullptr : environment.GetObjectClass(cacheOrNull);
        jmethodID pathMethodOrNull =
            fileClassOrNull == nullptr
                ? nullptr
                : environment.GetMethodID(fileClassOrNull, "getAbsolutePath", "()Ljava/lang/String;");
        jstring pathOrNull = pathMethodOrNull == nullptr
                                 ? nullptr
                                 : static_cast<jstring>(environment.CallObjectMethod(cacheOrNull, pathMethodOrNull));
        if (pathOrNull != nullptr && environment.ExceptionCheck() == JNI_FALSE)
        {
            const char* utf8OrNull = environment.GetStringUTFChars(pathOrNull, nullptr);
            if (utf8OrNull != nullptr)
            {
                isOpen =
                    inoutPlay.Open(package,
                                   { .SaveDirectory = inoutActivity.internalDataPath, .CacheDirectory = utf8OrNull });
                environment.ReleaseStringUTFChars(pathOrNull, utf8OrNull);
            }
        }
        environment.PopLocalFrame(nullptr);
    }
    if (environment.ExceptionCheck() == JNI_TRUE)
    {
        environment.ExceptionClear();
    }
    inoutActivity.vm->DetachCurrentThread();
    return isOpen;
}

void IngestPointer(const GameActivityMotionEvent& event,
                   uint32 index,
                   TouchPhase phase,
                   PlaySession& inoutPlay) noexcept
{
    const GameActivityPointerAxes& pointer = event.pointers[index];
    const int tool = GameActivityPointerAxes_getToolType(&pointer);
    if (tool != AMOTION_EVENT_TOOL_TYPE_FINGER && tool != AMOTION_EVENT_TOOL_TYPE_STYLUS &&
        tool != AMOTION_EVENT_TOOL_TYPE_ERASER)
    {
        WritePlayRecord({"ignored-pointer",
                         inoutPlay.GetGeneration(),
                         0,
                         static_cast<uint64>(pointer.id),
                         0,
                         foundation::time::Now().Nanoseconds,
                         {},
                         0,
                         static_cast<uint32>(tool)});
        return;
    }
    // GameActivity gives this SurfaceView's local positions in pixels. Use the
    // pointer index only to fetch its record, never as the stable native key.
    const TouchPosition positionPixel{GameActivityPointerAxes_getX(&pointer), GameActivityPointerAxes_getY(&pointer)};
    const uint64 nativeTimeNanoseconds = event.eventTime > 0 ? static_cast<uint64>(event.eventTime) : 0;
    const input::TouchRecord record
    {
        .Source = input::RecordSource::Native,
        .Phase = phase,
        .Kind = tool == AMOTION_EVENT_TOOL_TYPE_FINGER ? ContactKind::Finger : ContactKind::Stylus,
        .NativeContactKey = static_cast<uint64>(pointer.id),
        .PositionPixel = positionPixel,
        .HasNativeTime = nativeTimeNanoseconds != 0,
        .NativeTimeNanoseconds = nativeTimeNanoseconds,
    };
    inoutPlay.Ingest(record, index + 1);
}
} // namespace

void AndroidRuntime::Attach(GameActivity& inoutActivity) noexcept
{
    JavaVM* machine = inoutActivity.vm;
    mShouldDetach = machine->GetEnv(reinterpret_cast<void**>(&mEnvironmentOrNull), JNI_VERSION_1_6) == JNI_EDETACHED;
    if (mShouldDetach == true && machine->AttachCurrentThread(&mEnvironmentOrNull, nullptr) != JNI_OK)
    {
        mShouldDetach = false;
        mEnvironmentOrNull = nullptr;
    }
    if (mEnvironmentOrNull != nullptr)
    {
        JNIEnv& environment = *mEnvironmentOrNull;
        jclass typeOrNull = environment.GetObjectClass(inoutActivity.javaGameActivity);
        if (typeOrNull != nullptr)
        {
            mTakeEventsOrNull = environment.GetMethodID(typeOrNull, "takeEvents", "()I");
            if (mTakeEventsOrNull != nullptr)
            {
                mShowCaptionOrNull = environment.GetMethodID(typeOrNull, "showCaption", "([B)V");
            }
            environment.DeleteLocalRef(typeOrNull);
        }
        if (environment.ExceptionCheck() == JNI_TRUE)
        {
            environment.ExceptionClear();
        }
    }
    if (mShowCaptionOrNull == nullptr)
    {
        __android_log_write(ANDROID_LOG_ERROR, "LudusM3", "Runtime bridge unavailable. Reinstall the matching APK.");
    }
}

void AndroidRuntime::Update(GameActivity& inoutActivity, PlaySession& inoutPlay) noexcept
{
    if (mEnvironmentOrNull == nullptr || mTakeEventsOrNull == nullptr || mShowCaptionOrNull == nullptr)
    {
        return;
    }
    // Mirrors SmokeActivity's per-instance mailbox. Keep loss even when a
    // subsequent gain arrives before the native loop consumes the flags.
    constexpr jint HAS_FOCUS = 1;
    constexpr jint ROUTE_CHANGED = 2;
    constexpr jint WARNING = 4;
    constexpr jint CRITICAL = 8;
    constexpr jint FOCUS_LOST = 16;
    JNIEnv& environment = *mEnvironmentOrNull;
    const jint events = environment.CallIntMethod(inoutActivity.javaGameActivity, mTakeEventsOrNull);
    if (environment.ExceptionCheck() == JNI_TRUE)
    {
        environment.ExceptionClear();
        inoutPlay.SetAudioPermission(false);
        return;
    }
    constexpr jint MEASURE = 32;
    constexpr jint TWO_IMAGES = 64;
    constexpr jint DISPLAY_PACING = 128;
    ShouldPaceWithDisplay = (events & DISPLAY_PACING) != 0;
    IsMeasuring = (events & MEASURE) != 0;
    ShouldRequestTwoImages = (events & TWO_IMAGES) != 0;
    if ((events & (CRITICAL | WARNING)) != 0)
    {
        inoutPlay.RaiseMemoryPressure((events & CRITICAL) != 0 ? MemoryPressure::Critical : MemoryPressure::Warning);
    }
    if ((events & FOCUS_LOST) != 0)
    {
        inoutPlay.SetAudioPermission(false);
    }
    inoutPlay.SetAudioPermission((events & HAS_FOCUS) != 0, (events & ROUTE_CHANGED) != 0);
    const std::string_view text = inoutPlay.GetCaption();
    if (text == mLastCaption)
    {
        return;
    }
    // Catalog text is bounded by the pack entry and uses standard UTF-8, not JNI modified UTF-8.
    const jsize size = static_cast<jsize>(text.size());
    jbyteArray bytesOrNull = environment.NewByteArray(size);
    if (bytesOrNull != nullptr)
    {
        environment.SetByteArrayRegion(bytesOrNull, 0, size, reinterpret_cast<const jbyte*>(text.data()));
        if (environment.ExceptionCheck() == JNI_FALSE)
        {
            environment.CallVoidMethod(inoutActivity.javaGameActivity, mShowCaptionOrNull, bytesOrNull);
        }
        environment.DeleteLocalRef(bytesOrNull);
    }
    if (environment.ExceptionCheck() == JNI_TRUE)
    {
        environment.ExceptionClear();
        return;
    }
    mLastCaption = text;
}

void AndroidRuntime::Detach(GameActivity& inoutActivity) noexcept
{
    if (mShouldDetach == true)
    {
        inoutActivity.vm->DetachCurrentThread();
    }
    *this = {};
}

bool OpenAndroidPlay(GameActivity& inoutActivity, PlaySession& inoutPlay) noexcept
{
    filesystem::ProviderHandle package;
    const filesystem::Result read = inoutActivity.assetManager == nullptr
                                        ? filesystem::Result{filesystem::Status::InvalidArgument}
                                        : ReadPack(inoutActivity.assetManager, package);
    if (read.Succeeded() == false || OpenRoots(inoutActivity, package, inoutPlay) == false)
    {
        __android_log_write(
            ANDROID_LOG_ERROR,
            "LudusM3",
            "Could not open the playable package or private storage. Rebuild and reinstall the M3 APK.");
        return false;
    }
    return true;
}

PlayGeometry ReadAndroidPlayGeometry(android_app& inoutApplication, ANativeWindow* window, uint64 generation) noexcept
{
    LUDUS_ASSERT(window != nullptr);
    ARect bars{};
    ARect cutout{};
    GameActivity_getWindowInsets(inoutApplication.activity, GAMECOMMON_INSETS_TYPE_SYSTEM_BARS, &bars);
    GameActivity_getWindowInsets(inoutApplication.activity, GAMECOMMON_INSETS_TYPE_DISPLAY_CUTOUT, &cutout);
    constexpr float32 DENSITY_DPI_BASE = 160;
    const int density = AConfiguration_getDensity(inoutApplication.config);
    const float32 scale =
        density > 0 && density < ACONFIGURATION_DENSITY_ANY ? static_cast<float32>(density) / DENSITY_DPI_BASE : 1.0F;
    return {static_cast<float32>(ANativeWindow_getWidth(window)),
            static_cast<float32>(ANativeWindow_getHeight(window)),
            scale,
            static_cast<float32>(Max(bars.left, cutout.left)),
            static_cast<float32>(Max(bars.top, cutout.top)),
            static_cast<float32>(Max(bars.right, cutout.right)),
            static_cast<float32>(Max(bars.bottom, cutout.bottom)),
            generation};
}

// Thanks to Android's MotionEvent documentation, “Pointers”: the remaining
// contact's array index may change when another lifts; its ID stays stable.
// https://developer.android.com/reference/android/view/MotionEvent
void IngestAndroidMotion(const GameActivityMotionEvent& event, PlaySession& inoutPlay) noexcept
{
    const uint32 count = event.pointerCount;
    if (count > GAMEACTIVITY_MAX_NUM_POINTERS_IN_MOTION_EVENT)
    {
        inoutPlay.Suspend();
        return;
    }
    const int action = event.action & AMOTION_EVENT_ACTION_MASK;
    if (action == AMOTION_EVENT_ACTION_CANCEL && count == 0)
    {
        inoutPlay.CancelContacts();
        return;
    }
    if (action == AMOTION_EVENT_ACTION_MOVE || action == AMOTION_EVENT_ACTION_CANCEL)
    {
        const TouchPhase phase = action == AMOTION_EVENT_ACTION_MOVE ? TouchPhase::Moved : TouchPhase::Cancelled;
        for (uint32 index = 0; index < count; ++index)
        {
            IngestPointer(event, index, phase, inoutPlay);
        }
    }
    else if (action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_UP ||
             action == AMOTION_EVENT_ACTION_POINTER_DOWN || action == AMOTION_EVENT_ACTION_POINTER_UP)
    {
        const uint32 index = static_cast<uint32>((event.action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                                                 AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
        if (index < count)
        {
            const bool hasBegun = action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_POINTER_DOWN;
            // MotionEvent.FLAG_CANCELED marks an individual cancelled pointer-up on recent Android versions.
            constexpr int CANCELLED_POINTER_FLAG = 0x20;
            const TouchPhase ending =
                (event.flags & CANCELLED_POINTER_FLAG) != 0 ? TouchPhase::Cancelled : TouchPhase::Ended;
            IngestPointer(event, index, hasBegun == true ? TouchPhase::Began : ending, inoutPlay);
        }
    }
}

void WritePlayRecord(const PlayRecord& record) noexcept
{
    __android_log_print(ANDROID_LOG_INFO,
                        "LudusM3",
                        "event=%s pid=%d generation=%llu step=%llu contact=%llu value=%llu timeNs=%llu "
                        "x=%.2f y=%.2f scale=%.3f detail=%u",
                        record.Name,
                        getpid(),
                        static_cast<unsigned long long>(record.Generation),
                        static_cast<unsigned long long>(record.Step),
                        static_cast<unsigned long long>(record.Contact),
                        static_cast<unsigned long long>(record.Value),
                        static_cast<unsigned long long>(record.TimeNanoseconds),
                        static_cast<float64>(record.PositionPixel.X),
                        static_cast<float64>(record.PositionPixel.Y),
                        static_cast<float64>(record.Scale),
                        record.Detail);
}
} // namespace ludus::mobile
