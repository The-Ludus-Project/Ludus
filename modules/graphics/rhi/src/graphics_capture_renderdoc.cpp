#include "internal/graphics_capture_renderdoc.h"

#include "internal/owner.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>

#include <cstdlib>
#include <cstring>
#include <string_view>

#include <dlfcn.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

// Thanks to Baldur Karlsson and RenderDoc contributors, "In-application API" and
// renderdoc_app.h, RenderDoc v1.36, for API negotiation, the Vulkan dispatch-pointer
// conversion, explicit capture/discard and capture enumeration:
// https://renderdoc.org/docs/in_application_api.html
// https://github.com/baldurk/renderdoc/blob/v1.36/renderdoc/api/app/renderdoc_app.h
// Capture naming in core/core.cpp, RenderDoc::CreateRDC, can overwrite existing files.
// Each request therefore exclusively creates a bundle before giving RenderDoc its template.
// This adapter uses the instance dispatch target and a wildcard window for offscreen
// and surface work; multi-device capture/replay still needs separate qualification. It never changes the active
// overlay/window.

namespace ludus::graphics::rhi::backend
{
namespace
{
using namespace foundation;
namespace filesystem = foundation::filesystem;
constexpr logging::LogCategory LOG_CAPTURE{"RHI"};
constexpr std::string_view BUNDLE_EXTENSION = ".renderdoc";
constexpr const char* SHADER_SOURCE = "SPIR-V; authored source and stepping require matching shader debug information; "
                                      "multi-device, ray-tracing and external-memory replay are not qualified";

struct RenderDocRuntime final
{
    void* LibraryOrNull = nullptr;
    void* ApiOrNull = nullptr;
    bool IsInitialized = false;
    ~RenderDocRuntime() noexcept
    {
        if (LibraryOrNull != nullptr)
        {
            static_cast<void>(dlclose(LibraryOrNull));
        }
    }
};
RenderDocRuntime gRuntime;
StaticArray<RenderDocCaptureAdapter, MAX_DEVICE_OWNERS> gAdapters{};
} // namespace

void RenderDocCaptureAdapter::Initialize(pRENDERDOC_GetAPI getApiOrNull, void* instance) noexcept
{
    Release();
    LUDUS_ASSERT(instance != nullptr);
    void* apiOrNull = nullptr;
    if (getApiOrNull == nullptr || getApiOrNull(eRENDERDOC_API_Version_1_4_0, &apiOrNull) != 1 || apiOrNull == nullptr)
    {
        return;
    }
    RENDERDOC_API_1_4_0* api = static_cast<RENDERDOC_API_1_4_0*>(apiOrNull);
    if (api->GetAPIVersion == nullptr || api->StartFrameCapture == nullptr || api->EndFrameCapture == nullptr ||
        api->DiscardFrameCapture == nullptr || api->IsFrameCapturing == nullptr || api->GetNumCaptures == nullptr ||
        api->GetCapture == nullptr || api->GetCaptureFilePathTemplate == nullptr ||
        api->SetCaptureFilePathTemplate == nullptr)
    {
        return;
    }
    mApiOrNull = api;
    mDeviceOrNull = RENDERDOC_DEVICEPOINTER_FROM_VKINSTANCE(instance);
    int32 major = 0;
    int32 minor = 0;
    int32 patch = 0;
    api->GetAPIVersion(&major, &minor, &patch);
    // API components are nonnegative decimal integers; bounded storage also covers
    // a future compatible runtime reporting a longer version.
    static_cast<void>(mToolVersion.TryAssign("RenderDoc application API "));
    constexpr usize VERSION_COMPONENT_COUNT = 3;
    constexpr usize DECIMAL_DIGITS = 10;
    constexpr uint32 DECIMAL_BASE = 10;
    const StaticArray<int32, VERSION_COMPONENT_COUNT> components{{major, minor, patch}};
    for (usize component = 0; component < components.GetSize(); ++component)
    {
        StaticArray<char, DECIMAL_DIGITS> digits{};
        usize count = 0;
        uint32 value = static_cast<uint32>(components[component]);
        do
        {
            digits[DECIMAL_DIGITS - 1 - count] = static_cast<char>('0' + value % DECIMAL_BASE);
            value /= DECIMAL_BASE;
            ++count;
        } while (value != 0);
        if (component != 0)
        {
            static_cast<void>(mToolVersion.TryAppend("."));
        }
        static_cast<void>(mToolVersion.TryAppend({digits.GetData() + DECIMAL_DIGITS - count, count}));
    }
}
void RenderDocCaptureAdapter::Release() noexcept
{
    internal::GraphicsCaptureCleanup cleanup;
    Abandon(mActive, cleanup);
    mApiOrNull = nullptr;
    mDeviceOrNull = nullptr;
}
GraphicsCaptureTool RenderDocCaptureAdapter::GetTool() const noexcept
{
    return GraphicsCaptureTool::RenderDoc;
}
internal::GraphicsCaptureAdapterState RenderDocCaptureAdapter::QueryState() noexcept
{
    return
    {
        .IsToolAttached = mApiOrNull != nullptr,
        .IsRestartRequired = mApiOrNull == nullptr,
        .IsExternalCaptureActive =
            mApiOrNull != nullptr && mApiOrNull->IsFrameCapturing() != 0 && mIsCapturing == false,
        .CanCaptureOffscreen = true,
        .CaptureScope = "Vulkan instance dispatch target; wildcard window",
    };
}
GraphicsCaptureError RenderDocCaptureAdapter::BeginFrameCapture(const internal::GraphicsCaptureStart& start) noexcept
{
    mStartDiagnosticOrNull = nullptr;
    if (mApiOrNull == nullptr || mDeviceOrNull == nullptr)
    {
        mStartDiagnosticOrNull =
            "Relaunch the rendering executable under RenderDoc with application API 1.4.0 or newer";
        return GraphicsCaptureError::RestartRequired;
    }
    if (mApiOrNull->IsFrameCapturing() != 0 || mIsCapturing == true)
    {
        mStartDiagnosticOrNull = "Wait for the existing RenderDoc capture to finish before requesting another";
        return GraphicsCaptureError::Busy;
    }
    mStartDiagnosticOrNull = "Use a fresh writable capture destination with a shorter native path";
    // A completed request owns its bundle permanently. Never remove a previous capture.
    mHasBundle = false;
    mActive = {};
    const char* previousOrNull = mApiOrNull->GetCaptureFilePathTemplate();
    StaticArray<char, PATH_MAX> absoluteRoot{};
    if (previousOrNull == nullptr || mPreviousTemplate.TryAssign(previousOrNull) != StringStatus::Ok ||
        realpath(start.Destination, absoluteRoot.GetData()) == nullptr ||
        mArtifact.TryAssign(start.ArtifactStem) != StringStatus::Ok ||
        mArtifact.TryAppend(BUNDLE_EXTENSION) != StringStatus::Ok ||
        mBundlePath.TryAssign(absoluteRoot.GetData()) != StringStatus::Ok ||
        mBundlePath.TryAppend("/") != StringStatus::Ok ||
        mBundlePath.TryAppend(mArtifact.GetView()) != StringStatus::Ok)
    {
        return GraphicsCaptureError::NativeCaptureFailed;
    }
    NativePath captureTemplate = mBundlePath;
    if (captureTemplate.TryAppend("/frame") != StringStatus::Ok || mkdir(mBundlePath.GetData(), S_IRWXU) != 0)
    {
        return GraphicsCaptureError::InvalidDestination;
    }
    mHasBundle = true;
    mActive = start.Identity;
    mFirstCapture = mApiOrNull->GetNumCaptures();
    mApiOrNull->SetCaptureFilePathTemplate(captureTemplate.GetData());
    mHasTemplate = true;
    mStartDiagnosticOrNull =
        "Relaunch under RenderDoc and register the selected build's Vulkan capture layer before Vulkan starts";
    mApiOrNull->StartFrameCapture(mDeviceOrNull, nullptr);
    mIsCapturing = mApiOrNull->IsFrameCapturing() != 0;
    if (mIsCapturing == false)
    {
        restoreTemplate();
        static_cast<void>(rmdir(mBundlePath.GetData()));
        mHasBundle = false;
        mActive = {};
        return GraphicsCaptureError::NativeCaptureFailed;
    }
    return GraphicsCaptureError::None;
}
void RenderDocCaptureAdapter::restoreTemplate() noexcept
{
    if (mHasTemplate == true)
    {
        mApiOrNull->SetCaptureFilePathTemplate(mPreviousTemplate.GetData());
        mHasTemplate = false;
    }
}
GraphicsCaptureError RenderDocCaptureAdapter::EndFrameCapture(GraphicsCaptureIdentity identity) noexcept
{
    if (identity != mActive || mIsCapturing == false)
    {
        return GraphicsCaptureError::NativeCaptureFailed;
    }
    // EndFrameCapture is synchronous and may drain the captured work/write to disk.
    // Do not report success from IsFrameCapturing alone or from an earlier capture.
    bool hasSucceeded = mApiOrNull->EndFrameCapture(mDeviceOrNull, nullptr) == 1;
    mIsCapturing = mApiOrNull->IsFrameCapturing() != 0;
    if (mIsCapturing == true)
    {
        // A failed native stop must be cleaned up before reporting a terminal outcome;
        // the capture owner does not call Abandon again after a finalization report.
        hasSucceeded = false;
        discardCapture();
    }
    restoreTemplate();
    bool isVerified = false;
    const uint32 captureCount = mApiOrNull->GetNumCaptures();
    if (hasSucceeded == true && mIsCapturing == false && captureCount > mFirstCapture &&
        captureCount - mFirstCapture == 1)
    {
        uint32 pathLength = 0;
        StaticArray<char, NATIVE_PATH_BYTES> path{};
        if (mApiOrNull->GetCapture(mFirstCapture, nullptr, &pathLength, nullptr) == 1 && pathLength > 0 &&
            pathLength <= path.GetSize() &&
            mApiOrNull->GetCapture(mFirstCapture, path.GetData(), &pathLength, nullptr) == 1 && pathLength > 0 &&
            pathLength <= path.GetSize() && path[pathLength - 1] == '\0')
        {
            const std::string_view capturePath{path.GetData(), pathLength - 1};
            const std::string_view bundle = mBundlePath.GetView();
            if (capturePath.starts_with(bundle) == true && capturePath.size() > bundle.size() &&
                capturePath[bundle.size()] == '/' && capturePath.ends_with(".rdc") == true)
            {
                const std::string_view name = capturePath.substr(bundle.size() + 1);
                filesystem::Directory directory;
                filesystem::File file;
                isVerified = name.find('/') == std::string_view::npos && directory.Open(bundle).Succeeded() == true &&
                             directory.OpenRead(name, file).Succeeded() == true && file.Size() > 0;
            }
        }
    }
    const internal::GraphicsCaptureFinalization finalization
    {
        .Error = isVerified == true ? GraphicsCaptureError::None : GraphicsCaptureError::NativeCaptureFailed,
        .ArtifactOrNull = mArtifact.GetData(),
        .IsArtifactVerified = isVerified,
        .IsArtifactPreserved = mHasBundle,
        .ToolVersionOrNull = mToolVersion.GetData(),
        .DiagnosticOrNull = isVerified == true
                                ? nullptr
                                : "RenderDoc did not verify exactly one new nonempty .rdc in the request bundle; "
                                  "inspect the preserved bundle and relaunch under a compatible RenderDoc runtime",
        .ShaderSourceOrNull = SHADER_SOURCE,
    };
    internal::ReportGraphicsCaptureFinalization(identity, finalization);
    // Native capture is terminal. The bundle is now owned by the reported artifact,
    // including an empty/partial bundle on failure, and survives session teardown.
    mHasBundle = false;
    mActive = {};
    return GraphicsCaptureError::None;
}
void RenderDocCaptureAdapter::PollFinalization(GraphicsCaptureIdentity) noexcept
{
    // EndFrameCapture reports synchronously.
}
void RenderDocCaptureAdapter::Abandon(GraphicsCaptureIdentity identity,
                                      internal::GraphicsCaptureCleanup& outCleanup) noexcept
{
    if (identity != mActive || mApiOrNull == nullptr)
    {
        return;
    }
    discardCapture();
    restoreTemplate();
    // Discard produces no capture; remove only an empty directory that we created.
    if (mHasBundle == true && rmdir(mBundlePath.GetData()) != 0)
    {
        outCleanup.IsArtifactPreserved = true;
        const std::string_view name = mArtifact.GetView();
        std::memcpy(outCleanup.Artifact.GetData(), name.data(), name.size() + 1);
    }
    mHasBundle = false;
    mActive = {};
}
void RenderDocCaptureAdapter::discardCapture() noexcept
{
    if (mIsCapturing == true)
    {
        if (mApiOrNull->DiscardFrameCapture(mDeviceOrNull, nullptr) == 0)
        {
            // A failed discard can leave the owned capture live. End only that capture
            // before releasing the instance; any resulting file remains a partial artifact.
            if (mApiOrNull->IsFrameCapturing() != 0)
            {
                static_cast<void>(mApiOrNull->EndFrameCapture(mDeviceOrNull, nullptr));
            }
            LUDUS_LOG_WARN(LOG_CAPTURE, "RenderDoc discard failed; inspect the request bundle before retrying");
        }
        mIsCapturing = false;
    }
}
void InitializeRenderDocRuntime() noexcept
{
    if (gRuntime.IsInitialized == true)
    {
        return;
    }
    gRuntime.IsInitialized = true;
    gRuntime.LibraryOrNull = dlopen("librenderdoc.so", RTLD_NOW | RTLD_NOLOAD);
    if (gRuntime.LibraryOrNull == nullptr)
    {
        return;
    }
    const pRENDERDOC_GetAPI getApiOrNull =
        reinterpret_cast<pRENDERDOC_GetAPI>(dlsym(gRuntime.LibraryOrNull, "RENDERDOC_GetAPI"));
    if (getApiOrNull != nullptr && getApiOrNull(eRENDERDOC_API_Version_1_4_0, &gRuntime.ApiOrNull) != 1)
    {
        gRuntime.ApiOrNull = nullptr;
    }
}
namespace
{
int32 GetNegotiatedRenderDocApi(RENDERDOC_Version, void** outApi) noexcept
{
    *outApi = gRuntime.ApiOrNull;
    return gRuntime.ApiOrNull != nullptr ? 1 : 0;
}
} // namespace
void RegisterRenderDocCaptureAdapter(void* instance) noexcept
{
    RenderDocCaptureAdapter& adapter = gAdapters[internal::GetBoundOwnerSlot()];
    adapter.Initialize(GetNegotiatedRenderDocApi, instance);
    internal::SetGraphicsCaptureAdapter(&adapter);
}
void ReleaseRenderDocCaptureAdapter() noexcept
{
    gAdapters[internal::GetBoundOwnerSlot()].Release();
}
} // namespace ludus::graphics::rhi::backend
