#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/memory/owned_object.hpp>

#include "internal/reference_comparison.h"
#include "internal/reference_display_pass.h"
#include "internal/viewport_reference_capture.h"
#include "internal/viewport_tone_curve.h"
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/reference_comparison_pass.h"
#    include "internal/render_graph_library_capture.h"
#    include "internal/viewport_graph_capture.h"
#    include "internal/viewport_raster_capture.h"
#endif

#include <QElapsedTimer>
#include <QImage>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QStackedLayout;

namespace ludus::editor
{
class WorldWorkspace;
class CpuGraphRun;
class CapturedImageView;
class CelestialTimeLapseWindow;
class GraphComparisonPanel;
class RenderGraphCaptureProfile;
class RenderGraphLibraryCapture;
class RenderGraphPreview;
class RenderPreview;
class RendererWorkspace;

/// Display label for the RT1 traversal in capture status and saved comparison evidence.
[[nodiscard]] QString DescribeReferenceTraversal(graphics::renderer::ReferenceTraversal traversal);
/// Warning, with the repair, that light from the World's lights is missing behind solid glass; empty when none is.
[[nodiscard]] QString DescribeGlassBlockedLight(const graphics::renderer::ReferenceCaptureInfo& info);

/// Populate an empty chooser in ReferenceTraversal order and select the requested traversal.
void PopulateReferenceTraversalChoices(QComboBox& inoutChoice, graphics::renderer::ReferenceTraversal traversal);

/// Disable unsupported choices. When choosing a default, prefer GPU compute when available and otherwise CPU.
/// A scene with an absorbing medium (RenderScene::Medium) disables native ray queries, naming the medium in the
/// item's tooltip, and moves a native selection to that default, because only the other two transport media.
void UpdateReferenceTraversalAvailability(QComboBox& inoutChoice,
                                          const RenderPreview* previewOrNull,
                                          bool shouldSelectDefault);

/// How the capture window's progress bar reads for one state of a capture.
struct CaptureProgressView final
{
    /// False before anything ran, or when a capture stopped before its first sample: an empty bar says nothing.
    bool IsVisible = false;
    /// True while work runs with no sample count yet (building the scene, rendering the comparison side): the bar
    /// moves without claiming a fraction.
    bool IsBusy = false;
    /// The bar's range and position, in samples per pixel, when it is neither hidden nor busy.
    foundation::int32 Maximum = 0;
    foundation::int32 Value = 0;
};

/// The progress bar for a capture that isRunning (or not) with samples of targetSamples per pixel collected.
[[nodiscard]] CaptureProgressView
DescribeCaptureProgress(bool isRunning, foundation::int32 samples, foundation::int32 targetSamples) noexcept;

/// Wall time one service tick may spend preparing, tracing, converting display images and comparing them before
/// yielding to the event loop.
inline constexpr foundation::uint64 REFERENCE_SERVICE_BUDGET_NANOSECONDS = 8'000'000;
/// Share of a service tick's budget that converts and compares rows while a capture still runs.
inline constexpr foundation::uint64 REFERENCE_DISPLAY_SLICE_NANOSECONDS = REFERENCE_SERVICE_BUDGET_NANOSECONDS / 2;
/// Shortest interval between showing one progressive image and starting to convert the next.
inline constexpr foundation::int32 REFERENCE_DISPLAY_REFRESH_MILLISECONDS = 250;

/// Source index of the RT1 progressive reference in the window's Source choice.
inline constexpr foundation::int32 CAPTURE_SOURCE_REFERENCE_INDEX = 0;
/// Source index of the viewport's render graph in the window's Source choice.
inline constexpr foundation::int32 CAPTURE_SOURCE_GRAPH_INDEX = 1;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
/// One explicitly trusted graph frame, independent of GPU preview availability.
inline constexpr foundation::int32 CAPTURE_SOURCE_CPU_INDEX = 2;
#endif
/// Graph index of the viewport's own graph and output in the window's Graph choice; library outputs follow.
inline constexpr foundation::int32 CAPTURE_GRAPH_VIEWPORT_INDEX = 0;

/// Non-modal window that captures one viewport's current camera, either as an RT1 reference image or as the
/// viewport's render graph run to a target sample count. A reference can be compared with the viewport's
/// project-graph output at the same camera and extent: a converged graph capture when the output accumulates
/// ray samples, otherwise one raster frame. See docs/architecture/render-graph-frame-capture.md.
///
/// Capture freezes the viewport's scene and camera at the click; later navigation or edits do
/// not change the running capture. Work runs on the GUI thread in short service ticks. The
/// captures are released before the viewport's device stops. GUI thread only.
class ReferenceCaptureWindow final : public QWidget
{
    Q_OBJECT
public:
    /// preview is borrowed; the window releases its captures when the preview stops its device.
    explicit ReferenceCaptureWindow(RenderPreview* preview,
                                    QWidget* parentOrNull = nullptr,
                                    [[maybe_unused]] WorldWorkspace* workspaceOrNull = nullptr);
    ~ReferenceCaptureWindow() override;

