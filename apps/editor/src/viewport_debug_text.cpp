#include "internal/viewport_debug_text.h"

#include "internal/viewport_statistics.h"

#include <ludus/foundation/logging/debug_text.hpp>

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QGridLayout>
#include <QListWidget>
#include <QPushButton>
#include <QStringList>
#include <QVariant>
#include <QWidget>

namespace ludus::editor
{
using namespace foundation;
using namespace foundation::logging;
namespace
{
constexpr qsizetype MAX_OWNERS = 64;
constexpr qsizetype MAX_WATCHES = 32;
constexpr qsizetype MAX_RECENT = 16;
constexpr qsizetype MAX_OWNER_ROWS = 8;
constexpr qsizetype VISIBLE_WATCHES = 4;
constexpr int EVENT_LIFETIME_MS = 3000;
constexpr int WATCH_INTERVAL_MS = 100;
constexpr int BINARY64_DIGITS = 17;
constexpr int ASSET_DIGITS = 16;
constexpr int HEX_BASE = 16;

QString FormatValue(const DebugUpdate& update)
{
    QString value;
    switch (update.Kind)
    {
        case DebugValueKind::Text:
            value = QString::fromUtf8(update.Text.GetData());
            break;
        case DebugValueKind::Boolean:
            value = update.Number == 0 ? QStringLiteral("false") : QStringLiteral("true");
            break;
        case DebugValueKind::Number:
            value = QString::number(update.Number, 'g', BINARY64_DIGITS);
            break;
    }
    if (update.Unit.IsEmpty() == false)
    {
        value += QLatin1Char(' ') + QString::fromUtf8(update.Unit.GetData());
    }
    if (update.Count > 1)
    {
        value += QStringLiteral(" ×%1").arg(update.Count);
    }
    if (update.Source.Freshness == DebugFreshness::Previous)
    {
        value += QStringLiteral(" (previous)");
    }
    if (update.Source.Freshness == DebugFreshness::Pending)
    {
        value += QStringLiteral(" (pending)");
    }
    return value;
}
} // namespace

ViewportDebugText::ViewportDebugText(QWidget& inoutViewport) : QObject(&inoutViewport), mViewport(inoutViewport)
{
    mClock.start();
    mRefresh.setSingleShot(true);
    mRefresh.setTimerType(Qt::PreciseTimer);
    connect(&mRefresh, &QTimer::timeout, this, &ViewportDebugText::refresh);
}

void ViewportDebugText::Begin(Destination destination)
{
    End();
    mDestination = destination;
}

void ViewportDebugText::End()
{
    mDestination = {};
    mOwners.clear();
    mIsFrozen = false;
    Clear();
}

void ViewportDebugText::Clear()
{
    mWatches.clear();
    mRecent.clear();
    mDisplayed.clear();
    mDropped = 0;
    mNextWatch = 0;
    mHasWatchChanges = false;
    mRefresh.stop();
    refresh();
}

void ViewportDebugText::Accept(const DebugUpdate& update)
{
    const DebugTextScope& scope = update.Scope;
    if (mDestination.Session == 0 || scope.Session != mDestination.Session || scope.View != mDestination.View ||
        scope.Owner == 0 || scope.Generation == 0)
    {
        return;
    }
    if (mOwners.size() >= MAX_OWNERS && mOwners.contains(scope.Owner) == false)
    {
        ++mDropped;
        schedule(false);
        return;
    }
    Owner& owner = mOwners[scope.Owner];
    if (scope.Generation < owner.Generation || (owner.IsRetired == true && scope.Generation == owner.Generation))
    {
        return;
    }
    const bool isRetiring = update.Action == DebugAction::Retire;
    if (isRetiring == true || (owner.Generation != 0 && scope.Generation > owner.Generation))
    {
        const auto belongs = [&scope](const Row& row) { return row.Update.Scope.Owner == scope.Owner; };
        mWatches.removeIf(belongs);
        mRecent.removeIf(belongs);
        mDisplayed.removeIf(belongs);
        // A frozen display may never retain a detached owner.
        mIsFrozen = false;
    }
    owner = {scope.Generation, isRetiring};
    mDropped += update.Dropped;
    if (update.Action == DebugAction::Print)
    {
        acceptEvent(update);
    }
    else if (update.Action == DebugAction::Watch || update.Action == DebugAction::Clear)
    {
        acceptWatch(update);
        mHasWatchChanges = true;
        if (update.Action == DebugAction::Clear)
        {
            mNextWatch = 0;
        }
    }
    schedule(update.Action != DebugAction::Watch);
}

void ViewportDebugText::acceptWatch(const DebugUpdate& update)
{
    qsizetype owned = 0;
    for (qsizetype index = 0; index < mWatches.size(); ++index)
    {
        Row& row = mWatches[index];
        if (row.Update.Scope.Owner == update.Scope.Owner)
        {
            ++owned;
            if (row.Update.Key.GetView() == update.Key.GetView())
            {
                if (update.Action == DebugAction::Clear)
                {
                    mWatches.removeAt(index);
                }
                else
                {
                    row.Update = update;
                }
                return;
            }
        }
    }
    if (update.Action == DebugAction::Watch)
    {
        if (owned >= MAX_OWNER_ROWS || mWatches.size() >= MAX_WATCHES)
        {
            ++mDropped;
            return;
        }
        mWatches.append(Row{ .Update = update, .Identity = ++mLastIdentity });
    }
}

void ViewportDebugText::acceptEvent(const DebugUpdate& update)
{
    const qint64 now = mClock.elapsed();
    qsizetype owned = 0;
    for (qsizetype index = mRecent.size(); index > 0; --index)
    {
        Row& row = mRecent[index - 1];
        if (row.Update.Scope.Owner != update.Scope.Owner)
        {
            continue;
        }
        if (row.Deadline > now && row.Update.Text.GetView() == update.Text.GetView() &&
            row.Update.Source.Asset == update.Source.Asset && row.Update.Source.Line == update.Source.Line)
        {
            const uint32 count = row.Update.Count;
            row.Update = update;
            row.Update.Count = count > ~uint32{0} - update.Count ? ~uint32{0} : count + update.Count;
            row.Deadline = now + EVENT_LIFETIME_MS;
            mRecent.move(index - 1, mRecent.size() - 1);
            return;
        }
        if (++owned == MAX_OWNER_ROWS)
        {
            mRecent.removeAt(index - 1);
            ++mDropped;
            break;
        }
    }
    if (mRecent.size() >= MAX_RECENT)
    {
        mRecent.removeFirst();
        ++mDropped;
    }
    mRecent.append(Row{ .Update = update, .Deadline = now + EVENT_LIFETIME_MS, .Identity = ++mLastIdentity });
}

void ViewportDebugText::schedule(bool isImmediate)
{
    if (mIsShown == false || mIsFrozen == true)
    {
        return;
    }
    const int delay = isImmediate == true ? 0 : static_cast<int>(qMax<qint64>(0, mNextWatch - mClock.elapsed()));
    if (mRefresh.isActive() == false || mRefresh.remainingTime() > delay)
    {
        mRefresh.start(delay);
    }
}

void ViewportDebugText::SetShown(bool isShown)
{
    mIsShown = isShown;
    mNextWatch = 0;
    if (isShown == false && mPanelOrNull != nullptr)
    {
        mPanelOrNull->close();
    }
    refresh();
}

void ViewportDebugText::SetFrozen(bool isFrozen)
{
    if (mIsFrozen != isFrozen)
    {
        mIsFrozen = isFrozen;
        mNextWatch = 0;
        mFrozenAt = mClock.elapsed();
        refresh();
    }
}

void ViewportDebugText::refresh()
{
    mRefresh.stop();
    const qint64 now = mClock.elapsed();
    if (mIsFrozen == false)
    {
        // An immediate Print must neither publish pending samples early nor postpone them.
        if (mHasWatchChanges == true && now >= mNextWatch)
        {
            mDisplayed = mWatches;
            mHasWatchChanges = false;
            mNextWatch = now + WATCH_INTERVAL_MS;
        }
        else
        {
            mDisplayed.removeIf([](const Row& row) { return row.Update.Action == DebugAction::Print; });
        }
        mDisplayed.append(mRecent);
    }
    QStringList project;
    QStringList events;
    if (mIsShown == true)
    {
        for (const bool isPinned : {true, false})
        {
            for (const Row& row : mDisplayed)
            {
                const DebugUpdate& update = row.Update;
                if (update.Action == DebugAction::Watch && row.IsPinned == isPinned && project.size() < VISIBLE_WATCHES)
                {
                    project.append(QString::fromUtf8(update.Label.GetData()) + VIEWPORT_STATISTICS_VALUE_SEPARATOR +
                                   FormatValue(update));
                }
            }
        }
        qsizetype watches = 0;
        for (const Row& row : mDisplayed)
        {
            if (row.Update.Action == DebugAction::Watch)
            {
                ++watches;
            }
            else if (row.Deadline > (mIsFrozen == true ? mFrozenAt : now))
            {
                events.append(FormatValue(row.Update));
                if (events.size() > 2)
                {
                    events.removeFirst();
                }
            }
        }
        if (mIsFrozen == false && events.isEmpty() == false)
        {
            const qsizetype first = mRecent.size() - events.size();
            mRefresh.start(static_cast<int>(mRecent.at(first).Deadline - now));
        }
        if (mHasWatchChanges == true)
        {
            schedule(false);
        }
        if (watches > VISIBLE_WATCHES)
        {
            project.append(QStringLiteral("+%1 more").arg(watches - VISIBLE_WATCHES));
        }
        if (mDropped != 0)
        {
            project.append(QStringLiteral("%1 dropped").arg(mDropped));
        }
        if (project.isEmpty() == false || mIsFrozen == true)
        {
            project.prepend(mIsFrozen == true ? QStringLiteral("Project · frozen") : QStringLiteral("Project"));
        }
    }
    updatePanel();
    const QString group = project.join(QLatin1Char('\n'));
    const QString message = events.join(QLatin1Char('\n'));
    if (mProject != group || mEvents != message)
    {
        mProject = group;
        mEvents = message;
        Q_EMIT Changed();
    }
}

const ViewportDebugText::Row* ViewportDebugText::getSelectionOrNull() const
{
    const int index = mListOrNull->currentRow();
    return index >= 0 && index < mDisplayed.size() ? &mDisplayed.at(index) : nullptr;
}

void ViewportDebugText::updatePanel()
{
    if (mPanelOrNull == nullptr || mPanelOrNull->isVisible() == false)
    {
        return;
    }
    mFreezeOrNull->setText(mIsFrozen == true ? QStringLiteral("Resume") : QStringLiteral("Freeze"));
    QListWidgetItem* itemOrNull = mListOrNull->currentItem();
    const uint64 selected = itemOrNull == nullptr ? 0 : itemOrNull->data(Qt::UserRole).toULongLong();
    mListOrNull->clear();
    int selection = 0;
    for (const Row& row : mDisplayed)
    {
        const DebugUpdate& update = row.Update;
        const QString name =
            update.Action == DebugAction::Print ? QStringLiteral("Print") : QString::fromUtf8(update.Label.GetData());
        const QString text = QStringLiteral("%1%2 · %3   [owner %4, serial %5]")
                                 .arg(row.IsPinned == true ? QStringLiteral("★ ") : QString(),
                                      name,
                                      FormatValue(update),
                                      QString::number(update.Scope.Owner),
                                      QString::number(update.Source.Serial));
        if (selected == row.Identity)
        {
            selection = mListOrNull->count();
        }
        QListWidgetItem* item = new QListWidgetItem(text, mListOrNull);
        item->setData(Qt::UserRole, QVariant::fromValue(row.Identity));
    }
    mListOrNull->setCurrentRow(selection);
}

void ViewportDebugText::createPanel()
{
    mPanelOrNull = new QDialog(&mViewport, Qt::Tool);
    mPanelOrNull->setWindowTitle(QStringLiteral("Project debug text"));
    QGridLayout* layout = new QGridLayout(mPanelOrNull);
    mListOrNull = new QListWidget(mPanelOrNull);
    mListOrNull->setObjectName(QStringLiteral("projectDebugRows"));
    mListOrNull->setAccessibleName(QStringLiteral("Watches and recent messages"));
    mListOrNull->setTextElideMode(Qt::ElideNone);
    layout->addWidget(mListOrNull, 0, 0, 1, 2);
    const auto button = [this, layout](const QString& name, int row, int column) {
        QPushButton* action = new QPushButton(name, mPanelOrNull);
        layout->addWidget(action, row, column);
        return action;
    };
    mFreezeOrNull = button(QStringLiteral("Freeze"), 1, 0);
    connect(mFreezeOrNull, &QPushButton::clicked, this, [this]() { SetFrozen(mIsFrozen == false); });
    connect(button(QStringLiteral("Clear"), 1, 1), &QPushButton::clicked, this, &ViewportDebugText::Clear);
    QPushButton* copy = button(QStringLiteral("Copy value"), 2, 0);
    QPushButton* open = button(QStringLiteral("Open source"), 2, 1);
    constexpr int LAST_ROW = 3;
    QPushButton* pin = button(QStringLiteral("Pin / unpin"), LAST_ROW, 0);
    const auto updateActions = [this, copy, open, pin]() {
        const Row* rowOrNull = getSelectionOrNull();
        copy->setEnabled(rowOrNull != nullptr);
        open->setEnabled(rowOrNull != nullptr && rowOrNull->Update.Source.Asset != 0);
        pin->setEnabled(rowOrNull != nullptr && rowOrNull->Update.Action == DebugAction::Watch);
    };
    connect(mListOrNull, &QListWidget::currentRowChanged, this, updateActions);
    updateActions();
    connect(copy, &QPushButton::clicked, this, [this]() {
        const Row* rowOrNull = getSelectionOrNull();
        if (rowOrNull != nullptr)
        {
            QApplication::clipboard()->setText(FormatValue(rowOrNull->Update));
        }
    });
    connect(open, &QPushButton::clicked, this, [this]() {
        const Row* rowOrNull = getSelectionOrNull();
        if (rowOrNull != nullptr)
        {
            const DebugSource source = rowOrNull->Update.Source;
            Q_EMIT SourceRequested(QStringLiteral("%1").arg(source.Asset, ASSET_DIGITS, HEX_BASE, QLatin1Char('0')),
                                   static_cast<int>(source.Line));
        }
    });
    connect(pin, &QPushButton::clicked, this, [this]() {
        const Row* selectedOrNull = getSelectionOrNull();
        if (selectedOrNull != nullptr && selectedOrNull->Update.Action == DebugAction::Watch)
        {
            const uint64 identity = selectedOrNull->Identity;
            for (QList<Row>* rows : {&mWatches, &mDisplayed})
            {
                for (Row& row : *rows)
                {
                    if (row.Identity == identity)
                    {
                        row.IsPinned = row.IsPinned == false;
                    }
                }
            }
            refresh();
        }
    });
    connect(button(QStringLiteral("Close"), LAST_ROW, 1), &QPushButton::clicked, mPanelOrNull, &QDialog::close);
}

void ViewportDebugText::Inspect()
{
    if (mPanelOrNull == nullptr)
    {
        createPanel();
    }
    mPanelOrNull->show();
    mPanelOrNull->raise();
    mListOrNull->setFocus();
    refresh();
}
} // namespace ludus::editor
