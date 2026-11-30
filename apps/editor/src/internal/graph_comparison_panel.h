#pragma once

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>

#include "internal/graph_comparison_run.h"

#include <QTimer>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTabWidget;
class QTemporaryDir;
class QVBoxLayout;

namespace ludus::editor
{
class CapturedImageView;
class RenderGraphPreview;

/// Inline comparison settings and the result page shown in Reference Capture's preview area.
class GraphComparisonPanel final : public QWidget
{
    Q_OBJECT
public:
    explicit GraphComparisonPanel(QWidget& inoutParent);
    ~GraphComparisonPanel() override;

    void Expand(RendererWorkspace& inoutWorkspace, const RenderGraphCaptureTarget* initialTargetOrNull);
    [[nodiscard]] bool IsConfigured() const noexcept;
    [[nodiscard]] bool HasFileBaseline() const noexcept;
    [[nodiscard]] bool UsesPairedCapture(const RenderGraphCaptureTarget* targetOrNull) const;

    [[nodiscard]] bool Start(RenderPreview& inoutPreview,
                             RendererWorkspace& inoutWorkspace,
                             const ViewportReferenceSettings& settings,
                             QString& outError);
    void Stop();
    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] const QString& GetStatus() const noexcept;
    [[nodiscard]] bool CanSave() const;
    [[nodiscard]] bool Save(const QString& parentDirectory, QString& outDirectory, QString& outError) const;
    void SetPairedImages(const QImage& baseline, const QImage& graph, const QImage& difference);
    [[nodiscard]] QWidget* GetResultView() const noexcept;

Q_SIGNALS:
    void ConfigurationChanged();
    void RunChanged();
    void Finished();
    void ImageSaveReported(const QString& message);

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
    void selectBaseline();
    void updateConfiguration();
    void refresh();
    void showSelection();
    [[nodiscard]] QVector<GraphComparisonCandidate> readCandidates(const RenderGraphPreview* graphOrNull,
                                                                   foundation::uint32 defaultSamples) const;

    QVector<RenderGraphCaptureTarget> mTargets;
    QVector<CandidateControls> mCandidates;
    foundation::UniquePtr<QTemporaryDir> mResultsDirectory;
    GraphComparisonRun mRun;
    QTimer mTimer;
    QString mBaselinePath;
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
    QWidget* const mResultView;
    QComboBox* const mResult;
    QTabWidget* const mResultTabs;
    QLabel* const mDetails;
    CapturedImageView* const mBaselineView;
    CapturedImageView* const mCandidateView;
    CapturedImageView* const mDifferenceView;
};
} // namespace ludus::editor
