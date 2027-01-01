#pragma once

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>

#include "internal/graph_comparison_run.h"
#include "internal/rendering_experiment.h"
#include "internal/rendering_experiment_run.h"

#include <QMap>
#include <QPointer>
#include <QTimer>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QListWidget;
class QPushButton;
class QSpinBox;
class QTabWidget;
class QTemporaryDir;
class QTreeWidget;
class QVBoxLayout;

namespace ludus::editor
{
class CapturedImageView;
class RenderGraphPreview;

/// Inline comparison and bounded rendering experiment settings plus the result page shown in Capture images.
class GraphComparisonPanel final : public QWidget
{
    Q_OBJECT
public:
    explicit GraphComparisonPanel(QWidget& inoutParent);
    ~GraphComparisonPanel() override;

    void Expand(RendererWorkspace& inoutWorkspace, const RenderGraphCaptureTarget* initialTargetOrNull);
    /// Supply the live viewport preview and optional saved World path for camera pose capture and provenance.
    void SetWorldContext(RenderPreview* previewOrNull, const QString& worldPath);
    [[nodiscard]] bool IsConfigured() const noexcept;
    /// True when the bounded multi-pose / recipe experiment controls are active.
    [[nodiscard]] bool IsExperimentMode() const noexcept;
    /// Enable or disable the bounded experiment recipe controls and refresh the planned-row preview.
    void SetExperimentMode(bool isEnabled);
    /// Populate the TriangleLoop (baseline) vs ComputeBvh (candidate) 3-pose preset when targets exist.
    /// Returns false with outError if the current World or graph lacks usable poses/targets.
    [[nodiscard]] bool ApplyTraversalPreset(QString& outError);
    /// Capture the current live viewport camera into the experiment pose list.
    [[nodiscard]] bool AddCurrentCameraPose(QString& outError);
    /// Populate three distinct camera poses on the current saved World.
    [[nodiscard]] bool AddThreeWorldPoses(QString& outError);
    /// Build an ExperimentRecipe from the panel's current controls and settings.
    [[nodiscard]] ExperimentRecipe BuildRecipe(const ViewportReferenceSettings& settings) const;
    /// Apply a loaded ExperimentRecipe into the panel's controls and switch to experiment mode.
    void ApplyRecipe(const ExperimentRecipe& recipe);
    /// Validate the current recipe against drawableSize without dispatching GPU work.
    [[nodiscard]] ExperimentValidationResult ValidateRecipe(const ViewportReferenceSettings& settings,
                                                            const QSize& drawableSize) const;
    /// Refresh the visible row preview and validation status using the supplied reference settings.
    void RefreshExperimentPreview(const ViewportReferenceSettings& settings, const QSize& drawableSize);
    /// True when the baseline is a display image file, whose size sets the capture extent.
    [[nodiscard]] bool HasFileBaseline() const noexcept;
    /// True when the baseline is an RT1 reference rendered with the window's reference settings.
    [[nodiscard]] bool UsesReferenceBaseline() const noexcept;
    /// The chosen baseline; FirstCandidate means the row chosen as baseline renders first.
    [[nodiscard]] GraphComparisonBaselineKind GetBaselineKind() const noexcept;
    [[nodiscard]] bool UsesPairedCapture(const RenderGraphCaptureTarget* targetOrNull) const;

    [[nodiscard]] bool Start(RenderPreview& inoutPreview,
                             RendererWorkspace& inoutWorkspace,
                             const ViewportReferenceSettings& settings,
                             QString& outError);
    /// Repeat a single row from an earlier saved experiment manifest into a fresh immutable result folder.
    [[nodiscard]] bool StartRepeatRow(RenderPreview& inoutPreview,
                                      RendererWorkspace& inoutWorkspace,
                                      const QString& parentManifestPath,
                                      const QString& rowId,
                                      QString& outError);
    void Stop();
    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] const QString& GetStatus() const noexcept;
    [[nodiscard]] bool CanSave() const;
    [[nodiscard]] bool Save(const QString& parentDirectory, QString& outDirectory, QString& outError) const;
    /// Directory of the latest run's working artifacts and comparison.json; empty before any run.
    [[nodiscard]] const QString& GetActiveRunDirectory() const noexcept;
    void SetPairedImages(const QImage& baseline, const QImage& graph, const QImage& difference);
    [[nodiscard]] QWidget* GetResultView() const noexcept;

Q_SIGNALS:
    void ConfigurationChanged();
    void RunChanged();
    void Finished();
    void ImageSaveReported(const QString& message);
    void RepeatRowActivated(const QString& manifestPath, const QString& rowId);

private:
    struct CandidateControls final
    {
        QWidget* Container;
        QComboBox* Target;
        QComboBox* Mode;
        QSpinBox* Samples;
        QSpinBox* Bounces;
    };

