#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/input/keyboard.h>
#include <ludus/platform/base/window.h>
#include <ludus/runtime/game_api/services.h>
#include <ludus/runtime/game_host/host.h>
#include <ludus/runtime/lifecycle/runner.h>

#include "internal/hosted_frame_tracker.h"
#include "internal/world_raster.h"

namespace ludus::runtime::game_host
{
/// Outcome of one attempt to draw an admitted World snapshot.
enum class WorldSubmission : ludus::foundation::uint8
{
    Submitted = 0, // Encoded and submitted; the snapshot's producer work is in flight.
    Waiting = 1,   // Preparation, publication or acquisition is not ready. Retry the same snapshot later.
    Failed = 2     // A permanent frame error for this snapshot. The previous image stays visible.
};

namespace tests
{
struct HostedFrameTraceAccess;
struct FramePresenterAccess;
} // namespace tests

// Owns the Platform window, one explicit RHI device and its borrowed primary surface
// (ADR 0028, "Explicit device and surface"). A headless presenter acquires neither.
// Startup failure keeps the first error and releases what it acquired in reverse
// dependency order: device, which retires the surface, then the window. The same
// presenter drives dynamic editor sessions and static shipping games.
class FramePresenter final
{
public:
    FramePresenter() noexcept;
    ~FramePresenter() noexcept;
    FramePresenter(const FramePresenter&) = delete;
    FramePresenter& operator=(const FramePresenter&) = delete;

    /// Acquire the window and device for a windowed session. A failure releases both before returning.
    /// @param shouldDrawWorld Whether the session draws World snapshots, which needs a portable Raster device with
    /// the engine's Raster World budgets. A build without Engine Raster programs returns RenderingUnavailable.
    [[nodiscard]] RunResult Start(Presentation mode, bool shouldDrawWorld = false) noexcept;
    /// Retire renderer state, the device and the window in that order. Safe to repeat.
    void Stop() noexcept;
    [[nodiscard]] bool Poll() noexcept;
    /// Clear and present one frame. A device still starting, a zero-size target and a skipped
    /// acquisition open no frame and return Ok without counting a presented frame.
    [[nodiscard]] RunResult Present(const game_api::RenderParams& render) noexcept;
    /// Draw an admitted World snapshot through Engine Raster without waiting.
    /// @param meshes Mesh table of the drawable's leased content generation.
    /// @param drawable Engine Raster inputs of the Ready slot.
    /// @param outSubmission Receives whether the snapshot was submitted, should be retried or failed.
    /// @param outFrame Receives the nonzero World frame number of a submitted snapshot; TakeWorldNotice names it.
    /// @return Ok unless the device or surface is lost.
    [[nodiscard]] RunResult
    SubmitWorld(ludus::foundation::BorrowedView<const graphics::renderer::RenderGraphMesh> meshes,
                const WorldDrawable& drawable,
                WorldSubmission& outSubmission,
                ludus::foundation::uint64& outFrame) noexcept;
    /// @brief Take the oldest notice about a submitted World frame, collecting new ones first.
    ///
    /// A hosted window's frames are presented and returned by the Editor's viewport. A window this
    /// presenter shows itself presents each frame at its submission and returns it when the GPU
    /// work completes. Never waits.
    /// @return false when no notice waits.
    [[nodiscard]] bool TakeWorldNotice(WorldFrameNotice& outNotice) noexcept;
    /// Whether World frame tracking was lost; frames then end without presentation notices.
    [[nodiscard]] bool HasWorldTrackingFailed() const noexcept;
    /// Whether no submitted World frame waits for a notice.
    [[nodiscard]] bool IsWorldIdle() const noexcept;
    /// Whether the last World submission's GPU work has finished. True when nothing is in flight.
    [[nodiscard]] bool IsWorldProducerIdle() noexcept;
    /// Read one pixel of the last completed World image as 0xRRGGBB. Pending until the producer finishes.
    [[nodiscard]] graphics::rhi::RasterStatus ReadWorldPixel(ludus::foundation::uint32 x,
                                                             ludus::foundation::uint32 y,
                                                             ludus::foundation::uint32& outRgb) noexcept;
    void FillInput(game_api::FrameInput& frame) const noexcept;
    void ResetInput() noexcept;
    [[nodiscard]] bool ReplaceClearConfiguration(game_api::ByteView artifact,
                                                 ludus::foundation::uint64 digest) noexcept;
    [[nodiscard]] LUDUS_INLINE ludus::foundation::uint64 ClearConfigurationGeneration() const noexcept
    {
        return mClearDigest;
    }
    [[nodiscard]] LUDUS_INLINE ludus::foundation::uint64 PresentedFrames() const noexcept
    {
        return mPresentedFrames;
    }
    /// Whether this presenter owns a device. False for a headless session and after Stop.
    [[nodiscard]] LUDUS_INLINE bool Windowed() const noexcept
    {
        return mHasDevice;
    }
    /// Whether the window can be seen as of the latest Poll(); a headless presenter is always visible.
    /// The host lowers its pacing rate while this is false (high-resolution-time.md, "Native frame pacing").
    [[nodiscard]] LUDUS_INLINE bool IsWindowVisible() const noexcept
    {
        return mWindow.Get() == nullptr || mWindow->GetVisibility() == platform::WindowVisibility::Visible;
    }

private:
    friend struct tests::HostedFrameTraceAccess;
    friend struct tests::FramePresenterAccess;
    void attachKeyboardSink() noexcept;
    // Tests can supply a frame target before beginning the same plan as native Play.
    [[nodiscard]] RunResult startOnWindow() noexcept;
    [[nodiscard]] RunResult advanceStartup() noexcept;
    static lifecycle::StartResult startWindow(void*, foundation::uint64) noexcept;
    static lifecycle::StartResult startDevice(void*, foundation::uint64) noexcept;
    static lifecycle::StartResult pollDevice(void*, foundation::uint64) noexcept;
    static lifecycle::StartResult startRenderer(void*, foundation::uint64) noexcept;
    static lifecycle::StartResult pollRenderer(void*, foundation::uint64) noexcept;
    static lifecycle::StopResult stopRenderer(void*, foundation::uint64) noexcept;
    static lifecycle::StopResult stopDevice(void*, foundation::uint64) noexcept;
    static lifecycle::StopResult stopWindow(void*, foundation::uint64) noexcept;
    // Record a submitted frame with the tracker; frame zero is a clear-path frame.
    void recordSubmission(ludus::foundation::uint64 frame) noexcept;

