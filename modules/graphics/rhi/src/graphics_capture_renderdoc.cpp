#include "internal/graphics_capture_renderdoc.h"

#include "internal/owner.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>

#include <cstring>
#include <string_view>

#if defined(LUDUS_PLATFORM_WINDOWS)
#    include <windows.h>
#else
#    include <dlfcn.h>
#    include <limits.h>
#    include <stdlib.h>
#    include <sys/stat.h>
#    include <unistd.h>
#endif

// Thanks to Baldur Karlsson and RenderDoc contributors, "In-application API" and
// renderdoc_app.h, RenderDoc v1.36, for API negotiation, the Vulkan dispatch-pointer
// conversion, ID3D12Device/HWND targeting, explicit capture/discard and capture enumeration:
// https://renderdoc.org/docs/in_application_api.html
// https://github.com/baldurk/renderdoc/blob/v1.36/renderdoc/api/app/renderdoc_app.h
// Capture naming in core/core.cpp, RenderDoc::CreateRDC, can overwrite existing files.
// Each request therefore exclusively creates a bundle before giving RenderDoc its template.
// Linux uses the instance dispatch target with a wildcard window. Windows looks up
// the selected HWND at frame start and uses a wildcard for offscreen frames.

namespace ludus::graphics::rhi::backend
{
namespace
{
using namespace foundation;
namespace filesystem = foundation::filesystem;
constexpr logging::LogCategory LOG_CAPTURE{"RHI"};
constexpr std::string_view BUNDLE_EXTENSION = ".renderdoc";
constexpr const char* VULKAN_SHADER_SOURCE =
    "SPIR-V; authored source and stepping require matching shader debug information; "
    "multi-device, ray-tracing and external-memory replay are not qualified";
constexpr const char* DIRECT3D12_SHADER_SOURCE =
    "DXIL; authored source and stepping require matching shader debug information; "
    "multi-device, DXR and shared-resource replay are not qualified";

#if defined(LUDUS_PLATFORM_WINDOWS)
// Thanks to Microsoft, "GetFullPathNameW function (fileapi.h)", for resolving a
// relative destination once with bounded caller storage:
// https://learn.microsoft.com/windows/win32/api/fileapi/nf-fileapi-getfullpathnamew
// RenderDoc exchanges UTF-8 paths. Win32 directory operations use UTF-16.
constexpr usize WINDOWS_PATH_UNITS = filesystem::MAX_ROOT_BYTES + GRAPHICS_CAPTURE_NAME_BYTES + 2;
using WindowsPath = StaticArray<wchar_t, WINDOWS_PATH_UNITS>;

bool DecodeWindowsPath(const char* path, WindowsPath& outPath) noexcept
{
    return MultiByteToWideChar(CP_UTF8,
                               MB_ERR_INVALID_CHARS,
                               path,
                               -1,
                               outPath.GetData(),
                               static_cast<int32>(outPath.GetSize())) > 0;
}

void NormalizeWindowsSeparators(char* path) noexcept
{
    for (; *path != '\0'; ++path)
    {
        if (*path == '\\')
        {
            *path = '/';
        }
    }
}

bool ResolveCaptureRoot(const char* path, StaticArray<char, filesystem::MAX_ROOT_BYTES + 1>& outRoot) noexcept
{
    WindowsPath nativePath;
    WindowsPath absolutePath;
    if (DecodeWindowsPath(path, nativePath) == false)
    {
        return false;
    }
    const DWORD length = GetFullPathNameW(nativePath.GetData(),
                                          static_cast<DWORD>(absolutePath.GetSize()),
                                          absolutePath.GetData(),
                                          nullptr);
    if (length == 0 || length >= absolutePath.GetSize() ||
        WideCharToMultiByte(CP_UTF8,
                            WC_ERR_INVALID_CHARS,
                            absolutePath.GetData(),
                            -1,
                            outRoot.GetData(),
                            static_cast<int32>(outRoot.GetSize()),
                            nullptr,
                            nullptr) == 0)
    {
        return false;
    }
    NormalizeWindowsSeparators(outRoot.GetData());
    return true;
}

bool ReserveCaptureBundle(const char* path) noexcept
{
    WindowsPath nativePath;
    return DecodeWindowsPath(path, nativePath) == true && CreateDirectoryW(nativePath.GetData(), nullptr) != FALSE;
}

bool RemoveEmptyCaptureBundle(const char* path) noexcept
{
    WindowsPath nativePath;
    return DecodeWindowsPath(path, nativePath) == true && RemoveDirectoryW(nativePath.GetData()) != FALSE;
}
#else
bool ResolveCaptureRoot(const char* path, StaticArray<char, filesystem::MAX_ROOT_BYTES + 1>& outRoot) noexcept
{
    static_assert(PATH_MAX <= filesystem::MAX_ROOT_BYTES + 1);
    return realpath(path, outRoot.GetData()) != nullptr;
}

bool ReserveCaptureBundle(const char* path) noexcept
{
    return mkdir(path, S_IRWXU) == 0;
}

bool RemoveEmptyCaptureBundle(const char* path) noexcept
{
    return rmdir(path) == 0;
}
#endif

struct RenderDocRuntime final
{
    void* ApiOrNull = nullptr;
#if !defined(LUDUS_PLATFORM_WINDOWS)
    void* LibraryOrNull = nullptr;
    ~RenderDocRuntime() noexcept
    {
        if (LibraryOrNull != nullptr)
        {
            static_cast<void>(dlclose(LibraryOrNull));
        }
    }
#endif
    RenderDocRuntime() noexcept
    {
#if defined(LUDUS_PLATFORM_WINDOWS)
        const HMODULE moduleOrNull = GetModuleHandleW(L"renderdoc.dll");
        if (moduleOrNull == nullptr)
        {
            return;
        }
        const FARPROC procedureOrNull = GetProcAddress(moduleOrNull, "RENDERDOC_GetAPI");
        static_assert(sizeof(pRENDERDOC_GetAPI) == sizeof(FARPROC));
        pRENDERDOC_GetAPI getApiOrNull;
        std::memcpy(&getApiOrNull, &procedureOrNull, sizeof(getApiOrNull));
#else
        LibraryOrNull = dlopen("librenderdoc.so", RTLD_NOW | RTLD_NOLOAD);
        if (LibraryOrNull == nullptr)
        {
            return;
        }
        const pRENDERDOC_GetAPI getApiOrNull =
            reinterpret_cast<pRENDERDOC_GetAPI>(dlsym(LibraryOrNull, "RENDERDOC_GetAPI"));
#endif
        if (getApiOrNull != nullptr && getApiOrNull(eRENDERDOC_API_Version_1_4_0, &ApiOrNull) != 1)
        {
            ApiOrNull = nullptr;
        }
    }
};

const RenderDocRuntime& GetRenderDocRuntime() noexcept
{
    static const RenderDocRuntime RUNTIME;
    return RUNTIME;
}

int32 GetNegotiatedRenderDocApi(RENDERDOC_Version, void** outApi) noexcept
{
    *outApi = GetRenderDocRuntime().ApiOrNull;
    return *outApi != nullptr ? 1 : 0;
}
StaticArray<RenderDocCaptureAdapter, MAX_DEVICE_OWNERS> gAdapters{};
} // namespace

void RenderDocCaptureAdapter::Initialize(pRENDERDOC_GetAPI getApiOrNull,
                                         Backend backend,
                                         void* deviceOrInstance,
                                         GetRenderDocWindow getWindowOrNull) noexcept
{
    Release();
    LUDUS_ASSERT(deviceOrInstance != nullptr);
    LUDUS_ASSERT(backend == Backend::Vulkan || backend == Backend::Direct3D12);
    mBackend = backend;
    mGetWindowOrNull = getWindowOrNull;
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
    mDeviceOrNull =
        backend == Backend::Vulkan ? RENDERDOC_DEVICEPOINTER_FROM_VKINSTANCE(deviceOrInstance) : deviceOrInstance;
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
    mWindowOrNull = nullptr;
    mGetWindowOrNull = nullptr;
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
        .CaptureScope = mBackend == Backend::Direct3D12
                            ? "D3D12 device; selected HWND when presented, wildcard offscreen"
                            : "Vulkan instance dispatch target; wildcard window",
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
    StaticArray<char, filesystem::MAX_ROOT_BYTES + 1> absoluteRoot{};
    if (previousOrNull == nullptr || mPreviousTemplate.TryAssign(previousOrNull) != StringStatus::Ok ||
        ResolveCaptureRoot(start.Destination, absoluteRoot) == false ||
        mArtifact.TryAssign(start.ArtifactStem) != StringStatus::Ok ||
        mArtifact.TryAppend(BUNDLE_EXTENSION) != StringStatus::Ok ||
        mBundlePath.TryAssign(absoluteRoot.GetData()) != StringStatus::Ok ||
        (mBundlePath.GetView().ends_with('/') == false && mBundlePath.TryAppend("/") != StringStatus::Ok) ||
        mBundlePath.TryAppend(mArtifact.GetView()) != StringStatus::Ok)
    {
        return GraphicsCaptureError::NativeCaptureFailed;
    }
    NativePath captureTemplate = mBundlePath;
    if (captureTemplate.TryAppend("/frame") != StringStatus::Ok || ReserveCaptureBundle(mBundlePath.GetData()) == false)
    {
        return GraphicsCaptureError::InvalidDestination;
    }
    mHasBundle = true;
    mActive = start.Identity;
    mFirstCapture = mApiOrNull->GetNumCaptures();
    mApiOrNull->SetCaptureFilePathTemplate(captureTemplate.GetData());
    mHasTemplate = true;
    mStartDiagnosticOrNull = mBackend == Backend::Direct3D12
                                 ? "Relaunch the rendering executable from RenderDoc before it creates the D3D12 device"
                                 : "Relaunch under RenderDoc and register the selected build's Vulkan capture layer "
                                   "before Vulkan starts";
    mWindowOrNull = mGetWindowOrNull != nullptr ? mGetWindowOrNull() : nullptr;
    mApiOrNull->StartFrameCapture(mDeviceOrNull, mWindowOrNull);
    mIsCapturing = mApiOrNull->IsFrameCapturing() != 0;
    if (mIsCapturing == false)
    {
        restoreTemplate();
        static_cast<void>(RemoveEmptyCaptureBundle(mBundlePath.GetData()));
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
    bool hasSucceeded = mApiOrNull->EndFrameCapture(mDeviceOrNull, mWindowOrNull) == 1;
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
#if defined(LUDUS_PLATFORM_WINDOWS)
            NormalizeWindowsSeparators(path.GetData());
#endif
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
        .ShaderSourceOrNull = mBackend == Backend::Direct3D12 ? DIRECT3D12_SHADER_SOURCE : VULKAN_SHADER_SOURCE,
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
    if (mHasBundle == true && RemoveEmptyCaptureBundle(mBundlePath.GetData()) == false)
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
        if (mApiOrNull->DiscardFrameCapture(mDeviceOrNull, mWindowOrNull) == 0)
        {
            // A failed discard can leave the owned capture live. End only that capture
            // before releasing the instance; any resulting file remains a partial artifact.
            if (mApiOrNull->IsFrameCapturing() != 0)
            {
                static_cast<void>(mApiOrNull->EndFrameCapture(mDeviceOrNull, mWindowOrNull));
            }
            LUDUS_LOG_WARN(LOG_CAPTURE, "RenderDoc discard failed; inspect the request bundle before retrying");
        }
        mIsCapturing = false;
    }
}
void InitializeRenderDocRuntime() noexcept
{
    static_cast<void>(GetRenderDocRuntime());
}

void RegisterRenderDocCaptureAdapter(Backend backend,
                                     void* deviceOrInstance,
                                     GetRenderDocWindow getWindowOrNull) noexcept
{
    RenderDocCaptureAdapter& adapter = gAdapters[internal::GetBoundOwnerSlot()];
    adapter.Initialize(GetNegotiatedRenderDocApi, backend, deviceOrInstance, getWindowOrNull);
    internal::SetGraphicsCaptureAdapter(&adapter);
}

void ReleaseRenderDocCaptureAdapter() noexcept
{
    gAdapters[internal::GetBoundOwnerSlot()].Release();
}
} // namespace ludus::graphics::rhi::backend
