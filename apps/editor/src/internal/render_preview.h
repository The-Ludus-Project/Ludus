#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/viewport_frame.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/native_interop.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/platform/native_window.h>

#include "internal/browser_viewport_backend.h"
#include "internal/editor_camera_controller.h"
#include "internal/preview_shader_set.h"
#include "internal/preview_shading.h"
#include "internal/ray_path_overlay.h"
#include "internal/render_scene.h"
#include "internal/viewport_antialiasing.h"
#include "internal/viewport_frame_pump.h"
#include "internal/viewport_frame_source.h"
#include "internal/viewport_size.h"
#include "internal/viewport_statistics.h"
#include "internal/world_surface_bake.h"

#include <ludus/gameplay/traversal/walking_controller.h>

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QSize>

namespace ludus::graphics::renderer
{
// Declared in ludus/graphics/renderer/render_graph.hpp, which this header does not need to parse.
enum class RenderGraphExecution : foundation::uint8;
} // namespace ludus::graphics::renderer

namespace ludus::editor
{
class BrowserRenderGraph;
class PreviewGpuGeneration;
struct FittedStartView;
struct ResolvedWorldCamera;
/// How the World viewport chooses the base exposure of its clustered deferred graph output.
enum class ViewportExposureMode : foundation::uint8
{
    /// Meter the World's Earth Atmosphere and directional lights with an incident-light meter; Worlds without an
    /// enabled Atmosphere keep the graph's exposure, whose scale their authored lights were chosen for.
    Automatic,
    /// A camera exposure value at ISO 100 chosen by the user.
    Manual,
    /// The graph's authored ToneMap multiplier.
    Graph,
};
/// Base exposure resolved for one graph view (ViewDescription::Exposure and ExposureValue100).
struct ViewportExposure final
{
    graphics::renderer::ExposureMode Mode = graphics::renderer::ExposureMode::Graph;
    /// Meaningful when Mode is Physical.
    foundation::float32 ExposureValue100 = 0;
};
/// Identity of a completed producer frame used to authorize pending document changes.
struct PreviewFrameIdentity final
{
    foundation::uint64 ValidationRequest = 0;
    foundation::uint64 WorldRevision = 0;
    foundation::uint64 DeviceSerial = 0;
    QByteArray SceneIdentity;
};
// Main-thread renderer/device owner. Never destroys another preview's session.
// Its frames reach PreviewViewport through the ViewportFrameSource contract.
/// One Sequencer sample shown over the World: every member belongs to the same requested time.
struct SequencePreviewSample final
{
    /// Mesh-to-world transforms that replace the scene's, by object ID.
    QHash<QString, foundation::math::Affine3> Transforms;
    /// Objects that draw nothing.
    QSet<QString> HiddenObjects;
    /// Project graph direct lights explicitly hidden at this sample.
    QSet<foundation::uint64> HiddenLights;
    /// Apply this sample to a private copy of the authored World for graph preview or capture.
    void ApplyToScene(RenderScene& inoutScene) const;
    /// The view when HasCamera is true.
    gameplay::camera::CameraSample Camera;
    /// Look through Camera and ignore navigation; the free or authored camera is kept for later.
    bool HasCamera = false;
    [[nodiscard]] friend bool operator==(const SequencePreviewSample&, const SequencePreviewSample&) = default;
};

class RenderPreview final : public ViewportFrameSource
{
    Q_OBJECT
public:
    explicit RenderPreview(QObject* parent = nullptr);
    ~RenderPreview() override;
    // Reject malformed private snapshots before touching fixed GPU handle arrays.
    [[nodiscard]] bool SetScene(const RenderScene& scene, bool isVoxelEdit = false);
    /// Note that the scene also shows this World state, without another extraction.
    void SetSourceWorld(const QSharedPointer<const WorldDocument>& world);
    /// Show a Sequencer sample without changing the World or the scene. An empty sample shows the World again.
    /// Transforms, visibility and camera change together under one revision, so no image mixes two samples.
    void SetSequencePreview(const SequencePreviewSample& sample);
    [[nodiscard]] bool IsHiddenBySequence(const QString& id) const;
    /// Whether a nonempty sample is shown.
    [[nodiscard]] bool HasSequencePreview() const;
    /// Whether the visible view is the sequence sample's camera, which navigation never moves.
    [[nodiscard]] bool IsShowingSequenceCamera() const noexcept;
    /// Move the free camera to a pose and lens and look through it.
    /// @return False when the sample is not a usable view, which changes nothing.
    [[nodiscard]] bool TryAdoptView(const gameplay::camera::CameraSample& sample);
    /// The free camera and the authored camera it may have left, for a temporary view such as piloting.
    struct NavigationView final
    {
        EditorCameraController Controller;
        foundation::int32 Camera = -1;
        QString CameraId;
    };
    [[nodiscard]] NavigationView GetNavigationView() const;
    void RestoreNavigationView(const NavigationView& view);
    /// Revision of the shown sample. An image reports the revision it was drawn from in
    /// WorldLightingFrame::SequenceRevision.
    [[nodiscard]] foundation::uint64 GetSequencePreviewRevision() const noexcept;
    [[nodiscard]] RenderScene MakeSequencePreviewScene() const;
    /// Show a simulated calendar and weather, resolved against whatever scene is loaded, until
    /// ClearEnvironmentPreview. The scene, its identity and the World stay as they are. Project graphs draw it; the
    /// built-in views keep the authored light. GUI thread only.
    void SetEnvironmentPreview(const PreviewEnvironment& environment);
    /// Show the scene's own environment again.
    void ClearEnvironmentPreview();
    [[nodiscard]] LUDUS_INLINE bool HasEnvironmentPreview() const noexcept
    {
        return mHasEnvironmentPreview;
    }
    /// Show a fixed view and ignore navigation until ReleaseView, which returns to the free or authored camera exactly
    /// as it was. Navigation() keeps describing that camera. First-person exploration still works from it.
    /// @return False for a degenerate view, which changes nothing.
    [[nodiscard]] bool HoldView(const PreviewStartView& view);
    void ReleaseView();
    [[nodiscard]] LUDUS_INLINE bool IsViewHeld() const noexcept
    {
        return mIsViewHeld;
    }
    [[nodiscard]] foundation::math::Affine3 GetObjectPreviewTransform(const PreviewObject& object) const;

