#include "internal/graph_bindings_document.h"

#include <ludus/foundation/base/core.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonDocument>
#include <QTimer>

namespace ludus::editor
{
namespace
{
/// The tools' bound on ludus.rendering.json; one more byte detects an oversized file.
constexpr qint64 MAX_BINDINGS_BYTES = qint64{256} * 1024;
/// Coalesces the burst of directory notifications an atomic replace produces.
constexpr foundation::int32 EXTERNAL_CHECK_DELAY_MILLISECONDS = 200;
/// Longest a close or quit flow waits for the tools to validate and write the file.
constexpr foundation::int32 SAVE_WAIT_MILLISECONDS = 60000;

constexpr const char* REVERT_EDIT_NAME = "Discard Binding Changes";
} // namespace

GraphBindingsDocument::GraphBindingsDocument(const ToolingPaths& tooling, QObject* parentOrNull)
    : QObject(parentOrNull), mTooling(tooling), mCheckTimer(new QTimer(this))
{
    mCheckTimer->setSingleShot(true);
    mCheckTimer->setInterval(EXTERNAL_CHECK_DELAY_MILLISECONDS);
    connect(mCheckTimer, &QTimer::timeout, this, &GraphBindingsDocument::CheckForExternalChanges);
    connect(&mJob, &RenderGraphJob::Finished, this, &GraphBindingsDocument::acceptResult);
#if defined(Q_OS_WASM)
    mUnavailableReason = QStringLiteral("Graph bindings need the desktop editor's project tools. Edit %1 in the "
                                        "desktop editor or with the ludus command.")
                             .arg(GetGraphBindingsFileName());
#endif
}

GraphBindingsDocument::~GraphBindingsDocument() = default;

void GraphBindingsDocument::SetProject(const QString& projectRoot)
{
    ++mGeneration;
    if (mJob.IsActive() == true)
    {
        mJob.Cancel();
    }
    mProjectRoot = projectRoot;
    mDraft = {};
    mSaved = {};
    mSaving = {};
    mProject = {};
    mHistory.Reset();
    mBaseBytes.clear();
    mHasBaseFile = false;
    mIsLoaded = false;
    mHasExternalChange = false;
    mHasFailed = false;
    mFailedField.clear();
    mMessage.clear();
    mPending = Pending::None;
    mQueued = Pending::None;
    watchProject();
    if (mProjectRoot.isEmpty() == false)
    {
        startDescribe(Pending::Replace);
    }
    Q_EMIT Changed();
}

void GraphBindingsDocument::Reload(bool shouldDiscardDraft)
{
    if (mProjectRoot.isEmpty() == true)
    {
        return;
    }
    startDescribe(shouldDiscardDraft == true ? Pending::Replace : Pending::Refresh);
}

void GraphBindingsDocument::CheckForExternalChanges()
{
    if (mProjectRoot.isEmpty() == true || mIsLoaded == false || mPending == Pending::Save)
    {
        return;
    }
    bool hasFile = false;
    const QByteArray bytes = readFile(hasFile);
    if (hasFile == mHasBaseFile && bytes == mBaseBytes)
    {
        return;
    }
    if (IsDirty() == true)
    {
        if (mHasExternalChange == false)
        {
            mHasExternalChange = true;
            mMessage = QStringLiteral("%1 changed on disk. Your unsaved binding changes are kept: choose Reload to "
                                      "use the file instead, or Save to replace it with your changes.")
                           .arg(GetGraphBindingsFileName());
            mHasFailed = true;
            mFailedField.clear();
            Q_EMIT Changed();
        }
        return;
    }
    // A clean draft follows the file; a draft edited meanwhile is kept and reports the conflict.
    startDescribe(Pending::Refresh);
}

bool GraphBindingsDocument::IsBusy() const noexcept
{
    return mPending != Pending::None;
}

bool GraphBindingsDocument::CanEdit() const noexcept
{
    return mIsLoaded == true && mPending != Pending::Save && mUnavailableReason.isEmpty() == true;
}

GraphBindings GraphBindingsDocument::GetEditableDraft() const
{
    return mDraft.IsPresent == true ? mDraft : mProject.Proposal;
}

bool GraphBindingsDocument::Edit(const GraphBindings& after, const char* name, QString& outError)
{
    if (CanEdit() == false)
    {
        outError = mUnavailableReason.isEmpty() == false ? mUnavailableReason
                   : mIsLoaded == false ? QStringLiteral("Graph bindings are still loading. Try again in a moment.")
                                        : QStringLiteral("Graph bindings are being saved. Try again in a moment.");
        return false;
    }
    if (after == mDraft)
    {
        outError = QStringLiteral("That edit changes nothing.");
        return false;
    }
    if (mHistory.Commit(mDraft, after, false, name) == false)
    {
        outError = QStringLiteral("The binding history is full. Save, then continue.");
        return false;
    }
    mDraft = after;
    if (mHasExternalChange == false)
    {
        mHasFailed = false;
        mFailedField.clear();
        mMessage.clear();
    }
    Q_EMIT Changed();
    return true;
}

bool GraphBindingsDocument::Revert()
{
    QString error;
    return IsDirty() == true && Edit(mSaved, REVERT_EDIT_NAME, error) == true;
}

bool GraphBindingsDocument::CanUndo() const noexcept
{
    return CanEdit() == true && mHistory.CanUndo() == true;
}

bool GraphBindingsDocument::CanRedo() const noexcept
{
    return CanEdit() == true && mHistory.CanRedo() == true;
}

bool GraphBindingsDocument::Undo()
{
    if (CanUndo() == false || mHistory.Undo(mDraft) == false)
    {
        return false;
    }
    Q_EMIT Changed();
    return true;
}

bool GraphBindingsDocument::Redo()
{
    if (CanRedo() == false || mHistory.Redo(mDraft) == false)
    {
        return false;
    }
    Q_EMIT Changed();
    return true;
}

bool GraphBindingsDocument::JumpTo(foundation::usize cursor)
{
    if (CanEdit() == false || mHistory.JumpTo(mDraft, cursor) == false)
    {
        return false;
    }
    Q_EMIT Changed();
    return true;
}

bool GraphBindingsDocument::Save(bool shouldReplaceExternal)
{
    if (CanEdit() == false)
    {
        fail(mUnavailableReason.isEmpty() == false ? mUnavailableReason
             : mIsLoaded == false                  ? QStringLiteral("Graph bindings are still loading. Save again "
                                                                    "when they appear.")
                                                   : QStringLiteral("Graph bindings are already being saved."),
             {});
        return false;
    }
    if (mPending != Pending::None)
    {
        fail(QStringLiteral("Graph bindings are being read. Save again in a moment."), {});
        return false;
    }
    if (mDraft.IsPresent == false || IsDirty() == false)
    {
        return true;
    }
    CheckForExternalChanges();
    if (mHasExternalChange == true && shouldReplaceExternal == false)
    {
        fail(QStringLiteral("%1 changed on disk since you started editing. Choose Reload to use the file, or "
                            "Replace File to save your changes over it.")
                 .arg(GetGraphBindingsFileName()),
             {});
        return false;
    }
    mSaving = mDraft;
    const QByteArray document = QJsonDocument(WriteGraphBindings(mDraft)).toJson(QJsonDocument::Compact);
    RenderGraphJobRequest request = MakeGraphBindingSaveRequest(mProjectRoot, document);
    request.Request = mGeneration;
    if (mJob.Start(mTooling, request) == false)
    {
        fail(QStringLiteral("The project tools could not start. Check the editor's Python tooling, then save "
                            "again."),
             {});
        return false;
    }
    mPending = Pending::Save;
    mMessage = QStringLiteral("Saving graph bindings…");
    mHasFailed = false;
    Q_EMIT Changed();
    return true;
}

bool GraphBindingsDocument::SaveAndWait(bool shouldReplaceExternal)
{
    if (mDraft.IsPresent == false || IsDirty() == false)
    {
        return true;
    }
    if (mPending != Pending::None && mJob.WaitForFinished(SAVE_WAIT_MILLISECONDS) == false)
    {
        return false;
    }
    if (Save(shouldReplaceExternal) == false)
    {
        return false;
    }
    static_cast<void>(mJob.WaitForFinished(SAVE_WAIT_MILLISECONDS));
    return mPending != Pending::Save && IsDirty() == false;
}

void GraphBindingsDocument::startDescribe(Pending mode)
{
    if (mUnavailableReason.isEmpty() == false)
    {
        mIsLoaded = false;
        mMessage = mUnavailableReason;
        return;
    }
    if (mJob.IsActive() == true)
    {
        // A replacement read wins over a refresh; a save finishes first and then reads.
        if (mQueued != Pending::Replace)
        {
            mQueued = mode;
        }
        return;
    }
    RenderGraphJobRequest request = MakeGraphBindingDescriptionRequest(mProjectRoot);
    request.Request = mGeneration;
    if (mJob.Start(mTooling, request) == false)
    {
        mUnavailableReason = QStringLiteral("Graph bindings need the editor's project tools. Check its Python "
                                            "tooling and reopen the project.");
        mMessage = mUnavailableReason;
        mHasFailed = true;
        Q_EMIT Changed();
        return;
    }
    mPending = mode;
}

void GraphBindingsDocument::acceptResult(const RenderGraphJobResult& result)
{
    const Pending mode = mPending;
    mPending = Pending::None;
    // A cancelled or superseded job publishes nothing, but a read queued behind it still starts.
    if (result.Request.Request == mGeneration && result.IsCancelled == false && mode != Pending::None)
    {
        if (mode == Pending::Save)
        {
            acceptSave(result);
        }
        else
        {
            acceptDescription(result, mode);
        }
    }
    const Pending queued = mQueued;
    mQueued = Pending::None;
    if (queued != Pending::None && mPending == Pending::None)
    {
        startDescribe(queued);
    }
    Q_EMIT Changed();
}

void GraphBindingsDocument::acceptDescription(const RenderGraphJobResult& result, Pending mode)
{
    if (result.IsSuccessful == false)
    {
        fail(result.Message.isEmpty() == true ? QStringLiteral("The project tools could not read the bindings.")
                                              : result.Message,
             result.Location.value(QStringLiteral("field")).toString());
        return;
    }
    GraphBindingProject project;
    GraphBindings saved;
    QString error;
    if (ParseGraphBindingProject(result.Payload.value(QStringLiteral("bindings")).toObject(), project, saved, error) ==
        false)
    {
        fail(error, {});
        return;
    }
    bool hasFile = false;
    const QByteArray bytes = readFile(hasFile);
    const bool isFirst = mIsLoaded == false;
    mProject = foundation::Move(project);
    mIsLoaded = true;
    const bool shouldAdopt = mode == Pending::Replace || isFirst == true || IsDirty() == false;
    if (shouldAdopt == true)
    {
        if (mode == Pending::Replace || isFirst == true || (saved == mSaved) == false)
        {
            mHistory.Reset();
        }
        mSaved = saved;
        mDraft = foundation::Move(saved);
        mBaseBytes = bytes;
        mHasBaseFile = hasFile;
        mHasExternalChange = false;
    }
    else if (hasFile != mHasBaseFile || bytes != mBaseBytes)
    {
        mHasExternalChange = true;
    }
    if (mHasExternalChange == true)
    {
        mHasFailed = true;
        mFailedField.clear();
        mMessage = QStringLiteral("%1 changed on disk. Your unsaved binding changes are kept: choose Reload to use "
                                  "the file instead, or Save to replace it with your changes.")
                       .arg(GetGraphBindingsFileName());
        return;
    }
    if (mProject.ErrorMessage.isEmpty() == false)
    {
        mHasFailed = true;
        mFailedField = mProject.ErrorField;
        mMessage = mProject.ErrorMessage;
        return;
    }
    mHasFailed = false;
    mFailedField.clear();
    mMessage.clear();
}

void GraphBindingsDocument::acceptSave(const RenderGraphJobResult& result)
{
    if (result.IsSuccessful == false)
    {
        fail(result.Message.isEmpty() == true ? QStringLiteral("The project tools could not save the bindings.")
                                              : result.Message,
             result.Location.value(QStringLiteral("field")).toString());
        return;
    }
    // The tools wrote exactly the draft that was sent. Edits made while saving stay in the draft.
    mSaved = mSaving;
    bool hasFile = false;
    mBaseBytes = readFile(hasFile);
    mHasBaseFile = hasFile;
    mHasExternalChange = false;
    mHasFailed = false;
    mFailedField.clear();
    mMessage = QStringLiteral("Saved %1.").arg(GetGraphBindingsFileName());
    Q_EMIT Saved();
    // Saving can admit new roots; refresh their configurations without touching the draft.
    if (mQueued == Pending::None)
    {
        mQueued = Pending::Refresh;
    }
}

void GraphBindingsDocument::fail(const QString& message, const QString& field)
{
    mHasFailed = true;
    mMessage = message;
    mFailedField = field;
    Q_EMIT Changed();
}

QByteArray GraphBindingsDocument::readFile(bool& outHasFile) const
{
    outHasFile = false;
    if (mProjectRoot.isEmpty() == true)
    {
        return {};
    }
    QFile file(QDir(mProjectRoot).filePath(GetGraphBindingsFileName()));
    if (file.exists() == false)
    {
        return {};
    }
    outHasFile = true;
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return {};
    }
    return file.read(MAX_BINDINGS_BYTES + 1);
}

