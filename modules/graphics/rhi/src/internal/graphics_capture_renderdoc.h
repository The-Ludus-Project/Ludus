#pragma once

#include <ludus/foundation/base/compiler.h>

#include "graphics_capture.h"

#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <renderdoc_app.h>

namespace ludus::graphics::rhi::backend
{
/// Private, owner-thread control of an already attached RenderDoc runtime. Initialize
/// negotiates only API 1.4.0 (including discard); the API and Vulkan instance must outlive it.
/// The explicit entry point also lets tests exercise the production adapter without injection.
class RenderDocCaptureAdapter final : public internal::GraphicsCaptureAdapter
{
public:
    void Initialize(pRENDERDOC_GetAPI getApiOrNull, void* instance) noexcept;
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

/// Detect only an already loaded runtime before Vulkan initialization; never inject or load it.
void InitializeRenderDocRuntime() noexcept;
/// Register the bound device owner's adapter after Vulkan initialization. instance is a live VkInstance.
void RegisterRenderDocCaptureAdapter(void* instance) noexcept;
/// Release after the facade ends the capture session and before destroying the Vulkan instance.
void ReleaseRenderDocCaptureAdapter() noexcept;
} // namespace ludus::graphics::rhi::backend
