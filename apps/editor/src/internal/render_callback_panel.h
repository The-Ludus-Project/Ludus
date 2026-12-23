#pragma once

// The Logic tool window (RV4): declare, build, run and debug a project's C++ render callbacks. See
// docs/development/render-graph-authoring.md#write-a-render-callback-in-c.

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/code_editor_area.h"
#include "internal/controller.h"
#include "internal/error_list.h"
#include "internal/render_callback_preview.h"
#include "internal/render_graph_job.h"

#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QAction;
class QComboBox;
class QLabel;
class QPushButton;
class QShowEvent;
class QTreeWidget;
class QTreeWidgetItem;
QT_END_NAMESPACE

namespace ludus::editor
{
class RenderCallbackEditDialog;

/// Declarations, the accepted preview and its trace. The owner runs the build, saves code buffers first and opens
/// sources. Nothing builds or runs project code until Build & Apply, and only after the author trusted the project.
class RenderCallbackPanel final : public QWidget, public GeneratedSourceResolver
{
    Q_OBJECT
public:
    explicit RenderCallbackPanel(QWidget* parentOrNull = nullptr);

    /// Adopt a project, dropping the previous preview. An empty root clears the window.
    /// @param root Absolute project directory, which holds ludus.project.json.
    /// @param preset Selected build preset, which names the build tree and decides whether a preview can run.
    void SetProject(const QString& root, const QString& preset, const ToolingPaths& tooling);
    /// Why a build cannot start now, or empty. Shown in the tooltip of Build & Apply.
    void SetBuildBlocker(const QString& reason);
    /// Read the declarations again. Never writes.
    void Refresh();
    /// The owner started the requested build.
    void ShowBuildStarted();
    /// Apply or report a finished build.
    void ShowBuildFinished(const RenderCallbackBuildResult& result);

    /// Rows for the Error List: build diagnostics, then failed callbacks of the accepted preview.
    [[nodiscard]] LUDUS_INLINE const QList<ErrorListEntry>& GetEntries() const noexcept
    {
        return mEntries;
    }
    /// Open the source of one GetEntries row.
    void ActivateEntry(foundation::int32 index);
    /// Lead a location in a generated file to its owner: the callback source, the code-first declaration or the
    /// variable's row in this window. False when path is not generated for this project.
    [[nodiscard]] bool OpenGeneratedReference(const QString& path, foundation::int32 line) override;

    /// Preview or apply one edit of `render-graph edit-callbacks`. A dialog stays open until it is accepted.
    void SubmitEdit(const QJsonObject& edit, RenderCallbackEditDialog* dialogOrNull = nullptr);
    [[nodiscard]] LUDUS_INLINE RenderCallbackPreview& GetPreview() noexcept
    {
        return mPreview;
    }
    [[nodiscard]] QString GetStatus() const;
    /// Select a callback or variable row. False when it is not listed.
    bool SelectItem(const QString& id);

Q_SIGNALS:
    /// Save code buffers, then build this target.
    void BuildRequested(const ludus::editor::RenderCallbackTarget& target);
    void BuildCancelRequested();
    /// Open an absolute source path at a 1-based line.
    void SourceRequested(const QString& path, foundation::int32 line);
    void ProjectSetupRequested();
    void ProjectSettingsRequested();
    void ProblemsChanged();

protected:
    void showEvent(QShowEvent* event) override;

private:
    enum class Repair : foundation::uint8
    {
        None,
        SetUpProject,
        OpenProjectSettings,
        RepairBindings,
        OpenProblem,
    };

    enum class JobKind : foundation::uint8
    {
        Describe,
        PreviewEdit,
        ApplyEdit,
        /// Look for bindings that a changed code-first declaration left behind.
        ProbeRepair,
    };

    void buildActions();
    void buildLayout();
    void startNextJob();
    void finishJob(const RenderGraphJobResult& result);
    void finishEdit(const RenderGraphJobResult& result);
    [[nodiscard]] bool confirmEdit(const QJsonObject& preview);
    [[nodiscard]] bool confirmTrust();
    void build();
    void showCallbackDialog(const QString& callback);
    void showVariableDialog(const QJsonObject& variable);
    void openDialog(RenderCallbackEditDialog* dialog);
    void editSelected();
    void removeSelected();
    void openSelected();
    void addDeclarationSource();
    void runRepair();
    void showStatus(const QString& text, Repair repair = Repair::None);
    void renderTarget();
    void renderTree();
    void renderTrace();
    void renderActions();
    void renderEntries();
    void addCallbackRows();
    void addVariableRows();
    [[nodiscard]] QString describeOperation(const QString& id) const;
    [[nodiscard]] QJsonObject getSelectedRow(bool& outIsCallback) const;
    [[nodiscard]] QString getPresetProblem() const;
    void openSource(const QString& file, foundation::int32 line);

    ToolingPaths mTooling;
    QString mRoot;
    QString mPreset;
    QString mBuildBlocker;
    QJsonObject mDescription;
    RenderCallbackPreview mPreview;
    RenderGraphJob mJob;
    JobKind mJobKind = JobKind::Describe;
    QJsonObject mEdit;
    QPointer<RenderCallbackEditDialog> mDialog;
    QList<ErrorListEntry> mBuildEntries;
    QList<ErrorListEntry> mEntries;
    QString mBuildSummary;
    Repair mRepair = Repair::None;
    bool mShouldDescribe = false;
    bool mHasEdit = false;
    bool mShouldProbeRepair = false;
    bool mIsBuilding = false;

    QComboBox* mTarget;
    QTreeWidget* mTree;
    QTreeWidget* mTrace;
    QLabel* mStatus;
    QPushButton* mRepairButton;
    QPushButton* mNew;
    QPushButton* mBuild;
    QPushButton* mRun;
    QPushButton* mCancel;
    QAction* mRetry;
    QAction* mReset;
    QAction* mCheckPlayer;
    QAction* mNewVariable;
    QAction* mEditAction;
    QAction* mOpen;
    QAction* mRemove;
    QAction* mAddSource;
    QAction* mRefresh;
};
} // namespace ludus::editor