void GraphBindingsDocument::watchProject()
{
    delete mWatcherOrNull;
    mWatcherOrNull = nullptr;
    if (mProjectRoot.isEmpty() == true || mUnavailableReason.isEmpty() == false)
    {
        return;
    }
    // Watch the folder: an atomic replace swaps the file, which would end a watch on the file itself.
    mWatcherOrNull = new QFileSystemWatcher(QStringList{mProjectRoot}, this);
    const QString file = QDir(mProjectRoot).filePath(GetGraphBindingsFileName());
    if (QFileInfo::exists(file) == true)
    {
        static_cast<void>(mWatcherOrNull->addPath(file));
    }
    connect(mWatcherOrNull, &QFileSystemWatcher::directoryChanged, mCheckTimer, qOverload<>(&QTimer::start));
    connect(mWatcherOrNull, &QFileSystemWatcher::fileChanged, mCheckTimer, qOverload<>(&QTimer::start));
    connect(mWatcherOrNull, &QFileSystemWatcher::directoryChanged, this, [this, file]() {
        if (mWatcherOrNull != nullptr && QFileInfo::exists(file) == true &&
            mWatcherOrNull->files().contains(file) == false)
        {
            static_cast<void>(mWatcherOrNull->addPath(file));
        }
    });
}
} // namespace ludus::editor
