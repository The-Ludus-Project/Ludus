#pragma once

#include "device_camera.h"
#include "device_package.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>

#include "cooked_scene.h"

#include <string_view>

namespace ludus::device_player
{
/// Whether this player's World extraction can feed the graph: its vertex, instance, scene-input and per-draw value
/// interface must equal Engine Raster's.
[[nodiscard]] bool IsDeviceGraphInterface(const graphics::renderer::RenderGraphPackage& graph) noexcept;

/// An sRGB-coded RGBA8 copy of the graph's exported image, tightly packed from the top row down.
struct DeviceFrame final
{
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
    foundation::Array<foundation::uint8> Pixels;
};

/// Draws one admitted package with its own graph. Setup and GPU completion are polled, never waited for, so a UIKit
/// main thread stays responsive. Owner thread only; the package and device outlive this object.
class DeviceRenderer final
{
public:
    enum class Step : foundation::uint8
    {
        Pending, ///< Setup or the previous frame is still running; call again on the next display refresh.
        Drawn,   ///< A frame was submitted.
        Idle,    ///< The image is current; nothing was submitted.
        Skipped, ///< The drawable is unavailable right now.
        Failed,  ///< Drawing stopped; see GetProblem.
    };
    /// Start preparing the graph for a drawable size. False with GetProblem when the World or graph is refused.
    [[nodiscard]] bool Open(graphics::rhi::DeviceHandle device,
                            graphics::rhi::SurfaceHandle surface,
                            const DevicePackage& package) noexcept;
    /// Advance setup, or draw the camera's view into a drawable of this size in physical pixels.
    /// @param shouldPresent False renders the graph's image without acquiring the surface.
    [[nodiscard]] Step Advance(const DeviceCamera& camera,
                               foundation::uint32 width,
                               foundation::uint32 height,
                               bool shouldPresent = true) noexcept;
    /// Submit the next frame even when the view did not change, for example after a drawable was lost.
    void RequestFrame() noexcept;
    /// Wait a bounded time for the submitted frame before the app stops drawing. False when it did not finish.
    [[nodiscard]] bool Drain() noexcept;
    /// Frames whose GPU work completed since Open.
    [[nodiscard]] foundation::uint64 GetCompletedFrames() const noexcept;
    /// What stopped the player and how to repair it; empty while drawing is possible.
    [[nodiscard]] std::string_view GetProblem() const noexcept;
    /// Copy the latest completed image. Blocks for the readback; call after a frame completes.
    [[nodiscard]] bool ReadFrame(DeviceFrame& outFrame) noexcept;

private:
    enum class Phase : foundation::uint8
    {
        Empty,
        Compositor,
        CompositorViews,
        Graph,
        Scene,
        Presentation,
        Ready,
        Failed,
    };
    [[nodiscard]] graphics::rhi::RasterStatus prepare(const DeviceCamera& camera) noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus initializeGraph() noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus updateScene(const DeviceCamera& camera) noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus preparePresentation() noexcept;
    [[nodiscard]] Step draw(bool shouldPresent) noexcept;
    [[nodiscard]] bool observeCompletion() noexcept;
    Step fail(std::string_view problem) noexcept;

    const DevicePackage* mPackageOrNull = nullptr;
    graphics::rhi::DeviceHandle mDevice;
    graphics::rhi::SurfaceHandle mSurface;
    cooked_scene::CookedSceneInputs mScene;
    graphics::renderer::RenderGraph mGraph;
    graphics::renderer::Renderer mCompositor;
    graphics::renderer::Presentation mPresentation;
    graphics::rhi::SubmissionToken mCompletion;
    std::string_view mProblem;
    FitRectangle mFit;
    foundation::uint32 mDrawableWidth = 0;
    foundation::uint32 mDrawableHeight = 0;
    foundation::uint32 mColorResource = 0;
    foundation::uint64 mViewRevision = 0;
    foundation::uint64 mCompletedFrames = 0;
    Phase mPhase = Phase::Empty;
    bool mIsSrgbExport = true;
    bool mHasPendingStatus = false;
    bool mHasPresentation = false;
    bool mHasOutstandingFrame = false;
    bool mShouldDraw = false;
    /// The drawable size changed, so the presentation must map the image again.
    bool mShouldPresentAnew = false;
    graphics::renderer::ViewDescription mView;
};
} // namespace ludus::device_player