    /// Update lighting inputs without changing the World extraction or its geometry resources.
    void SetProbeGrid(const graphics::renderer::GiProbeGrid& grid) noexcept;
    void SetSurfaceBakeWorldPath(const QString& path);
    void SetSurfaceBakeMode(WorldSurfaceBakeMode mode);
    [[nodiscard]] bool SaveSurfaceBake();
    [[nodiscard]] QSharedPointer<const WorldSurfaceBake> GetSurfaceBake() const;
    [[nodiscard]] QString GetSurfaceBakeFailure() const;
    [[nodiscard]] WorldProbeBakeStatus GetProbeBakeStatus() const;
    void RetryProbeBake();
    [[nodiscard]] const WorldSurfaceBakeState& GetSurfaceBakeState() const noexcept;
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetWorldRevision() const noexcept
    {
        return mWorldRevision;
    }
    [[nodiscard]] foundation::uint64 GetCameraRevision() const noexcept;
    /// Provenance of the image that the next successful TakeFrame will lease. GUI thread only.
    [[nodiscard]] WorldLightingFrame GetPendingWorldLightingFrame() const;
    [[nodiscard]] bool Start();
    [[nodiscard]] bool AdmitDevice(const graphics::rhi::NativeDeviceDescription& native);
    /// Start an engine-owned headless device for viewports that cannot share Qt's device.
    /// Frames are then copied to the CPU by the viewport (see OffscreenFrameReader).
    /// @return False when no preview start is pending or the device cannot start.
    [[nodiscard]] bool AdmitOffscreenDevice();
    /// One browser viewport startup attempt on a connected, separately owned canvas.
    struct BrowserDeviceRequest final
    {
        /// CSS selector of a canvas no graphics API has claimed yet; must outlive Stop.
        const char* CanvasSelectorOrNull = nullptr;
        BrowserViewportApi Api = BrowserViewportApi::WebGpu;
        /// Active-API note for the statistics overlay, for example why WebGL 2 is used.
        QString ApiNote;
    };
    /// Start an engine WebGPU or WebGL 2 device for the request's canvas. Pending startup is serviced by
    /// Tick. A startup failure, now or later, never shows an error: it stops the device, keeps the reason
    /// in GetBrowserStartupFailure and (when asynchronous) emits BrowserApiFailed, so the viewport can try
    /// another API or call ReportBrowserUnavailable. Either way the start stays pending (Running() remains
    /// true) until the viewport admits another API or reports; a synchronous failure returns false.
    /// Failures after the device reached Ready are reported as ordinary failures.
    [[nodiscard]] bool AdmitBrowserDevice(const BrowserDeviceRequest& request);
    /// Reason the last browser startup attempt failed, for example "no compatible GPU adapter".
    [[nodiscard]] LUDUS_INLINE const QString& GetBrowserStartupFailure() const noexcept
    {
        return mBrowserStartupFailure;
    }
    /// End a browser start that no API could satisfy: shows message and emits Failed. An operation waiting
    /// for the first frame, such as a World scene import, rolls back with message as its cause.
    void ReportBrowserUnavailable(const QString& message);
    void Stop() noexcept;
    /// Select a view; orbitDegrees contains yaw/pitch in degrees and zoom is the legacy radius scale.
    void Navigate(foundation::int32 camera,
                  foundation::math::Vector2 orbitDegrees,
                  foundation::float32 zoom,
                  bool isReference);
    void FrameAll() noexcept;
    /// True when the current scene carries a level start view (see PreviewStartView).
    [[nodiscard]] LUDUS_INLINE bool HasStartView() const noexcept
    {
        return Scene_.HasStartView;
    }
    /// Move the free editor camera to the scene's start view, detaching an authored camera like
    /// other navigation. The field of view is clamped to the editor's admitted range. Without a
    /// start view, or for a degenerate one, the camera is preserved and false is returned.
    /// A scene's first load already opens at its start view unless navigation was restored.
    bool GoToStartView();
    /// Width over height of the requested drawable.
    [[nodiscard]] foundation::float32 GetViewportAspect() const noexcept;
    /// Resolve the World camera's physical settings through the visible lens.
    /// @return False without settings, in an orthographic view and while viewing through an authored camera entity,
    /// which has its own lens; outCamera is then unchanged.
    [[nodiscard]] bool TryResolveCamera(ResolvedWorldCamera& outCamera) const;
    /// Describe the visible camera as a start view: its eye, a target at the orbit distance along
    /// the view, its up direction and its vertical field of view. Orthographic views have no
    /// field of view and fail; failure preserves outView. The description carries no physical settings.
    [[nodiscard]] bool TryDescribeStartView(PreviewStartView& outView) const noexcept;
    void SetSelection(const QString& id);
    [[nodiscard]] bool FrameSelection() noexcept;
    /// Frame the visible mesh bounds of a World entity by stable ID.
    [[nodiscard]] bool FrameEntity(const QString& id) noexcept;
    /// Fit the given world-space bounds in the free editor camera.
    [[nodiscard]] bool FrameBounds(const foundation::math::Aabb3& boundsWorld) noexcept;
    /// Use a transient first-person camera while retaining the editor's navigation and scene.
    [[nodiscard]] bool BeginFirstPerson(const gameplay::camera::CameraSample& spawn, QString& outError);
    // NOLINTBEGIN(bugprone-easily-swappable-parameters): elapsed seconds then speed, as in Fly; the units differ.
    /// Move and apply gravity to the transient player. Controls use only X and Z.
    void AdvanceFirstPerson(foundation::math::Vector3 movementControls,
                            foundation::float32 deltaSeconds,
                            foundation::float32 speed,
                            bool shouldJump);
    // NOLINTEND(bugprone-easily-swappable-parameters)
    /// Restore the normal editor view; safe to call when no session is active.
    void EndFirstPerson();
    [[nodiscard]] LUDUS_INLINE bool IsExploringFirstPerson() const noexcept
    {
        return mIsExploringFirstPerson;
    }
    void Look(foundation::float32 deltaX, foundation::float32 deltaY);
    void Fly(foundation::math::Vector3 movementControls, foundation::float32 deltaSeconds, foundation::float32 speed);
    [[nodiscard]] foundation::float32 GetOrbitDistance() const noexcept;
    /// Persist the local viewport renderer preference; emits RendererPreferenceChanged on change.
    void SetForceRaster(bool shouldForceRaster);
    [[nodiscard]] LUDUS_INLINE bool ShouldForceRaster() const noexcept
    {
        return mShouldForceRaster;
    }
    /// Select how the viewport's render graph records frames: Direct, the serial ordered-graph control or the
    /// merged candidate (graphics::renderer::RenderGraphExecution). Session-local, not persisted; emits
    /// GraphExecutionChanged on change. The World graph preview applies it between frames.
    void SetGraphExecution(graphics::renderer::RenderGraphExecution execution);
    [[nodiscard]] LUDUS_INLINE graphics::renderer::RenderGraphExecution GetGraphExecution() const noexcept
    {
        return mGraphExecution;
    }
    /// Spatial antialiasing of the displayed frame (FXAA in the output pass). Changing it rebuilds the GPU viewport
    /// on the next frame; every shading mode honours it. Persisted with the navigation state.
    void SetAntialiasing(graphics::renderer::SpatialAntialiasing antialiasing);
    [[nodiscard]] LUDUS_INLINE graphics::renderer::SpatialAntialiasing GetAntialiasing() const noexcept
    {
        return mAntialiasing;
    }
    void SetShading(PreviewShading shading);
    [[nodiscard]] LUDUS_INLINE PreviewShading GetShading() const noexcept
    {
        return mShading;
    }
    /// Show or hide the viewport statistics overlay. While visible, each submitted frame adds a
    /// CPU sample and the GPU timestamp probe is re-armed only after its previous sample was read
    /// (never waiting for the GPU). Showing restarts the rolling averages. Persisted by Navigation.
    void SetStatisticsVisible(bool isVisible);
    /// Recording demand is independent of Stats visibility; owner-thread, no GPU waits.
    [[nodiscard]] bool SetGpuProfilingEnabled(bool isEnabled) noexcept;
    [[nodiscard]] bool CanProfileGpu() const noexcept;
    [[nodiscard]] bool HasGpuProfilingPending(foundation::uint64 throughTicks = ~foundation::uint64{0}) const noexcept;
    /// Poll without arming work; used to finalize recordings even when the viewport is hidden.
    void PollGpuProfiling() noexcept;
    /// Shared sampler boundaries for the built-in and delegated graph producers.
    [[nodiscard]] bool CanProfileGpuPasses() const noexcept;
    [[nodiscard]] bool HasGpuFrameProfilingPending(foundation::uint64 throughTicks = ~foundation::uint64{
                                                       0}) const noexcept;
    [[nodiscard]] bool HasGpuPassProfilingPending(foundation::uint64 throughTicks = ~foundation::uint64{
                                                      0}) const noexcept;
    void PrepareGpuProfileFrame() noexcept;
    [[nodiscard]] LUDUS_INLINE bool IsRecordingGpu() const noexcept
    {
        return mIsGpuProfilingEnabled;
    }
    void NotifyGpuProfileSubmission(const QByteArray& runtimeIdentity = {},
                                    const QJsonObject& timingPlan = {},
                                    const QJsonArray& mergedScopes = {}) noexcept;
    /// Next successful submission identity shared by CPU viewport spans and GPU samples.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetNextProfileFrameId() const noexcept
    {
        return mSubmittedFrameSequence + 1;
    }
    [[nodiscard]] LUDUS_INLINE bool IsStatisticsVisible() const noexcept
    {
        return mIsStatisticsVisible;
    }
    /// Smoothed measurements of the presented frames; meaningful while statistics are visible.
    [[nodiscard]] LUDUS_INLINE const ViewportStatistics& GetStatistics() const noexcept
    {
        return mStatistics;
    }
    /// Draw with shaders from the next generation on. The live generation keeps drawing until the
    /// replacement presents its first frame (the existing generation swap, so GPU work that still uses
    /// the old pipelines completes first). A set with a new revision that fails preparation is
    /// rejected: the last presented set is restored and ShadersRejected reports why.
    void SetShaders(const PreviewShaderSet& shaders);
    /// Most recently requested shader set (not necessarily presented yet).
    [[nodiscard]] LUDUS_INLINE const PreviewShaderSet& GetShaders() const noexcept
    {
        return mShaders;
    }
    void Resize(foundation::int32 width, foundation::int32 height, foundation::float32 pixelRatio = 1) override;
    /// Track whether a viewport can display new frames.
    void SetPresentationVisible(bool isVisible) noexcept;
    [[nodiscard]] bool ShouldRenderPresentation() const noexcept;
    /// A scene import needs a candidate frame even while its viewport is hidden.
    void SetNeedsValidationFrame(bool isNeeded) noexcept;
    /// Begin a validation frame request for the active scene and return its unique non-zero token.
    [[nodiscard]] foundation::uint64 BeginValidationFrame() noexcept;
    /// End the validation frame request identified by request when it is still active.
    void EndValidationFrame(foundation::uint64 request) noexcept;
    /// Token of the active validation request, or zero when none is active.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetActiveValidationRequest() const noexcept
    {
        return mActiveValidationRequest;
    }
    /// Identity of the producer frame that most recently completed on this preview.
    [[nodiscard]] LUDUS_INLINE const PreviewFrameIdentity& GetCompletedFrameIdentity() const noexcept
    {
        return mCompletedFrameIdentity;
    }
    /// Whether the last completed frame drew the current scene. FrameAvailable also accepts a frame of the
    /// scene before it, which stays pending for TakeFrame until the current scene needs its image to draw into.
    [[nodiscard]] LUDUS_INLINE bool HasCurrentSceneFrame() const noexcept
    {
        return mHasFrame == true && mCompletedFrameIdentity.WorldRevision == mWorldRevision &&
               mCompletedFrameIdentity.SceneIdentity == Scene_.Identity;
    }
    /// Pair each active capture on this device with a matching end call.
    void BeginGpuCapture() noexcept;
    void EndGpuCapture() noexcept;
    [[nodiscard]] bool HasActiveGpuCapture() const noexcept;
    /// @brief Mark that a game plays in this preview's viewport, from Play's start until it ends.
    ///
    /// No frame of the edit view is seen meanwhile, so the project graph that draws it prepares no new scene (see
    /// IsPausedForPlay). Work already submitted still completes.
    void SetHostingPlay(bool isHosting) noexcept;
    /// @brief Mark that the author's game plays in its own window, from its launch until it exits.
    ///
    /// The viewport shows the World as edited meanwhile, but prepares no new graph scene for it (see IsPausedForPlay).
    void SetPlayingElsewhere(bool isPlayingElsewhere) noexcept;
    /// @brief Whether a game plays in this viewport or in its own window.
    ///
    /// The project graph that draws this view then prepares no new scene: a large World's ray scene takes seconds of
    /// GUI-thread time, which would stall the Play the author waits for and the replies the game waits for. The view
    /// prepares its current inputs once the game ends.
    [[nodiscard]] bool IsPausedForPlay() const noexcept;
    /// Reserve the shared device only across ticks of an unfinished monitor submission.
    /// The primary graph and other captures must yield until its owner finishes or detaches.
    void SetMonitorSubmissionOpen(bool isOpen) noexcept;
    [[nodiscard]] bool HasOpenViewportSubmission() const noexcept;
    /// Lowest admitted mouse rotation multiplier, relative to the default angular speed.
    static constexpr foundation::float32 MINIMUM_LOOK_SENSITIVITY = 0.1F;
    /// Highest admitted mouse rotation multiplier.
    static constexpr foundation::float32 MAXIMUM_LOOK_SENSITIVITY = 4;
    /// Set the multiplier for right-drag look and Alt/Option orbit. Invalid values preserve it.
    /// GUI thread only; changing sensitivity preserves the camera pose and selected camera.
    void SetLookSensitivity(foundation::float32 sensitivity);
    /// Current mouse rotation multiplier; independent of keyboard fly speed.
    [[nodiscard]] LUDUS_INLINE foundation::float32 GetLookSensitivity() const noexcept
    {
        return mLookSensitivity;
    }
    /// Keyboard flight rate at 1×, independent of selection and orbit radius.
    static constexpr foundation::float32 FLY_METRES_PER_SECOND = 3;
    /// Lowest admitted keyboard fly speed multiplier.
    static constexpr foundation::float32 MINIMUM_FLY_SPEED = 0.01F;
    /// Highest admitted keyboard fly speed multiplier.
    static constexpr foundation::float32 MAXIMUM_FLY_SPEED = 100;
    /// Factor one wheel notch applies to the fly speed while flying. Three notches about double
    /// the speed, and a notch back undoes a notch forward.
    static constexpr foundation::float32 FLY_SPEED_NOTCH_FACTOR = 1.25F;
    /// Set the multiplier for WASD/QE flight while the right mouse button is held, relative to the
    /// base flight rate. Nonfinite or out-of-range values preserve it. Persisted by
    /// Navigation; GUI thread only; changing it preserves the camera pose and selected camera.
    void SetFlySpeed(foundation::float32 multiplier);
    /// Scale the fly speed by FLY_SPEED_NOTCH_FACTOR raised to notches (negative notches slow down),
    /// clamped to the admitted range. False, with the speed preserved, for zero or nonfinite notches
    /// and when the speed is already at the limit it was pushed towards.
    bool ScaleFlySpeed(foundation::float32 notches);
    /// Current fly speed multiplier; 1 by default. Independent of look sensitivity.
    [[nodiscard]] LUDUS_INLINE foundation::float32 GetFlySpeed() const noexcept
    {
        return mFlySpeed;
    }
    /// Keyboard speed in metres per second before the temporary Shift boost.
    [[nodiscard]] LUDUS_INLINE foundation::float32 GetFlyMetresPerSecond() const noexcept
    {
        return FLY_METRES_PER_SECOND * mFlySpeed;
    }
    /// Adjust the native viewport's tone-mapped raster output, in stops. The value belongs to this view session.
    /// Invalid values preserve it. Zero resets the preview to the graph's authored exposure.
    void SetRasterExposureStops(foundation::float32 stops);
    [[nodiscard]] LUDUS_INLINE foundation::float32 GetRasterExposureStops() const noexcept
    {
        return mRasterExposureStops;
    }
    /// Choose how the viewport's base exposure is found. A view session choice, not persisted; Automatic by default.
    /// Values outside ViewportExposureMode preserve the current choice. GUI thread only.
    void SetExposureMode(ViewportExposureMode mode);
    [[nodiscard]] LUDUS_INLINE ViewportExposureMode GetExposureMode() const noexcept
    {
        return mExposureMode;
    }
    /// Camera exposure value at ISO 100 that ViewportExposureMode::Manual uses. Values outside
    /// [MIN_EXPOSURE_VALUE_100, MAX_EXPOSURE_VALUE_100] preserve it. GUI thread only.
    void SetManualExposureValue100(foundation::float32 exposureValue100);
    [[nodiscard]] LUDUS_INLINE foundation::float32 GetManualExposureValue100() const noexcept
    {
        return mManualExposureValue100;
    }
    /// Base exposure for the current scene and mode. Automatic meters level ground at the Atmosphere's surface
    /// anchor: MeterAtmosphereIlluminance for the Sun and clear sky, plus MeterDirectionalIlluminance for the Moon
    /// and other directional lights, converted by ComputeIncidentExposureValue100. The atmosphere reading is cached
    /// until the Atmosphere changes. Automatic returns Graph when the scene has no enabled Atmosphere or the
    /// Atmosphere cannot be metered. GUI thread only.
    [[nodiscard]] ViewportExposure ResolveExposure();
    /// Lighting term the clustered deferred World output draws instead of its final colour, and the analytic light
    /// that Light and ShadowCoverage isolate (render-graph-authoring.md, "Lighting views"). A view session choice,
    /// not persisted; graphs without a clustered deferred final output ignore it. Values outside DeferredLightingView
    /// preserve the current choice. GUI thread only.
    void SetLightingView(graphics::renderer::DeferredLightingView view, foundation::uint64 sourceId);
    [[nodiscard]] LUDUS_INLINE graphics::renderer::DeferredLightingView GetLightingView() const noexcept
    {
        return mLightingView;
    }
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetLightingViewSourceId() const noexcept
    {
        return mLightingViewSourceId;
    }
    /// Select the viewport toolbar's size preset by index (below VIEWPORT_SIZE_PRESET_COUNT);
    /// other values preserve it. The viewport letterboxes its frame to the preset and requests
    /// the drawable from ComputeViewportDrawableSize. Persisted by Navigation; GUI thread only.
    void SetViewportSize(foundation::usize presetIndex);
    /// Current viewport size preset index; 0 (Fill) by default.
    [[nodiscard]] LUDUS_INLINE foundation::usize GetViewportSize() const noexcept
    {
        return mViewportSizeIndex;
    }
    /// Look along a world axis through an orthographic editor lens, keeping the pivot and the
    /// visible height there. Detaches an authored camera like other navigation; the eye backs
    /// off outside the scene bounds so nothing is clipped. Failure preserves the camera.
    void SetAxisView(EditorAxisView view);
    /// Switch the editor camera between perspective and orthographic projection, keeping its
    /// orientation, pivot and visible height. Failure, or no change, preserves the camera.
    void SetOrthographic(bool isOrthographic);
    /// Set the editor camera's perspective vertical field of view, in degrees between
    /// MINIMUM_EDITOR_VERTICAL_FOV_DEGREES and MAXIMUM_EDITOR_VERTICAL_FOV_DEGREES. Other
    /// values, or an unchanged angle, preserve the camera. Persisted by Navigation.
    void SetVerticalFovDegrees(foundation::float32 degrees);
    /// Show the accepted transient composition preview over the World viewport without editing the authored camera.
    void SetCameraCompositionPreview(const gameplay::camera::CameraSample& sample);
    void ClearCameraCompositionPreview();
    /// Camera the viewport shows: the first-person view, selected authored camera, or editor camera.
    [[nodiscard]] const gameplay::camera::CameraSample& GetVisibleCameraSample() const noexcept;
    void Orbit(foundation::float32 deltaX, foundation::float32 deltaY);
    void Pan(foundation::float32 deltaX, foundation::float32 deltaY, foundation::float32 heightLogical = 480);
    void Zoom(foundation::float32 steps);
    void SetOrbitDistance(foundation::float32 distance);
    [[nodiscard]] QJsonObject Navigation() const;
    /// Exact world bounds of every object in Scene(), computed once when the scene is published.
    /// False when the scene has no finite geometry; outBoundsWorld is then unchanged.
    [[nodiscard]] bool TryGetSceneBounds(foundation::math::Aabb3& outBoundsWorld) const noexcept;
    /// Build the current camera or orbit view for an explicit physical size, without a device.
    /// Software viewports call this after NavigationChanged. Failure preserves outView.
    [[nodiscard]] bool DescribeView(foundation::uint32 width,
                                    foundation::uint32 height,
                                    graphics::renderer::ViewDescription& outView,
                                    QString& outError) const;
    /// DescribeView for the render-graph runtime profile, which admits only finite projections: the
    /// same camera, with an infinite perspective lens replaced by a finite one whose far plane
    /// encloses the scene's geometry, in the viewport's reverse-Z depth. RenderGraph keeps reverse-Z
    /// where its passes allow, so positions rebuilt from depth stay precise far from the camera.
    /// Needs no device. Failure (including a scene without geometry bounds) preserves outView.
    [[nodiscard]] bool DescribeGraphView(foundation::uint32 width,
                                         foundation::uint32 height,
                                         graphics::renderer::ViewDescription& outView,
                                         QString& outError) const;
    /// DescribeGraphView for consumers that admit only DepthConvention::Conventional (the reference
    /// tracer and raster captures compared with it): clip z is also rewritten as w - z.
    /// Needs no device. Failure (including a scene without geometry bounds) preserves outView.
    [[nodiscard]] bool DescribeConventionalView(foundation::uint32 width,
                                                foundation::uint32 height,
                                                graphics::renderer::ViewDescription& outView,
                                                QString& outError) const;
    /// Restore saved viewport preferences on the GUI thread. An empty state resets preferences
    /// without suppressing automatic framing of the first subsequently loaded scene.
    void RestoreNavigation(const QJsonObject& state);
    /// Delegate GPU frame production to the project graph; this owner keeps scene/navigation
    /// and device lifetime, without preparing or drawing a second built-in scene.
    void UseProjectGraph() noexcept;
    /// Set the current delegated renderer diagnostic on the GUI thread. A nonempty problem
    /// refuses Start and fails pending scene preparation without destroying the last frame
    /// or device. Clearing the problem permits an explicit retry.
    void SetProjectGraphProblem(const QString& problem);
    /// Publish completion of the current World extraction from the delegated graph producer.
    /// Ignored while inspecting ray paths, when this preview produces its own frames, or when frame
    /// does not match the active device, scene revision or validation request.
    void NotifyProjectFrame(const PreviewFrameIdentity& frame);
    /// Draw this viewport's built-in raster scene from the free editor camera even while
    /// UseProjectGraph delegates frame production, for ray path inspection; false returns frame
    /// production to the project graph. Raster navigation needs no ray hardware. The scene target
    /// becomes linear RGBA8 while inspecting, so the overlay can compose into it. GUI thread only.
    void SetRayPathInspection(bool isInspecting);
    [[nodiscard]] LUDUS_INLINE bool IsRayPathInspection() const noexcept
    {
        return mIsInspectingRayPaths;
    }
    /// Draw this viewport's built-in raster scene in shading even while UseProjectGraph delegates
    /// frame production, for the graph viewport's debug views (albedo, normals, depth, wireframe and
    /// the other material and lighting quantities). Repeated calls only change the shading. Until
    /// HideBuiltInView, Navigation keeps saving the shading from before the first call, so a debug
    /// view is not persisted. Without a project graph this preview always draws. GUI thread only.
    void ShowBuiltInView(PreviewShading shading);
    /// Return frame production to the project graph and restore the shading from before
    /// ShowBuiltInView; nothing happens while no built-in view is shown. GUI thread only.
    void HideBuiltInView();
    /// Whether the project's render graph draws the viewport, rather than a built-in view.
    [[nodiscard]] LUDUS_INLINE bool IsProjectGraphShown() const noexcept
    {
        return isDelegatingToProjectGraph();
    }
    [[nodiscard]] LUDUS_INLINE bool IsBuiltInViewShown() const noexcept
    {
        return mIsBuiltInViewShown;
    }
    /// World-space lines composed into built-in frames while inspecting, depth-tested against
    /// that frame's scene depth unless overlay.IsXRay. The lines are projected with the current
    /// camera every time it changes; an empty overlay draws nothing. Native GPU preview only.
    void SetRayPathOverlay(const RayPathOverlay& overlay);
    /// Overlay lines composed into the latest submitted built-in frame; zero without an overlay.
    [[nodiscard]] foundation::usize GetPresentedRayPathLines() const noexcept;
    void Tick();
    [[nodiscard]] LUDUS_INLINE bool Running() const noexcept
    {
        return OwnsDevice_ || mIsStarting;
    }
    [[nodiscard]] LUDUS_INLINE foundation::uint64 Frames() const noexcept
    {
        return Frames_;
    }
    [[nodiscard]] LUDUS_INLINE QString Status() const
    {
        return Status_;
    }
    [[nodiscard]] LUDUS_INLINE const RenderScene& Scene() const noexcept
    {
        return Scene_;
    }
    [[nodiscard]] LUDUS_INLINE graphics::renderer::ViewDescription ViewDescription() const noexcept
    {
        return Description_;
    }
    [[nodiscard]] LUDUS_INLINE graphics::renderer::ViewReport Report() const noexcept
    {
        return Report_;
    }
    [[nodiscard]] LUDUS_INLINE bool FrameAvailable() const noexcept
    {
        return mHasFrame;
    }
    [[nodiscard]] platform::NativeWindowInfo WindowInfo() const noexcept;
    /// Drawable view size before the edit-preview rendering cap, in physical pixels.
    [[nodiscard]] QSize GetDrawableSize() const noexcept;
    [[nodiscard]] bool TakeFrame(graphics::renderer::ViewportFrame& outFrame,
                                 graphics::renderer::ViewportImage& outImage) noexcept override;
    void ReleaseFrame(graphics::renderer::ViewportFrame& inoutFrame) noexcept override;
    /// Borrowed handle of the owned device; null while no device is admitted.
    [[nodiscard]] LUDUS_INLINE graphics::rhi::DeviceHandle GetDevice() const noexcept
    {
        return Device_;
    }
    /// Whether a device is admitted and owned (not merely requested).
    [[nodiscard]] LUDUS_INLINE bool HasDevice() const noexcept
    {
        return OwnsDevice_;
    }
    /// Borrowed headless surface of the owned device; null while no device is admitted.
    [[nodiscard]] LUDUS_INLINE graphics::rhi::SurfaceHandle GetSurface() const noexcept
    {
        return Surface_;
    }
    /// Increments each time a device is admitted, so borrowers can rebind after a restart.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetDeviceSerial() const noexcept
    {
        return mDeviceSerial;
    }
    [[nodiscard]] graphics::rhi::RasterStatus PinDevice(graphics::rhi::NativeDeviceLease& outLease) noexcept;
    /// @brief Record whether a Qt Quick compositor renders on this preview's device.
    ///
    /// The shared-device viewport sets it once Qt adopted the device and clears it before Qt's
    /// scene graph goes away. Only then can the editor compositor be captured (G4).
    void SetCompositorAttached(bool isAttached) noexcept;
    /// True while a Qt Quick compositor renders on this preview's device.
    [[nodiscard]] bool IsCompositorAttached() const noexcept;
    /// @brief Open one compositor frame for an external-frame capture (rhi::BeginExternalCaptureFrame).
    ///
    /// Call from Qt's beforeFrameBegin, on the GUI thread. Does nothing without an owned device
    /// or an attached compositor; a refused frame is not counted.
    void BeginCompositorFrame() noexcept;
    /// @brief Close the compositor frame opened by BeginCompositorFrame(), from Qt's afterFrameEnd.
    /// @param isSubmitted False when Qt abandoned the frame.
    void EndCompositorFrame(bool isSubmitted) noexcept;
    /// Ask the compositor to draw a frame soon, so an armed compositor capture sees one.
    void RequestCompositorFrame();
    [[nodiscard]] LUDUS_INLINE bool HasPendingFrame() const noexcept override
    {
        return mHasPendingFrame;
    }
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    /// Identity captured at recording, for the completed frame just taken by the browser viewport.
    [[nodiscard]] LUDUS_INLINE const QByteArray& GetBrowserCompletedSceneIdentity() const noexcept
    {
        return mBrowserCompletedSceneIdentity;
    }
    [[nodiscard]] const BrowserRenderGraph* GetBrowserGraphOrNull() const noexcept;
#endif
Q_SIGNALS:
    /// Drawable reference changed, in physical pixels before the preview rendering cap.
    /// Emitted on the GUI thread even when no device or rendered frame is ready.
    void DrawableSizeChanged(const QSize& size);
    void Changed();
    /// Scene().SourceWorld changed, also when the new World state looks the same.
    void SourceWorldChanged();
    /// The bake state for the current extraction changed, even when a project graph draws the image.
    void ProbeBakeChanged();
    void NavigationChanged();
    void SequencePreviewChanged();
    void RasterExposureChanged();
    /// SetLightingView changed the lighting view or its light.
    void LightingViewChanged();
    void RenderAdmissionChanged();
    void RendererPreferenceChanged(bool shouldForceRaster);
    /// SetGraphExecution changed the render graph recording mode.
    void GraphExecutionChanged(graphics::renderer::RenderGraphExecution execution);
    void DeviceRequested();
    /// Emitted before the owned device is destroyed; borrowers must release device resources.
    void DeviceStopping();
    /// A compositor capture waits for a Qt Quick frame; the shared-device viewport schedules one.
    void CompositorFrameRequested();
    /// A browser device failed before it reached Ready; the device is stopped, the start stays pending
    /// and no error is shown. The receiver must admit another API or call ReportBrowserUnavailable.
    void BrowserApiFailed(ludus::editor::BrowserViewportApi api, const QString& reason);
    void Stopped();
    void Failed(const QString& error);
    /// The built-in view shown over a project graph (ShowBuiltInView or ray path inspection) cannot be
    /// prepared. The device, the project graph and its last image stay alive; this preview draws nothing
    /// until the view is hidden or another shading is chosen. Unlike Failed, World edits are unaffected.
    void BuiltInViewFailed(const QString& error);
    /// Rate-limited notification that GetStatistics changed while the overlay is visible.
    void StatisticsChanged();
    void GpuProfileSubmission(foundation::uint64 frameId,
                              foundation::uint64 deviceSession,
                              const QByteArray& runtimeIdentity,
                              const QJsonObject& timingPlan,
                              const QJsonArray& mergedScopes);
    /// Direct GUI-thread notification; batch is borrowed only for the signal delivery.
    void GpuPassProfileBatch(foundation::uint64 frameId,
                             foundation::uint64 deviceSession,
                             foundation::uint64 submissionTicks,
                             const graphics::rhi::GpuPassTimings& batch);
    void GpuProfileSample(foundation::uint64 frameId,
                          foundation::uint64 deviceSession,
                          foundation::uint64 submissionTicks,
                          foundation::uint64 durationNanoseconds,
                          bool isValid);
    /// A frame drawn with the shader set of this revision was presented for the first time.
    void ShadersApplied(foundation::uint64 revision);
    /// The shader set of this revision could not prepare GPU pipelines; the last presented set is
    /// drawn again. reason is the preparation diagnostic.
    void ShadersRejected(foundation::uint64 revision, const QString& reason);

private:
    bool mIsCompositorAttached = false;
    bool mIsCompositorFrameOpen = false;
    [[nodiscard]] PreviewViewOptions makeViewOptions(foundation::uint32 width,
                                                     foundation::uint32 height) const noexcept;
    /// Shared body of DescribeGraphView and DescribeConventionalView; failure preserves outView.
    [[nodiscard]] bool describeFiniteView(foundation::uint32 width,
                                          foundation::uint32 height,
                                          bool shouldUseConventionalDepth,
                                          graphics::renderer::ViewDescription& outView,
                                          QString& outError) const;
    [[nodiscard]] bool beginNavigation();
    void navigationChanged();
    /// Keep the free camera's lens on the World camera after its settings or the viewport's aspect changed.
    /// The pose, a shown authored camera and an orthographic projection stay as they are.
    /// @param previous The World camera and aspect before the change; Scene_ and the drawable hold the new ones.
    void followWorldCamera(const FittedStartView& previous);
    void invalidateView();
    EditorCameraController mCameraController;
    gameplay::camera::CameraSample mCameraCompositionSample{};
    bool mHasCameraCompositionPreview = false;
    gameplay::camera::CameraSample mHeldViewSample;
    bool mIsViewHeld = false;
    EditorCameraController mFirstPersonCamera;
    gameplay::traversal::WalkingController mFirstPersonCollision;
    bool mIsExploringFirstPerson = false;
    bool mHasPendingWalkGeometry = false;
    void publishWalkGeometryForFrame() noexcept;
    foundation::float32 mLookSensitivity = 1;
    foundation::float32 mFlySpeed = 1;
    foundation::float32 mRasterExposureStops = 0;
    ViewportExposureMode mExposureMode = ViewportExposureMode::Automatic;
    /// A clear sunny day, as the Sunny 16 rule meters it.
    static constexpr foundation::float32 DEFAULT_MANUAL_EXPOSURE_VALUE_100 = 15;
    foundation::float32 mManualExposureValue100 = DEFAULT_MANUAL_EXPOSURE_VALUE_100;
    /// Atmosphere the cached reading was metered for, and its level-ground illuminance in lux.
    graphics::renderer::AtmosphereDescription mMeteredAtmosphere{};
    foundation::float64 mMeteredAtmosphereLux = 0;
    bool mHasMeteredAtmosphere = false;
    graphics::renderer::DeferredLightingView mLightingView = graphics::renderer::DeferredLightingView::Final;
    foundation::uint64 mLightingViewSourceId = 0;
    /// Viewport size preset index; see SetViewportSize.
    foundation::usize mViewportSizeIndex = 0;
    QString mSelectedId;
    [[nodiscard]] LUDUS_INLINE bool usesLitMaterials() const noexcept
    {
        return (Scene_.Lit == true && (mShading != PreviewShading::Albedo || HasTerrainLayers(Scene_) == true)) ||
               IsPreviewDebugShading(mShading) == true;
    }
    PreviewShading mShading = PreviewShading::Solid;
    bool mShouldForceRaster = false;
    /// Zero is graphics::renderer::RenderGraphExecution::Direct.
    graphics::renderer::RenderGraphExecution mGraphExecution{};
    graphics::renderer::SpatialAntialiasing mAntialiasing = DEFAULT_VIEWPORT_ANTIALIASING;
    /// The GPU viewport was built with an older antialiasing choice and is rebuilt on the next frame.
    bool mIsViewportStale = false;
    /// Read a completed GPU timing sample and re-arm the probe; call only between frames.
    void serviceGpuTiming(bool shouldArm) noexcept;
    bool mIsGpuProfilingEnabled = false;
    void serviceGpuPassTimings(bool shouldArm) noexcept;
    /// Fold one completed per-pass batch into the overlay's per-scope averages.
    void recordPassStatistics(const graphics::rhi::GpuPassTimings& batch);
    bool mIsPassTimingSupported = false;
    bool mIsPassTimingArmed = false;
    bool mHasPassTimingAssociation = false;
    foundation::uint64 mPassTimingFrameId = 0;
    foundation::uint64 mPassTimingSubmissionTicks = 0;
    foundation::uint64 mPassTimingDeviceSession = 0;
    foundation::uint64 mPassTimingCandidateTicks = 0;
    bool mIsTimingArmed = false;
    bool mHasTimingAssociation = false;
    foundation::uint64 mTimingFrameId = 0;
    foundation::uint64 mTimingSubmissionTicks = 0;
    foundation::uint64 mTimingDeviceSession = 0;
    foundation::uint64 mTimingCandidateTicks = 0;
    foundation::uint64 mSubmittedFrameSequence = 0;
    /// Record the CPU time of a submitted frame and publish the overlay at its refresh rate.
    void recordFrameStatistics(const QElapsedTimer& frameTimer);
    void resetStatistics() noexcept;
    bool mIsStatisticsVisible = false;
    ViewportStatistics mStatistics;
    bool mIsProjectGraphEnabled = false;
    QString mProjectGraphProblem;
    QElapsedTimer mStatisticsRefresh;
    foundation::UniquePtr<PreviewGpuGeneration> mResources;
    foundation::UniquePtr<PreviewGpuGeneration> mRetiredResources;
    bool mNeedsResourceRestart = false;
    bool mHasPreparationFailed = false;
    [[nodiscard]] bool beginResourceRestart() noexcept;
    /// Restore the last presented shader set after a generation built from mShaders failed.
    /// Returns false when that generation already drew with the last presented set.
    [[nodiscard]] bool rejectShaders();
    PreviewShaderSet mShaders;
    /// Shader set of the most recently presented frame; the fallback for a rejected set.
    PreviewShaderSet mPresentedShaders;
    struct Residency;
    foundation::UniquePtr<Residency> Residency_;
    graphics::renderer::ViewportFrame mPendingFrame;
    graphics::renderer::ViewportImage mPendingImage;
    graphics::rhi::SubmissionToken mProducer;
    foundation::uint64 mWorldRevision = 0;
    foundation::uint64 mCameraRevision = 0;
    foundation::uint64 mValidationRequestSerial = 0;
    foundation::uint64 mActiveValidationRequest = 0;
    PreviewFrameIdentity mPreparedFrameIdentity;
    PreviewFrameIdentity mSubmittedFrameIdentity;
    PreviewFrameIdentity mCompletedFrameIdentity;
    void notifyProbeBakeChanged();
    WorldProbeBakeStatus mReportedProbeBakeStatus = WorldProbeBakeStatus::Disabled;
    WorldLightingFrame mPreparedWorldLighting;
    WorldLightingFrame mSubmittedWorldLighting;
    WorldLightingFrame mPendingWorldLighting;
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    QByteArray mBrowserPreparedSceneIdentity;
    QByteArray mBrowserSubmittedSceneIdentity;
    QByteArray mBrowserCompletedSceneIdentity;
#endif
    bool mHasPendingFrame = false;
    bool mHasFrame = false;
    bool mIsPresentationVisible = true;
    bool mIsValidationFrameNeeded = false;
    bool mIsMonitorSubmissionOpen = false;
    foundation::usize mActiveGpuCaptures = 0;
    bool mIsHostingPlay = false;
    bool mIsPlayingElsewhere = false;
    bool mHasViewport = false;
    bool mHasPreparedView = false;
    bool mIsAwaitingProducer = false;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    /// Record every frame of the admitted device offscreen. Qt shows the published images, so no producer on this
    /// device draws to or waits for its surface.
    void disableSurfacePresentation(const graphics::rhi::FrameTarget& extent) noexcept;
#endif
    [[nodiscard]] bool prepare();
    void restartResources() noexcept;
    bool mIsInspectingRayPaths = false;
    bool mIsBuiltInViewShown = false;
    /// Shading restored by HideBuiltInView and saved by Navigation while a built-in view is shown.
    PreviewShading mShadingBeforeBuiltInView = PreviewShading::Solid;
    /// Whether the project graph, not this preview, produces the presented frames.
    [[nodiscard]] LUDUS_INLINE bool isDelegatingToProjectGraph() const noexcept
    {
        return mIsProjectGraphEnabled == true && mIsInspectingRayPaths == false && mIsBuiltInViewShown == false;
    }
    RayPathOverlay mRayPathOverlay;
    foundation::uint64 mRayPathOverlayRevision = 0;
    /// Overlay renderer, list and prepared versions on the owned device; null until first used.
    struct RayPathOverlayResources;
    foundation::UniquePtr<RayPathOverlayResources> mRayPathOverlayResources;
    /// Prepare and attach the overlay version for the current camera before a built-in frame.
    void serviceRayPathOverlay() noexcept;
    /// Detach and release every overlay version; resetRenderer also drops the renderer before device loss.
    void releaseRayPathOverlay(bool shouldResetRenderer) noexcept;
    RenderScene Scene_;
    SequencePreviewSample mSequencePreview;
    foundation::uint64 mSequencePreviewRevision = 0;
    PreviewEnvironment mEnvironmentPreview;
    bool mHasEnvironmentPreview = false;
    /// The scene a frame shows: Scene_, with the environment preview applied.
    [[nodiscard]] RenderScene makeShownScene() const;
    /// The atmosphere of makeShownScene(). Without an environment preview it copies no scene, as every frame needs it.
    [[nodiscard]] graphics::renderer::AtmosphereDescription makeShownAtmosphere() const;
    WorldSurfaceBakeState mSurfaceBake;
    /// TryGetBounds({}) of Scene_, replaced with it in SetScene.
    foundation::math::Aabb3 mSceneBoundsWorld{};
    bool mHasSceneBounds = false;
    static constexpr foundation::int32 DEFAULT_DRAWABLE_WIDTH = 640;
    static constexpr foundation::int32 DEFAULT_DRAWABLE_HEIGHT = 480;
    QSize mDrawableSize{DEFAULT_DRAWABLE_WIDTH, DEFAULT_DRAWABLE_HEIGHT};
    foundation::uint32 RequestedWidth_ = 640, RequestedHeight_ = 480;
    bool RestoredOrbit_ = false;
    QString CameraId_;
    void resetFrames() noexcept;
    void fail(const QString& message);
    /// Generation-scoped failure: over a project graph only the built-in view stops (BuiltInViewFailed);
    /// otherwise this is fail().
    void failGeneration(const QString& message);
    /// Forget a built-in view failure once frame production returns to the project graph.
    void clearBuiltInViewFailure() noexcept;