    void addCandidate(foundation::int32 targetIndex);
    void removeCandidate(QWidget* container);
    void selectBaseline(foundation::int32 index);
    void chooseBaselineFile();
    void updateConfiguration();
    void updateBaselineChoices();
    void updatePoseList();
    void syncMetricDefaultsForSpace();
    void saveRecipeWithDialog();
    void loadRecipeWithDialog();
    void openSavedExperimentWithDialog();
    void beginResultDisplay(const QStringList& rowLabels,
                            GraphComparisonBaselineKind baselineKind,
                            const QString& baselineLabel,
                            const QImage& initialBaseline);
    void refresh();
    void showSelection();
    void updateGrid();
    [[nodiscard]] const QJsonArray& activeResults() const noexcept;
    [[nodiscard]] const QString& activeDirectory() const noexcept;
    [[nodiscard]] GraphComparisonBaselineKind activeBaselineKind() const noexcept;
    [[nodiscard]] bool hasWrittenActiveManifest() const noexcept;
    [[nodiscard]] QVector<qsizetype> getRunOrder() const;
    [[nodiscard]] QVector<GraphComparisonCandidate> readCandidates(const RenderGraphPreview* graphOrNull,
                                                                   foundation::uint32 defaultSamples) const;

    QPointer<RenderPreview> mPreview;
    QString mWorldPath;
    QString mFolderPrefix;
    QVector<RenderGraphCaptureTarget> mTargets;
    /// Chooser index to local runtime path. Experiment recipes only address one generation.
    QMap<foundation::int32, QString> mBuiltPackages;
    QVector<CandidateControls> mCandidates;
    QVector<ExperimentCameraPose> mPoses;
    foundation::UniquePtr<QTemporaryDir> mResultsDirectory;
    GraphComparisonRun mRun;
    RenderingExperimentRun mExperimentRun;
    bool mIsUsingExperimentRun = false;
    QTimer mTimer;
    QString mBaselinePath;
    GraphComparisonBaselineKind mBaselineKind = GraphComparisonBaselineKind::Reference;
    /// Row chosen as the baseline when mBaselineKind is FirstCandidate.
    QWidget* mBaselineRowOrNull = nullptr;
    /// Display image of each result row, in run order; null where the row saved none.
    QVector<QImage> mResultImages;
    qsizetype mDisplayedResults = 0;
    QVBoxLayout* const mCandidateLayout;
    QPushButton* const mAdd;
    QComboBox* const mBaseline;
    QLabel* const mBaselineName;
    QLabel* const mCount;
    QSpinBox* const mGraphSamples;
    QSpinBox* const mGraphBounces;
    QPushButton* const mAdvancedToggle;
    QWidget* const mAdvanced;
    QPushButton* const mExperimentToggle;
    QWidget* const mExperimentSection;
    QPushButton* const mPresetTraversal;
    QListWidget* const mPoseList;
    QPushButton* const mAddCurrentPose;
    QPushButton* const mAddThreePoses;
    QPushButton* const mRemovePose;
    QComboBox* const mMeasurementSpace;
    QComboBox* const mSeedPolicy;
    QSpinBox* const mBaseSeed;
    QSpinBox* const mRepetitions;
    QCheckBox* const mMetricMae;
    QCheckBox* const mMetricRmse;
    QCheckBox* const mMetricMax;
    QCheckBox* const mMetricBias;
    QCheckBox* const mMetricRelMse;
    QCheckBox* const mMetricPsnr;
    QCheckBox* const mMetricVisible;
    QCheckBox* const mMetricTiming;
    QDoubleSpinBox* const mToleranceRmse;
    QDoubleSpinBox* const mToleranceMax;
    QSpinBox* const mBudgetRows;
    QSpinBox* const mBudgetSamples;
    QSpinBox* const mBudgetStorage;
    QPushButton* const mSaveRecipe;
    QPushButton* const mLoadRecipe;
    QPushButton* const mOpenSaved;
    QLabel* const mBudgetSummary;
    QLabel* const mValidationLabel;
    QWidget* const mResultView;
    QComboBox* const mResult;
    QWidget* const mResultChooser;
    QTabWidget* const mResultTabs;
    QWidget* const mGrid;
    QGridLayout* const mGridLayout;
    QWidget* const mPreviewPage;
    QTreeWidget* const mPreviewTable;
    QLabel* const mPreviewHeader;
    QWidget* const mBaselineColumn;
    QLabel* const mBaselineTitle;
    QLabel* const mDetails;
    CapturedImageView* const mBaselineView;
    CapturedImageView* const mCandidateView;
    CapturedImageView* const mDifferenceView;
};
} // namespace ludus::editor
