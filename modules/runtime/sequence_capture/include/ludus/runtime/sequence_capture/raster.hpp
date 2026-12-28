#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/gameplay/sequencer/scene_extraction.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>
#include <ludus/graphics/renderer/viewport.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/sequence_capture/runner.hpp>

/// @file
/// Ludus::RuntimeSequenceCapture raster producer: draws each sequence frame through the
/// engine Renderer's RasterViewport on a headless device and reads the display image back.
/// See docs/architecture/sequencer-cinematics.md, "Render modes and history".
///
/// Thanks to Sascha Willems, "Headless Vulkan examples", Headless rendering
/// (https://www.saschawillems.de/blog/2017/09/16/headless-vulkan-examples/#headless-rendering):
/// the bounded submit, wait-for-completion and readback sequence follows that example, here
/// through the portable RHI's submission tokens and readback tickets rather than raw Vulkan.
namespace ludus::runtime::sequence_capture
{
/// Largest physical camera distance from the world origin a view admits, in world units. The
/// renderer receives float32 origin-relative positions, as the Editor's camera adapter does.
inline constexpr foundation::float64 MAX_SEQUENCE_CAMERA_DISTANCE = 10000000.0;

/// Build a reverse-Z view for a sampled camera at the given physical extent.
/// Orthographic lenses use max(VerticalSpan, MinimumVisibleWidth / aspect). The view keeps the
/// Renderer's ordinary culling and ordering (Reference stays false).
/// @param sample Validated camera sample.
/// @param width Positive image width in pixels.
/// @param height Positive image height in pixels.
/// @param outView Replaced only on success.
/// @return Ready, or InvalidDescription for an invalid sample, a camera beyond
/// MAX_SEQUENCE_CAMERA_DISTANCE, a zero extent or a pose that cannot be inverted.
[[nodiscard]] graphics::rhi::RasterStatus TryBuildSequenceView(const gameplay::camera::CameraSample& sample,
                                                               foundation::uint32 width,
                                                               foundation::uint32 height,
                                                               graphics::renderer::ViewDescription& outView) noexcept;

/// Display transform and test fault injection of RasterSequenceFrameRenderer.
struct RasterSequenceSettings final
{
    /// Finite exposure multiplier admitted by LightingOutput.
    foundation::float32 Exposure = 1;
    /// Linear scene target; Linear8 draws flat and unlit textured programs.
    graphics::renderer::ViewportColorMode ColorMode = graphics::renderer::ViewportColorMode::Linear8;
    /// Display curve applied before sRGB encoding.
    graphics::renderer::ToneCurve Curve = graphics::renderer::ToneCurve::Reinhard;
    /// Fault injection: Poll calls that report Pending after the frame's view is prepared and before
    /// it is drawn, as a slow scene preparation would. Zero in ordinary runs.
    foundation::uint32 PreparationDelayPolls = 0;
    /// Fault injection: Poll calls that hold a completed readback ticket, still owning it and the
    /// display-image lease, before copying its bytes, as a slow readback would. Zero in ordinary runs.
    foundation::uint32 ReadbackDelayPolls = 0;
};

/// Which scene item follows which catalog target.
struct RasterSequenceBinding final
{
    /// Index in the items passed to Initialize.
    foundation::usize ItemIndex = gameplay::sequencer::SEQUENCE_NO_INDEX;
    /// Index of the followed target in the catalog the plan was prepared against.
    foundation::usize TargetIndex = gameplay::sequencer::SEQUENCE_NO_INDEX;
    /// Item mesh space to target local space, for example a mesh offset or its half extents.
    foundation::math::Affine3 ItemToTarget{};
};

/// Independent raster images of one scene for SequenceCaptureRunner.
///
/// Bound items follow the frame's object overrides: each frame draws a new snapshot whose bound items take
/// the target's sampled local-to-world composed with ItemToTarget, and omits those of a hidden target. The
/// base items stay unchanged, so no frame inherits another's pose.
///
/// Each frame builds a fresh view from the sampled camera, waits until that exact candidate is the
/// viewport's drawable view (never drawing the previous one), draws it once, waits for its submission,
/// leases the display image and reads it back in bands that fit the device's transfer budget. The
/// lease and each readback ticket are released only after their bytes are copied. Raster frames keep
/// no history, so every image is independent of the order and timing of earlier frames.
///
/// Runs on the device's owner thread, between frames. The Renderer must be Ready with its views and
/// lighting profiles initialized, and Renderer and device must outlive this object; call Reset
/// before Renderer::Reset.
class RasterSequenceFrameRenderer final : public SequenceFrameRenderer
{
public:
    /// Construct an empty producer; performs no GPU work.
    RasterSequenceFrameRenderer() noexcept = default;
    /// Release CPU storage; call Reset first while the device is alive.
    ~RasterSequenceFrameRenderer() noexcept override = default;
    /// Owns a viewport and a snapshot; not copied.
    RasterSequenceFrameRenderer(const RasterSequenceFrameRenderer&) = delete;
    /// Owns a viewport and a snapshot; not copied.
    RasterSequenceFrameRenderer& operator=(const RasterSequenceFrameRenderer&) = delete;

