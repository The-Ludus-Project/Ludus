#pragma once

// Save as Baseline and Compare with Baseline of the Variables view (RV5). Both work on a result frozen when they open.

#include "internal/render_graph_variables.h"
#include "internal/render_result_capture.h"

#include <QDialog>
#include <QSharedPointer>
#include <QStringList>
#include <QVector>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;
class QWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// One Graph setting or input variable that a baseline can fix.
struct RenderResultInput final
{
    QString Id;
    QString Label;
    bool IsSetting = false;
};

/// What Save as Baseline offers, copied from the draft and the live values.
struct RenderResultOffer final
{
    QVector<RenderVariable> Variables;
    /// Display text of each variable's value, in the same order.
    QStringList Texts;
    /// Variables that sampled renders produce, so their noise is unknown until the author names it.
    QStringList Sampled;
    QVector<RenderResultInput> Inputs;
    /// Preselected variable, or empty.
    QString Selected;
};

/// Names, tolerances and fixed inputs of one new baseline. It stays open, with the reason, until the file is written.
class RenderResultSaveDialog final : public QDialog
{
    Q_OBJECT
public:
    RenderResultSaveDialog(const ToolingPaths& tooling,
                           const QSharedPointer<RenderResultCapture>& capture,
                           const RenderResultOffer& offer,
                           QWidget* parentOrNull);

    /// Project-relative path of the written file; empty until then.
    [[nodiscard]] const QString& GetPath() const noexcept
    {
        return mPath;
    }
    void accept() override;

private:
    struct Row final
    {
        RenderResultField Field;
        bool IsNumber = true;
    };

    void fillUncertainty(qsizetype row);
    void showRow();
    void readRow();
    void refreshRows();
    void refreshSummary();
    void chooseCapture();
    void acceptTool(const RenderGraphJobResult& result);
    void save(const QString& replacedDigest);
    void showError(const QString& message);
    void setBusy(bool isBusy);
    [[nodiscard]] bool readChoice(RenderResultChoice& outChoice, QString& outError) const;
    [[nodiscard]] bool confirmReplacement(const QString& path);

    RenderResultTool mTool;
    QSharedPointer<RenderResultCapture> mCapture;
    RenderResultOffer mOffer;
    QVector<Row> mRows;
    QJsonArray mBaselines;
    QString mPath;
    bool mIsShowing = false;
    bool mIsNameEdited = false;
    QLineEdit* mName;
    QTreeWidget* mValues;
    QComboBox* mUncertainty;
    QLineEdit* mEntered;
    QLineEdit* mAbsolute;
    QLineEdit* mRelative;
    QListWidget* mInputs;
    QCheckBox* mView;
    QLineEdit* mComparison;
    QLabel* mSummary;
    QLabel* mError;
    QPushButton* mAccept;
};

/// Compares the frozen result with one baseline. It never writes, renders or changes a variable.
class RenderResultCompareDialog final : public QDialog
{
    Q_OBJECT
public:
    RenderResultCompareDialog(const ToolingPaths& tooling,
                              const QSharedPointer<RenderResultCapture>& capture,
                              const QString& selected,
                              QWidget* parentOrNull);

    /// The shown report; empty while none is available.
    [[nodiscard]] const QJsonObject& GetReport() const noexcept
    {
        return mReport;
    }

private:
    void acceptTool(const RenderGraphJobResult& result);
    void fillBaselines(const QJsonArray& baselines);
    void compare();
    void showReport();
    void showMessage(const QString& verdict, const QString& message, bool isProblem);

    RenderResultTool mTool;
    QSharedPointer<RenderResultCapture> mCapture;
    /// Variable the author selected; a baseline that holds it is chosen first.
    QString mSelected;
    QJsonArray mBaselines;
    QJsonObject mReport;
    QComboBox* mBaseline;
    QCheckBox* mMethod;
    QLabel* mVerdict;
    QLabel* mMessage;
    QTreeWidget* mValues;
    QTreeWidget* mDifferences;
    QPushButton* mCopy;
};
} // namespace ludus::editor
