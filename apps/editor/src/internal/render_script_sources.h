#pragma once

#include "internal/script_code_document.h"

#include <QByteArray>
#include <QMap>
#include <QObject>
#include <QSharedPointer>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// @brief Open drafts of project callbacks, one undoable text host per file (RS5).
///
/// A draft runs in the live preview before it is saved. Save writes only the callback; the graph and its attachments
/// are separate. An external edit of a dirty draft is kept as a conflict until the author chooses a version.
/// GUI thread only.
class RenderScriptSources final : public QObject
{
    Q_OBJECT
public:
    explicit RenderScriptSources(QObject* parentOrNull = nullptr);

    /// Close every draft and use another project.
    void SetProject(const QString& root);
    /// Open the project-relative path. stagedSource is its text while the graph draft has not created the file yet.
    /// A staged text that replaced an earlier one, after Undo and another Add, replaces its draft too.
    /// @return Null with outError when the file is missing, unreadable or larger than a callback may be. The host stays
    /// valid until SetProject.
    [[nodiscard]] ScriptCodeDocument*
    OpenOrNull(const QString& path, const QByteArray& stagedSource, QString& outError);
    [[nodiscard]] ScriptCodeDocument* FindOrNull(const QString& path) const;
    /// Callbacks the graph draft attaches. A draft that is neither attached nor a file, because its Add was undone,
    /// does not count as unsaved and is never written.
    void SetAttached(const QStringList& paths);
    [[nodiscard]] bool IsDirty() const;
    [[nodiscard]] bool IsDirty(const QString& path) const;
    /// True while the file differs from the text that this dirty draft started from.
    [[nodiscard]] bool HasConflict(const QString& path) const;
    /// Text of every dirty draft, by path.
    [[nodiscard]] QMap<QString, QString> GetDrafts() const;
    /// Write every dirty draft. Stops at the first conflict or write failure and names its repair; drafts are kept.
    [[nodiscard]] bool Save(QString& outError);
    /// Write one draft over whatever the file holds now, after the author chose to keep it.
    [[nodiscard]] bool SaveOver(const QString& path, QString& outError);
    /// Replace the draft with the file.
    [[nodiscard]] bool Reload(const QString& path, QString& outError);
    /// Follow external edits of clean drafts. Returns true when a text or conflict changed.
    bool RefreshFromDisk();
    /// An editor bound to path's host changed its text.
    void NotifyEdited(const QString& path);
    /// Drop unsaved text of every draft.
    void Discard();

Q_SIGNALS:
    /// A draft was edited, undone, saved or reloaded.
    void Changed(const QString& path);
    /// Every host is about to be destroyed; views release theirs now.
    void Closing();

private:
    struct Source final
    {
        QSharedPointer<ScriptCodeDocument> Host;
        bool HasConflict = false;
    };
    [[nodiscard]] QString getAbsolutePath(const QString& path) const;

    [[nodiscard]] bool isDetached(const QString& path) const;

    QString mRoot;
    QStringList mAttached;
    QMap<QString, Source> mSources;
};
} // namespace ludus::editor
