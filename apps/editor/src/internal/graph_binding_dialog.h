#pragma once

// Graph canvas → Bind to World or Scene… (WB2): make the open root graph available to chosen targets,
// previewing every target that gains or loses it before the Project Settings draft changes.
// See docs/development/render-graph-authoring.md#bind-a-graph-to-worlds-and-scenes.

#include "internal/graph_bindings.h"

#include <QDialog>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
class GraphBindingsDocument;

/// Modal binding of one project root. Applying is one undoable Project Settings edit; nothing is written until
/// Project Settings is saved. A rejected request stays in the dialog with its repair. GUI thread only.
class GraphBindingDialog final : public QDialog
{
    Q_OBJECT
public:
    /// rootPath is the graph's project-relative main.lurender.json; configuration the one shown on the canvas.
    GraphBindingDialog(GraphBindingsDocument& inoutDocument,
                       const QString& rootPath,
                       const QString& configuration,
                       QWidget* parentOrNull = nullptr);

    /// Check exactly these scopes (the shared choices included) in the target list.
    void SetSelected(const QVector<GraphBindingScope>& scopes);
    void SetExclusive(bool isExclusive);
    void SetMakeDefault(bool shouldMakeDefault, const QString& configuration = {});
    /// Choose the starting graph that replaces this graph in a scope that would lose its default.
    bool SetReplacement(const GraphBindingScope& scope, const QString& key);
    /// The plan the dialog previews.
    [[nodiscard]] const GraphBindingPlan& GetPlan() const noexcept
    {
        return mPlan;
    }
    /// The graph key used for this root.
    [[nodiscard]] QString GetKey() const;
    /// Apply the previewed plan as one Project Settings edit and close. False keeps the dialog open with the
    /// reason shown in it.
    bool Apply();
    /// The text shown in the dialog's error line.
    [[nodiscard]] QString GetError() const;

private:
    void replan();
    void rebuildReplacements();
    [[nodiscard]] GraphBindingRequest makeRequest() const;

    GraphBindingsDocument& mDocument;
    QString mRootPath;
    GraphBindingPlan mPlan;
    QLabel* mSummary;
    QLineEdit* mKey;
    QListWidget* mTargets;
    QCheckBox* mExclusive;
    QCheckBox* mMakeDefault;
    QComboBox* mConfiguration;
    QListWidget* mPreview;
    QWidget* mReplacementPanel;
    QFormLayout* mReplacements;
    QLabel* mError;
    QPushButton* mApply;
    QVector<QPair<QString, QString>> mReplacementChoices;
    bool mIsUpdating = false;
};
} // namespace ludus::editor
