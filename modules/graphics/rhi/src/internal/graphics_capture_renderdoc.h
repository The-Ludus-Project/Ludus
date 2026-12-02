#pragma once

#include <ludus/foundation/base/compiler.h>

#include "graphics_capture.h"

#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <renderdoc_app.h>

namespace ludus::graphics::rhi::backend
{
/// The selected native window for this frame, or null for an offscreen target.
using GetRenderDocWindow = void* (*)() noexcept;

/// Private, owner-thread control of an already attached RenderDoc runtime. Initialize
/// negotiates only API 1.4.0 (including discard); the API and native device or instance must outlive it.
/// The explicit entry point also lets tests exercise the production adapter without injection.
class RenderDocCaptureAdapter final : public internal::GraphicsCaptureAdapter
{
public:
    void Initialize(pRENDERDOC_GetAPI getApiOrNull,
                    Backend backend,
                    void* deviceOrInstance,
                    GetRenderDocWindow getWindowOrNull = nullptr) noexcept;
    void Release() noexcept;
    [[nodiscard]] GraphicsCaptureTool GetTool() const noexcept override;
    [[nodiscard]] internal::GraphicsCaptureAdapterState QueryState() noexcept override;
    [[nodiscard]] GraphicsCaptureError BeginFrameCapture(const internal::GraphicsCaptureStart& start) noexcept override;
    [[nodiscard]] LUDUS_INLINE const char* GetStartFailureDiagnosticOrNull() const noexcept override
    {
        return mStartDiagnosticOrNull;
    }
    [[nodiscard]] GraphicsCaptureError EndFrameCapture(GraphicsCaptureIdentity identity) noexcept override;
    void PollFinalization(GraphicsCaptureIdentity identity) noexcept override;
    void Abandon(GraphicsCaptureIdentity identity, internal::GraphicsCaptureCleanup& outCleanup) noexcept override;

private:
    // Native root plus bundle/name separators and the longest artifact name.
    static constexpr foundation::usize NATIVE_PATH_BYTES =
        foundation::filesystem::MAX_ROOT_BYTES + GRAPHICS_CAPTURE_NAME_BYTES + 2;
    using NativePath = foundation::StaticString<NATIVE_PATH_BYTES>;
    using ArtifactName = foundation::StaticString<GRAPHICS_CAPTURE_NAME_BYTES>;
    void restoreTemplate() noexcept;
    void discardCapture() noexcept;
    RENDERDOC_API_1_4_0* mApiOrNull = nullptr;
    void* mDeviceOrNull = nullptr;
    void* mWindowOrNull = nullptr;
    GetRenderDocWindow mGetWindowOrNull = nullptr;
    Backend mBackend = Backend::Vulkan;
    const char* mStartDiagnosticOrNull = nullptr;
    GraphicsCaptureIdentity mActive;
    NativePath mBundlePath;
    NativePath mPreviousTemplate;
    ArtifactName mArtifact;
    foundation::StaticString<GRAPHICS_CAPTURE_DIAGNOSTIC_BYTES> mToolVersion;
    foundation::uint32 mFirstCapture = 0;
    bool mIsCapturing = false;
    bool mHasTemplate = false;
    bool mHasBundle = false;
};

/// Look for the already attached runtime before the native API creates a device.
void InitializeRenderDocRuntime() noexcept;
/// Register the bound owner's live ID3D12Device or VkInstance and its optional frame-window lookup.
void RegisterRenderDocCaptureAdapter(Backend backend,
                                     void* deviceOrInstance,
                                     GetRenderDocWindow getWindowOrNull = nullptr) noexcept;
/// Release after the facade ends the capture session and before releasing the native device or instance.
void ReleaseRenderDocCaptureAdapter() noexcept;
} // namespace ludus::graphics::rhi::backend
