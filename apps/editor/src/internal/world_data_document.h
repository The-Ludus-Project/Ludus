#pragma once

// The project's World Data draft (WD6): one history for every declaration edit, whichever surface starts it. Save
// writes ludus.world-data.json atomically; render-graph packages stay free of World IDs and project tags.

#include "internal/document_history.h"
#include "internal/world_data_declaration.h"

#include <QByteArray>
#include <QObject>
#include <QString>

QT_BEGIN_NAMESPACE
class QFileSystemWatcher;
class QTimer;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Owns the World Data declarations of the open project. GUI thread only.
class WorldDataDocument final : public QObject
{
    Q_OBJECT
public:
    explicit WorldDataDocument(QObject* parentOrNull = nullptr);
    ~WorldDataDocument() override;

    /// Open the project rooted at an existing directory and read its declarations, discarding any draft and history.
    /// A project without the file has no declarations. An empty root closes the document.
    void SetProject(const QString& projectRoot);
    [[nodiscard]] const QString& GetProjectRoot() const noexcept
    {
        return mProjectRoot;
    }
    /// Restart the draft from the file. An unreadable file keeps the current draft and reports why.
    /// @return Whether the draft now matches the file.
    [[nodiscard]] bool Reload();
    /// Follow an external edit when the draft is clean. A dirty draft is kept and HasExternalChange reports it.
    void CheckForExternalChanges();

    [[nodiscard]] const WorldDataProject& GetDraft() const noexcept
    {
        return mDraft;
    }
    [[nodiscard]] const WorldDataProject& GetSaved() const noexcept
    {
        return mSaved;
    }
    [[nodiscard]] bool IsOpen() const noexcept
    {
        return mProjectRoot.isEmpty() == false;
    }
    [[nodiscard]] bool IsDirty() const noexcept
    {
        return (mDraft == mSaved) == false;
    }
    /// The file changed after the draft started from it. Save refuses until it may replace the file.
    [[nodiscard]] bool HasExternalChange() const noexcept
    {
        return mHasExternalChange;
    }
    /// The file on disk is unreadable. The draft still holds the last valid declarations, and Save restores them.
    [[nodiscard]] bool IsFileInvalid() const noexcept
    {
        return mIsFileInvalid;
    }

    /// Replace the draft as one undoable edit. outError explains a refusal.
    /// @param name History name with static storage duration.
    [[nodiscard]] bool Edit(const WorldDataProject& after, const char* name, QString& outError);
    [[nodiscard]] bool CanUndo() const noexcept
    {
        return mHistory.CanUndo();
    }
    [[nodiscard]] bool CanRedo() const noexcept
    {
        return mHistory.CanRedo();
    }
    [[nodiscard]] bool Undo();
    [[nodiscard]] bool Redo();

    /// Write the draft. A changed or unreadable file stops the save unless shouldReplaceFile is true.
    /// @return Whether the file now holds the draft. GetMessage explains a failure.
    [[nodiscard]] bool Save(bool shouldReplaceFile = false);

    /// Latest outcome: a status, or a failure with its repair.
    [[nodiscard]] const QString& GetMessage() const noexcept
    {
        return mMessage;
    }
    /// Whether GetMessage describes a failure.
    [[nodiscard]] bool HasFailed() const noexcept
    {
        return mHasFailed;
    }

Q_SIGNALS:
    /// The draft, saved state or status changed.
    void Changed();

private:
    enum class FileState : foundation::uint8
    {
        Missing,
        Read,
        Unreadable,
    };
    [[nodiscard]] QString getPath() const;
    [[nodiscard]] FileState readFile(QByteArray& outBytes) const;
    [[nodiscard]] bool adoptFile();
    void report(const QString& message, bool hasFailed);
    void watchProject();

    QString mProjectRoot;
    WorldDataProject mDraft;
    WorldDataProject mSaved;
    DocumentHistory<WorldDataProject> mHistory;
    QByteArray mBaseBytes;
    QString mMessage;
    QFileSystemWatcher* mWatcherOrNull = nullptr;
    QTimer* mCheckTimer;
    FileState mBaseState = FileState::Missing;
    bool mHasFailed = false;
    bool mHasExternalChange = false;
    bool mIsFileInvalid = false;
};
} // namespace ludus::editor
