#pragma once

// Editor integration for versioned render-variable result baselines (RV5, issue 3921).
// Delegates persistence, integrity checks and comparisons to the shared headless tool
// (`ludus render-graph save-baseline / list-baselines / compare-baseline`, implemented in
// scripts/python/ludus_tools/render_baselines.py) so the Editor and CLI share one comparator.
// Never serializes live contexts or device handles, never promotes a replay to a baseline,
// and never modifies a baseline during comparison or replay.

#include <ludus/foundation/base/types.h>

#include "internal/controller.h"
#include "internal/render_graph_variables.h"
#include "internal/render_logic_session.h"
#include "internal/render_script_controller.h"

#include <QDialog>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QTableWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// One saved typed field inside a baseline record or candidate snapshot.
struct RenderBaselineField final
{
    QString Id;
    QString Label;
    QString Type = QStringLiteral("Float64");
    QString Unit;
    foundation::float64 Value = 0;
    bool HasUncertainty = false;
    foundation::float64 Uncertainty = 0;
    bool HasUncertaintyUnresolved = false;
    bool HasAbsoluteTolerance = false;
    foundation::float64 AbsoluteTolerance = 0;
    bool HasRelativeTolerance = false;
    foundation::float64 RelativeTolerance = 0;
    bool HasMinimumDenominator = false;
    foundation::float64 MinimumDenominator = 0;
};

/// Author-supplied provenance and physical input metadata for saving or comparing a baseline.
struct RenderBaselineMetadata final
{
    QString Name;
    QString Label;
    QString Note;
    QString MethodId = QStringLiteral("custom");
    foundation::int32 MethodRevision = 1;
    QString MethodLabel;
    QString SceneFingerprint;
    QString DomainFingerprint;
    bool HasWavelengthNm = false;
    foundation::float64 WavelengthNm = 0;
    QString Polarization;
    QVector<foundation::float64> ReceiverExtent;
    QString Quadrature;
    bool HasSampleCount = false;
    foundation::uint32 SampleCount = 0;
    bool HasSeed = false;
    foundation::uint32 Seed = 0;
    /// Optional project-relative path to a `comparison.json` capture comparison manifest.
    QString CaptureManifest;
    QVector<RenderBaselineField> Fields;
};

/// Summary entry returned by ListRenderResultBaselines.
struct RenderBaselineEntry final
{
    QString Path;
    QString Name;
    QString Label;
    QString MethodId;
    foundation::int32 MethodRevision = 0;
    QString EventId;
    foundation::int32 FieldCount = 0;
    QString ContentSha256;
    QString Error;
    bool IsValid = false;
    bool HasCaptureComparison = false;
};

/// Options for replaying a baseline comparison without rendering, uploads or baseline mutation.
struct RenderBaselineComparisonOptions final
{
    QString BaselineNameOrPath;
    /// Empty uses the candidate JSON supplied to CompareRenderResultBaseline.
    QString CandidateFilePath;
    QStringList AllowedMethods;
    QMap<QString, foundation::float64> AbsoluteTolerances;
    QMap<QString, foundation::float64> RelativeTolerances;
    QMap<QString, foundation::float64> MinimumDenominators;
    QString ReportPath;
};

/// Outcome of CompareRenderResultBaseline.
struct RenderBaselineComparisonResult final
{
    bool IsOk = false;
    QString Verdict;
    foundation::int32 ExitCode = 0;
    QString SummaryText;
    QString Error;
    QJsonObject Report;
};

/// Suggest a fresh unused baseline name derived from eventId and source frame.
[[nodiscard]] QString SuggestRenderBaselineName(const QString& eventId,
                                                const QVector<RenderBaselineEntry>& existing,
                                                const RenderScriptRender& source);

/// Build default field rows from a completed event run and its bound variable declarations.
[[nodiscard]] QVector<RenderBaselineField> BuildRenderBaselineFields(const RenderEvent& event,
                                                                     const RenderLogicReport& report,
                                                                     const QVector<RenderVariable>& variables);

/// Build a canonical baseline/candidate JSON payload using only project-relative paths.
/// Rejects replays, incomplete/failed/stale runs, empty fields and nonfinite values when isSavingBaseline is true.
[[nodiscard]] bool BuildRenderBaselineRecord(const RenderScriptContext& context,
                                             const RenderEvent& event,
                                             const RenderLogicReport& report,
                                             const QVector<RenderVariable>& variables,
                                             const RenderBaselineMetadata& metadata,
                                             bool isReplay,
                                             bool isSavingBaseline,
                                             QJsonObject& outRecord,
                                             QString& outError);

