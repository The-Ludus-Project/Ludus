#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/reconstruction_comparison.h"
#include "internal/reconstruction_comparison_run.h"

#include <QPointer>
#include <QString>
#include <QTimer>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;

namespace ludus::editor
{
class ReferenceCaptureWindow;
class RenderPreview;

namespace detail
{
class ReconstructionPixelImageView;
} // namespace detail

/// Tab inside ReferenceCaptureWindow that freezes one raw linear buffer and replays it through two
/// reconstruction routes with synchronized pixel inspection, separate timing/memory readouts,
/// history-input validation/reset controls and save/reopen processing-chain persistence. GUI thread only.
class ReconstructionComparisonView final : public QWidget
{
    Q_OBJECT
public:
    /// previewOrNull and captureWindow are borrowed; the view stops GPU work when previewOrNull stops.
    ReconstructionComparisonView(RenderPreview* previewOrNull,
                                 ReferenceCaptureWindow& inoutCaptureWindow,
                                 QWidget* parentOrNull = nullptr);
    ~ReconstructionComparisonView() override;

    /// Freeze the completed or partial linear capture currently held by Capture images.
    [[nodiscard]] bool FreezeFromCaptureWindow(QString& outError);
    /// Freeze an already constructed FrozenRawBuffer into this view.
    void FreezeRawBuffer(const FrozenRawBuffer& buffer);
    /// Load and freeze a `.lurgcap`, `.luhdr`, or display `.png` file from disk.
    [[nodiscard]] bool FreezeFromFile(const QString& path, QString& outError);

    /// Select or inspect Route A / Route B specifications.
    void SetRouteA(const ReconstructionRouteSpec& spec);
    void SetRouteB(const ReconstructionRouteSpec& spec);
    [[nodiscard]] ReconstructionRouteSpec BuildRouteSpecA() const;
    [[nodiscard]] ReconstructionRouteSpec BuildRouteSpecB() const;

    /// Supply explicit declared history inputs for Route A or Route B (nullptr reverts to UI checkbox state).
    void SetHistoryInputsA(const TemporalHistoryInputs* inputsOrNull);
    void SetHistoryInputsB(const TemporalHistoryInputs* inputsOrNull);
    /// Arm a one-shot camera cut flag on the next temporal-history step.
    void SetNextStepCameraCut(bool isCameraCut);
    /// Explicitly reset both routes' temporal history states.
    void ResetTemporalHistory();

    /// Synchronize the shared selected pixel coordinate across input, outputs and residuals.
    void SetSelectedPixel(foundation::uint32 x, foundation::uint32 y);
    [[nodiscard]] foundation::uint32 GetSelectedPixelX() const noexcept;
    [[nodiscard]] foundation::uint32 GetSelectedPixelY() const noexcept;
    [[nodiscard]] ReconstructionPixelInspection GetPixelInspection() const;

    /// Replay the frozen raw input through Route A and Route B asynchronously.
    [[nodiscard]] bool StartReplay(QString& outError);
    /// Cancel in-flight GPU filter work while keeping completed outputs inspectable.
    void StopReplay();
    [[nodiscard]] bool IsRunning() const noexcept;

    /// Save the current frozen input, both routes, residuals, cost and selected pixel into directory.
    [[nodiscard]] bool
    SaveChainToDirectory(const QString& directory, QString& outManifestPath, QString& outError) const;
    /// Reopen a saved `reconstruction_chain.lurecon.json` without needing a GPU or OIDN runtime.
    [[nodiscard]] bool ReopenChainFromFile(const QString& manifestPath, QString& outError);

