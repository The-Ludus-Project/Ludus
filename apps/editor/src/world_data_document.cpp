#include "internal/world_data_document.h"

#include <ludus/foundation/base/core.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QSaveFile>
#include <QTimer>

namespace ludus::editor
{
namespace
{
/// Coalesces the burst of directory notifications an atomic replace produces.
constexpr foundation::int32 EXTERNAL_CHECK_DELAY_MILLISECONDS = 200;
} // namespace

WorldDataDocument::WorldDataDocument(QObject* parentOrNull) : QObject(parentOrNull), mCheckTimer(new QTimer(this))
{
    mCheckTimer->setSingleShot(true);
    mCheckTimer->setInterval(EXTERNAL_CHECK_DELAY_MILLISECONDS);
    connect(mCheckTimer, &QTimer::timeout, this, &WorldDataDocument::CheckForExternalChanges);
}

WorldDataDocument::~WorldDataDocument() = default;

void WorldDataDocument::SetProject(const QString& projectRoot)
{
#if defined(Q_OS_WASM)
    // Layout reflection needs the desktop project tools, so the browser editor never opens the draft.
    static_cast<void>(projectRoot);
    mProjectRoot.clear();
#else
    mProjectRoot = projectRoot;
#endif
    mDraft = {};
    mSaved = {};
    mHistory.Reset();
    mBaseBytes.clear();
    mBaseState = FileState::Missing;
    mHasExternalChange = false;
    mIsFileInvalid = false;
    mHasFailed = false;
    mMessage.clear();
    watchProject();
    if (IsOpen() == true)
    {
        static_cast<void>(adoptFile());
    }
    Q_EMIT Changed();
}

bool WorldDataDocument::Reload()
{
    if (IsOpen() == false)
    {
        return false;
    }
    const bool isAdopted = adoptFile();
    Q_EMIT Changed();
    return isAdopted;
}

void WorldDataDocument::CheckForExternalChanges()
{
    if (IsOpen() == false)
    {
        return;
    }
    QByteArray bytes;
    const FileState state = readFile(bytes);
    if (state == mBaseState && bytes == mBaseBytes)
    {
        return;
    }
    if (IsDirty() == false)
    {
        static_cast<void>(adoptFile());
        Q_EMIT Changed();
        return;
    }
    if (mHasExternalChange == false)
    {
        mHasExternalChange = true;
        report(QStringLiteral("%1 changed on disk. Your unsaved World Data edits are kept. Choose Reload to use the "
                              "file, or Replace File to save your edits over it.")
                   .arg(GetWorldDataFileName()),
               true);
        Q_EMIT Changed();
    }
}

bool WorldDataDocument::Edit(const WorldDataProject& after, const char* name, QString& outError)
{
    if (IsOpen() == false)
    {
        outError = QStringLiteral("Open a project before adding World Data.");
        return false;
    }
    if (after == mDraft)
    {
        outError = QStringLiteral("That edit changes nothing.");
        return false;
    }
    const QString problem = FindWorldDataProblem(after);
    if (problem.isEmpty() == false)
    {
        outError = problem;
        return false;
    }
    if (mHistory.Commit(mDraft, after, false, name) == false)
    {
        outError = QStringLiteral("The World Data history is full. Save, reopen the project and continue.");
        return false;
    }
    mDraft = after;
    if (mHasExternalChange == false && mIsFileInvalid == false)
    {
        report({}, false);
    }
    Q_EMIT Changed();
    return true;
}

bool WorldDataDocument::Undo()
{
    if (mHistory.Undo(mDraft) == false)
    {
        return false;
    }
    Q_EMIT Changed();
    return true;
}

bool WorldDataDocument::Redo()
{
    if (mHistory.Redo(mDraft) == false)
    {
        return false;
    }
    Q_EMIT Changed();
    return true;
}

bool WorldDataDocument::Save(bool shouldReplaceFile)
{
    if (IsOpen() == false)
    {
        report(QStringLiteral("Open a project before saving World Data."), true);
        Q_EMIT Changed();
        return false;
    }
    QByteArray current;
    const FileState state = readFile(current);
    const bool isChanged = state != mBaseState || current != mBaseBytes;
    if (shouldReplaceFile == false && (isChanged == true || mIsFileInvalid == true))
    {
        mHasExternalChange = isChanged == true || mHasExternalChange == true;
        report(QStringLiteral("%1 %2. Choose Reload to use the file, or Replace File to save your World Data over it.")
                   .arg(GetWorldDataFileName(),
                        mIsFileInvalid == true ? QStringLiteral("is not a valid World Data file")
                                               : QStringLiteral("changed on disk since you started editing")),
               true);
        Q_EMIT Changed();
        return false;
    }
    if (shouldReplaceFile == false && IsDirty() == false)
    {
        return true;
    }
    const QByteArray bytes = WriteWorldDataProject(mDraft);
    QSaveFile file(getPath());
    if (bytes.size() > MAX_WORLD_DATA_BYTES || file.open(QIODevice::WriteOnly) == false ||
        file.write(bytes) != bytes.size() || file.commit() == false)
    {
        report(bytes.size() > MAX_WORLD_DATA_BYTES
                   ? QStringLiteral("World Data exceeds %L1 bytes. Remove unused declarations, then save again.")
                         .arg(MAX_WORLD_DATA_BYTES)
                   : QStringLiteral("%1 could not be written (%2). Check the folder's permissions and free space, "
                                    "then save again. Your edits are kept.")
                         .arg(GetWorldDataFileName(), file.errorString()),
               true);
        Q_EMIT Changed();
        return false;
    }
    mSaved = mDraft;
    mBaseBytes = bytes;
    mBaseState = FileState::Read;
    mHasExternalChange = false;
    mIsFileInvalid = false;
    report(QStringLiteral("Saved %1.").arg(GetWorldDataFileName()), false);
    Q_EMIT Changed();
    return true;
}

QString WorldDataDocument::getPath() const
{
    return QDir(mProjectRoot).filePath(GetWorldDataFileName());
}

WorldDataDocument::FileState WorldDataDocument::readFile(QByteArray& outBytes) const
{
    outBytes.clear();
    QFile file(getPath());
    if (file.exists() == false)
    {
        return FileState::Missing;
    }
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return FileState::Unreadable;
    }
    // One more byte than the limit detects an oversized file.
    outBytes = file.read(MAX_WORLD_DATA_BYTES + 1);
    return FileState::Read;
}

