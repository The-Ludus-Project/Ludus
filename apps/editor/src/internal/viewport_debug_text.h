#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/logging/debug_text.hpp>

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

class QDialog;
class QListWidget;
class QPushButton;
class QWidget;

namespace ludus::editor
{
/// GUI-thread subscriber for one viewport. Host time continues independently of simulation time.
/// The connection owns the session/view namespace. Begin and End bracket each hosted game.
class ViewportDebugText final : public QObject
{
    Q_OBJECT
public:
    explicit ViewportDebugText(QWidget& inoutViewport);
    struct Destination final
    {
        foundation::uint64 Session = 0;
        foundation::uint64 View = 0;
    };
    void Begin(Destination destination);
    void End();
    void Accept(const foundation::logging::DebugUpdate& update);
    void Inspect();
    void SetShown(bool isShown);
    void SetFrozen(bool isFrozen);
    void Clear();
    [[nodiscard]] LUDUS_INLINE const QString& GetProject() const noexcept
    {
        return mProject;
    }
    [[nodiscard]] LUDUS_INLINE const QString& GetEvents() const noexcept
    {
        return mEvents;
    }
    [[nodiscard]] LUDUS_INLINE bool HasPendingRefresh() const noexcept
    {
        return mRefresh.isActive();
    }

Q_SIGNALS:
    void Changed();
    void SourceRequested(const QString& asset, int line);

private:
    struct Owner final
    {
        foundation::uint64 Generation = 0;
        bool IsRetired = false;
    };
    struct Row final
    {
        foundation::logging::DebugUpdate Update;
        qint64 Deadline = 0;
        foundation::uint64 Identity = 0;
        bool IsPinned = false;
    };

    void acceptWatch(const foundation::logging::DebugUpdate& update);
    void acceptEvent(const foundation::logging::DebugUpdate& update);
    void schedule(bool isImmediate);
    void refresh();
    void updatePanel();
    void createPanel();
    [[nodiscard]] const Row* getSelectionOrNull() const;

    QWidget& mViewport;
    QElapsedTimer mClock;
    QTimer mRefresh;
    qint64 mNextWatch = 0;
    qint64 mFrozenAt = 0;
    Destination mDestination;
    foundation::uint64 mLastIdentity = 0;
    foundation::uint64 mDropped = 0;
    QHash<foundation::uint64, Owner> mOwners;
    QList<Row> mWatches;
    QList<Row> mRecent;
    QList<Row> mDisplayed;
    QString mProject;
    QString mEvents;
    bool mHasWatchChanges = false;
    bool mIsShown = true;
    bool mIsFrozen = false;
    QDialog* mPanelOrNull = nullptr;
    QListWidget* mListOrNull = nullptr;
    QPushButton* mFreezeOrNull = nullptr;
};
} // namespace ludus::editor