    ludus::input::InputSystem mInput;
    ludus::foundation::uint64 mInputStep = 0;
    ludus::foundation::core::UniquePtr<ludus::platform::Window> mWindow;
    graphics::rhi::DeviceHandle mDevice;
    graphics::rhi::SurfaceHandle mSurface;
    WorldRaster mWorld;
    HostedFrameTracker mFrames;
    ludus::foundation::uint64 mWorldFrames = 0;
    ludus::foundation::uint64 mSurfacePresentedFrames = 0;
    bool mIsTrackingFrames = false;
    bool mShouldDrawWorld = false;
    bool mIsWorldStarted = false;
    bool mHasDevice = false;
    bool mIsDeviceReady = false;
    game_api::RenderParams mClearConfiguration = {};
    ludus::foundation::uint64 mClearDigest = 0;
    ludus::foundation::uint64 mPresentedFrames = 0;

    static constexpr foundation::usize WINDOW = 0;
    static constexpr foundation::usize DEVICE = 1;
    static constexpr foundation::usize RENDERER = 2;
    static constexpr foundation::usize NODE_COUNT = RENDERER + 1;
    foundation::StaticArray<lifecycle::Node, NODE_COUNT> mPlan{};
    foundation::StaticArray<lifecycle::NodeRecord, NODE_COUNT> mRecords{};
    foundation::StaticArray<foundation::usize, NODE_COUNT> mJournal{};
    lifecycle::Runner mLifecycle;
};
} // namespace ludus::runtime::game_host