bool WorldDataDocument::adoptFile()
{
    QByteArray bytes;
    const FileState state = readFile(bytes);
    WorldDataProject project;
    QString error;
    const bool isValid = state == FileState::Missing ||
                         (state == FileState::Read && ReadWorldDataProject(bytes, project, error) == true);
    // Remember what was read even when it is unusable, so the same bytes are reported once.
    mBaseBytes = foundation::Move(bytes);
    mBaseState = state;
    mIsFileInvalid = isValid == false;
    if (isValid == false)
    {
        if (state == FileState::Unreadable)
        {
            error = QStringLiteral("%1 cannot be opened. Check its permissions.").arg(GetWorldDataFileName());
        }
        report(error + QStringLiteral(" The last valid World Data stays active. Repair the file, or choose Replace "
                                      "File to write the last valid version."),
               true);
        return false;
    }
    if ((project == mSaved) == false || IsDirty() == true)
    {
        mHistory.Reset();
    }
    mSaved = project;
    mDraft = foundation::Move(project);
    mHasExternalChange = false;
    report({}, false);
    return true;
}

void WorldDataDocument::report(const QString& message, bool hasFailed)
{
    mMessage = message;
    mHasFailed = hasFailed;
}

void WorldDataDocument::watchProject()
{
    delete mWatcherOrNull;
    mWatcherOrNull = nullptr;
    if (IsOpen() == false)
    {
        return;
    }
    // Watch the folder: an atomic replace swaps the file, which would end a watch on the file itself.
    mWatcherOrNull = new QFileSystemWatcher(QStringList{mProjectRoot}, this);
    const QString path = getPath();
    if (QFileInfo::exists(path) == true)
    {
        static_cast<void>(mWatcherOrNull->addPath(path));
    }
    connect(mWatcherOrNull, &QFileSystemWatcher::directoryChanged, mCheckTimer, qOverload<>(&QTimer::start));
    connect(mWatcherOrNull, &QFileSystemWatcher::fileChanged, mCheckTimer, qOverload<>(&QTimer::start));
    connect(mWatcherOrNull, &QFileSystemWatcher::directoryChanged, this, [this, path]() {
        if (mWatcherOrNull != nullptr && QFileInfo::exists(path) == true &&
            mWatcherOrNull->files().contains(path) == false)
        {
            static_cast<void>(mWatcherOrNull->addPath(path));
        }
    });
}
} // namespace ludus::editor
