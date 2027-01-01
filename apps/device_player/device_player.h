#pragma once

#include "device_camera.h"
#include "device_package.h"
#include "device_renderer.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/graphics/rhi/adapter.h>
#include <ludus/input/touch.h>
#include <ludus/platform/native_window.h>

#include <string_view>

namespace ludus::device_player
{
enum class PlayerState : foundation::uint8
{
    Empty,     ///< No package yet.
    Rejected,  ///< The package was refused. Nothing is drawn.
    Preparing, ///< The package is admitted and the first frame is not on the GPU yet.
    Running,   ///< Frames of the package's own graph have completed.
    Failed,    ///< The GPU or the graph stopped. Open can start again with the same package.
};

/// Loads, draws and navigates one demo. A native host owns the window, the display clock and the touch stream; it calls
/// everything here on one thread.
class DevicePlayer final
{
public:
    DevicePlayer() noexcept = default;
    ~DevicePlayer() noexcept;
    DevicePlayer(const DevicePlayer&) = delete;
    DevicePlayer& operator=(const DevicePlayer&) = delete;
    /// Take a loaded package and start at its captured view.
    void Adopt(foundation::core::UniquePtr<DevicePackage> package) noexcept;
    /// Record why the package was refused.
    void Reject(PackageProblem problem) noexcept;
    /// Create a GPU device for a borrowed window and start preparing the retained package. Any earlier device is
    /// released first, so this also recovers from a lost device or a replaced view. The camera keeps its place.
    [[nodiscard]] bool Open(const platform::NativeWindowInfo& window) noexcept;
    /// Release the device. The package and camera stay for a later Open. Call before the window goes away.
    void Close() noexcept;
    /// Accept touches for a drawable generation; zero stops input and ends held gestures.
    void SetInputGeneration(foundation::uint64 generation) noexcept;
    void Ingest(const input::TouchRecord& record) noexcept;
    /// Apply touches and draw into a drawable of this size, in physical pixels.
    DeviceRenderer::Step
    Advance(foundation::uint32 width, foundation::uint32 height, bool shouldPresent = true) noexcept;
    /// Finish the submitted frame before the app stops drawing in the background.
    void Suspend() noexcept;
    void ResetView() noexcept;
    [[nodiscard]] bool IsAtCapturedView() const noexcept;
    [[nodiscard]] PlayerState GetState() const noexcept;
    /// Rejection or failure with its repair; empty otherwise.
    [[nodiscard]] std::string_view GetProblem() const noexcept;
    [[nodiscard]] PackageStatus GetPackageStatus() const noexcept;
    /// The admitted package, or null.
    [[nodiscard]] const DevicePackage* GetPackageOrNull() const noexcept;
    [[nodiscard]] foundation::uint64 GetCompletedFrames() const noexcept;
    [[nodiscard]] bool ReadFrame(DeviceFrame& outFrame) noexcept;
    /// Name the GPU and driver of the open device, for the launch record. @return False without a ready device.
    [[nodiscard]] bool GetAdapter(graphics::rhi::AdapterInfo& outAdapter) const noexcept;

private:
    // Released in reverse order: the renderer's graph borrows the package.
    foundation::core::UniquePtr<DevicePackage> mPackageOrNull;
    foundation::core::UniquePtr<DeviceRenderer> mRendererOrNull;
    graphics::rhi::DeviceHandle mDevice;
    graphics::rhi::SurfaceHandle mSurface;
    DeviceCamera mCamera;
    input::TouchReducer mTouches;
    PackageProblem mProblem;
    std::string_view mFailure;
    foundation::uint64 mStep = 0;
    PlayerState mState = PlayerState::Empty;
    bool mHasDevice = false;
};
} // namespace ludus::device_player
