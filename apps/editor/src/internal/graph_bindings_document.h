#pragma once

// The Project Settings draft of ludus.rendering.json (WB2): one history for every binding edit, whichever surface
// (Project Settings, a World's Render Graphs menu or the graph canvas) starts it. Only an explicit Save writes the
// file, through the project tools that own its validation. See docs/development/render-graph-authoring.md.

#include <ludus/foundation/base/types.h>

#include "internal/controller.h"
#include "internal/document_history.h"
#include "internal/graph_bindings.h"
#include "internal/render_graph_job.h"

#include <QByteArray>
#include <QObject>
#include <QString>

QT_BEGIN_NAMESPACE
class QFileSystemWatcher;
class QTimer;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Owns the bindings draft of the open project. GUI thread only. Edits never touch Worlds or graph packages.
class GraphBindingsDocument final : public QObject
{
    Q_OBJECT
public:
    explicit GraphBindingsDocument(const ToolingPaths& tooling, QObject* parentOrNull = nullptr);
    ~GraphBindingsDocument() override;

    /// Open the project rooted at projectRoot (an existing directory), discarding any draft and history, and
    /// start reading its bindings. An empty root closes the document.
    void SetProject(const QString& projectRoot);
    [[nodiscard]] const QString& GetProjectRoot() const noexcept
    {
        return mProjectRoot;
    }
    /// Read the file and project facts again. With shouldDiscardDraft the draft and history restart from the
    /// file; otherwise only project facts refresh and a clean draft follows the file.
    void Reload(bool shouldDiscardDraft);
    /// Compare the file with the revision the draft started from. A clean draft follows an external edit; a
    /// dirty draft is kept and HasExternalChange reports the conflict.
    void CheckForExternalChanges();

    /// True once the project tools have described this project.
    [[nodiscard]] bool IsLoaded() const noexcept
    {
        return mIsLoaded;
    }
    /// True while a read or save runs.
    [[nodiscard]] bool IsBusy() const noexcept;
    /// Why bindings cannot be edited here (no project tools, browser build); empty when they can.
    [[nodiscard]] const QString& GetUnavailableReason() const noexcept
    {
        return mUnavailableReason;
    }
    /// True when edits are accepted: loaded, not busy saving, and available.
    [[nodiscard]] bool CanEdit() const noexcept;

    [[nodiscard]] const GraphBindings& GetDraft() const noexcept
    {
        return mDraft;
    }
    [[nodiscard]] const GraphBindings& GetSaved() const noexcept
    {
        return mSaved;
    }
    [[nodiscard]] const GraphBindingProject& GetProject() const noexcept
    {
        return mProject;
    }
    /// The draft the canvas and World routes start from: the draft, or the first-setup proposal without a file.
    [[nodiscard]] GraphBindings GetEditableDraft() const;
    [[nodiscard]] bool IsDirty() const noexcept
    {
        return (mDraft == mSaved) == false;
    }
    /// The file changed on disk after this draft started from it. Save refuses until replaced or reloaded.
    [[nodiscard]] bool HasExternalChange() const noexcept
    {
        return mHasExternalChange;
    }

    /// Replace the draft with after as one undoable edit named name (static storage). False when unchanged or
    /// editing is unavailable; outError then explains why.
    [[nodiscard]] bool Edit(const GraphBindings& after, const char* name, QString& outError);
    /// Return the draft to the saved file as one undoable edit.
    [[nodiscard]] bool Revert();
    [[nodiscard]] bool CanUndo() const noexcept;
    [[nodiscard]] bool CanRedo() const noexcept;
    [[nodiscard]] bool Undo();
    [[nodiscard]] bool Redo();
    /// Move the history cursor, as the History panel does.
    [[nodiscard]] bool JumpTo(foundation::usize cursor);
    [[nodiscard]] const DocumentHistory<GraphBindings>& GetHistory() const noexcept
    {
        return mHistory;
    }

    /// Ask the project tools to validate and write the draft. With shouldReplaceExternal an external edit is
    /// replaced; otherwise it stops the save. Returns false when the save cannot start (see GetMessage).
    [[nodiscard]] bool Save(bool shouldReplaceExternal = false);
    /// Save and wait for the tools, for flows that must know the outcome now (closing the project). True when
    /// the file now holds the draft.
    [[nodiscard]] bool SaveAndWait(bool shouldReplaceExternal = false);

    /// The latest outcome: a status, or the read/save failure with its field and repair.
    [[nodiscard]] const QString& GetMessage() const noexcept
    {
        return mMessage;
    }
    /// True when GetMessage describes a failure that needs a repair.
    [[nodiscard]] bool HasFailed() const noexcept
    {
        return mHasFailed;
    }
    /// The failing field of the file or draft ("targets[1].world"), when the tools named one.
    [[nodiscard]] const QString& GetFailedField() const noexcept
    {
        return mFailedField;
    }

Q_SIGNALS:
    /// The draft, saved state, project facts or status changed.
    void Changed();
    /// The tools wrote the draft to ludus.rendering.json.
    void Saved();

private:
    enum class Pending : foundation::uint8
    {
        None,
        Replace,
        Refresh,
        Save,
    };
    void startDescribe(Pending mode);
    void acceptResult(const RenderGraphJobResult& result);
    void acceptDescription(const RenderGraphJobResult& result, Pending mode);
    void acceptSave(const RenderGraphJobResult& result);
    void fail(const QString& message, const QString& field);
    [[nodiscard]] QByteArray readFile(bool& outHasFile) const;
    void watchProject();

    ToolingPaths mTooling;
    RenderGraphJob mJob;
    QString mProjectRoot;
    QString mUnavailableReason;
    GraphBindings mDraft;
    GraphBindings mSaved;
    GraphBindings mSaving;
    GraphBindingProject mProject;
    DocumentHistory<GraphBindings> mHistory;
    QByteArray mBaseBytes;
    QString mMessage;
    QString mFailedField;
    QFileSystemWatcher* mWatcherOrNull = nullptr;
    QTimer* mCheckTimer;
    foundation::uint64 mGeneration = 0;
    Pending mPending = Pending::None;
    Pending mQueued = Pending::None;
    bool mHasBaseFile = false;
    bool mIsLoaded = false;
    bool mHasFailed = false;
    bool mHasExternalChange = false;
};
} // namespace ludus::editor
