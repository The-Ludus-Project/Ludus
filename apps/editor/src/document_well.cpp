#include "internal/document_well.h"
#include "internal/tab_modified.h"

#include <ludus/foundation/base/core.h>

#include <algorithm>

#include <QAbstractScrollArea>
#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QEvent>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHelpEvent>
#include <QJsonArray>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QMenu>
#include <QPair>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QScreen>
#include <QScrollBar>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>

// Thanks to Microsoft, "Customize window layouts and personalize document tabs in
// Visual Studio" (Visual Studio documentation, "Tab groups" and "Arrange windows"):
// documents live in tab groups in one direction at a time, and "New Vertical/Horizontal
// Tab Group" and "Move to Next/Previous Tab Group" move the active document between
// them. https://learn.microsoft.com/visualstudio/ide/customizing-window-layouts-in-visual-studio
// Ludus adopts that arrangement on QSplitter/QTabWidget. A split in the other direction nests,
// as VS does, within a bounded depth, and "Float" moves a document into its own window. Qt
// Widgets has no drag-to-dock guide diamond, so documents move with commands instead.

namespace ludus::editor
{
namespace
{
constexpr foundation::int32 STATE_VERSION = 2;
/// The flat, single-direction arrangement saved before nested splits; restored as one branch.
constexpr foundation::int32 LEGACY_STATE_VERSION = 1;
constexpr QLatin1StringView VERSION_KEY{"version"};
constexpr QLatin1StringView ORIENTATION_KEY{"orientation"};
constexpr QLatin1StringView GROUPS_KEY{"groups"};
constexpr QLatin1StringView DOCUMENTS_KEY{"documents"};
constexpr QLatin1StringView CURRENT_KEY{"current"};
constexpr QLatin1StringView SIZES_KEY{"sizes"};
constexpr QLatin1StringView ACTIVE_KEY{"active"};
constexpr QLatin1StringView HORIZONTAL{"horizontal"};
constexpr QLatin1StringView VERTICAL{"vertical"};
constexpr QLatin1StringView SPLIT_KEY{"split"};
constexpr QLatin1StringView RATIOS_KEY{"ratios"};
constexpr QLatin1StringView CHILDREN_KEY{"children"};
constexpr QLatin1StringView FLOATING_KEY{"floating"};
constexpr QLatin1StringView GROUP_KEY{"group"};
constexpr QLatin1StringView GEOMETRY_KEY{"geometry"};
/// Values in a saved window geometry: x, y, width, height.
constexpr qsizetype GEOMETRY_VALUES = 4;
constexpr qsizetype GEOMETRY_X_INDEX = 0;
constexpr qsizetype GEOMETRY_Y_INDEX = 1;
constexpr qsizetype GEOMETRY_WIDTH_INDEX = 2;
constexpr qsizetype GEOMETRY_HEIGHT_INDEX = 3;
// A saved arrangement lists at most every registered document once; this bounds the
// arrays read from a local preference file independently of the registry size.
constexpr qsizetype MAX_SAVED_DOCUMENTS = 64;
constexpr foundation::int32 MAX_GROUP_PIXELS = 1 << 16;
/// Largest magnitude of a saved window position, in pixels across every display.
constexpr foundation::int32 MAX_WINDOW_COORDINATE = 1 << 16;
/// Ratios are saved to this many parts and applied as splitter weights, so a round trip is exact.
constexpr foundation::float64 RATIO_PARTS = 10000.0;
/// A floating window keeps at least this much of itself, in pixels, on some screen; otherwise it is recovered.
constexpr foundation::int32 MIN_VISIBLE_FLOATING_PIXELS = 48;
/// A new floating window opens offset from the editor's top-left corner by this much.
constexpr foundation::int32 FLOATING_OFFSET_PIXELS = 48;
/// Smallest default size of a new floating window.
constexpr foundation::int32 MIN_FLOATING_WIDTH_PIXELS = 480;
constexpr foundation::int32 MIN_FLOATING_HEIGHT_PIXELS = 320;
/// Letters of its title a tab keeps before it stops shrinking: "opening.w…" stays readable and the close button
/// stays reachable. Tabs that would need to shrink below this scroll instead.
constexpr foundation::int32 TAB_MINIMUM_VISIBLE_CHARACTERS = 8;
/// Gap between a tab's bottom edge and the tool tip below it, so the tip never touches the strip.
constexpr foundation::int32 TAB_TOOL_TIP_GAP = 2;

/// The tab strip of a document group. Tabs shorten their titles with an ellipsis when the strip is crowded, each down
/// to a readable minimum, and only then does the strip scroll.
class DocumentTabBar final : public QTabBar
{
public:
    using QTabBar::QTabBar;

protected:
    QSize minimumTabSizeHint(int index) const override
    {
        const QSize minimum = QTabBar::minimumTabSizeHint(index);
        const QSize natural = tabSizeHint(index);
        const QFontMetrics metrics(font());
        const QString title = tabText(index);
        if (title.size() <= TAB_MINIMUM_VISIBLE_CHARACTERS)
        {
            return natural;
        }
        // Everything in the tab but its title (padding, icon, close button) stays; the title keeps its first letters.
        const foundation::int32 chrome = natural.width() - metrics.horizontalAdvance(title);
        const foundation::int32 floorWidth =
            chrome + metrics.horizontalAdvance(title.left(TAB_MINIMUM_VISIBLE_CHARACTERS) + QStringLiteral("…"));
        return {std::min(natural.width(), std::max(minimum.width(), floorWidth)), minimum.height()};
    }
};

/// A document group whose tab strip is a DocumentTabBar.
class DocumentTabWidget final : public QTabWidget
{
public:
    explicit DocumentTabWidget(QWidget* parentOrNull) : QTabWidget(parentOrNull)
    {
        setTabBar(new DocumentTabBar(this));
    }
};

/// Splitter weights for ratios: each positive ratio keeps a weight of at least one.
QList<foundation::int32> GetRatioWeights(const QList<foundation::float64>& ratios)
{
    QList<foundation::int32> weights;
    for (const foundation::float64 ratio : ratios)
    {
        weights.append(qMax(1, qRound(ratio * RATIO_PARTS)));
    }
    return weights;
}

/// Ratios of a splitter's sizes, rounded to RATIO_PARTS; equal when nothing has been laid out yet.
QList<foundation::float64> GetRatios(const QList<foundation::int32>& sizes)
{
    foundation::int64 total = 0;
    for (const foundation::int32 size : sizes)
    {
        total += qMax(0, size);
    }
    QList<foundation::float64> ratios;
    for (const foundation::int32 size : sizes)
    {
        const foundation::float64 share =
            total > 0 ? static_cast<foundation::float64>(qMax(0, size)) / static_cast<foundation::float64>(total)
                      : 1.0 / static_cast<foundation::float64>(sizes.size());
        ratios.append(qMax(1.0, qRound(share * RATIO_PARTS) * 1.0) / RATIO_PARTS);
    }
    return ratios;
}

/// True when rectangle keeps a usable part of itself on some screen's available area.
bool IsOnSomeScreen(const QRect& rectangle)
{
    for (const QScreen* screen : QGuiApplication::screens())
    {
        const QRect visible = screen->availableGeometry().intersected(rectangle);
        if (visible.width() >= MIN_VISIBLE_FLOATING_PIXELS && visible.height() >= MIN_VISIBLE_FLOATING_PIXELS)
        {
            return true;
        }
    }
    return false;
}

/// rectangle unchanged when it is on a screen, otherwise centred on the primary screen and no larger than it.
QRect FitOnScreen(const QRect& rectangle)
{
    const QScreen* primaryOrNull = QGuiApplication::primaryScreen();
    if (primaryOrNull == nullptr || IsOnSomeScreen(rectangle) == true)
    {
        return rectangle;
    }
    const QRect available = primaryOrNull->availableGeometry();
    QRect fitted(QPoint(0, 0), rectangle.size().boundedTo(available.size()));
    fitted.moveCenter(available.center());
    return fitted;
}

bool ParseOrientation(const QJsonValue& value, Qt::Orientation& outOrientation)
{
    const QString text = value.toString();
    if (text != HORIZONTAL && text != VERTICAL)
    {
        return false;
    }
    outOrientation = text == HORIZONTAL ? Qt::Horizontal : Qt::Vertical;
    return true;
}

QString GetOrientationText(Qt::Orientation orientation)
{
    return orientation == Qt::Horizontal ? QString(HORIZONTAL) : QString(VERTICAL);
}
} // namespace

QRect FitWindowOnScreen(const QRect& frame)
{
    return FitOnScreen(frame);
}

struct DocumentWell::Arrangement final
{
    struct Group final
    {
        QList<QWidget*> Documents;
        QWidget* CurrentOrNull = nullptr;
    };
    /// A tab group leaf (Group >= 0) or a splitter branch over Children, with one ratio per child.
    struct Node final
    {
        foundation::int32 Group = -1;
        Qt::Orientation Orientation = Qt::Horizontal;
        QList<foundation::float64> Ratios;
        QList<foundation::int32> Children;
    };
    struct Floating final
    {
        foundation::int32 Group = -1;
        QRect Geometry;
        bool HasGeometry = false;
    };
    QList<Group> Groups;
    /// Nodes[0] is the well's own splitter.
    QList<Node> Nodes;
    QList<Floating> Floatings;
    foundation::int32 Active = 0;
};

struct DocumentWell::PaneFocus final
{
    QPointer<QTabWidget> Group;
    QList<QPair<QPointer<QSplitter>, QList<foundation::int32>>> Sizes;
    QList<QPointer<QWidget>> Hidden;
    QList<QPair<QPointer<QScrollBar>, foundation::int32>> Scrolls;
    QPointer<QWidget> FocusOrNull;
};

DocumentWell::DocumentWell(QWidget* parentOrNull)
    : QWidget(parentOrNull), mSplitter(new QSplitter(Qt::Horizontal, this)), mParking(new QWidget(this))
{
    setObjectName(QStringLiteral("documentWell"));
    setAccessibleName(QStringLiteral("Documents"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(mSplitter);
    mSplitter->setObjectName(QStringLiteral("documentGroupSplitter"));
    mSplitter->setChildrenCollapsible(false);
    mParking->setObjectName(QStringLiteral("closedDocuments"));
    mParking->hide();
    QTabWidget* first = createGroup();
    mSplitter->addWidget(first);
    refreshGroupOrder();
    mActiveGroupOrNull = first;
    mLastDockedGroupOrNull = first;
    // Like VS, keyboard focus entering an open document makes it the active document,
    // even when focus is moved programmatically to a background tab.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* nowOrNull) {
        if (nowOrNull == nullptr)
        {
            return;
        }
        for (const Entry& entry : mEntries)
        {
            QTabWidget* groupOrNull = groupOfOrNull(entry.Document);
            if (groupOrNull != nullptr &&
                (entry.Document == nowOrNull || entry.Document->isAncestorOf(nowOrNull) == true))
            {
                setActiveGroup(groupOrNull);
                groupOrNull->setCurrentWidget(entry.Document);
                publishActiveDocument();
                return;
            }
        }
        for (QTabWidget* group : mGroups)
        {
            if (group->isAncestorOf(nowOrNull) == true)
            {
                setActiveGroup(group);
                return;
            }
        }
    });
}

DocumentWell::~DocumentWell()
{
    // Child teardown moves focus before QObject disconnects this receiver.
    disconnect(qApp, nullptr, this, nullptr);
    for (QTabWidget* group : mGroups)
    {
        disconnect(group, nullptr, this, nullptr);
    }
    for (QWidget* window : mFloatingWindows)
    {
        window->removeEventFilter(this);
    }
    delete mPaneFocusOrNull;
}

QTabWidget* DocumentWell::createGroup()
{
    QTabWidget* group = new DocumentTabWidget(nullptr);
    group->setObjectName(QStringLiteral("documentGroup"));
    group->setAccessibleName(QStringLiteral("Document tab group"));
    group->setDocumentMode(true);
    group->setTabsClosable(true);
    group->setMovable(true);
    group->setUsesScrollButtons(true);
    // A crowded strip shortens titles with an ellipsis (the full title is in the tool tip) instead of cutting them.
    group->setElideMode(Qt::ElideRight);
    // Documents own their overflow; a long tab strip must not widen the window.
    group->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    group->tabBar()->setContextMenuPolicy(Qt::CustomContextMenu);
    group->installEventFilter(this);
    group->tabBar()->installEventFilter(this);
    connect(group, &QTabWidget::tabCloseRequested, this, [this, group](foundation::int32 tab) {
        CloseDocument(group->widget(tab));
    });
    connect(group, &QTabWidget::currentChanged, this, [this, group]() {
        if (group == mActiveGroupOrNull)
        {
            publishActiveDocument();
        }
    });
    connect(group, &QTabWidget::tabBarClicked, this, [this, group]() { setActiveGroup(group); });
    connect(group->tabBar(), &QTabBar::customContextMenuRequested, this, [this, group](const QPoint& position) {
        showTabMenu(group, group->tabBar()->tabAt(position), group->tabBar()->mapToGlobal(position));
    });
    return group;
}

QSplitter* DocumentWell::createBranch(Qt::Orientation orientation)
{
    QSplitter* branch = new QSplitter(orientation);
    branch->setObjectName(QStringLiteral("documentBranchSplitter"));
    branch->setChildrenCollapsible(false);
    branch->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    return branch;
}

bool DocumentWell::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Close)
    {
        for (qsizetype i = 0; i < mFloatingWindows.size(); ++i)
        {
            if (watched != mFloatingWindows.at(i))
            {
                continue;
            }
            // Closing a floating window hides the window, never its documents: they return to the well.
            event->ignore();
            dockFloatingGroup(mFloatingWindows.at(i)->findChild<QTabWidget*>(QStringLiteral("documentGroup"),
                                                                             Qt::FindDirectChildrenOnly));
            return true;
        }
    }
    if (event->type() == QEvent::ToolTip)
    {
        for (QTabWidget* group : mGroups)
        {
            if (watched != group->tabBar())
            {
                continue;
            }
            // The tip opens under the strip, where it covers the document and no neighbouring tab.
            QTabBar* tabBar = group->tabBar();
            const foundation::int32 tab = tabBar->tabAt(static_cast<QHelpEvent*>(event)->pos());
            if (tab < 0 || tabBar->tabToolTip(tab).isEmpty() == true)
            {
                QToolTip::hideText();
                return true;
            }
            const QRect tabRect = tabBar->tabRect(tab);
            QToolTip::showText(tabBar->mapToGlobal(tabRect.bottomLeft() + QPoint(0, TAB_TOOL_TIP_GAP)),
                               tabBar->tabToolTip(tab),
                               tabBar,
                               tabRect);
            return true;
        }
    }
    if (event->type() == QEvent::MouseButtonPress)
    {
        for (QTabWidget* group : mGroups)
        {
            if (watched == group || watched == group->tabBar())
            {
                setActiveGroup(group);
                break;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void DocumentWell::AddDocument(QWidget* document, const QString& title, DocumentCloseMode closeMode)
{
    LUDUS_REQUIRE(document != nullptr && document->objectName().isEmpty() == false);
    LUDUS_REQUIRE(findEntryOrNull(document) == nullptr);
    mEntries.append(
    {
        .Document = document,
        .Title = title,
        .IsAvailable = true,
        .CloseMode = closeMode,
        .IsModified = false,
        .CanFloat = true,
    });
    document->setParent(mParking);
    document->hide();
}

bool DocumentWell::RemoveDocument(QWidget* document)
{
    qsizetype index = 0;
    while (index < mEntries.size() && mEntries.at(index).Document != document)
    {
        ++index;
    }
    if (index == mEntries.size())
    {
        return false;
    }
    const bool wasOpen = groupOfOrNull(document) != nullptr;
    detach(document);
    forgetClosedDocument(document);
    mEntries.removeAt(index);
    document->hide();
    document->setParent(nullptr);
    if (wasOpen == true)
    {
        removeEmptyGroups();
        publishActiveDocument();
        Q_EMIT LayoutChanged();
    }
    return true;
}

const DocumentWell::Entry* DocumentWell::findEntryOrNull(const QWidget* document) const
{
    for (const Entry& entry : mEntries)
    {
        if (entry.Document == document)
        {
            return &entry;
        }
    }
    return nullptr;
}

DocumentWell::Entry* DocumentWell::findEntryOrNull(const QWidget* document)
{
    for (Entry& entry : mEntries)
    {
        if (entry.Document == document)
        {
            return &entry;
        }
    }
    return nullptr;
}

QTabWidget* DocumentWell::groupOfOrNull(const QWidget* document) const
{
    for (QTabWidget* group : mGroups)
    {
        if (group->indexOf(document) >= 0)
        {
            return group;
        }
    }
    // A group being placed (by a split or a restored arrangement) holds its documents before the group order is
    // refreshed; a tab page's parent is the group's page stack.
    const QWidget* stackOrNull = document->parentWidget();
    QTabWidget* groupOrNull = stackOrNull == nullptr ? nullptr : qobject_cast<QTabWidget*>(stackOrNull->parentWidget());
    if (groupOrNull == nullptr || groupOrNull->objectName() != QStringLiteral("documentGroup") ||
        groupOrNull->indexOf(document) < 0)
    {
        return nullptr;
    }
    return groupOrNull;
}

QWidget* DocumentWell::floatingWindowOfOrNull(const QTabWidget* group) const
{
    if (group == nullptr)
    {
        return nullptr;
    }
    QWidget* parentOrNull = group->parentWidget();
    return mFloatingWindows.contains(parentOrNull) == true ? parentOrNull : nullptr;
}

QSplitter* DocumentWell::parentSplitterOrNull(const QWidget* widget) const
{
    return widget != nullptr ? qobject_cast<QSplitter*>(widget->parentWidget()) : nullptr;
}

foundation::int32 DocumentWell::getSplitterDepth(const QSplitter* splitter) const
{
    foundation::int32 depth = 1;
    while (splitter != nullptr && splitter != mSplitter)
    {
        splitter = parentSplitterOrNull(splitter);
        ++depth;
    }
    return depth;
}

QTabWidget* DocumentWell::activeGroup() const
{
    return mActiveGroupOrNull != nullptr ? mActiveGroupOrNull : mGroups.first();
}

QTabWidget* DocumentWell::lastDockedGroup() const
{
    if (mLastDockedGroupOrNull != nullptr && mGroups.contains(mLastDockedGroupOrNull) == true &&
        floatingWindowOfOrNull(mLastDockedGroupOrNull) == nullptr)
    {
        return mLastDockedGroupOrNull;
    }
    for (QTabWidget* group : mGroups)
    {
        if (floatingWindowOfOrNull(group) == nullptr)
        {
            return group;
        }
    }
    LUDUS_UNREACHABLE();
}

void DocumentWell::collectGroups(const QSplitter* splitter, QList<QTabWidget*>& inoutGroups) const
{
    for (foundation::int32 i = 0; i < splitter->count(); ++i)
    {
        QWidget* child = splitter->widget(i);
        if (QSplitter* branchOrNull = qobject_cast<QSplitter*>(child); branchOrNull != nullptr)
        {
            collectGroups(branchOrNull, inoutGroups);
        }
        else if (QTabWidget* groupOrNull = qobject_cast<QTabWidget*>(child); groupOrNull != nullptr)
        {
            inoutGroups.append(groupOrNull);
        }
    }
}

void DocumentWell::refreshGroupOrder()
{
    QList<QTabWidget*> groups;
    collectGroups(mSplitter, groups);
    for (QWidget* window : mFloatingWindows)
    {
        QTabWidget* groupOrNull =
            window->findChild<QTabWidget*>(QStringLiteral("documentGroup"), Qt::FindDirectChildrenOnly);
        if (groupOrNull != nullptr)
        {
            groups.append(groupOrNull);
        }
    }
    mGroups = foundation::Move(groups);
}

void DocumentWell::insertInto(QTabWidget* group, QWidget* document, foundation::int32 index)
{
    const Entry* entryOrNull = findEntryOrNull(document);
    LUDUS_REQUIRE(entryOrNull != nullptr);
    group->insertTab(index, document, entryOrNull->Title);
    renderTab(*entryOrNull);
    forgetClosedDocument(document);
}

void DocumentWell::renderTab(const Entry& entry)
{
    QTabWidget* groupOrNull = groupOfOrNull(entry.Document);
    if (groupOrNull == nullptr)
    {
        return;
    }
    const foundation::int32 tab = groupOrNull->indexOf(entry.Document);
    groupOrNull->setTabText(tab, entry.Title);
    // The dot is drawn, so the tooltip carries the unsaved state for a pointer and for assistive technology.
    const QString& toolTip = entry.ToolTip.isEmpty() == true ? entry.Title : entry.ToolTip;
    groupOrNull->setTabToolTip(tab,
                               entry.IsModified == true ? QStringLiteral("%1 (unsaved changes)").arg(toolTip)
                                                        : toolTip);
    SetTabModified(*groupOrNull->tabBar(), tab, entry.IsModified);
    if (QWidget* windowOrNull = floatingWindowOfOrNull(groupOrNull);
        windowOrNull != nullptr && groupOrNull->currentWidget() == entry.Document)
    {
        windowOrNull->setWindowTitle(entry.Title);
    }
}

void DocumentWell::detach(QWidget* document)
{
    QTabWidget* groupOrNull = groupOfOrNull(document);
    if (groupOrNull == nullptr)
    {
        return;
    }
    groupOrNull->removeTab(groupOrNull->indexOf(document));
    document->hide();
    document->setParent(mParking);
}

bool DocumentWell::OpenDocument(QWidget* document)
{
    const Entry* entryOrNull = findEntryOrNull(document);
    if (entryOrNull == nullptr || entryOrNull->IsAvailable == false)
    {
        return false;
    }
    QTabWidget* groupOrNull = groupOfOrNull(document);
    // A document hidden behind the enlarged pane comes back with its neighbours.
    if (mPaneFocusOrNull != nullptr && groupOrNull != nullptr && groupOrNull != mPaneFocusOrNull->Group)
    {
        endPaneFocus();
    }
    if (groupOrNull == nullptr)
    {
        groupOrNull = activeGroup();
        insertInto(groupOrNull, document, groupOrNull->count());
        Q_EMIT LayoutChanged();
    }
    setActiveGroup(groupOrNull);
    groupOrNull->setCurrentWidget(document);
    publishActiveDocument();
    if (QWidget* windowOrNull = floatingWindowOfOrNull(groupOrNull); windowOrNull != nullptr)
    {
        windowOrNull->setWindowTitle(entryOrNull->Title);
        windowOrNull->raise();
        windowOrNull->activateWindow();
    }
    document->setFocus(Qt::OtherFocusReason);
    return true;
}

bool DocumentWell::ActivateAdjacentDocument(bool isForward)
{
    QTabWidget* group = activeGroup();
    if (group->count() == 0)
    {
        return false;
    }
    foundation::int32 tab = group->currentIndex() + (isForward == true ? 1 : -1);
    if (tab < 0 || tab >= group->count())
    {
        const qsizetype groupIndex = mGroups.indexOf(group);
        const qsizetype nextGroup =
            isForward == true ? (groupIndex + 1) % mGroups.size() : (groupIndex + mGroups.size() - 1) % mGroups.size();
        group = mGroups.at(nextGroup);
        tab = isForward == true ? 0 : group->count() - 1;
    }
    return OpenDocument(group->widget(tab));
}

void DocumentWell::CloseDocument(QWidget* document)
{
    if (groupOfOrNull(document) == nullptr)
    {
        return;
    }
    if (findEntryOrNull(document)->CloseMode == DocumentCloseMode::OwnerCloses)
    {
        requestClose({document});
        return;
    }
    hideDocument(document);
    rememberClosedDocument(document);
}

bool DocumentWell::ReopenClosedDocument()
{
    if (HasClosedDocuments() == false)
    {
        return false;
    }
    return OpenDocument(mClosedDocuments.GetLast());
}

bool DocumentWell::HasClosedDocuments() const
{
    return mClosedDocuments.IsEmpty() == false;
}

void DocumentWell::ClearClosedDocumentHistory()
{
    if (HasClosedDocuments() == true)
    {
        mClosedDocuments.Clear();
        Q_EMIT ClosedDocumentHistoryChanged();
    }
}

void DocumentWell::rememberClosedDocument(QWidget* document)
{
    if (mClosedDocuments.IsFull() == true)
    {
        mClosedDocuments.RemoveAt(0);
    }
    LUDUS_REQUIRE(mClosedDocuments.TryAdd(document) == true);
    Q_EMIT ClosedDocumentHistoryChanged();
}

void DocumentWell::forgetClosedDocument(QWidget* document)
{
    for (foundation::usize index = 0; index < mClosedDocuments.GetSize(); ++index)
    {
        if (mClosedDocuments[index] == document)
        {
            mClosedDocuments.RemoveAt(index);
            Q_EMIT ClosedDocumentHistoryChanged();
            return;
        }
    }
}

void DocumentWell::hideDocument(QWidget* document)
{
    if (groupOfOrNull(document) == nullptr)
    {
        return;
    }
    detach(document);
    removeEmptyGroups();
    publishActiveDocument();
    Q_EMIT LayoutChanged();
}

void DocumentWell::requestClose(const QList<QWidget*>& documents)
{
    // A handler may remove, and its owner then delete, any view in the list.
    QList<QPointer<QWidget>> pending;
    for (QWidget* document : documents)
    {
        pending.append(document);
    }
    for (const QPointer<QWidget>& document : pending)
    {
        if (document.isNull() == false && findEntryOrNull(document.data()) != nullptr &&
            groupOfOrNull(document.data()) != nullptr)
        {
            Q_EMIT CloseRequested(document.data());
        }
    }
}

void DocumentWell::CloseAllDocuments()
{
    QList<QWidget*> requests;
    for (const QTabWidget* group : mGroups)
    {
        for (foundation::int32 tab = 0; tab < group->count(); ++tab)
        {
            QWidget* document = group->widget(tab);
            if (findEntryOrNull(document)->CloseMode == DocumentCloseMode::OwnerCloses)
            {
                requests.append(document);
            }
        }
    }
    for (const Entry& entry : mEntries)
    {
        if (entry.CloseMode == DocumentCloseMode::Hide && groupOfOrNull(entry.Document) != nullptr)
        {
            detach(entry.Document);
            rememberClosedDocument(entry.Document);
        }
    }
    removeEmptyGroups();
    publishActiveDocument();
    Q_EMIT LayoutChanged();
    requestClose(requests);
}

void DocumentWell::SetDocumentAvailable(QWidget* document, bool isAvailable)
{
    Entry* entryOrNull = findEntryOrNull(document);
    if (entryOrNull == nullptr)
    {
        return;
    }
    entryOrNull->IsAvailable = isAvailable;
    if (isAvailable == false)
    {
        forgetClosedDocument(document);
        // Unavailability is not a user close, so an owner-closed view is hidden as well.
        hideDocument(document);
    }
}

bool DocumentWell::IsDocumentAvailable(const QWidget* document) const
{
    const Entry* entryOrNull = findEntryOrNull(document);
    return entryOrNull != nullptr && entryOrNull->IsAvailable == true;
}

bool DocumentWell::IsDocumentOpen(const QWidget* document) const
{
    return groupOfOrNull(document) != nullptr;
}

bool DocumentWell::IsDocumentOwnerClosed(const QWidget* document) const
{
    const Entry* entryOrNull = findEntryOrNull(document);
    return entryOrNull != nullptr && entryOrNull->CloseMode == DocumentCloseMode::OwnerCloses;
}

void DocumentWell::SetDocumentTitle(QWidget* document, const QString& title, const QString& toolTip)
{
    Entry* entryOrNull = findEntryOrNull(document);
    if (entryOrNull == nullptr || (entryOrNull->Title == title && entryOrNull->ToolTip == toolTip))
    {
        return;
    }
    entryOrNull->Title = title;
    entryOrNull->ToolTip = toolTip;
    renderTab(*entryOrNull);
}

void DocumentWell::SetDocumentModified(QWidget* document, bool isModified)
{
    Entry* entryOrNull = findEntryOrNull(document);
    if (entryOrNull == nullptr || entryOrNull->IsModified == isModified)
    {
        return;
    }
    entryOrNull->IsModified = isModified;
    renderTab(*entryOrNull);
}

bool DocumentWell::IsDocumentModified(const QWidget* document) const
{
    const Entry* entryOrNull = findEntryOrNull(document);
    return entryOrNull != nullptr && entryOrNull->IsModified == true;
}

QString DocumentWell::GetDocumentTitle(const QWidget* document) const
{
    const Entry* entryOrNull = findEntryOrNull(document);
    return entryOrNull != nullptr ? entryOrNull->Title : QString();
}

QWidget* DocumentWell::GetActiveDocumentOrNull() const
{
    return activeGroup()->currentWidget();
}

QList<QWidget*> DocumentWell::GetDocuments() const
{
    QList<QWidget*> documents;
    for (const Entry& entry : mEntries)
    {
        documents.append(entry.Document);
    }
    return documents;
}

foundation::int32 DocumentWell::GetGroupCount() const
{
    return static_cast<foundation::int32>(mGroups.size());
}

foundation::int32 DocumentWell::GetGroupIndex(const QWidget* document) const
{
    QTabWidget* groupOrNull = groupOfOrNull(document);
    return groupOrNull != nullptr ? static_cast<foundation::int32>(mGroups.indexOf(groupOrNull)) : -1;
}

foundation::int32 DocumentWell::GetActiveGroupIndex() const
{
    return static_cast<foundation::int32>(mGroups.indexOf(activeGroup()));
}

Qt::Orientation DocumentWell::GetSplitOrientation() const
{
    return mSplitter->orientation();
}

Qt::Orientation DocumentWell::GetGroupOrientation(const QWidget* document) const
{
    const QTabWidget* groupOrNull = groupOfOrNull(document);
    const QSplitter* splitterOrNull =
        floatingWindowOfOrNull(groupOrNull) == nullptr ? parentSplitterOrNull(groupOrNull) : nullptr;
    return splitterOrNull != nullptr ? splitterOrNull->orientation() : mSplitter->orientation();
}

foundation::int32 DocumentWell::GetGroupDepth(const QWidget* document) const
{
    const QTabWidget* groupOrNull = groupOfOrNull(document);
    if (groupOrNull == nullptr || floatingWindowOfOrNull(groupOrNull) != nullptr)
    {
        return 0;
    }
    return getSplitterDepth(parentSplitterOrNull(groupOrNull));
}

bool DocumentWell::CanSplit(Qt::Orientation orientation) const
{
    const QTabWidget* group = activeGroup();
    if (group->count() < 2 || GetGroupCount() >= MAX_DOCUMENT_GROUPS || floatingWindowOfOrNull(group) != nullptr)
    {
        return false;
    }
    const QSplitter* parent = parentSplitterOrNull(group);
    return parent->orientation() == orientation || parent->count() == 1 ||
           getSplitterDepth(parent) < MAX_DOCUMENT_SPLIT_DEPTH;
}

bool DocumentWell::SplitActiveDocument(Qt::Orientation orientation)
{
    if (CanSplit(orientation) == false)
    {
        return false;
    }
    endPaneFocus();
    QTabWidget* source = activeGroup();
    QWidget* document = source->currentWidget();
    QSplitter* parent = parentSplitterOrNull(source);
    QSplitter* destination = parent;
    if (parent->orientation() != orientation && parent->count() > 1)
    {
        // Nest: a branch in the other direction takes the source group's place and size.
        QSplitter* branch = createBranch(orientation);
        parent->replaceWidget(parent->indexOf(source), branch);
        branch->addWidget(source);
        destination = branch;
    }
    destination->setOrientation(orientation);
    QTabWidget* target = createGroup();
    destination->insertWidget(destination->indexOf(source) + 1, target);
    detach(document);
    insertInto(target, document, 0);
    // Give the groups of this splitter equal space, like a fresh VS tab group.
    destination->setSizes(QList<foundation::int32>(destination->count(), 1));
    refreshGroupOrder();
    OpenDocument(document);
    Q_EMIT LayoutChanged();
    return true;
}

bool DocumentWell::MoveActiveDocument(foundation::int32 offset)
{
    QTabWidget* source = activeGroup();
    QWidget* documentOrNull = source->currentWidget();
    const qsizetype target = mGroups.indexOf(source) + offset;
    if (documentOrNull == nullptr || target < 0 || target >= mGroups.size())
    {
        return false;
    }
    endPaneFocus();
    QTabWidget* destination = mGroups.at(target);
    detach(documentOrNull);
    insertInto(destination, documentOrNull, destination->count());
    removeEmptyGroups();
    OpenDocument(documentOrNull);
    Q_EMIT LayoutChanged();
    return true;
}

bool DocumentWell::IsDocumentCurrent(const QWidget* document) const
{
    LUDUS_REQUIRE(document != nullptr);
    const QTabWidget* groupOrNull = groupOfOrNull(document);
    return groupOrNull != nullptr && groupOrNull->currentWidget() == document;
}

void DocumentWell::flattenSplits()
{
    QList<QTabWidget*> docked;
    collectGroups(mSplitter, docked);
    bool isNested = false;
    for (const QTabWidget* group : docked)
    {
        isNested = isNested == true || parentSplitterOrNull(group) != mSplitter;
    }
    if (isNested == false)
    {
        return;
    }
    QList<QSplitter*> branches;
    for (foundation::int32 i = 0; i < mSplitter->count(); ++i)
    {
        if (QSplitter* branchOrNull = qobject_cast<QSplitter*>(mSplitter->widget(i)); branchOrNull != nullptr)
        {
            branches.append(branchOrNull);
        }
    }
    for (qsizetype i = 0; i < docked.size(); ++i)
    {
        mSplitter->insertWidget(static_cast<foundation::int32>(i), docked.at(i));
    }
    for (QSplitter* branch : branches)
    {
        branch->setParent(nullptr);
        branch->deleteLater();
    }
    mSplitter->setSizes(QList<foundation::int32>(mSplitter->count(), 1));
    refreshGroupOrder();
}

bool DocumentWell::ShowDocumentsSideBySide(QWidget* firstDocument, QWidget* secondDocument, QWidget* leadingOrNull)
{
    LUDUS_REQUIRE(firstDocument != nullptr && secondDocument != nullptr);
    if (firstDocument == secondDocument || IsDocumentAvailable(firstDocument) == false ||
        IsDocumentAvailable(secondDocument) == false ||
        (leadingOrNull != nullptr && (leadingOrNull == firstDocument || leadingOrNull == secondDocument ||
                                      IsDocumentAvailable(leadingOrNull) == false)))
    {
        return false;
    }
    endPaneFocus();
    flattenSplits();

    // Reserve the live surface first. Move only conflicting tabs, never its native host.
    const foundation::int32 previousCount = static_cast<foundation::int32>(mSplitter->count());
    mSplitter->setOrientation(Qt::Horizontal);
    static_cast<void>(OpenDocument(secondDocument));
    QList<QTabWidget*> available;
    collectGroups(mSplitter, available);
    available.removeOne(groupOfOrNull(secondDocument));
    for (QWidget* documentOrNull : {firstDocument, leadingOrNull})
    {
        if (documentOrNull == nullptr)
        {
            continue;
        }
        QTabWidget* groupOrNull = groupOfOrNull(documentOrNull);
        if (available.removeOne(groupOrNull) == false)
        {
            // Prefer an unused group over displacing the other requested view.
            if (documentOrNull == firstDocument && leadingOrNull != nullptr && available.size() > 1 &&
                available.first() == groupOfOrNull(leadingOrNull))
            {
                available.swapItemsAt(0, 1);
            }
            if (available.isEmpty() == true)
            {
                groupOrNull = createGroup();
                mSplitter->insertWidget(0, groupOrNull);
                refreshGroupOrder();
            }
            else
            {
                groupOrNull = available.takeFirst();
            }
            detach(documentOrNull);
            insertInto(groupOrNull, documentOrNull, groupOrNull->count());
        }
        groupOrNull->setCurrentWidget(documentOrNull);
    }
    removeEmptyGroups();
    if (mSplitter->count() != previousCount)
    {
        const foundation::int32 share = qMax(1, mSplitter->width() / mSplitter->count());
        mSplitter->setSizes(QList<foundation::int32>(mSplitter->count(), share));
    }
    static_cast<void>(OpenDocument(firstDocument));
    Q_EMIT LayoutChanged();
    return true;
}

void DocumentWell::MergeGroups()
{
    if (mGroups.size() < 2)
    {
        return;
    }
    endPaneFocus();
    QWidget* activeOrNull = GetActiveDocumentOrNull();
    QList<QTabWidget*> docked;
    collectGroups(mSplitter, docked);
    QTabWidget* first = docked.first();
    for (QTabWidget* group : mGroups)
    {
        if (group == first)
        {
            continue;
        }
        while (group->count() > 0)
        {
            QWidget* document = group->widget(0);
            detach(document);
            insertInto(first, document, first->count());
        }
    }
    removeEmptyGroups();
    setActiveGroup(first);
    if (activeOrNull != nullptr)
    {
        first->setCurrentWidget(activeOrNull);
    }
    publishActiveDocument();
    Q_EMIT LayoutChanged();
}

void DocumentWell::collapseBranches()
{
    bool hasChanged = true;
    while (hasChanged == true)
    {
        hasChanged = false;
        QList<QSplitter*> branches;
        QList<QSplitter*> pending{mSplitter};
        while (pending.isEmpty() == false)
        {
            QSplitter* splitter = pending.takeLast();
            for (foundation::int32 i = 0; i < splitter->count(); ++i)
            {
                if (QSplitter* branchOrNull = qobject_cast<QSplitter*>(splitter->widget(i)); branchOrNull != nullptr)
                {
                    branches.append(branchOrNull);
                    pending.append(branchOrNull);
                }
            }
        }
        for (QSplitter* branch : branches)
        {
            QSplitter* parent = parentSplitterOrNull(branch);
            const foundation::int32 index = parent->indexOf(branch);
            if (branch->count() == 0)
            {
                branch->setParent(nullptr);
                branch->deleteLater();
            }
            else if (branch->count() == 1)
            {
                parent->replaceWidget(index, branch->widget(0));
                branch->deleteLater();
            }
            else if (branch->orientation() == parent->orientation() || parent->count() == 1)
            {
                // A branch in its parent's direction, or alone in it, adds nothing: lift its children, keeping the
                // space it had shared between them in proportion.
                const QList<foundation::int32> parentSizes = parent->sizes();
                const QList<foundation::int32> childSizes = branch->sizes();
                foundation::int64 childTotal = 0;
                for (const foundation::int32 size : childSizes)
                {
                    childTotal += size;
                }
                const foundation::int32 share = parentSizes.value(index, 0);
                QList<foundation::int32> sizes;
                for (foundation::int32 i = 0; i < index; ++i)
                {
                    sizes.append(parentSizes.at(i));
                }
                const foundation::int32 children = branch->count();
                for (foundation::int32 i = 0; i < children; ++i)
                {
                    sizes.append(childTotal > 0 ? static_cast<foundation::int32>(static_cast<foundation::int64>(share) *
                                                                                 childSizes.at(i) / childTotal)
                                                : qMax(1, share / children));
                }
                for (foundation::int32 i = index + 1; i < parentSizes.size(); ++i)
                {
                    sizes.append(parentSizes.at(i));
                }
                parent->setOrientation(branch->orientation());
                for (foundation::int32 i = 0; i < children; ++i)
                {
                    parent->insertWidget(index + 1 + i, branch->widget(0));
                }
                branch->setParent(nullptr);
                branch->deleteLater();
                parent->setSizes(sizes);
            }
            else
            {
                continue;
            }
            hasChanged = true;
            break;
        }
    }
}

void DocumentWell::removeEmptyGroups()
{
    if (mPaneFocusOrNull != nullptr &&
        (mPaneFocusOrNull->Group.isNull() == true || mPaneFocusOrNull->Group->count() == 0))
    {
        endPaneFocus();
    }
    const QList<QTabWidget*> previous = mGroups;
    for (qsizetype i = mFloatingWindows.size() - 1; i >= 0; --i)
    {
        QWidget* window = mFloatingWindows.at(i);
        QTabWidget* groupOrNull =
            window->findChild<QTabWidget*>(QStringLiteral("documentGroup"), Qt::FindDirectChildrenOnly);
        if (groupOrNull != nullptr && groupOrNull->count() != 0)
        {
            continue;
        }
        mFloatingWindows.removeAt(i);
        window->removeEventFilter(this);
        if (groupOrNull != nullptr)
        {
            disconnect(groupOrNull, nullptr, this, nullptr);
        }
        window->hide();
        window->deleteLater();
    }
    QList<QTabWidget*> docked;
    collectGroups(mSplitter, docked);
    qsizetype remaining = docked.size();
    for (qsizetype i = docked.size() - 1; i >= 0 && remaining > 1; --i)
    {
        QTabWidget* group = docked.at(i);
        if (group->count() != 0)
        {
            continue;
        }
        disconnect(group, nullptr, this, nullptr);
        group->hide();
        group->setParent(nullptr);
        group->deleteLater();
        --remaining;
    }
    collapseBranches();
    refreshGroupOrder();
    if (mGroups.contains(mActiveGroupOrNull) == false)
    {
        // The group before the removed one takes over, as a VS tab group does.
        QTabWidget* replacement = mGroups.first();
        for (qsizetype i = previous.indexOf(mActiveGroupOrNull) - 1; i >= 0; --i)
        {
            if (mGroups.contains(previous.at(i)) == true)
            {
                replacement = previous.at(i);
                break;
            }
        }
        mActiveGroupOrNull = replacement;
    }
    if (mGroups.contains(mLastDockedGroupOrNull) == false)
    {
        mLastDockedGroupOrNull = nullptr;
        mLastDockedGroupOrNull = lastDockedGroup();
    }
}

void DocumentWell::setActiveGroup(QTabWidget* group)
{
    if (floatingWindowOfOrNull(group) == nullptr)
    {
        mLastDockedGroupOrNull = group;
    }
    if (group == mActiveGroupOrNull)
    {
        return;
    }
    mActiveGroupOrNull = group;
    publishActiveDocument();
}

void DocumentWell::publishActiveDocument()
{
    QWidget* currentOrNull = GetActiveDocumentOrNull();
    if (currentOrNull == mPublishedDocumentOrNull)
    {
        return;
    }
    mPublishedDocumentOrNull = currentOrNull;
    Q_EMIT ActiveDocumentChanged(currentOrNull);
}

void DocumentWell::showTabMenu(QTabWidget* group, foundation::int32 index, const QPoint& position)
{
    if (index < 0)
    {
        return;
    }
    QWidget* document = group->widget(index);
    setActiveGroup(group);
    group->setCurrentIndex(index);
    QMenu menu(this);
    QAction* close = menu.addAction(QStringLiteral("&Close"));
    QAction* closeOthers = menu.addAction(QStringLiteral("Close All &But This"));
    menu.addSeparator();
    QAction* vertical = menu.addAction(QStringLiteral("New &Vertical Tab Group"));
    QAction* horizontal = menu.addAction(QStringLiteral("New &Horizontal Tab Group"));
    QAction* next = menu.addAction(QStringLiteral("Move to &Next Tab Group"));
    QAction* previous = menu.addAction(QStringLiteral("Move to &Previous Tab Group"));
    const bool isFloating = floatingWindowOfOrNull(group) != nullptr;
    QAction* floating = menu.addAction(isFloating == true ? QStringLiteral("&Dock") : QStringLiteral("&Float"));
    vertical->setEnabled(CanSplit(Qt::Horizontal));
    horizontal->setEnabled(CanSplit(Qt::Vertical));
    floating->setEnabled(isFloating == true || CanFloatActiveDocument() == true);
    const qsizetype groupPosition = mGroups.indexOf(group);
    next->setEnabled(groupPosition + 1 < mGroups.size());
    previous->setEnabled(groupPosition > 0);
    QAction* chosenOrNull = menu.exec(position);
    if (chosenOrNull == close)
    {
        CloseDocument(document);
    }
    else if (chosenOrNull == closeOthers)
    {
        QList<QWidget*> requests;
        for (const Entry& entry : mEntries)
        {
            if (entry.Document == document || groupOfOrNull(entry.Document) == nullptr)
            {
                continue;
            }
            if (entry.CloseMode == DocumentCloseMode::OwnerCloses)
            {
                requests.append(entry.Document);
            }
            else
            {
                detach(entry.Document);
                rememberClosedDocument(entry.Document);
            }
        }
        removeEmptyGroups();
        OpenDocument(document);
        Q_EMIT LayoutChanged();
        requestClose(requests);
    }
    else if (chosenOrNull == vertical)
    {
        SplitActiveDocument(Qt::Horizontal);
    }
    else if (chosenOrNull == horizontal)
    {
        SplitActiveDocument(Qt::Vertical);
    }
    else if (chosenOrNull == next || chosenOrNull == previous)
    {
        MoveActiveDocument(chosenOrNull == next ? 1 : -1);
    }
    else if (chosenOrNull == floating)
    {
        static_cast<void>(isFloating == true ? DockActiveDocument() : FloatActiveDocument());
    }
}

void DocumentWell::SetFloatingAvailable(bool isAvailable)
{
    mIsFloatingAvailable = isAvailable;
    if (isAvailable == false)
    {
        DockFloatingDocuments();
    }
}

void DocumentWell::DockFloatingDocuments()
{
    const QList<QTabWidget*> groups = mGroups;
    for (QTabWidget* group : groups)
    {
        if (floatingWindowOfOrNull(group) != nullptr)
        {
            dockFloatingGroup(group);
        }
    }
}

bool DocumentWell::IsFloatingAvailable() const
{
    return mIsFloatingAvailable;
}

void DocumentWell::SetDocumentFloatable(QWidget* document, bool canFloat)
{
    Entry* entryOrNull = findEntryOrNull(document);
    if (entryOrNull == nullptr)
    {
        return;
    }
    entryOrNull->CanFloat = canFloat;
    if (canFloat == false && IsDocumentFloating(document) == true)
    {
        QTabWidget* target = lastDockedGroup();
        detach(document);
        insertInto(target, document, target->count());
        removeEmptyGroups();
        publishActiveDocument();
        Q_EMIT LayoutChanged();
    }
}

bool DocumentWell::CanFloatActiveDocument() const
{
    const QTabWidget* group = activeGroup();
    const QWidget* documentOrNull = group->currentWidget();
    const Entry* entryOrNull = findEntryOrNull(documentOrNull);
    return mIsFloatingAvailable == true && entryOrNull != nullptr && entryOrNull->CanFloat == true &&
           floatingWindowOfOrNull(group) == nullptr && GetGroupCount() < MAX_DOCUMENT_GROUPS;
}

QRect DocumentWell::getDefaultFloatingGeometry(const QWidget* document) const
{
    const QSize size = document->size().expandedTo(QSize(MIN_FLOATING_WIDTH_PIXELS, MIN_FLOATING_HEIGHT_PIXELS));
    const QPoint origin = window()->geometry().topLeft() + QPoint(FLOATING_OFFSET_PIXELS, FLOATING_OFFSET_PIXELS);
    QRect geometry(origin, size);
    if (const QScreen* screenOrNull = window()->screen(); screenOrNull != nullptr)
    {
        const QRect available = screenOrNull->availableGeometry();
        geometry.setSize(geometry.size().boundedTo(available.size()));
        geometry.moveRight(qMin(geometry.right(), available.right()));
        geometry.moveBottom(qMin(geometry.bottom(), available.bottom()));
        geometry.moveLeft(qMax(geometry.left(), available.left()));
        geometry.moveTop(qMax(geometry.top(), available.top()));
    }
    return FitOnScreen(geometry);
}

QWidget* DocumentWell::createFloatingWindow(QTabWidget* group, const QRect& geometry)
{
    QWidget* floatingWindow = new QWidget(this, Qt::Window);
    floatingWindow->setObjectName(QStringLiteral("floatingDocumentWindow"));
    floatingWindow->setAccessibleName(QStringLiteral("Floating documents"));
    QVBoxLayout* layout = new QVBoxLayout(floatingWindow);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(group);
    group->show();
    floatingWindow->installEventFilter(this);
    mFloatingWindows.append(floatingWindow);
    floatingWindow->setGeometry(FitOnScreen(geometry));
    floatingWindow->show();
    Q_EMIT FloatingWindowCreated(floatingWindow);
    return floatingWindow;
}

bool DocumentWell::FloatActiveDocument()
{
    if (CanFloatActiveDocument() == false)
    {
        return false;
    }
    endPaneFocus();
    QWidget* document = activeGroup()->currentWidget();
    const QRect geometry = getDefaultFloatingGeometry(document);
    detach(document);
    QTabWidget* group = createGroup();
    insertInto(group, document, 0);
    QWidget* floatingWindow = createFloatingWindow(group, geometry);
    removeEmptyGroups();
    refreshGroupOrder();
    static_cast<void>(OpenDocument(document));
    floatingWindow->setWindowTitle(GetDocumentTitle(document));
    Q_EMIT LayoutChanged();
    return true;
}

void DocumentWell::dockFloatingGroup(QTabWidget* group)
{
    if (group == nullptr || floatingWindowOfOrNull(group) == nullptr)
    {
        return;
    }
    QWidget* currentOrNull = group->currentWidget();
    QTabWidget* target = lastDockedGroup();
    while (group->count() > 0)
    {
        QWidget* document = group->widget(0);
        detach(document);
        insertInto(target, document, target->count());
    }
    removeEmptyGroups();
    if (currentOrNull != nullptr)
    {
        static_cast<void>(OpenDocument(currentOrNull));
    }
    publishActiveDocument();
    Q_EMIT LayoutChanged();
}

bool DocumentWell::DockActiveDocument()
{
    QTabWidget* group = activeGroup();
    QWidget* documentOrNull = group->currentWidget();
    if (documentOrNull == nullptr || floatingWindowOfOrNull(group) == nullptr)
    {
        return false;
    }
    QTabWidget* target = lastDockedGroup();
    detach(documentOrNull);
    insertInto(target, documentOrNull, target->count());
    removeEmptyGroups();
    static_cast<void>(OpenDocument(documentOrNull));
    Q_EMIT LayoutChanged();
    return true;
}

bool DocumentWell::IsDocumentFloating(const QWidget* document) const
{
    return GetFloatingWindowOrNull(document) != nullptr;
}

QWidget* DocumentWell::GetFloatingWindowOrNull(const QWidget* document) const
{
    return floatingWindowOfOrNull(groupOfOrNull(document));
}

foundation::int32 DocumentWell::RecoverOffscreenWindows()
{
    foundation::int32 moved = 0;
    for (QWidget* floatingWindow : mFloatingWindows)
    {
        const QRect fitted = FitOnScreen(floatingWindow->frameGeometry());
        if (fitted != floatingWindow->frameGeometry())
        {
            floatingWindow->setGeometry(FitOnScreen(floatingWindow->geometry()));
            if (IsOnSomeScreen(floatingWindow->frameGeometry()) == false)
            {
                floatingWindow->move(fitted.topLeft());
            }
            ++moved;
        }
    }
    return moved;
}

bool DocumentWell::SetPaneFocused(bool isFocused)
{
    if (isFocused == false)
    {
        if (mPaneFocusOrNull == nullptr)
        {
            return false;
        }
        endPaneFocus();
        Q_EMIT LayoutChanged();
        return true;
    }
    QTabWidget* group = activeGroup();
    QList<QTabWidget*> docked;
    collectGroups(mSplitter, docked);
    if (mPaneFocusOrNull != nullptr || docked.size() < 2 || floatingWindowOfOrNull(group) != nullptr)
    {
        return false;
    }
    PaneFocus* focus = new PaneFocus;
    focus->Group = group;
    focus->FocusOrNull = QApplication::focusWidget();
    QList<QSplitter*> pending{mSplitter};
    while (pending.isEmpty() == false)
    {
        QSplitter* splitter = pending.takeLast();
        focus->Sizes.append({splitter, splitter->sizes()});
        for (foundation::int32 i = 0; i < splitter->count(); ++i)
        {
            if (QSplitter* branchOrNull = qobject_cast<QSplitter*>(splitter->widget(i)); branchOrNull != nullptr)
            {
                pending.append(branchOrNull);
            }
        }
    }
    for (const QTabWidget* dockedGroup : docked)
    {
        for (QScrollBar* scrollBar : dockedGroup->findChildren<QScrollBar*>())
        {
            focus->Scrolls.append({scrollBar, scrollBar->value()});
        }
    }
    QWidget* child = group;
    for (QSplitter* splitter = parentSplitterOrNull(group); splitter != nullptr;
         splitter = splitter == mSplitter ? nullptr : parentSplitterOrNull(splitter))
    {
        for (foundation::int32 i = 0; i < splitter->count(); ++i)
        {
            QWidget* sibling = splitter->widget(i);
            if (sibling != child && sibling->isHidden() == false)
            {
                sibling->hide();
                focus->Hidden.append(sibling);
            }
        }
        child = splitter;
    }
    mPaneFocusOrNull = focus;
    Q_EMIT LayoutChanged();
    return true;
}

bool DocumentWell::IsPaneFocused() const
{
    return mPaneFocusOrNull != nullptr;
}

void DocumentWell::endPaneFocus()
{
    if (mPaneFocusOrNull == nullptr)
    {
        return;
    }
    PaneFocus* focus = mPaneFocusOrNull;
    mPaneFocusOrNull = nullptr;
    for (const QPointer<QWidget>& hidden : focus->Hidden)
    {
        if (hidden.isNull() == false)
        {
            hidden->show();
        }
    }
    for (const QPair<QPointer<QSplitter>, QList<foundation::int32>>& sizes : focus->Sizes)
    {
        if (sizes.first.isNull() == false && sizes.first->count() == sizes.second.size())
        {
            sizes.first->setSizes(sizes.second);
        }
    }
    // Showing the panes again relays them out first, which can clamp scroll positions; restore them after both.
    const QList<QPair<QPointer<QScrollBar>, foundation::int32>> scrolls = focus->Scrolls;
    const auto restoreScrolls = [scrolls]() {
        for (const QPair<QPointer<QScrollBar>, foundation::int32>& scroll : scrolls)
        {
            if (scroll.first.isNull() == false)
            {
                scroll.first->setValue(scroll.second);
            }
        }
    };
    restoreScrolls();
    QTimer::singleShot(0, this, restoreScrolls);
    if (focus->FocusOrNull.isNull() == false && focus->FocusOrNull->isVisible() == true)
    {
        focus->FocusOrNull->setFocus(Qt::OtherFocusReason);
    }
    delete focus;
}

QJsonObject DocumentWell::saveSplit(const QSplitter* splitter) const
{
    QList<foundation::int32> sizes = splitter->sizes();
    if (mPaneFocusOrNull != nullptr)
    {
        for (const QPair<QPointer<QSplitter>, QList<foundation::int32>>& saved : mPaneFocusOrNull->Sizes)
        {
            if (saved.first == splitter && saved.second.size() == sizes.size())
            {
                sizes = saved.second;
            }
        }
    }
    QJsonArray ratios;
    for (const foundation::float64 ratio : GetRatios(sizes))
    {
        ratios.append(ratio);
    }
    QJsonArray children;
    for (foundation::int32 i = 0; i < splitter->count(); ++i)
    {
        QWidget* child = splitter->widget(i);
        if (const QSplitter* branchOrNull = qobject_cast<QSplitter*>(child); branchOrNull != nullptr)
        {
            children.append(saveSplit(branchOrNull));
        }
        else
        {
            children.append(static_cast<foundation::int32>(mGroups.indexOf(qobject_cast<QTabWidget*>(child))));
        }
    }
    return {
        {QString(ORIENTATION_KEY), GetOrientationText(splitter->orientation())},
        {QString(RATIOS_KEY), ratios},
        {QString(CHILDREN_KEY), children},
    };
}

QJsonObject DocumentWell::SaveState() const
{
    QJsonArray groups;
    for (const QTabWidget* group : mGroups)
    {
        QJsonArray documents;
        for (foundation::int32 tab = 0; tab < group->count(); ++tab)
        {
            documents.append(group->widget(tab)->objectName());
        }
        const QWidget* currentOrNull = group->currentWidget();
        groups.append(QJsonObject{
            {QString(DOCUMENTS_KEY), documents},
            {QString(CURRENT_KEY), currentOrNull != nullptr ? currentOrNull->objectName() : QString()},
        });
    }
    QJsonArray floating;
    for (qsizetype i = 0; i < mGroups.size(); ++i)
    {
        const QWidget* windowOrNull = floatingWindowOfOrNull(mGroups.at(i));
        if (windowOrNull == nullptr)
        {
            continue;
        }
        const QRect geometry = windowOrNull->geometry();
        floating.append(QJsonObject{
            {QString(GROUP_KEY), static_cast<foundation::int32>(i)},
            {QString(GEOMETRY_KEY), QJsonArray{geometry.x(), geometry.y(), geometry.width(), geometry.height()}},
        });
    }
    return {
        {QString(VERSION_KEY), STATE_VERSION},
        {QString(ORIENTATION_KEY), GetOrientationText(mSplitter->orientation())},
        {QString(GROUPS_KEY), groups},
        {QString(SPLIT_KEY), saveSplit(mSplitter)},
        {QString(FLOATING_KEY), floating},
        {QString(ACTIVE_KEY), GetActiveGroupIndex()},
    };
}

bool DocumentWell::parseState(const QJsonObject& state, Arrangement& outArrangement, QStringList& outSkipped) const
{
    const foundation::int32 version = state.value(VERSION_KEY).toInt();
    const QJsonArray groups = state.value(GROUPS_KEY).toArray();
    if ((version != STATE_VERSION && version != LEGACY_STATE_VERSION) || groups.isEmpty() == true ||
        groups.size() > MAX_DOCUMENT_GROUPS)
    {
        return false;
    }
    const bool isLegacy = version == LEGACY_STATE_VERSION;
    Arrangement arrangement;
    QList<QWidget*> seen;
    QStringList seenNames;
    for (const QJsonValueConstRef value : groups)
    {
        const QJsonValue documentsValue = value.toObject().value(DOCUMENTS_KEY);
        const QJsonArray documents = documentsValue.toArray();
        if (value.isObject() == false || documents.size() > MAX_SAVED_DOCUMENTS ||
            (isLegacy == false && documentsValue.isArray() == false))
        {
            return false;
        }
        Arrangement::Group group;
        for (const QJsonValueConstRef id : documents)
        {
            const QString name = id.toString();
            if (isLegacy == false)
            {
                // A version 2 arrangement names each view once; a repeated or empty ID is not ours.
                if (id.isString() == false || name.isEmpty() == true || seenNames.contains(name) == true)
                {
                    return false;
                }
                seenNames.append(name);
            }
            const Entry* matchOrNull = nullptr;
            for (const Entry& entry : mEntries)
            {
                if (entry.Document->objectName() == name)
                {
                    matchOrNull = &entry;
                    break;
                }
            }
            if (matchOrNull == nullptr || matchOrNull->IsAvailable == false)
            {
                outSkipped.append(matchOrNull == nullptr
                                      ? QStringLiteral("The view \"%1\" no longer exists.").arg(name)
                                      : QStringLiteral("%1 is not available now.").arg(matchOrNull->Title));
                continue;
            }
            if (seen.contains(matchOrNull->Document) == true)
            {
                continue;
            }
            group.Documents.append(matchOrNull->Document);
            seen.append(matchOrNull->Document);
        }
        for (QWidget* document : group.Documents)
        {
            if (document->objectName() == value.toObject().value(CURRENT_KEY).toString())
            {
                group.CurrentOrNull = document;
            }
        }
        if (group.CurrentOrNull == nullptr && group.Documents.isEmpty() == false)
        {
            group.CurrentOrNull = group.Documents.first();
        }
        arrangement.Groups.append(group);
    }

    if (isLegacy == true)
    {
        // A flat split becomes the well's own splitter with one leaf per group.
        Arrangement::Node root;
        if (ParseOrientation(state.value(ORIENTATION_KEY), root.Orientation) == false)
        {
            return false;
        }
        const QJsonArray sizes = state.value(SIZES_KEY).toArray();
        QList<foundation::int32> weights;
        for (qsizetype i = 0; i < groups.size(); ++i)
        {
            weights.append(sizes.size() == groups.size() ? qBound(1, sizes.at(i).toInt(), MAX_GROUP_PIXELS) : 1);
        }
        root.Ratios = GetRatios(weights);
        arrangement.Nodes.append(root);
        for (qsizetype i = 0; i < groups.size(); ++i)
        {
            arrangement.Nodes[0].Children.append(static_cast<foundation::int32>(arrangement.Nodes.size()));
            arrangement.Nodes.append(Arrangement::Node
            {
                .Group = static_cast<foundation::int32>(i),
                .Orientation = Qt::Horizontal,
                .Ratios = {},
                .Children = {},
            });
        }
    }
    else
    {
        QList<bool> isPlaced(groups.size(), false);
        // Returns the parsed node's index, or -1 for any invalid value.
        const auto parseNode = [&](const auto& self, const QJsonValue& value, foundation::int32 depth) -> qsizetype {
            const QJsonObject object = value.toObject();
            const QJsonArray children = object.value(CHILDREN_KEY).toArray();
            const QJsonArray ratios = object.value(RATIOS_KEY).toArray();
            Arrangement::Node node;
            if (value.isObject() == false || depth > MAX_DOCUMENT_SPLIT_DEPTH ||
                ParseOrientation(object.value(ORIENTATION_KEY), node.Orientation) == false ||
                children.isEmpty() == true || children.size() > MAX_DOCUMENT_GROUPS || ratios.size() != children.size())
            {
                return -1;
            }
            const qsizetype index = arrangement.Nodes.size();
            arrangement.Nodes.append(node);
            for (qsizetype i = 0; i < children.size(); ++i)
            {
                const foundation::float64 ratio = ratios.at(i).toDouble(-1.0);
                if (ratios.at(i).isDouble() == false || qIsFinite(ratio) == false || ratio <= 0.0 || ratio > 1.0)
                {
                    return -1;
                }
                const QJsonValue child = children.at(i);
                qsizetype childIndex = -1;
                if (child.isObject() == true)
                {
                    childIndex = self(self, child, depth + 1);
                }
                else if (child.isDouble() == true)
                {
                    const foundation::float64 number = child.toDouble();
                    const foundation::int32 group = child.toInt(-1);
                    if (number != static_cast<foundation::float64>(group) || group < 0 || group >= groups.size() ||
                        isPlaced.at(group) == true)
                    {
                        return -1;
                    }
                    isPlaced[group] = true;
                    childIndex = arrangement.Nodes.size();
                    arrangement.Nodes.append(Arrangement::Node
                    {
                        .Group = group,
                        .Orientation = Qt::Horizontal,
                        .Ratios = {},
                        .Children = {},
                    });
                }
                if (childIndex < 0)
                {
                    return -1;
                }
                arrangement.Nodes[index].Children.append(static_cast<foundation::int32>(childIndex));
                arrangement.Nodes[index].Ratios.append(ratio);
            }
            return index;
        };
        if (parseNode(parseNode, state.value(SPLIT_KEY), 1) != 0)
        {
            return false;
        }
        const QJsonValue floatingValue = state.value(FLOATING_KEY);
        const QJsonArray floating = floatingValue.toArray();
        if ((floatingValue.isUndefined() == false && floatingValue.isArray() == false) ||
            floating.size() > MAX_DOCUMENT_GROUPS)
        {
            return false;
        }
        for (const QJsonValueConstRef value : floating)
        {
            const QJsonObject object = value.toObject();
            const QJsonValue geometryValue = object.value(GEOMETRY_KEY);
            const QJsonArray geometry = geometryValue.toArray();
            Arrangement::Floating parsed
            {
                .Group = object.value(GROUP_KEY).toInt(-1),
                .Geometry = QRect(),
                .HasGeometry = false,
            };
            if (value.isObject() == false || object.value(GROUP_KEY).isDouble() == false || parsed.Group < 0 ||
                parsed.Group >= groups.size() || isPlaced.at(parsed.Group) == true ||
                (geometryValue.isUndefined() == false && geometry.size() != GEOMETRY_VALUES))
            {
                return false;
            }
            isPlaced[parsed.Group] = true;
            if (geometry.size() == GEOMETRY_VALUES)
            {
                for (const QJsonValueConstRef coordinate : geometry)
                {
                    if (coordinate.isDouble() == false)
                    {
                        return false;
                    }
                }
                parsed.Geometry = QRect(geometry.at(GEOMETRY_X_INDEX).toInt(),
                                        geometry.at(GEOMETRY_Y_INDEX).toInt(),
                                        geometry.at(GEOMETRY_WIDTH_INDEX).toInt(),
                                        geometry.at(GEOMETRY_HEIGHT_INDEX).toInt());
                if (qAbs(parsed.Geometry.x()) > MAX_WINDOW_COORDINATE ||
                    qAbs(parsed.Geometry.y()) > MAX_WINDOW_COORDINATE || parsed.Geometry.width() < 1 ||
                    parsed.Geometry.height() < 1 || parsed.Geometry.width() > MAX_GROUP_PIXELS ||
                    parsed.Geometry.height() > MAX_GROUP_PIXELS)
                {
                    return false;
                }
                parsed.HasGeometry = true;
            }
            arrangement.Floatings.append(parsed);
        }
        if (isPlaced.contains(false) == true)
        {
            return false;
        }
    }
    if (mIsFloatingAvailable == false)
    {
        // This host has no floating windows: each saved one becomes a column of the well instead.
        for (const Arrangement::Floating& floating : arrangement.Floatings)
        {
            const Arrangement::Group& group = arrangement.Groups.at(floating.Group);
            if (group.Documents.isEmpty() == false)
            {
                outSkipped.append(QStringLiteral("%1 opens docked: this editor has no floating windows.")
                                      .arg(GetDocumentTitle(group.CurrentOrNull)));
            }
            arrangement.Nodes[0].Children.append(static_cast<foundation::int32>(arrangement.Nodes.size()));
            arrangement.Nodes[0].Ratios.append(
                1.0 / static_cast<foundation::float64>(arrangement.Nodes[0].Ratios.size() + 1));
            arrangement.Nodes.append(Arrangement::Node
            {
                .Group = floating.Group,
                .Orientation = Qt::Horizontal,
                .Ratios = {},
                .Children = {},
            });
        }
        arrangement.Floatings.clear();
    }
    arrangement.Active = state.value(ACTIVE_KEY).toInt();
    outArrangement = foundation::Move(arrangement);
    return true;
}

void DocumentWell::applyArrangement(const Arrangement& arrangement)
{
    endPaneFocus();
    const qsizetype groupCount = arrangement.Groups.size();
    // A group left without views is pruned with every branch that held only such groups.
    const auto hasDocuments = [&](const auto& self, foundation::int32 node) -> bool {
        const Arrangement::Node& value = arrangement.Nodes.at(node);
        if (value.Group >= 0)
        {
            return arrangement.Groups.at(value.Group).Documents.isEmpty() == false;
        }
        for (const foundation::int32 child : value.Children)
        {
            if (self(self, child) == true)
            {
                return true;
            }
        }
        return false;
    };
    QList<bool> isTarget(groupCount, false);
    QList<bool> isFloatingTarget(groupCount, false);
    for (const Arrangement::Node& node : arrangement.Nodes)
    {
        if (node.Group >= 0)
        {
            isTarget[node.Group] = arrangement.Groups.at(node.Group).Documents.isEmpty() == false;
        }
    }
    for (const Arrangement::Floating& floating : arrangement.Floatings)
    {
        isTarget[floating.Group] = arrangement.Groups.at(floating.Group).Documents.isEmpty() == false;
        isFloatingTarget[floating.Group] = true;
    }

    // Keep each view in the group that already holds it, so a live viewport's host is not rebuilt. Views that
    // cannot float (a live World) claim their group first, then views already current where they will be current.
    enum class ClaimPass : foundation::uint8
    {
        HostBound,
        Current,
        Any,
    };
    QList<QTabWidget*> claimed(groupCount, nullptr);
    QList<QTabWidget*> unclaimed = mGroups;
    for (const ClaimPass pass : {ClaimPass::HostBound, ClaimPass::Current, ClaimPass::Any})
    {
        for (qsizetype g = 0; g < groupCount; ++g)
        {
            if (isTarget.at(g) == false || claimed.at(g) != nullptr)
            {
                continue;
            }
            for (QWidget* document : arrangement.Groups.at(g).Documents)
            {
                QTabWidget* existingOrNull = groupOfOrNull(document);
                const Entry* entryOrNull = findEntryOrNull(document);
                const bool isEligible =
                    pass == ClaimPass::Any ||
                    (pass == ClaimPass::HostBound && entryOrNull != nullptr && entryOrNull->CanFloat == false) ||
                    (pass == ClaimPass::Current && existingOrNull != nullptr &&
                     document == arrangement.Groups.at(g).CurrentOrNull && existingOrNull->currentWidget() == document);
                if (isEligible == true && existingOrNull != nullptr && unclaimed.contains(existingOrNull) == true &&
                    (floatingWindowOfOrNull(existingOrNull) != nullptr) == isFloatingTarget.at(g))
                {
                    claimed[g] = existingOrNull;
                    unclaimed.removeOne(existingOrNull);
                    break;
                }
            }
        }
    }
    for (const Entry& entry : mEntries)
    {
        QTabWidget* groupOrNull = groupOfOrNull(entry.Document);
        if (groupOrNull == nullptr)
        {
            continue;
        }
        const qsizetype g = claimed.indexOf(groupOrNull);
        if (g < 0 || arrangement.Groups.at(g).Documents.contains(entry.Document) == false)
        {
            detach(entry.Document);
        }
    }

    QList<QSplitter*> oldBranches;
    QList<QSplitter*> pending{mSplitter};
    while (pending.isEmpty() == false)
    {
        const QSplitter* splitter = pending.takeLast();
        for (foundation::int32 i = 0; i < splitter->count(); ++i)
        {
            if (QSplitter* branchOrNull = qobject_cast<QSplitter*>(splitter->widget(i)); branchOrNull != nullptr)
            {
                oldBranches.append(branchOrNull);
                pending.append(branchOrNull);
            }
        }
    }
    QList<QSplitter*> reused;
    QList<QPair<QSplitter*, QList<foundation::int32>>> weights;
    const auto firstClaimed = [&](const auto& self, foundation::int32 node) -> QTabWidget* {
        const Arrangement::Node& value = arrangement.Nodes.at(node);
        if (value.Group >= 0)
        {
            return claimed.at(value.Group);
        }
        for (const foundation::int32 child : value.Children)
        {
            if (QTabWidget* groupOrNull = self(self, child); groupOrNull != nullptr)
            {
                return groupOrNull;
            }
        }
        return nullptr;
    };
    const auto place = [&](const auto& self, foundation::int32 node, QSplitter* splitter) -> void {
        const Arrangement::Node& value = arrangement.Nodes.at(node);
        splitter->setOrientation(value.Orientation);
        QList<foundation::int32> childWeights;
        foundation::int32 position = 0;
        for (qsizetype i = 0; i < value.Children.size(); ++i)
        {
            const foundation::int32 child = value.Children.at(i);
            if (hasDocuments(hasDocuments, child) == false)
            {
                continue;
            }
            const Arrangement::Node& childValue = arrangement.Nodes.at(child);
            QWidget* placedOrNull = nullptr;
            if (childValue.Group >= 0)
            {
                if (claimed.at(childValue.Group) == nullptr)
                {
                    claimed[childValue.Group] = createGroup();
                }
                placedOrNull = claimed.at(childValue.Group);
            }
            else
            {
                // Reuse a branch that already holds this subtree's first group in this splitter.
                QSplitter* candidateOrNull = parentSplitterOrNull(firstClaimed(firstClaimed, child));
                QSplitter* branch = candidateOrNull != nullptr && oldBranches.contains(candidateOrNull) == true &&
                                            reused.contains(candidateOrNull) == false &&
                                            parentSplitterOrNull(candidateOrNull) == splitter
                                        ? candidateOrNull
                                        : createBranch(childValue.Orientation);
                reused.append(branch);
                self(self, child, branch);
                placedOrNull = branch;
            }
            LUDUS_REQUIRE(placedOrNull != nullptr);
            if (splitter->indexOf(placedOrNull) != position)
            {
                splitter->insertWidget(position, placedOrNull);
            }
            placedOrNull->show();
            childWeights.append(GetRatioWeights({value.Ratios.at(i)}).first());
            ++position;
        }
        weights.append({splitter, childWeights});
    };
    place(place, 0, mSplitter);

    // Remove what the arrangement no longer uses: groups it did not claim, then the branches they leave.
    for (QTabWidget* group : unclaimed)
    {
        disconnect(group, nullptr, this, nullptr);
        QWidget* windowOrNull = floatingWindowOfOrNull(group);
        group->hide();
        group->setParent(nullptr);
        group->deleteLater();
        if (windowOrNull != nullptr)
        {
            mFloatingWindows.removeOne(windowOrNull);
            windowOrNull->removeEventFilter(this);
            windowOrNull->hide();
            windowOrNull->deleteLater();
        }
    }
    for (QSplitter* branch : oldBranches)
    {
        if (reused.contains(branch) == false)
        {
            branch->hide();
            branch->setParent(nullptr);
            branch->deleteLater();
        }
    }
    for (const Arrangement::Floating& floating : arrangement.Floatings)
    {
        if (isTarget.at(floating.Group) == false)
        {
            continue;
        }
        const Arrangement::Group& group = arrangement.Groups.at(floating.Group);
        if (claimed.at(floating.Group) != nullptr)
        {
            if (floating.HasGeometry == true)
            {
                floatingWindowOfOrNull(claimed.at(floating.Group))->setGeometry(FitOnScreen(floating.Geometry));
            }
            continue;
        }
        claimed[floating.Group] = createGroup();
        static_cast<void>(createFloatingWindow(
            claimed.at(floating.Group),
            floating.HasGeometry == true ? floating.Geometry : getDefaultFloatingGeometry(group.Documents.first())));
    }
    for (qsizetype g = 0; g < groupCount; ++g)
    {
        QTabWidget* groupOrNull = claimed.at(g);
        if (groupOrNull == nullptr)
        {
            continue;
        }
        const QList<QWidget*>& documents = arrangement.Groups.at(g).Documents;
        for (qsizetype j = 0; j < documents.size(); ++j)
        {
            const foundation::int32 index = groupOrNull->indexOf(documents.at(j));
            if (index < 0)
            {
                insertInto(groupOrNull, documents.at(j), static_cast<foundation::int32>(j));
            }
            else if (index != j)
            {
                groupOrNull->tabBar()->moveTab(index, static_cast<foundation::int32>(j));
            }
        }
        if (arrangement.Groups.at(g).CurrentOrNull != nullptr)
        {
            groupOrNull->setCurrentWidget(arrangement.Groups.at(g).CurrentOrNull);
        }
    }
    for (const QPair<QSplitter*, QList<foundation::int32>>& sizes : weights)
    {
        sizes.first->setSizes(sizes.second);
    }
    refreshGroupOrder();
    QList<QTabWidget*> docked;
    collectGroups(mSplitter, docked);
    if (docked.isEmpty() == true)
    {
        mSplitter->addWidget(createGroup());
    }
    collapseBranches();
    refreshGroupOrder();
    QTabWidget* activeOrNull = claimed.value(arrangement.Active, nullptr);
    mActiveGroupOrNull = mGroups.contains(activeOrNull) == true ? activeOrNull : mGroups.first();
    mLastDockedGroupOrNull = nullptr;
    mLastDockedGroupOrNull =
        floatingWindowOfOrNull(mActiveGroupOrNull) == nullptr ? mActiveGroupOrNull : lastDockedGroup();
    for (QWidget* floatingWindow : mFloatingWindows)
    {
        const QTabWidget* groupOrNull =
            floatingWindow->findChild<QTabWidget*>(QStringLiteral("documentGroup"), Qt::FindDirectChildrenOnly);
        if (groupOrNull != nullptr && groupOrNull->currentWidget() != nullptr)
        {
            floatingWindow->setWindowTitle(GetDocumentTitle(groupOrNull->currentWidget()));
        }
    }
    publishActiveDocument();
    Q_EMIT LayoutChanged();
}

bool DocumentWell::RestoreState(const QJsonObject& state, QStringList* outSkippedOrNull)
{
    Arrangement arrangement;
    QStringList skipped;
    // Resolve and validate everything before changing anything, so malformed input has no effect.
    if (parseState(state, arrangement, skipped) == false)
    {
        return false;
    }
    applyArrangement(arrangement);
    if (outSkippedOrNull != nullptr)
    {
        *outSkippedOrNull = skipped;
    }
    return true;
}
} // namespace ludus::editor
