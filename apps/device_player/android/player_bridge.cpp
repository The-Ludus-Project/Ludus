#include "player_bridge.hpp"

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::device_player
{
using namespace foundation;
namespace
{
/// Clear a pending Java exception. @return Whether there was one.
[[nodiscard]] bool ClearException(JNIEnv& inoutEnvironment) noexcept
{
    if (inoutEnvironment.ExceptionCheck() == JNI_FALSE)
    {
        return false;
    }
    inoutEnvironment.ExceptionDescribe();
    inoutEnvironment.ExceptionClear();
    return true;
}

/// Copy a Java string and release its local reference.
[[nodiscard]] bool TakeString(JNIEnv& inoutEnvironment, jstring valueOrNull, String& outText) noexcept
{
    if (valueOrNull == nullptr)
    {
        return false;
    }
    String text;
    const char* utf8OrNull = inoutEnvironment.GetStringUTFChars(valueOrNull, nullptr);
    const bool isCopied = utf8OrNull != nullptr && text.TryAppend(utf8OrNull) == StringStatus::Ok;
    if (utf8OrNull != nullptr)
    {
        inoutEnvironment.ReleaseStringUTFChars(valueOrNull, utf8OrNull);
    }
    inoutEnvironment.DeleteLocalRef(valueOrNull);
    if (isCopied == true)
    {
        outText = Move(text);
    }
    return isCopied;
}
} // namespace

bool PlayerBridge::Attach(GameActivity& inoutActivity) noexcept
{
    JavaVM& machine = *inoutActivity.vm;
    mShouldDetach = machine.GetEnv(reinterpret_cast<void**>(&mEnvironmentOrNull), JNI_VERSION_1_6) == JNI_EDETACHED;
    if (mShouldDetach == true && machine.AttachCurrentThread(&mEnvironmentOrNull, nullptr) != JNI_OK)
    {
        mShouldDetach = false;
        mEnvironmentOrNull = nullptr;
    }
    if (mEnvironmentOrNull == nullptr)
    {
        return false;
    }
    JNIEnv& environment = *mEnvironmentOrNull;
    jclass typeOrNull = environment.GetObjectClass(inoutActivity.javaGameActivity);
    struct Method final
    {
        jmethodID* IdOrNull;
        const char* Name;
        const char* Signature;
    };
    constexpr usize METHOD_COUNT = 7;
    const StaticArray<Method, METHOD_COUNT> methods{
        {
            {&mGetBuildIdentityOrNull, "getBuildIdentity", "()Ljava/lang/String;"},
            {&mGetDemoIdentityOrNull, "getDemoIdentity", "()Ljava/lang/String;"},
            {&mGetLaunchOrNull, "getLaunch", "()Ljava/lang/String;"},
            {&mShouldExportFrameOrNull, "shouldExportFrame", "()Z"},
            {&mGetSystemMajorOrNull, "getSystemMajor", "()I"},
            {&mShowStateOrNull, "showState", "([BI)V"},
            {&mTakeActionOrNull, "takeAction", "()I"},
        },
    };
    bool isComplete = typeOrNull != nullptr;
    for (const Method& method : methods)
    {
        *method.IdOrNull =
            isComplete == true ? environment.GetMethodID(typeOrNull, method.Name, method.Signature) : nullptr;
        isComplete = isComplete == true && *method.IdOrNull != nullptr;
    }
    static_cast<void>(ClearException(environment));
    if (typeOrNull != nullptr)
    {
        environment.DeleteLocalRef(typeOrNull);
    }
    return isComplete;
}

void PlayerBridge::Detach(GameActivity& inoutActivity) noexcept
{
    if (mShouldDetach == true)
    {
        inoutActivity.vm->DetachCurrentThread();
    }
    *this = {};
}

String PlayerBridge::readText(GameActivity& inoutActivity, jmethodID method) noexcept
{
    String text;
    jstring valueOrNull =
        static_cast<jstring>(mEnvironmentOrNull->CallObjectMethod(inoutActivity.javaGameActivity, method));
    if (ClearException(*mEnvironmentOrNull) == false)
    {
        static_cast<void>(TakeString(*mEnvironmentOrNull, valueOrNull, text));
    }
    return text;
}

void PlayerBridge::ReadLaunch(GameActivity& inoutActivity, LaunchRequest& outRequest) noexcept
{
    outRequest.BuildIdentity = readText(inoutActivity, mGetBuildIdentityOrNull);
    outRequest.DemoIdentity = readText(inoutActivity, mGetDemoIdentityOrNull);
    outRequest.Launch = readText(inoutActivity, mGetLaunchOrNull);
    outRequest.ShouldExportFrame =
        mEnvironmentOrNull->CallBooleanMethod(inoutActivity.javaGameActivity, mShouldExportFrameOrNull) == JNI_TRUE;
    if (ClearException(*mEnvironmentOrNull) == true)
    {
        outRequest.ShouldExportFrame = false;
    }
    const jint major = mEnvironmentOrNull->CallIntMethod(inoutActivity.javaGameActivity, mGetSystemMajorOrNull);
    outRequest.SystemMajor = ClearException(*mEnvironmentOrNull) == true || major < 0 ? 0 : static_cast<uint32>(major);
}

void PlayerBridge::ShowState(GameActivity& inoutActivity, std::string_view message, PlayerAction action) noexcept
{
    // Messages are standard UTF-8, which JNI's NewStringUTF does not accept in full. Java decodes the bytes.
    JNIEnv& environment = *mEnvironmentOrNull;
    const jsize size = static_cast<jsize>(message.size());
    jbyteArray bytesOrNull = environment.NewByteArray(size);
    if (bytesOrNull != nullptr)
    {
        environment.SetByteArrayRegion(bytesOrNull, 0, size, reinterpret_cast<const jbyte*>(message.data()));
        if (environment.ExceptionCheck() == JNI_FALSE)
        {
            environment.CallVoidMethod(inoutActivity.javaGameActivity,
                                       mShowStateOrNull,
                                       bytesOrNull,
                                       static_cast<jint>(action));
        }
        environment.DeleteLocalRef(bytesOrNull);
    }
    static_cast<void>(ClearException(environment));
}

PlayerAction PlayerBridge::TakeAction(GameActivity& inoutActivity) noexcept
{
    const jint action = mEnvironmentOrNull->CallIntMethod(inoutActivity.javaGameActivity, mTakeActionOrNull);
    if (ClearException(*mEnvironmentOrNull) == true)
    {
        return PlayerAction::None;
    }
    switch (action)
    {
        case static_cast<jint>(PlayerAction::ResetView):
            return PlayerAction::ResetView;
        case static_cast<jint>(PlayerAction::TryAgain):
            return PlayerAction::TryAgain;
        default:
            return PlayerAction::None;
    }
}

bool DemoCopier::Connect(GameActivity& inoutActivity) noexcept
{
    JNIEnv* environmentOrNull = nullptr;
    if (inoutActivity.vm->GetEnv(reinterpret_cast<void**>(&environmentOrNull), JNI_VERSION_1_6) != JNI_OK)
    {
        return false;
    }
    JNIEnv& environment = *environmentOrNull;
    constexpr jint LOCAL_REFERENCE_CAPACITY = 8;
    if (environment.PushLocalFrame(LOCAL_REFERENCE_CAPACITY) != JNI_OK)
    {
        static_cast<void>(ClearException(environment));
        return false;
    }
    // A worker thread has the system class loader, so keep the class that this Activity was loaded with.
    jclass typeOrNull = environment.GetObjectClass(inoutActivity.javaGameActivity);
    jmethodID contextMethodOrNull =
        typeOrNull == nullptr
            ? nullptr
            : environment.GetMethodID(typeOrNull, "getApplicationContext", "()Landroid/content/Context;");
    jobject contextOrNull = contextMethodOrNull == nullptr
                                ? nullptr
                                : environment.CallObjectMethod(inoutActivity.javaGameActivity, contextMethodOrNull);
    if (contextOrNull != nullptr && environment.ExceptionCheck() == JNI_FALSE)
    {
        mPrepareOrNull =
            environment.GetStaticMethodID(typeOrNull, "copyDemo", "(Landroid/content/Context;Z)Ljava/lang/String;");
        mContextOrNull = environment.NewGlobalRef(contextOrNull);
        mStoreOrNull = static_cast<jclass>(environment.NewGlobalRef(typeOrNull));
        mMachineOrNull = inoutActivity.vm;
    }
    const bool hasFailed = ClearException(environment);
    environment.PopLocalFrame(nullptr);
    return hasFailed == false && mPrepareOrNull != nullptr && mContextOrNull != nullptr && mStoreOrNull != nullptr;
}

bool DemoCopier::Copy(bool shouldReplace, String& outDirectory) const noexcept
{
    JNIEnv* environmentOrNull = nullptr;
    if (mMachineOrNull == nullptr || mMachineOrNull->AttachCurrentThread(&environmentOrNull, nullptr) != JNI_OK)
    {
        return false;
    }
    jstring pathOrNull =
        static_cast<jstring>(environmentOrNull->CallStaticObjectMethod(mStoreOrNull,
                                                                       mPrepareOrNull,
                                                                       mContextOrNull,
                                                                       shouldReplace == true ? JNI_TRUE : JNI_FALSE));
    const bool isCopied =
        ClearException(*environmentOrNull) == false && TakeString(*environmentOrNull, pathOrNull, outDirectory) == true;
    mMachineOrNull->DetachCurrentThread();
    return isCopied;
}
} // namespace ludus::device_player