    graphics::rhi::DeviceHandle Device_{};
    graphics::rhi::SurfaceHandle Surface_{};
    graphics::renderer::ViewReport Report_{};
    graphics::renderer::ViewDescription Description_{};
    foundation::math::Vector3 OrbitCenter_{};
    foundation::float32 OrbitRadius_ = 1;
    foundation::uint32 Width_ = 0, Height_ = 0;
    foundation::uint64 Frames_ = 0;
    foundation::int32 Camera_ = -1;
    foundation::float32 Yaw_ = 25, Pitch_ = 20, Zoom_ = 3;
    bool Reference_ = false;
    bool ViewDirty_ = true;
    bool FreshReport_ = true;
    bool OwnsDevice_ = false;
    bool mIsStarting = false;
    foundation::uint64 mDeviceSerial = 0;
    ViewportFramePump mFramePump;
    QString Status_;
    /// Browser viewport API of the current device and whether it has reached Ready at least once.
    BrowserViewportApi mBrowserApi = BrowserViewportApi::WebGpu;
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    foundation::UniquePtr<BrowserRenderGraph> mBrowserGraph;
#endif
    bool mHasBrowserDeviceStarted = false;
    QString mBrowserApiNote;
    QString mBrowserStartupFailure;
    /// Reason recorded by the preparation stage that rejected the current generation, if any.
    QString mPreparationFailure;
};
} // namespace ludus::editor