    /// Borrow the viewport's project renderer, whose live graph producer supplies the package, output and
    /// renderer choice that the Render graph source and the comparison render. The window names that graph,
    /// configuration and output, and follows changes to them, including a graph the viewport requests only after
    /// the window opened. Null (and browser builds) disables both.
    /// While the window is shown with a graph capture or comparison selected, it also requests the workspace's
    /// capture profile of the current generation (RendererWorkspace::GetCaptureProfileOrNull), so a graph
    /// capture links the graph's capture budget; Capture waits while the profile builds.
    void SetProjectGraph(RendererWorkspace* workspaceOrNull);
    /// Start a single capture or the configured inline comparison. False reports why in the status.
    bool StartCapture();
    /// Cancel a single capture or stop a multi-output comparison, preserving its completed results.
    void StopCapture();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    /// Start a single linear capture from the current World and Capture images settings.
    /// Failure preserves a running capture and reports how to proceed in outError.
    [[nodiscard]] bool StartPowerCapture(QString& outError);
    /// Render both versions from one frozen World, camera and capture source. The second omits only maskId.
    /// directory remains available through CaptureFinished. A failed start reports outError.
    [[nodiscard]] bool StartPowerCapturePair(const QString& maskId,
                                             const QByteArray& worldIdentity,
                                             const QString& directory,
                                             QString& outError);
    /// Return both capture paths after the pair completes. Failure preserves both outputs.
    [[nodiscard]] bool
    GetCompletedPowerCapturePair(QString& outWithMask, QString& outWithoutMask, QString& outError) const;
    /// Store the completed linear capture in the supplied directory. Failure leaves outPath unchanged.
    [[nodiscard]] bool SaveCompletedPowerCapture(const QString& directory, QString& outPath, QString& outError) const;
    /// Repeat one row from an earlier saved experiment manifest into a new immutable results folder.
    [[nodiscard]] bool
    StartRepeatExperimentRow(const QString& parentManifestPath, const QString& rowId, QString& outError);
#endif
    /// Write the current capture to hdrPath and a display PNG beside it: a LUHDR01 reference, or a `.lurgcap`
    /// graph capture for the Render graph source. With a comparison, also write `<base>.raster.png`,
    /// `<base>.difference.png` and `<base>.comparison.json`, and for a graph comparison `<base>.graph.lurgcap`.
    [[nodiscard]] bool SaveCapture(const QString& hdrPath, QString& outError) const;
    [[nodiscard]] LUDUS_INLINE const ViewportReferenceCapture& GetCapture() const noexcept
    {
        return mCapture;
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    /// The render graph capture: the Render graph source, or the converged side of a comparison.
    [[nodiscard]] LUDUS_INLINE const ViewportGraphCapture& GetGraphCapture() const noexcept
    {
        return mGraphCapture;
    }
    /// True when the running or last comparison compares a converged graph capture, not one raster frame.
    [[nodiscard]] LUDUS_INLINE bool IsGraphComparison() const noexcept
    {
        return mIsGraphComparison;
    }
#endif
    /// True when the running or last capture used the Render graph source rather than RT1 reference.
    [[nodiscard]] LUDUS_INLINE bool IsCapturingGraph() const noexcept
    {
        return mIsCapturingGraph;
    }
    /// Display transform frozen for the running or last capture.
    [[nodiscard]] LUDUS_INLINE const ViewportDisplayTransform& GetDisplayTransform() const noexcept
    {
        return mDisplay;
    }
    /// Most recent progressive display image; null before the first samples.
    [[nodiscard]] LUDUS_INLINE const QImage& GetImage() const noexcept
    {
        return mImage;
    }
    /// True once the raster output and some reference samples have been compared.
    [[nodiscard]] LUDUS_INLINE bool HasComparison() const noexcept
    {
        return mHasComparison;
    }
    /// Latest comparison; meaningful while HasComparison.
    [[nodiscard]] LUDUS_INLINE const ReferenceComparison& GetComparison() const noexcept
    {
        return mComparison;
    }
    /// Captured project-graph output as displayed; null without a completed raster capture.
    [[nodiscard]] LUDUS_INLINE const QImage& GetRasterImage() const noexcept
    {
        return mRasterImage;
    }
    /// Signed difference image of the latest comparison.
    [[nodiscard]] LUDUS_INLINE const QImage& GetDifferenceImage() const noexcept
    {
        return mDifferenceImage;
    }
    [[nodiscard]] QString GetStatusText() const;
    /// The graph, configuration and output that the Render graph source and the comparison would use now:
    /// the viewport's, or a library output chosen in the Graph list, which renders from a library capture
    /// package built from the viewport's generation (RendererWorkspace::GetLibraryCaptureOrNull).
    [[nodiscard]] QString GetGraphText() const;
    /// Why the Render graph source cannot capture that output, known before Capture from the active generation;
    /// empty when it can or before the generation is active. Capture is disabled for that source meanwhile.
    [[nodiscard]] LUDUS_INLINE const QString& GetGraphCaptureProblem() const noexcept
    {
        return mGraphCaptureProblem;
    }
    /// Path Save writes beside hdrPath for one comparison artefact, such as "raster.png".
    [[nodiscard]] static QString GetComparisonPath(const QString& hdrPath, const QString& suffix);

Q_SIGNALS:
    /// The capture completed, failed or was stopped.
    void CaptureFinished();

protected:
    void showEvent(QShowEvent* event) override;

private:
    [[nodiscard]] bool startCapture(bool shouldCompare);
    void resetCaptureResult();
    [[nodiscard]] ViewportReferenceSettings getReferenceSettings() const;
    void startService();
    void stopService();
    void service();
    /// Bring the display images and comparison up to date in slices. A progressive refresh is due every
    /// REFERENCE_DISPLAY_REFRESH_MILLISECONDS, and at once when the comparison side or the whole capture finishes.
    /// @return True when a refresh ended in this tick, so the window should show its images and progress.
    [[nodiscard]] bool advanceDisplay(bool isFinished, bool hasSideFinished);
    /// What a refresh converts next. A stage without pixels is skipped, so a refresh always reaches Idle.
    enum class RefreshStage : foundation::uint8
    {
        Idle,
        /// The captured image: RT1's, or the render graph's for the Render graph source.
        Image,
        /// The converged graph side of a comparison. A raster frame is converted once, when its capture completes.
        ComparedImage,
        /// The metrics and difference image.
        Comparison,
    };
    void beginRefreshStage(RefreshStage stage);
    /// Convert rows of the current stage for up to budgetNanoseconds, and begin the next stage after the last row.
    void advanceRefreshStage(foundation::uint64 budgetNanoseconds);
    /// Replace the shown images and metrics with the finished refresh's, all in one tick so they belong together.
    void publishRefresh();
    void cancelRefresh() noexcept;
    void updateControls();
    /// Show the progress bar as DescribeCaptureProgress says for the running or last capture.
    void updateProgress(bool isRunning);
    void updateStatus();
    void updateTraversalAvailability();
    void updateComparisonAvailability();
    void updateGraphDescription();
    /// List the workspace's library outputs in the Graph choice, keeping the selected one when it remains.
    void refreshGraphTargets();
    void releaseCaptures() noexcept;
    void saveWithDialog();
    void showImages();
    [[nodiscard]] bool isRasterRendering() const noexcept;
    [[nodiscard]] bool isGraphSource() const noexcept;
    /// Request the capture profile of the viewport's drawing generation when a graph capture is selected.
    void requestCaptureProfile();
    /// True while a selected graph capture waits for its capture profile to build.
    [[nodiscard]] bool isAwaitingCaptureProfile() const noexcept;
    /// One line on the capture profile of a selected graph capture; empty when none applies.
    [[nodiscard]] QString describeCaptureProfile() const;
    /// Copy the viewport's exposure mode, EV100 and compensation into a capture view and hide the World grid, an
    /// editor overlay the reference never draws, so the render graph side shows the scene as the viewport does.
    void prepareCaptureView(graphics::renderer::ViewDescription& inoutView) const;
    /// Display transform of the viewport output for a view prepared by prepareCaptureView: its ToneMap's exposure
    /// and curve when one draws the output, otherwise the viewport's default transform.
    [[nodiscard]] ViewportDisplayTransform
    resolveDisplayTransform(const graphics::renderer::ViewDescription& view) const;
    [[nodiscard]] bool startRasterCapture(const QSize& requestedSize, QSize& outExtent, QString& outError);
    [[nodiscard]] bool
    startGraphCapture(const QSize& requestedSize, foundation::uint32 samples, QSize& outExtent, QString& outError);
    [[nodiscard]] bool startGraphSource();
    [[nodiscard]] QString describeRaster() const;
    [[nodiscard]] bool saveComparison(const QString& hdrPath, QString& outError) const;
    QPointer<RenderPreview> mPreview;
    ViewportReferenceCapture mCapture;
    /// Display transform of every image of the running or last capture, frozen when it started.
    ViewportDisplayTransform mDisplay{};
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    QPointer<WorldWorkspace> mWorldWorkspace;
    void expandGraphComparison();
    [[nodiscard]] bool isPairedComparisonConfigured() const;
    [[nodiscard]] bool startGraphComparison();
    void openTimeLapse();
    [[nodiscard]] bool
    resolveGraphSource(ViewportRasterSource& outSource, QString& outProfilePath, QString& outError) const;
    QPointer<CelestialTimeLapseWindow> mTimeLapse;
    QPushButton* mTimeLapseButtonOrNull = nullptr;
    bool mHasBatchComparisonResult = false;
    CpuGraphRun* mCpu;
    bool mHasCpuResult = false;
    QPointer<RendererWorkspace> mProjectWorkspace;
    QPointer<RenderGraphPreview> mProjectGraph;
    QPointer<QWidget> mDetectorView;
    QPointer<RenderGraphCaptureProfile> mCaptureProfile;
    QPointer<RenderGraphLibraryCapture> mLibraryCapture;
    /// Library outputs offered after the viewport's own in the Graph choice, in item order.
    QVector<RenderGraphCaptureTarget> mCaptureTargets;
    /// The library output selected in the Graph choice; false for the viewport's graph and output.
    [[nodiscard]] bool getLibraryTarget(RenderGraphCaptureTarget& outTarget) const;
    /// Path, size and modification time of the runtime package whose generation identity was last read, so
    /// frequent preview changes decode an unchanged package only once.
    QString mCaptureProfileSourceKey;
    QByteArray mCaptureProfileSourceIdentity;
    ViewportRasterCapture mRasterCapture;
    ViewportGraphCapture mGraphCapture;
    /// Package the current raster capture loaded, recorded with a saved comparison.
    ViewportRasterSource mRasterSource;
    QString mComparisonLabel;
    /// The comparison side is a converged graph capture rather than one raster frame.
    bool mIsGraphComparison = false;
    /// Why a comparison fell back to one raster frame; empty for a graph comparison.
    QString mGraphFallbackReason;
#endif
    /// The running or last capture used the Render graph source.
    bool mIsCapturingGraph = false;
    /// FindViewportGraphCaptureProblem of the viewport's current output; empty when capturable or unknown.
    QString mGraphCaptureProblem;
    QTimer mServiceTimer;
    QElapsedTimer mRefreshTimer;
    QElapsedTimer mCaptureTimer;
    /// The refresh in progress. The shown images and metrics stay until publishRefresh replaces them.
    RefreshStage mRefreshStage = RefreshStage::Idle;
    ReferenceDisplayPass mDisplayPass;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    ReferenceComparisonPass mComparisonPass;
#endif
    /// Finished images of the refresh in progress; null when a stage was skipped or failed.
    QImage mNextImage;
    QImage mNextRasterImage;
    /// The refresh over the finished capture's pixels has begun; an earlier one may hold rows of older samples.
    bool mHasFinalDisplayBegun = false;
    QImage mImage;
    QImage mRasterImage;
    QImage mDifferenceImage;
    ReferenceComparison mComparison;
    QString mMessage;
    QString mComparisonError;
    bool mHasComparison = false;
    bool mIsComparing = false;
    bool mHasSelectedTraversal = false;
    bool mIsComparisonAvailable = false;
    /// Samples per pixel the running or last capture collected, and the count it aims for.
    foundation::int32 mProgressSamples = 0;
    foundation::int32 mProgressTarget = 0;
    // Child widgets, created in the constructor and owned by this window.
    QSpinBox* const mLongSide;
    QSpinBox* const mSamples;
    QComboBox* const mSamplePreset;
    QLabel* const mSamplePresetDescription;
    QSpinBox* const mGraphSamples;
    QSpinBox* const mMaxDepth;
    QComboBox* const mTraversal;
    QCheckBox* const mCenterRays;
    QPushButton* const mCaptureButton;
    QPushButton* const mStopButton;
    QPushButton* const mSaveButton;
    QProgressBar* const mProgress;
    QLabel* const mStatus;
    QLabel* const mComparisonText;
    // Right-click copies or saves the full-resolution image.
    CapturedImageView* const mImageView;
    QComboBox* const mSource;
    QLabel* const mGraph;
    QLabel* const mGraphProblem;
    QComboBox* const mGraphTarget;
    QFormLayout* const mSettingsForm;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    GraphComparisonPanel* const mComparisonPanel;
    QPushButton* const mCompareWith;
    QStackedLayout* const mResultLayout;
    struct PowerCapturePair;
    foundation::UniquePtr<PowerCapturePair> mPowerCapturePair;
    [[nodiscard]] bool canStartPowerCapture(QString& outError);
    [[nodiscard]] bool hasCompletedPowerCapture() const noexcept;
    [[nodiscard]] bool startPowerPairFrame(PowerCapturePair& inoutPair, QString& outError);
    [[nodiscard]] bool advancePowerCapturePair();
#endif
};
} // namespace ludus::editor
