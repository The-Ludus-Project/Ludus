#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_script_actions.h"

#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QLabel;
class QPushButton;
class QTreeWidget;
class QVBoxLayout;
QT_END_NAMESPACE

namespace ludus::editor
{
class CodeDocumentController;
class CodeEditor;

/// @brief Live state, provenance and actions of one render script (RS5).
///
/// The Scripts tab and node Details show the same card. It follows the controller; GUI thread only.
class RenderScriptCard final : public QWidget
{
    Q_OBJECT
public:
    /// inoutActions must outlive the card. An empty id shows nothing until SetScript.
    RenderScriptCard(RenderScriptActions& inoutActions, const QString& id, QWidget* parentOrNull = nullptr);

    void SetScript(const QString& id);
    [[nodiscard]] const QString& GetScript() const noexcept
    {
        return mId;
    }

Q_SIGNALS:
    /// The author opened the code from this card; a modal host closes itself.
    void CodeOpened();

private:
    void refresh();

    RenderScriptActions& mActions;
    QString mId;
    QLabel* mTitle;
    QLabel* mProblem;
    QLabel* mFacts;
    QPushButton* mRepair;
    QPushButton* mRun;
    QPushButton* mBypass;
    QPushButton* mCode;
    QPushButton* mEdit;
    QPushButton* mRebind;
    QPushButton* mRemove;
    QString mAction;
    bool mIsRunning = false;
};

/// "0.5, 2" with a bounded number of digits; "none" for an empty list.
[[nodiscard]] QString DescribeRenderScriptValues(const QVector<foundation::float64>& values);
/// Reads the state, endpoints, targets, bytes, requested render and producing render of a row, one per line.
[[nodiscard]] QString DescribeRenderScriptRow(const RenderScriptRow& row);

/// @brief The Rendering workspace's Scripts view: every script of the graph, its card and its callback's code.
///
/// Editing a callback checks and applies the draft in the live preview. It never edits the graph, so no shader
/// rebuilds. GUI thread only.
class RenderScriptPanel final : public QWidget
{
    Q_OBJECT
public:
    /// inoutActions must outlive the panel.
    explicit RenderScriptPanel(RenderScriptActions& inoutActions, QWidget* parentOrNull = nullptr);

    /// Select a script and show its callback at a one-based line; zero keeps the caret.
    void ShowScript(const QString& id, foundation::int32 line = 0, foundation::int32 column = 0);
    /// Selected script, or empty.
    [[nodiscard]] QString GetSelectedScript() const;
    [[nodiscard]] CodeEditor& GetEditor() noexcept
    {
        return *mEditor;
    }
    /// Show a refused operation here, where the author acted.
    void ShowProblem(const QString& message);

private:
    void refresh();
    void openSource();
    void refreshCode();

    RenderScriptActions& mActions;
    QTreeWidget* mList;
    QLabel* mEmpty;
    QLabel* mStatus;
    QLabel* mSetup;
    QPushButton* mCopySetup;
    QPushButton* mAdd;
    RenderScriptCard* mCard;
    QLabel* mCodeStatus;
    QPushButton* mKeep;
    QPushButton* mReload;
    CodeEditor* mEditor;
    CodeDocumentController* mCode;
    /// Project-relative callback the editor is bound to; empty while it shows none.
    QString mSource;
    QString mProblem;
    /// Markers the editor shows now.
    QString mDiagnosticIdentity;
    bool mIsRefreshing = false;
};
} // namespace ludus::editor