    [[nodiscard]] const FrozenRawBuffer& GetFrozenInput() const noexcept;
    [[nodiscard]] const ReconstructionRouteResult& GetRouteA() const noexcept;
    [[nodiscard]] const ReconstructionRouteResult& GetRouteB() const noexcept;
    [[nodiscard]] const QString& GetStatusText() const noexcept;

Q_SIGNALS:
    /// Emitted when an asynchronous reconstruction replay completes or stops.
    void ReplayFinished();

private:
    void serviceRun();
    void updateRouteControls();
    void updateInputSummary();
    void updateRouteDisplays();
    void updatePixelReadout();
    void updateControls();
    void loadRawFileWithDialog();
    void saveChainWithDialog();
    void reopenChainWithDialog();
    void applyComboRouteChoice(QComboBox& inoutCombo, const ReconstructionRouteSpec& spec);
    [[nodiscard]] ReconstructionRouteSpec
    buildSpecFromCombo(const QComboBox& combo, const QString& routeId, const ReconstructionRouteSpec& baseSpec) const;
    [[nodiscard]] bool resolveHistoryInputs(const ReconstructionRouteSpec& spec,
                                            bool hasExplicitInputs,
                                            const TemporalHistoryInputs& explicitInputs,
                                            TemporalHistoryInputs& outResolved) const;

    QPointer<RenderPreview> mPreview;
    QPointer<ReferenceCaptureWindow> mCaptureWindow;
    FrozenRawBuffer mFrozenInput;
    ReconstructionRouteSpec mRouteSpecA;
    ReconstructionRouteSpec mRouteSpecB;
    ReconstructionRouteResult mRouteResultA;
    ReconstructionRouteResult mRouteResultB;
    bool mHasCrossRouteComparison = false;
    ReferenceComparison mCrossRouteComparison{};
    QImage mCrossRouteDifference;
    QJsonObject mEnvironmentProvenance;
    TemporalHistoryState mHistoryStateA;
    TemporalHistoryState mHistoryStateB;
    bool mHasExplicitHistoryInputsA = false;
    bool mHasExplicitHistoryInputsB = false;
    TemporalHistoryInputs mExplicitHistoryInputsA;
    TemporalHistoryInputs mExplicitHistoryInputsB;
    bool mIsNextStepCameraCut = false;
    foundation::uint32 mHistoryFrameIndex = 0;
    foundation::uint32 mSelectedPixelX = 0;
    foundation::uint32 mSelectedPixelY = 0;
    ReconstructionComparisonRun mRun;
    QTimer mServiceTimer;
    QString mStatusText;
    QString mLastDirectory;

    QPushButton* const mFreezeCurrentButton;
    QPushButton* const mLoadFileButton;
    QLabel* const mInputSummary;
    QComboBox* const mRouteACombo;
    QComboBox* const mRouteBCombo;
    QLabel* const mAvailabilityLabel;
    QWidget* const mHistoryControls;
    QCheckBox* const mSupplyHistoryCheck;
    QDoubleSpinBox* const mTemporalAlphaSpin;
    QPushButton* const mCameraCutButton;
    QPushButton* const mResetHistoryButton;
    QLabel* const mHistoryStatusLabel;
    QPushButton* const mRunButton;
    QPushButton* const mStopButton;
    QPushButton* const mSaveChainButton;
    QPushButton* const mReopenChainButton;
    QLabel* const mEvidenceNotice;
    QLabel* const mStatusLabel;
    QSpinBox* const mPixelXSpin;
    QSpinBox* const mPixelYSpin;
    QLabel* const mPixelReadout;
    detail::ReconstructionPixelImageView* const mInputImageView;
    detail::ReconstructionPixelImageView* const mRouteAImageView;
    detail::ReconstructionPixelImageView* const mRouteAResidualView;
    detail::ReconstructionPixelImageView* const mCrossDifferenceView;
    detail::ReconstructionPixelImageView* const mRouteBImageView;
    detail::ReconstructionPixelImageView* const mRouteBResidualView;
    QLabel* const mRouteADetails;
    QLabel* const mRouteBDetails;
    QLabel* const mCrossDetails;
};
} // namespace ludus::editor