    /// Copy the scene into a renderer snapshot.
    /// @param inoutRenderer Ready Renderer whose InitializeViews and InitializeLighting are Ready.
    /// @param device The Renderer's device.
    /// @param surface Headless (or windowed) surface of device; its frame target follows each image extent.
    /// @param items Opaque scene items with Ready meshes; copied, so the caller may release them.
    /// @param bindings Items that follow catalog targets; copied. Empty for a scene whose objects never animate.
    /// List every item of a target that a sequence can bind and of its descendants, including items whose target
    /// is hidden in the base scene.
    /// @param settings Display transform and fault injection.
    /// @return Ready, InvalidState when already initialized, InvalidDescription for a binding outside the items or
    /// without a target, CapacityExceeded when a copy cannot be allocated, or the Renderer's snapshot rejection.
    [[nodiscard]] graphics::rhi::RasterStatus
    Initialize(graphics::renderer::Renderer& inoutRenderer,
               graphics::rhi::DeviceHandle device,
               graphics::rhi::SurfaceHandle surface,
               foundation::BorrowedView<const graphics::renderer::SceneItem> items,
               foundation::BorrowedView<const RasterSequenceBinding> bindings,
               const RasterSequenceSettings& settings) noexcept;
    /// Start a frame; prepares new targets when the extent changes.
    /// @return Success, InvalidState before Initialize or with a frame in flight, InvalidArgument for a
    /// camera the view cannot represent, UnsupportedAnimation for an override whose target no binding names,
    /// or RenderFailed when the Renderer rejects the posed scene or the viewport its targets.
    [[nodiscard]] SequenceCaptureStatus
    Begin(const SequenceCaptureFrame& frame,
          foundation::BorrowedView<const gameplay::sequencer::SequenceTargetOverride> overrides,
          foundation::uint32 width,
          foundation::uint32 height) noexcept override;
    /// Advance preparation, drawing and readback by at most one step; see SequenceFrameRenderer::Poll.
    [[nodiscard]] SequenceCaptureStatus Poll(SequenceFrameImage& outImage) noexcept override;
    /// Drop the frame in flight: release any readback ticket and display lease. Submitted GPU work and
    /// readback sources are retained by the RHI until they retire.
    void Abandon() noexcept override;
    /// Abandon any frame, release the viewport and snapshot and return to the uninitialized state.
    /// Requires a live device; call before Renderer::Reset.
    void Reset() noexcept;

private:
    enum class Phase : foundation::uint8
    {
        Idle,
        PreparingTargets,
        PreparingView,
        Rendering,
        Completing,
        Acquiring,
        ReadingBack,
        Complete,
    };
    [[nodiscard]] SequenceCaptureStatus
    poseScene(foundation::BorrowedView<const gameplay::sequencer::SequenceTargetOverride> overrides) noexcept;
    [[nodiscard]] SequenceCaptureStatus pollReadback() noexcept;
    [[nodiscard]] SequenceCaptureStatus requestBand() noexcept;
    void releaseFrameResources() noexcept;

    graphics::renderer::Renderer* mRendererOrNull = nullptr;
    graphics::renderer::RasterViewport mViewport;
    graphics::renderer::Snapshot mSnapshot{};
    graphics::renderer::ViewDescription mView{};
    graphics::renderer::ViewportFrame mLease{};
    graphics::renderer::ViewportImage mImage{};
    graphics::rhi::DeviceHandle mDevice{};
    graphics::rhi::SurfaceHandle mSurface{};
    graphics::rhi::SubmissionToken mCompletion{};
    graphics::rhi::ReadbackTicket mTicket{};
    foundation::Array<graphics::renderer::SceneItem> mItems;
    foundation::Array<graphics::renderer::SceneItem> mPosedItems;
    foundation::Array<RasterSequenceBinding> mBindings;
    /// Per item: index of the binding it follows, or SEQUENCE_NO_INDEX.
    foundation::Array<foundation::usize> mItemBindings;
    /// Per catalog target up to the largest bound one: this frame's override, or SEQUENCE_NO_INDEX.
    foundation::Array<foundation::usize> mTargetOverrides;
    foundation::Array<foundation::uint8> mPixels;
    RasterSequenceSettings mSettings{};
    foundation::usize mRowsPerBand = 0;
    foundation::uint32 mWidth = 0;
    foundation::uint32 mHeight = 0;
    foundation::uint32 mNextBandRow = 0;
    foundation::uint32 mBandRows = 0;
    foundation::uint32 mDelayPolls = 0;
    Phase mPhase = Phase::Idle;
    bool mHasViewport = false;
    bool mHasLease = false;
    bool mHasTicket = false;
};
} // namespace ludus::runtime::sequence_capture
