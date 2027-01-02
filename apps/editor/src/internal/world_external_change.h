#pragma once

#include "internal/code_external_change_watch.h"

#include <ludus/foundation/base/types.h>

#include <QDateTime>
#include <QFrame>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

class QLabel;
class QPushButton;

namespace ludus::editor
{
/// Reports once, after writes settle, that the open World or a grid it uses may have changed on disk. Like
/// CodeExternalChangeWatch it only nominates files: the World workspace compares them with the revision it accepted,
/// so this editor's own saves cost one comparison. The browser editor has no file watcher, where Schedule still runs.
/// GUI thread only.
class WorldFileWatch final : public QObject
{
    Q_OBJECT
public:
    explicit WorldFileWatch(QObject* parentOrNull = nullptr);

    /// Watch exactly `files`, absolute and canonical. Files that stay watched keep a change not yet taken.
    void SetFiles(const QStringList& files);
    /// Emit Settled once no further change arrives for a moment; each call restarts that wait.
    void Schedule();
    /// Whether the size or modification time of watched `file` differs from the last call, or from when it was first
    /// watched. Cheaper than reading a large grid after every event in its folder.
    [[nodiscard]] bool TakeStampChange(const QString& file);

Q_SIGNALS:
    /// Files were quiet for the settle time after a possible change or a Schedule call.
    void Settled();

private:
    /// A file's observable identity without reading it.
    struct Stamp final
    {
        foundation::int64 Size = -1;
        QDateTime Modified;

        [[nodiscard]] bool operator==(const Stamp&) const = default;
    };
    [[nodiscard]] static Stamp readStamp(const QString& file);

    CodeExternalChangeWatch mWatch;
    QTimer mSettle;
    QHash<QString, Stamp> mStamps;
};

/// The bar above the World viewport that explains an outside change the editor did not apply by itself and offers the
/// choices that settle it. Editing stays usable while it is shown.
class WorldExternalChangeNotice final : public QFrame
{
    Q_OBJECT
public:
    /// The choices a notice offers.
    struct Actions final
    {
        /// Keep the open World and let the next Save replace the file.
        bool CanKeep = false;
        /// Words of the action that takes the file instead; empty when the file cannot be used.
        QString Reload;
    };

    explicit WorldExternalChangeNotice(QWidget* parentOrNull = nullptr);

    /// Show `message` with the choices in `actions`, replacing any earlier notice.
    void Present(const QString& message, const Actions& actions);

Q_SIGNALS:
    void KeepRequested();
    void ReloadRequested();

private:
    // Assigned in the constructor; nonnull for the widget's lifetime.
    QLabel* mMessage;
    QPushButton* mKeep;
    QPushButton* mReload;
};
} // namespace ludus::editor