/// Persist a frozen baseline record atomically via the shared CLI tool.
/// Sets outHasConflict when an existing baseline with the same name blocks a non-replacing save.
[[nodiscard]] bool SaveRenderResultBaseline(const ToolingPaths& tooling,
                                            const QString& projectRoot,
                                            const QJsonObject& record,
                                            const QString& name,
                                            bool shouldReplace,
                                            const QString& captureManifest,
                                            QString& outSavedPath,
                                            QString& outError,
                                            bool& outHasConflict);

/// Enumerate saved baselines in `<project>/render_baselines/`, reporting corrupt files explicitly.
[[nodiscard]] bool ListRenderResultBaselines(const ToolingPaths& tooling,
                                             const QString& projectRoot,
                                             QVector<RenderBaselineEntry>& outEntries,
                                             QString& outError);

/// Replay a comparison against a saved baseline using the shared headless comparator.
[[nodiscard]] RenderBaselineComparisonResult
CompareRenderResultBaseline(const ToolingPaths& tooling,
                            const QString& projectRoot,
                            const QJsonObject& candidateRecord,
                            const RenderBaselineComparisonOptions& options);

/// Format a structured comparison JSON report into plain readable text.
[[nodiscard]] QString FormatRenderBaselineComparison(const QJsonObject& report);

/// Modal dialog for explicitly naming and saving an accepted completed result as a project baseline.
class RenderBaselineSaveDialog final : public QDialog
{
    Q_OBJECT
public:
    RenderBaselineSaveDialog(const ToolingPaths& tooling,
                             const RenderScriptContext& context,
                             const RenderEvent& event,
                             const RenderLogicReport& report,
                             const QVector<RenderVariable>& variables,
                             bool isReplay,
                             QWidget* parentOrNull = nullptr);

    [[nodiscard]] const QString& GetSavedPath() const noexcept
    {
        return mSavedPath;
    }
    [[nodiscard]] const QString& GetSavedName() const noexcept
    {
        return mSavedName;
    }

private:
    void browseCaptureManifest();
    void save();
    [[nodiscard]] bool readMetadata(RenderBaselineMetadata& outMetadata, QString& outError) const;

    ToolingPaths mTooling;
    RenderScriptContext mContext;
    RenderEvent mEvent;
    RenderLogicReport mReport;
    QVector<RenderVariable> mVariables;
    QVector<RenderBaselineEntry> mExisting;
    bool mIsReplay = false;
    QString mSavedPath;
    QString mSavedName;
    QLineEdit* mName;
    QLineEdit* mLabel;
    QLineEdit* mNote;
    QLineEdit* mMethodId;
    QSpinBox* mMethodRevision;
    QLineEdit* mSceneFingerprint;
    QLineEdit* mDomainFingerprint;
    QLineEdit* mWavelengthNm;
    QLineEdit* mPolarization;
    QLineEdit* mReceiverExtent;
    QLineEdit* mQuadrature;
    QLineEdit* mSampleCount;
    QLineEdit* mSeed;
    QLineEdit* mCaptureManifest;
    QTableWidget* mFieldsTable;
    QLabel* mError;
    QPushButton* mSaveButton;
};

/// Modal dialog for replaying a baseline comparison against the current result or a recorded candidate file.
class RenderBaselineCompareDialog final : public QDialog
{
    Q_OBJECT
public:
    RenderBaselineCompareDialog(const ToolingPaths& tooling,
                                const RenderScriptContext& context,
                                const RenderEvent& event,
                                const RenderLogicReport& report,
                                const QVector<RenderVariable>& variables,
                                bool isReplay,
                                QWidget* parentOrNull = nullptr);

    [[nodiscard]] const RenderBaselineComparisonResult& GetLastResult() const noexcept
    {
        return mLastResult;
    }

private:
    void reloadBaselines();
    void browseCandidate();
    void runComparison();
    void exportReport();

    ToolingPaths mTooling;
    RenderScriptContext mContext;
    RenderEvent mEvent;
    RenderLogicReport mReport;
    QVector<RenderVariable> mVariables;
    QVector<RenderBaselineEntry> mEntries;
    bool mIsReplay = false;
    RenderBaselineComparisonResult mLastResult;
    QComboBox* mBaselineCombo;
    QLabel* mBaselineStatus;
    QRadioButton* mUseCurrent;
    QRadioButton* mUseFile;
    QLineEdit* mCandidatePath;
    QPushButton* mBrowseCandidate;
    QLineEdit* mAllowedMethods;
    QLineEdit* mAbsoluteToleranceOverride;
    QLineEdit* mRelativeToleranceOverride;
    QLabel* mError;
    QPlainTextEdit* mOutput;
    QPushButton* mCompareButton;
    QPushButton* mExportButton;
};
} // namespace ludus::editor
