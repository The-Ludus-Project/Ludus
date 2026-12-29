#pragma once

#include "internal/preview_shading.h"
#include "internal/render_preview.h"
#include "internal/viewport_debug_text.h"
#include "internal/viewport_frame_source.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_size.h"
#if defined(Q_OS_MACOS)
#    include "internal/viewport_relative_mouse.h"
#endif

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/input/key.h>

#include <QElapsedTimer>
#include <QFocusEvent>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QRect>
#include <QResizeEvent>
#include <QTimer>
#include <QWheelEvent>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QAction;
class QContextMenuEvent;
class QMenu;
class QMessageBox;
QT_END_NAMESPACE
namespace ludus::platform
{
class HostedWindowEndpoint;
}
namespace ludus::editor
{
class PreviewShaderReload;
class RayPathInspection;
class RendererWorkspace;
class WorldWorkspace;
/// How the viewport shows engine frames in this process.
enum class ViewportPresentation : foundation::uint8
{
    /// Qt Quick and the engine share one GPU device: Qt's Metal device, or on Linux a Vulkan
    /// device the editor creates on Qt's instance and Qt Quick adopts (any Qt 6 release).
    SharedDevice,
    /// Engine WebGPU canvas positioned over the Qt layout/input proxy, without pixel readback.
    BrowserCanvas,
    /// The engine owns a headless Vulkan device and the viewport paints double-buffered CPU copies.
    /// Used when forced with LUDUS_EDITOR_VIEWPORT=offscreen or when no shareable device presents.
    OffscreenReadback,
    /// Neither path exists on this platform; the viewport only explains why.
    Unavailable,
};
/// Fit a status overlay's text to a viewport maxWidth logical pixels wide: each line wraps at spaces, and only a
/// single word wider than the panel is shortened in its middle, so a path keeps its file name and line.
/// @param text Overlay text; its own line breaks are kept.
/// @param maxWidth Viewport width in logical pixels; a non-positive width returns text unchanged.
/// @return The text with the added line breaks and shortened words.
[[nodiscard]] QString FitOverlayText(const QString& text, qreal maxWidth);
/// Offer to switch a viewport whose ray render graph draws too slowly to navigate to the engine's default raster
/// renderer, naming the measured frame time. The window-modal box opens without a nested event loop and deletes
/// itself when closed. **Switch to raster** (the default button) turns on inoutSource's Force raster preference,
/// which persists with the viewport and stays visible in its toolbar; **Keep current renderer** (Escape) changes
/// nothing. The render graph and the World are never edited. GUI thread only.
/// @param inoutSource Preview whose Force raster is turned on; the box stops acting on it if it is destroyed first.
/// @param frameMilliseconds Mean measured frame time, in milliseconds.
/// @return The open box, owned by inoutParent; object name `viewportSlowFrameSuggestion`.
QMessageBox*
SuggestRasterFallback(QWidget& inoutParent, RenderPreview& inoutSource, foundation::float64 frameMilliseconds);
/// Places the viewport toolbar overflow menu inside the viewport, opening downward and leftward,
/// and to the left of the axis gizmo when gizmoGlobal is a valid rectangle so the menu never covers it.
void PlaceViewportOverflowMenu(QMenu& inoutMenu,
                               const QWidget& viewport,
                               const QRect& overflowButtonGlobal,
                               const QRect& gizmoGlobal);
/// As above, keeping the menu clear of every rectangle in obstaclesGlobal (the axis widget, statistics, message
/// and legend overlays): when the menu would cover one it moves beside it or below it, staying inside the viewport.
/// Obstacles the menu cannot avoid inside the viewport are ignored in favour of staying visible.
void PlaceViewportOverflowMenu(QMenu& inoutMenu,
                               const QWidget& viewport,
                               const QRect& overflowButtonGlobal,
                               const QList<QRect>& obstaclesGlobal);
// One embedded presentation surface for both World bindings and cooked scenes.
// Frames come from a ViewportFrameSource; device admission and navigation stay with the RenderPreview.
class PreviewViewport final : public QWidget
{
    Q_OBJECT

public:
    /// Present preview's own frames.
    explicit PreviewViewport(RenderPreview* preview, QWidget* parentOrNull = nullptr, bool isAutomatic = true);
    /// Present frames leased from frameSource, whose images live on preview's admitted device.
    /// preview still admits the device and receives navigation. frameSource must emit
    /// ResettingFrames before it is destroyed and before preview's device stops, so that no
    /// lease this viewport holds outlives its image. The browser canvas presents preview directly.
    PreviewViewport(RenderPreview* preview,
                    ViewportFrameSource* frameSource,
                    QWidget* parentOrNull = nullptr,
                    bool isAutomatic = true);
    ~PreviewViewport() override;
    [[nodiscard]] LUDUS_INLINE ViewportDebugText& GetDebugText() noexcept
    {
        return mDebugText;
    }
    /// Present frames from another source from now on. Every read of the current source is
    /// ended first, so its last image disappears when the next source's first frame is shown;
    /// switch once that source has a pending frame. Null returns to the project's GPU display
    /// source when bound, otherwise to preview's own frames.
    /// The new source has the same contract as the constructor's. Native builds only; the
    /// browser canvas always presents preview.
    void SetFrameSource(ViewportFrameSource* frameSourceOrNull);
    /// Show the hosted game's frames, or return to editing on null. Keep the edit frame's admission state.
    void SetHostedFrameSource(ViewportFrameSource* frameSourceOrNull);
    /// The source this viewport presents.
    [[nodiscard]] ViewportFrameSource& GetFrameSource() const noexcept;
    /// @brief Whether a hosted game's images can be shown here.
    ///
    /// True while the viewport presents through its shared Qt device and that device can import
    /// them (Metal, or Vulkan with `VK_KHR_external_memory_fd`); false for the readback canvas.
    [[nodiscard]] bool CanImportHostedImages() const noexcept;
    /// @brief Make this viewport the window of a game playing in it, or return it to navigation.
    ///
    /// While set, the viewport acts as the game's window: keyboard focus becomes FocusEntered and
    /// FocusLost, keys go to the game by physical key (Platform's native key maps), editor
    /// shortcuts do not take them, and showing or hiding reports Visible or Occluded. Two chords
    /// stay with the editor: Shift+F6 (Stop) and Shift+F1, which releases Play focus and capture.
    /// A click captures relative pointer motion for opted-in games on Cocoa.
    /// @param endpointOrNull The game's hosted window, borrowed until replaced; null ends forwarding.
    void SetPlayInput(platform::HostedWindowEndpoint* endpointOrNull);
    /// Release input now while the stopping game's final frame still owns the viewport.
    void SuspendPlayInput();
    /// Explore the currently presented World from spawn, at speed in metres per second.
    /// Existing right-drag navigation controls the camera; Escape or losing focus restores the editor view.
    [[nodiscard]] bool
    BeginFirstPerson(const gameplay::camera::CameraSample& spawn, foundation::float32 speed, QString& outError);
    void EndFirstPerson();
    /// Present the project's graph output using this viewport's scene, camera and device.
    /// Call on the GUI thread; workspace must outlive the binding. Native builds only.
    /// While this viewport's preview feeds the graph, it also presents the workspace's ray path
    /// inspection: picking a pixel takes the next left click on the graph output, and inspecting
    /// shows the preview's raster frames from the free camera with the frozen paths over them.
    /// Leaving inspection presents the live graph again. Choosing a debug view in the graph's
    /// output menu likewise presents the preview's raster frames in that shading until a graph
    /// output is chosen again.
    void UseProjectGraph(RendererWorkspace& inoutWorkspace);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    /// Supply material navigation for the viewport's World power tab.
    void SetWorldWorkspace(WorldWorkspace& inoutWorkspace);
#endif
    /// Whether this viewport presents a ray path inspection (raster frames and frozen paths).
    [[nodiscard]] LUDUS_INLINE bool IsInspectingRayPaths() const noexcept
    {
        return mIsInspectingRayPaths;
    }
    /// Authoring interaction controller; GUI thread only, owned by this viewport.
    [[nodiscard]] LUDUS_INLINE ViewportObjectInteraction& GetObjectInteraction() noexcept
    {
        return *mObjectInteraction;
    }
    /// Distinguish a World context click from right-drag navigation on this surface.
    void EnableWorldContextMenu() noexcept;
    /// Expose the viewport's transform tool selector for World authoring.
    void ShowObjectTools();
    /// Switch the object tool for an unmodified Q, W, E or R while authoring input is available.
    [[nodiscard]] bool TrySelectObjectTool(const QKeyEvent& event);
    /// View menu action "Set start view from this view". Hidden until an owner that can store a
    /// start view shows it and handles triggered, describing the view with
    /// RenderPreview::TryDescribeStartView. Owned by this viewport; GUI thread only.
    [[nodiscard]] QAction& GetStartViewSaveAction() noexcept;
    /// View menu action that focuses the World's camera on a clicked surface. Hidden until an owner that can store the
    /// distance shows it and handles triggered with BeginFocusPick. Owned by this viewport; GUI thread only.
    [[nodiscard]] QAction& GetFocusPickAction() noexcept;
    /// Install World terrain actions in the viewport toolbar and right-click menu. Call once.
    void SetTerrainActions();
    [[nodiscard]] QAction& GetAddTerrainAction() noexcept;
    [[nodiscard]] QAction& GetEditTerrainAction() noexcept;
    [[nodiscard]] QAction& GetPaintFoliageAction() noexcept;
    /// Show what the terrain dock drafts or brushes above the image. Empty text hides the label.
    void SetTerrainLabel(const QString& text);
    /// @brief Save the render result this viewport currently shows as a PNG file (View → Save screenshot…).
    ///
    /// The file holds the presented frame only, at the resolution it was rendered at: editor overlays
    /// (statistics, debug legend, axis widget, object handles) and letterbox bars are left out, and a
    /// translucent frame is composited over the viewport background. A CPU frame (readback canvas or CPU
    /// fallback) is written before this returns. A GPU frame is read back from Qt Quick when the viewport
    /// next draws, which needs a visible viewport; IsTakingScreenshot is true until then. The browser
    /// editor cannot read its canvas back and always fails. GUI thread only.
    /// @param path Destination file; empty asks for one with a save dialog once the image is read, and a
    /// write failure then offers to choose another location. A non-empty path is written without asking.
    /// @param outError Why no screenshot was started: no rendered frame is shown, the viewport cannot be
    /// read, or another screenshot is still being read. Unchanged when this returns true.
    /// @return True when the screenshot was written or its read-back started. A later failure is left in
    /// GetScreenshotError (and, for an empty path, shown in a message box).
    [[nodiscard]] bool SaveScreenshot(const QString& path, QString& outError);
    /// True while a screenshot started by SaveScreenshot waits for the viewport to draw.
    [[nodiscard]] bool IsTakingScreenshot() const noexcept;
    /// File the last screenshot was written to; empty before one succeeded.
    [[nodiscard]] const QString& GetScreenshotPath() const noexcept;
    /// Why the last started screenshot failed; empty while it is pending, after success or a cancelled dialog.
    [[nodiscard]] const QString& GetScreenshotError() const noexcept;
    /// Retain the last shown frame while an import candidate awaits publication.
    void HoldFrame();
    void ShowFrame();
    void ClearFrame(const QString& text);
    /// Whether a delegated graph image remains displayed, including after its device stops.
    /// GUI thread only. Native graph viewports only; false before the first image or after ClearFrame.
    [[nodiscard]] bool HasRetainedGraphFrame() const noexcept;
    /// GUI thread only: serial of the graph snapshot currently sampled by the native scene graph.
    /// Zero before its first GPU image, for another source, or for CPU/browser presentation.
    [[nodiscard]] foundation::uint64 GetPresentedGraphFrameSerial() const noexcept;
    /// True while the axis orientation widget may be drawn: a frame is on screen and the game is not playing.
    /// Whether it is drawn also depends on the overlay layout leaving it room; see IsOrientationWidgetShown.
    [[nodiscard]] bool IsOrientationWidgetAllowed() const noexcept;
    /// True while the axis orientation widget is drawn: it is allowed and no message or legend leaves it no room.
    [[nodiscard]] bool IsOrientationWidgetShown() const noexcept;
    /// Show or hide the toolbar's Maximize viewport button. It is hidden until a host that can hand the viewport the
    /// whole window (the World workspace) makes it available; the Renderer workspace has its own control.
    void SetFocusViewportAvailable(bool isAvailable);
    /// Switch the Maximize viewport button between "maximize" (false) and "restore the panels" (true). Does not emit
    /// FocusViewportRequested; the host calls this after it changes the layout, however the change was requested.
    void SetViewportFocused(bool isFocused);
    /// Global rectangles of the overlays currently drawn over the frame (axis widget, statistics, message and
    /// legend), so a popup can keep clear of them. Empty before the first layout.
    [[nodiscard]] QList<QRect> GetOverlayGlobalRects() const;
    /// Global rectangle reserved for the axis widget, whether or not it is currently drawn.
    [[nodiscard]] QRect GetOrientationWidgetGlobalRect() const;
    /// Drawable bounds in viewport-local logical pixels, as used by selection and transform handles.
    [[nodiscard]] QRectF GetInteractionFrame() const;
    /// Text of the GPU/CPU statistics overlay as currently shown; empty while Stats is off.
    [[nodiscard]] QString GetStatisticsText() const;
    /// Live shader status shown below the statistics (reload notices and errors); empty when none.
    /// While flying, a wheel change shows the fly speed there for FLY_SPEED_STATUS_MILLISECONDS.
    [[nodiscard]] QString GetShaderStatusText() const;
    /// Wait for a click on an XY receiver in this viewport. Escape cancels without changing the receiver.
    [[nodiscard]] bool BeginReceiverPick(QString& outError);
    /// Wait for a click on one mask mesh instance. Escape cancels without selecting a mask.
    [[nodiscard]] bool BeginMaskPick(QString& outError);
    /// Wait for a click on a surface to focus the World's camera on. Escape cancels without a distance. Needs a
    /// perspective view.
    [[nodiscard]] bool BeginFocusPick(QString& outError);
    /// Time the fly speed readout stays in the status overlay after the last wheel change, in milliseconds.
    static constexpr foundation::int32 FLY_SPEED_STATUS_MILLISECONDS = 1500;
    /// Live shader controller behind the toolbar's "Live shaders" toggle; null in the browser
    /// editor, which has no compiler worker or shader source tree.
    [[nodiscard]] PreviewShaderReload* GetShaderReloadOrNull() const noexcept;
    [[nodiscard]] foundation::uint64 PresentedFrames() const noexcept;
    /// Pixels of the surface below the toolbar, at the selected viewport size. Empty before the surface exists and in
    /// the browser editor.
    [[nodiscard]] QSize GetDrawableSize() const noexcept;
    /// Lighting provenance of the shown World image. Empty for an image from a non-World source.
    [[nodiscard]] WorldLightingFrame GetPresentedWorldLightingFrame() const;
    /// True when either the shared-device or the offscreen readback path can show frames.
    [[nodiscard]] static bool CanPresent() noexcept;
    /// Select the presentation path from the Qt version and platform plugin. Setting the
    /// environment variable LUDUS_EDITOR_VIEWPORT=offscreen forces the readback path on Linux.
    /// LUDUS_EDITOR_VIEWPORT=disabled suppresses native presentation for widget and document tests.
    [[nodiscard]] static ViewportPresentation GetPresentation() noexcept;

Q_SIGNALS:
    /// The Maximize / Restore viewport button was activated; the host toggles Focus Viewport.
    void FocusViewportRequested();
    /// Ends a receiver pick. The selected mesh name and face coordinate are meaningful when error is empty.
    void ReceiverPickFinished(foundation::float32 zWorld, const QString& name, const QString& error);
    /// Ends a mask pick. Object identity and name are meaningful when error is empty.
    void MaskPickFinished(const QString& objectId,
                          const QString& name,
                          const QByteArray& worldIdentity,
                          const QString& error);
    /// Ends a focus pick. The distance, in world units from the visible camera along its view axis to the clicked
    /// surface, is positive and meaningful when error is empty.
    void FocusPickFinished(foundation::float32 focusDistance, const QString& error);
    /// Right click on the edit surface or a keyboard context request. Entity ID is empty on the background.
    void WorldContextMenuRequested(const QPoint& positionGlobal, const QString& entityId);
    /// @brief A new image reached this viewport's own presentation and PresentedFrames() advanced by one.
    ///
    /// The observation point is where the viewport hands Qt a different image: the Qt Quick
    /// scene-graph update (updatePaintNode) on the native path, or the readback canvas update on the
    /// offscreen path. It precedes Qt's draw and display scanout. Delegated World graph views and the
    /// browser canvas count their images in PresentedFrames() without emitting this signal.
    /// Emitted on the GUI thread; on the native path a connected slot runs inside Qt Quick's scene
    /// synchronization, so it must not block or change this viewport.
    /// @param presentedTicks Monotonic foundation::time::NowTicks() reading in nanoseconds.
    void ImagePresented(foundation::uint64 presentedTicks);
    /// The shown image changed its probe atlas, receiver bindings or output. Use a queued connection for widgets.
    void ProbePresentationChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    struct State;
    foundation::UniquePtr<State> mState;
    ViewportDebugText mDebugText{*this};
    [[nodiscard]] bool tryInspectDebugText(QPointF globalPosition);
    ViewportObjectInteraction* mObjectInteraction;
    void updateObjectInteractionAvailability();
    /// Open hand over a transform handle, closed hand while dragging one; the default cursor otherwise.
    void updateGizmoCursor();
    bool mHasGizmoCursor = false;
    /// Keep companion buttons from starting navigation until the transform's pointer sequence ends.
    Qt::MouseButtons mObjectPointerButtons = Qt::NoButton;
    /// Write a read screenshot to the requested path, or ask for one; reports failures as SaveScreenshot says.
    void finishScreenshot(const QImage& image);
    void failScreenshot(const QString& error);
    /// Ask where to save a screenshot; empty when the dialog was cancelled.
    [[nodiscard]] QString askScreenshotPath();
    /// Point object selection at the camera of the shown project graph frame, or the live camera.
    void applyPresentedView();
    /// Draw the selection outline on the GPU into the shown graph frame while that is possible, and on the CPU in the
    /// overlay otherwise; keeps the GPU request in step with the selection and its drag preview.
    void updateGpuSelectionOutline();
    [[nodiscard]] QPointF getInteractionPosition(QPointF globalPosition) const;
    enum class PowerPickTarget : foundation::uint8
    {
        Receiver,
        Mask,
        Focus,
    };
    [[nodiscard]] bool beginPowerPick(PowerPickTarget target, QString& outError);
    [[nodiscard]] bool tryPickPowerInput(QPointF globalPosition);
    /// Finish a focus pick on the surface under position, or keep waiting when there is none.
    void pickFocus(QPointF position, const QRectF& frame);
    [[nodiscard]] bool isPickingPowerInput() const noexcept;
    /// @param value World Z of a picked receiver, or the focus distance of a focus pick.
    void finishPowerPick(foundation::float32 value, const QString& objectId, const QString& name, const QString& error);
    /// Snap the camera to the axis view of the orientation handle under globalPosition. False when the
    /// widget is hidden or the point misses every handle.
    [[nodiscard]] bool tryPickOrientationWidget(QPointF globalPosition);
    /// Front-most orientation handle under globalPosition. Failure leaves outView unchanged.
    [[nodiscard]] bool tryHitOrientationWidget(QPointF globalPosition, EditorAxisView& outView) const;
    /// Frame the selected probe volume, player or object, as the F key does. False when nothing frameable is selected.
    [[nodiscard]] bool tryFrameSelection();
    /// Toggle the collapsed statistics chip when globalPosition hits the overlay. False otherwise.
    [[nodiscard]] bool tryToggleStatisticsOverlay(QPointF globalPosition);
    /// Paint a quiet hover halo on the orientation handle under the cursor, or clear it.
    void updateOrientationHover(QPointF globalPosition);
    /// Open the Error List when globalPosition hits the build-failure chip over the frame. False otherwise.
    [[nodiscard]] bool tryActivateProblemChip(QPointF globalPosition);
    void resizeSurface();
    /// Letterbox the frame and resize the drawable for the preview's current size preset.
    void applyViewportSize();
    void setRenderPresentationVisible(bool isVisible) noexcept;
    /// Size preset the frame layout currently uses; differs from the preview's until applied.
    foundation::usize mAppliedViewportSize = VIEWPORT_SIZE_PRESET_COUNT;
    /// Reformat the statistics overlay from RenderPreview and push it to the active presentation.
    void updateStatistics();
    /// Copy the live shader status from its controller and push it to the active presentation.
    void updateShaderStatus();
    RenderPreview* Preview_;
    ViewportFrameSource* mFrameSource;
    /// The current source's connections, replaced by SetFrameSource.
    QMetaObject::Connection mResettingFramesConnection;
    QMetaObject::Connection mFrameReadyConnection;
    bool mIsAutomatic = true;
    void connectFrameSource();
    void setFrameSource(ViewportFrameSource* frameSourceOrNull, bool shouldResetEditAdmission);
    platform::HostedWindowEndpoint* mPlayEndpointOrNull = nullptr;
    /// Keys the game has seen pressed and not released, by input::KeyIndex.
    foundation::StaticArray<bool, input::KEY_COUNT> mPlayHeldKeys{};
    [[nodiscard]] bool handlePlayKey(QKeyEvent& inoutEvent, bool isPress);
    void sendPlayFocus(bool isFocused);
    void beginPlayPointerCapture();
    void endPlayPointerCapture();
    bool mHasPlayFocus = false;
    bool mIsPlayInputSuspended = false;
    bool mHasPlayPointerCapture = false;
#if defined(Q_OS_MACOS)
    friend class ViewportRelativeMouse;
    ViewportRelativeMouse mRelativeMouse;
#endif
    static constexpr foundation::usize MOVEMENT_KEY_COUNT = 7;
    foundation::StaticArray<bool, MOVEMENT_KEY_COUNT> mHeldKeys{};
    QPointF mLastPositionGlobal;
    QPoint mCaptureStartGlobal;
    bool mCanWarpPointer = false;
    QTimer mNavigationTimer;
    QElapsedTimer mNavigationClock;
    /// Hides the fly speed readout once the wheel has been still for FLY_SPEED_STATUS_MILLISECONDS.
    QTimer mFlySpeedStatusTimer;
    /// Whether the status overlay shows the fly speed, which is cleared when flying stops or the timer fires.
    bool mIsShowingFlySpeedStatus = false;
    /// Show the preview's fly speed multiplier in the status overlay and restart its timer.
    void showFlySpeedStatus();
    /// Give the status overlay back to its own text (ray path inspection or live shaders).
    void clearFlySpeedStatus();
    foundation::float32 mFirstPersonSpeed = 0;
    bool mShouldJump = false;
    bool mIsFlying = false;
    bool mHasWorldContextMenu = false;
    bool mHasContextPress = false;
    QPointF mContextPressGlobal;
    void beginFlyNavigation(QPointF positionGlobal, Qt::KeyboardModifiers modifiers);
    bool mHasMouseCapture = false;
    void stopNavigation();
    void advanceNavigation();
    void recenterPointer();
    [[nodiscard]] bool navigateMouse(foundation::float32 deltaX,
                                     foundation::float32 deltaY,
                                     Qt::MouseButtons buttons,
                                     Qt::KeyboardModifiers modifiers);
    [[nodiscard]] foundation::float32 getDrawableHeight() const noexcept;
    /// Ray path inspection of the bound project graph; null without one.
    QPointer<RayPathInspection> mRayPaths;
    RendererWorkspace* mRayPathWorkspaceOrNull = nullptr;
    bool mIsInspectingRayPaths = false;
    /// Whether the status overlay shows the inspection's text, which must be cleared when it ends.
    bool mIsShowingRayPathStatus = false;
    /// Follow the inspection stage: switch presentation and the picking cursor.
    void updateRayPathInspection();
    /// The graph output menu selects a built-in debug view, drawn by the preview instead of the graph.
    bool mIsShowingGraphDebugView = false;
    /// Follow the graph output menu's debug view: preview shading and presentation.
    void updateGraphDebugView();
    /// The preview's World is loaded but has no objects, so the graph has nothing to extract; the
    /// preview's built-in view draws the empty World (its grid) instead of the previous World's image.
    bool mIsShowingEmptyWorld = false;
    /// Follow whether the preview's World is empty: preview built-in view and presentation.
    void updateEmptyWorldView();
    /// Whether the preview's raster frames, not the graph's, are presented (inspection, a debug view
    /// or an empty World).
    [[nodiscard]] LUDUS_INLINE bool isShowingBuiltInView() const noexcept
    {
        return mIsInspectingRayPaths == true || mIsShowingGraphDebugView == true || mIsShowingEmptyWorld == true;
    }
    /// Present the preview's or the graph's frames after isShowingBuiltInView changed from wasShowing.
    void applyBuiltInPresentation(bool wasShowing);
    /// Select the edit frame source a newly created GPU window presents: the preview's frames while
    /// isShowingBuiltInView, otherwise the project graph's. A play source keeps the window.
    void applyEditFrameSource();
    /// Hand the inspection's current lines to the preview.
    void updateRayPathOverlay();
    /// Pick the clicked output pixel while the inspection waits for one.
    /// @return True when the click was taken by picking.
    [[nodiscard]] bool pickGraphPixel(QPointF globalPosition);
    [[nodiscard]] bool pickRayPathPixel(QPointF globalPosition);
};
} // namespace ludus::editor
