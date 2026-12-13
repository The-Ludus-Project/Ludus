#pragma once

// Engine Raster drawing of admitted World snapshots on FramePresenter's explicit device
// (ADR 0028, "Explicit device and surface"). Every call returns without waiting: preparation
// and scene publication report Pending and advance on later calls, so the host loop keeps
// polling its platform, supervisor and completions while the renderer prepares.

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>

#include "internal/frame_admission.h"

namespace ludus::runtime::game_host
{
/// Owns the Raster render graph and its surface compositor for one device. Loop-thread only.
class WorldRaster final
{
public:
    WorldRaster() noexcept = default;
    ~WorldRaster() noexcept;
    WorldRaster(const WorldRaster&) = delete;
    WorldRaster& operator=(const WorldRaster&) = delete;

    /// Whether this build carries the Engine Raster programs hosted World presentation needs.
    [[nodiscard]] static bool IsAvailable() noexcept;

    /// Bind a Ready device. Preparation starts on the first Prepare call.
    void Start(graphics::rhi::DeviceHandle device) noexcept;
    /// Advance preparation for a drawable extent. Ready once the graph, compositor and presentation for this
    /// extent are prepared; Pending while they prepare; a failure is terminal for the session.
    [[nodiscard]] graphics::rhi::RasterStatus Prepare(foundation::uint32 width, foundation::uint32 height) noexcept;
    /// Publish a drawable to the graph. Ready once it is the drawable scene; Pending while it prepares.
    /// Call again with the same drawable until it settles. A failure preserves the previous drawable scene.
    /// @param meshes Mesh table of the drawable's content generation, alive until the next Publish settles.
    [[nodiscard]] graphics::rhi::RasterStatus
    Publish(foundation::BorrowedView<const graphics::renderer::RenderGraphMesh> meshes,
            const WorldDrawable& drawable) noexcept;
    /// Whether the previous submission's GPU work has finished, so a new scene may be published and encoded.
    [[nodiscard]] bool IsProducerIdle() noexcept;
    /// Record the published scene into the frame acquired on surface.
    [[nodiscard]] graphics::rhi::RasterStatus Encode(graphics::rhi::SurfaceHandle surface) noexcept;
    /// Hand the graph the token EndFrame returned for the last Encode, or a null token after a failed EndFrame.
    [[nodiscard]] graphics::rhi::RasterStatus Confirm(graphics::rhi::SubmissionToken completion) noexcept;
    /// Read one pixel of the last completed output as 0xRRGGBB. Pending until the producer finishes.
    [[nodiscard]] graphics::rhi::RasterStatus
    ReadPixel(foundation::uint32 x, foundation::uint32 y, foundation::uint32& outRgb) noexcept;
    /// Release renderer state while the device is still alive.
    void Stop() noexcept;

private:
    enum class Stage : foundation::uint8
    {
        Idle = 0,
        Compositor = 1,
        Views = 2,
        Graph = 3,
        Presentation = 4,
        Ready = 5,
        Failed = 6
    };

    [[nodiscard]] graphics::rhi::RasterStatus advance() noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus startPresentation() noexcept;

    graphics::rhi::DeviceHandle mDevice;
    graphics::renderer::RenderGraph mGraph;
    graphics::renderer::Renderer mCompositor;
    graphics::renderer::Presentation mPresentation;
    graphics::rhi::SubmissionToken mLastSubmission;
    graphics::rhi::ReadbackTicket mReadback;
    RenderFrameIdentity mPublished;
    RenderFrameIdentity mPublishing; // Drawable of the Update that still prepares.
    Stage mStage = Stage::Idle;
    foundation::uint32 mColorResource = 0;
    foundation::uint32 mWidth = 0;
    foundation::uint32 mHeight = 0;
    foundation::uint32 mPendingWidth = 0; // Extent the graph initializes with.
    foundation::uint32 mPendingHeight = 0;
    foundation::uint64 mSceneRevision = 0;
    foundation::uint64 mInstanceRevision = 0;
    foundation::uint64 mLightRevision = 0;
    foundation::uint64 mInstanceDigest = 0;
    foundation::uint64 mLightDigest = 0;
    foundation::uint64 mGeometryGeneration = 0;
    bool mIsStarted = false;
    bool mHasPresentation = false;
    bool mIsPublishing = false;
    bool mHasPublished = false; // Whether mPublished is the graph's drawable scene.
    bool mHasSubmission = false;
    bool mIsReading = false;
    bool mShouldPreparePresentation = false;
};
} // namespace ludus::runtime::game_host
