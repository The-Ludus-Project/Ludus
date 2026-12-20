#pragma once

// Project Settings → Render graph bindings (WB2): edit the project's World and scene graph choices.
// See docs/development/render-graph-authoring.md#bind-a-graph-to-worlds-and-scenes.

#include "internal/graph_bindings.h"

#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
class GraphBindingsDocument;

/// The Render graph bindings section of Project Settings. Borrows the document for its lifetime. Every change is
/// one GraphBindingsDocument edit; a rejected change stays here with its repair. GUI thread only.
class GraphBindingsSettings final : public QWidget
{
    Q_OBJECT
public:
    explicit GraphBindingsSettings(GraphBindingsDocument& inoutDocument, QWidget* parentOrNull = nullptr);

    /// Show a scope's choices, for the World route and repair links. False when the scope is not listed.
    bool SelectScope(const GraphBindingScope& scope);
    /// The scope whose choices are shown.
    [[nodiscard]] GraphBindingScope GetSelectedScope() const;
    /// Select a graph in the shown choices. False when the scope does not list it.
    bool SelectChoice(const QString& key);
    /// Give keyboard focus to the target list, or to the choices of the shown scope.
    void FocusTargets();
    void FocusChoices();
    /// True when keyboard focus belongs to this section, so Undo and Redo act on the binding history.
    [[nodiscard]] bool ContainsFocus() const;
    /// Disable editing while project commands are unavailable.
    void SetProjectEditable(bool canEdit);
    /// The latest rejected or completed action, as the section shows it.
    [[nodiscard]] QString GetFeedback() const;

    // Commands behind the buttons, also used by keyboard shortcuts and tests. Each reports failure here.
    bool SetUp();
    bool CustomizeSelected();
    bool UseSharedChoicesForSelected();
    bool AddChoice(const QString& keyOrRootPath);
    bool RemoveSelectedChoice();
    bool MakeSelectedChoiceDefault(const QString& configuration = {});
    bool RetargetSelected(const GraphBindingScope& to);
    bool RebindGraph(const QString& key, const QString& rootPath);
    bool RemoveGraph(const QString& key);

Q_SIGNALS:
    /// Open ludus.rendering.json as text, for a file the section cannot show.
    void OpenFileRequested(const QString& path);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void refresh();
    void refreshChoices();
    void showFeedback(const QString& message, bool isFailure);
    [[nodiscard]] bool edit(const GraphBindings& after, const char* name);
    [[nodiscard]] QString getSelectedChoice() const;
    [[nodiscard]] QString describeChoice(const QString& key, const GraphBindingChoice& choice) const;
    void promptRetarget();
    void promptRebindGraph();

    GraphBindingsDocument& mDocument;
    QLabel* mStatus;
    QLabel* mFeedback;
    QPushButton* mSetUp;
    QPushButton* mSave;
    QPushButton* mDiscard;
    QPushButton* mReload;
    QPushButton* mReplaceFile;
    QPushButton* mOpenFile;
    QListWidget* mScopes;
    QLabel* mScopeSummary;
    QPushButton* mCustomize;
    QPushButton* mUseShared;
    QPushButton* mRetarget;
    QListWidget* mChoices;
    QComboBox* mAddGraph;
    QPushButton* mAdd;
    QPushButton* mRemove;
    QPushButton* mMakeDefault;
    QComboBox* mConfiguration;
    QPushButton* mRebindGraph;
    QPushButton* mRemoveGraph;
    QLabel* mUses;
    QLabel* mUnassigned;
    QString mSelectedScopeKey = QStringLiteral("shared");
    QString mSelectedChoice;
    bool mCanEdit = false;
    bool mIsRefreshing = false;
};
} // namespace ludus::editor
