#include "internal/render_graph_execution_plan.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_live_build.h"
#include "internal/render_graph_plan_resource_uses.h"
#include "render_graph_plan_policy.h"

#include <ludus/foundation/base/core.h>

#include <QAccessible>
#include <QAction>
#include <QEvent>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QToolBar>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidget>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Relative heights of the operations table and the selected operation's resource uses.
constexpr int32 OPERATIONS_SHARE = 3;
constexpr int32 OPERATION_USES_SHARE = 1;
QString FormatOrders(const QVector<int32>& orders)
{
    QStringList text;
    for (const int32 order : orders)
    {
        text.append(QStringLiteral("#%1").arg(order));
    }
    return text.join(QStringLiteral(", "));
}
QJsonObject FindNode(const QJsonObject& record, const QString& identity)
{
    for (const QJsonValueConstRef value : record.value(QStringLiteral("nodes")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return value.toObject();
        }
    }
    return {};
}

/// A single row that keeps its full text for accessibility and elides what it paints when the view is narrow.
class PlanStatusLabel final : public QLabel
{
public:
    explicit PlanStatusLabel(QWidget* parent) : QLabel(parent)
    {
        setTextFormat(Qt::PlainText);
        setWordWrap(false);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }
    [[nodiscard]] QSize sizeHint() const override
    {
        return {0, fontMetrics().height()};
    }
    [[nodiscard]] QSize minimumSizeHint() const override
    {
        return sizeHint();
    }

protected:
    void paintEvent(QPaintEvent* /*event*/) override
    {
        QPainter painter(this);
        painter.setFont(font());
        painter.setPen(palette().color(isEnabled() == true ? QPalette::Active : QPalette::Disabled, foregroundRole()));
        painter.drawText(contentsRect(),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         fontMetrics().elidedText(text(), Qt::ElideRight, contentsRect().width()));
    }
};
} // namespace

RenderGraphExecutionPlan::RenderGraphExecutionPlan(const RenderGraphDocument& document,
                                                   RenderGraphCanvas& inoutCanvas,
                                                   QToolBar& inoutToolbar)
    : QObject(&inoutCanvas), mDocument(document), mCanvas(inoutCanvas), mPage(new QWidget(&inoutCanvas)),
      mOperations(new QTreeWidget(mPage)), mRaw(new QPlainTextEdit(mPage)),
      mReveal(new QPushButton(QStringLiteral("Reveal on Canvas"), mPage)),
      mResourceUses(new RenderGraphPlanResourceUses(*mPage)),
      mToggle(new QAction(QStringLiteral("Execution Plan"), this)), mState(new QLabel(&inoutToolbar)),
      mPageState(new PlanStatusLabel(mPage))
{
    mPage->hide();
    mPage->setObjectName(QStringLiteral("renderGraphPlanPage"));
    mPage->installEventFilter(this);
    mOperations->installEventFilter(this);
    mOperations->setObjectName(QStringLiteral("renderGraphPlanOperations"));
    mOperations->setAccessibleName(QStringLiteral("Accepted plan operations in logical order"));
    mOperations->setHeaderLabels({QStringLiteral("Order"),
                                  QStringLiteral("Operation"),
                                  QStringLiteral("Expanded instance / node"),
                                  QStringLiteral("Source")});
    mOperations->setRootIsDecorated(false);
    mOperations->setSortingEnabled(false);
    mOperations->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    mOperations->header()->setStretchLastSection(true);
    mOperations->setToolTip(QStringLiteral("Double-click an operation, press Enter, or choose Reveal on Canvas. "
                                           "Order describes the compiler's serial contract plan, not GPU timestamps."));
    mRaw->setObjectName(QStringLiteral("renderGraphPlan"));
    mRaw->setReadOnly(true);
    mRaw->setPlaceholderText(
        QStringLiteral("Validate the graph to inspect its accepted serial plan and source provenance."));
    mReveal->setObjectName(QStringLiteral("renderGraphRevealPlanOperation"));
    mPageState->setObjectName(QStringLiteral("renderGraphPlanPageState"));
    QTabWidget* views = new QTabWidget(mPage);
    views->setObjectName(QStringLiteral("renderGraphPlanViews"));
    // The same flat strip of inner tabs as the Variables view, leaving the height to the plan.
    views->setDocumentMode(true);
    views->tabBar()->setExpanding(false);
    views->tabBar()->setDrawBase(false);
    QWidget* operationsPage = new QWidget(views);
    QSplitter* split = new QSplitter(Qt::Vertical, operationsPage);
    split->setObjectName(QStringLiteral("renderGraphPlanOperationsSplit"));
    split->addWidget(mOperations);
    split->addWidget(mResourceUses->GetOperationUses());
    split->setCollapsible(0, false);
    split->setCollapsible(1, false);
    // The operations are the plan: they take most of the height, and the selected operation's uses sit below.
    split->setStretchFactor(0, OPERATIONS_SHARE);
    split->setStretchFactor(1, OPERATION_USES_SHARE);
    split->setSizes({OPERATIONS_SHARE, OPERATION_USES_SHARE});
    QVBoxLayout* operationsLayout = new QVBoxLayout(operationsPage);
    operationsLayout->addWidget(split, 1);
    operationsLayout->addWidget(mReveal, 0, Qt::AlignLeft);
    views->addTab(operationsPage, QStringLiteral("Operations"));
    views->addTab(mResourceUses, QStringLiteral("Resources"));
    views->addTab(mRaw, QStringLiteral("Raw JSON"));
    // One elided row reports the plan's state; its tooltip holds the full explanation. With no plan and no
    // failure, one centred empty state replaces the empty table, its tabs and the disabled button.
    mPageState->hide();
    QLabel* empty = new QLabel(mPage);
    empty->setObjectName(QStringLiteral("renderGraphPlanEmpty"));
    empty->setAlignment(Qt::AlignCenter);
    empty->setWordWrap(true);
    empty->setText(QStringLiteral("Plan unavailable. Validate the graph to see its operations in logical order."));
    QVBoxLayout* layout = new QVBoxLayout(mPage);
    layout->addWidget(mPageState);
    layout->addWidget(views, 1);
    layout->addWidget(empty, 1);
    connect(mResourceUses, &RenderGraphPlanResourceUses::ResourceSelected, this, [this, views]() {
        views->setCurrentWidget(mResourceUses);
    });
    connect(mResourceUses, &RenderGraphPlanResourceUses::RevealRequested, this, [this](int32 order) {
        static_cast<void>(RevealOperation(order));
    });
    mToggle->setCheckable(true);
    mToggle->setObjectName(QStringLiteral("renderGraphExecutionPlanOverlay"));
    mToggle->setToolTip(QStringLiteral(
        "Show accepted compiler activity and serial operation order; preserves canvas selection, tracing and layout."));
    mState->setObjectName(QStringLiteral("renderGraphPlanState"));
    inoutToolbar.addSeparator();
    inoutToolbar.addAction(mToggle);
    inoutToolbar.addWidget(mState);
    connect(mToggle, &QAction::toggled, this, [this]() {
        refreshControls();
        Q_EMIT Changed();
    });
    connect(mOperations, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item, int32) {
        static_cast<void>(RevealOperation(item->data(0, Qt::UserRole).toInt()));
    });
    connect(mOperations, &QTreeWidget::currentItemChanged, this, [this]() { refreshSelection(); });
    connect(mReveal, &QPushButton::clicked, this, [this]() {
        const QTreeWidgetItem* itemOrNull = mOperations->currentItem();
        if (itemOrNull != nullptr)
        {
            static_cast<void>(RevealOperation(itemOrNull->data(0, Qt::UserRole).toInt()));
        }
    });
    Reset();
}
QWidget* RenderGraphExecutionPlan::GetPage() const noexcept
{
    return mPage;
}
bool RenderGraphExecutionPlan::IsEnabled() const
{
    return mToggle->isChecked();
}
void RenderGraphExecutionPlan::SetEnabled(bool isEnabled)
{
    mToggle->setChecked(isEnabled);
}
RenderGraphPlanFreshness RenderGraphExecutionPlan::GetFreshness() const noexcept
{
    return mFreshness;
}

void RenderGraphExecutionPlan::Reset()
{
    const QSignalBlocker blocker(mOperations);
    mContexts.clear();
    mPasses.clear();
    mGraphs.clear();
    mRoot.clear();
    mInputIdentity.clear();
    mRaw->clear();
    mOperations->clear();
    mLatestOutcome.clear();
    mNavigationFailure.clear();
    mPlanRevision = 0;
    mResourceUses->SetPlan({}, {}, false);
    refreshSelection();
    mHasCachedIdentity = false;
    mFreshness = RenderGraphPlanFreshness::Unavailable;
    refreshControls();
    Q_EMIT Changed();
}

bool RenderGraphExecutionPlan::readPlan(const QJsonObject& plan)
{
    const QJsonValue activity = plan.value(QStringLiteral("activity"));
    const QJsonValue passes = plan.value(QStringLiteral("passes"));
    const QString root = plan.value(QStringLiteral("asset")).toString();
    const QRegularExpression identifier(
        QStringLiteral("\\A[A-Za-z][A-Za-z0-9_-]{0,%1}\\z").arg(RenderGraphDocument::MAX_IDENTIFIER_LENGTH - 1));
    if (plan.value(QStringLiteral("version")).toInt() != plan_policy::VERSION || activity.isArray() == false ||
        activity.toArray().isEmpty() == true || activity.toArray().size() > plan_policy::MAX_EXPANDED_NODES + 1 ||
        passes.isArray() == false || passes.toArray().size() > plan_policy::MAX_PASSES ||
        identifier.match(root).hasMatch() == false)
    {
        return false;
    }
    QHash<QString, Context> contexts;
    int32 retainedCount = 0;
    for (const QJsonValueConstRef value : activity.toArray())
    {
        const QJsonObject record = value.toObject();
        const QString prefix = record.value(QStringLiteral("instance")).toString();
        const QStringList segments = prefix.split(QLatin1Char('/'));
        Context context{record.value(QStringLiteral("source")).toString(),
                        record.value(QStringLiteral("configuration")).toString(),
                        {}};
        if (segments.first() != root || segments.size() > plan_policy::MAX_DEPTH || contexts.contains(prefix) == true ||
            context.File.isEmpty() == true || identifier.match(context.Configuration).hasMatch() == false ||
            record.value(QStringLiteral("retained")).isArray() == false ||
            record.value(QStringLiteral("retained")).toArray().size() > plan_policy::MAX_NODES)
        {
            return false;
        }
        for (const QString& segment : segments)
        {
            if (identifier.match(segment).hasMatch() == false)
            {
                return false;
            }
        }
        if (segments.size() > 1)
        {
            const QString parent = prefix.left(prefix.lastIndexOf(QLatin1Char('/')));
            if (contexts.contains(parent) == false ||
                contexts.value(parent).Retained.contains(segments.last()) == false)
            {
                return false;
            }
        }
        for (const QJsonValueConstRef node : record.value(QStringLiteral("retained")).toArray())
        {
            const QString identity = node.toString();
            if (identifier.match(identity).hasMatch() == false || context.Retained.contains(identity) == true)
            {
                return false;
            }
            context.Retained.insert(identity);
            ++retainedCount;
            if (retainedCount > plan_policy::MAX_EXPANDED_NODES)
            {
                return false;
            }
        }
        contexts.insert(prefix, context);
    }
    if (contexts.contains(root) == false || contexts.value(root).File != mDocument.GetRootGraph() ||
        contexts.value(root).File != plan.value(QStringLiteral("source")).toString() ||
        contexts.value(root).Configuration != plan.value(QStringLiteral("configuration")).toString())
    {
        return false;
    }
    QVector<Operation> operations;
    QSet<QString> claimed;
    for (const QJsonValueConstRef value : passes.toArray())
    {
        const QJsonObject record = value.toObject();
        const QString identity = record.value(QStringLiteral("id")).toString();
        const int32 separator = static_cast<int32>(identity.lastIndexOf(QLatin1Char('/')));
        Operation operation{identity,
                            identity.left(separator),
                            identity.mid(separator + 1),
                            record.value(QStringLiteral("kind")).toString(),
                            record.value(QStringLiteral("source_kind")).toString()};
        if (operation.AuthoredKind.isEmpty() == true && record.value(QStringLiteral("pipeline")).isObject() == true)
        {
            operation.AuthoredKind =
                record.value(QStringLiteral("pipeline")).toObject().value(QStringLiteral("kind")).toString();
        }
        if (operation.AuthoredKind.isEmpty() == true)
        {
            operation.AuthoredKind = operation.Kind;
        }
        const Context context = contexts.value(operation.Prefix);
        if (separator <= 0 || claimed.contains(identity) == true ||
            context.Retained.contains(operation.Node) == false ||
            context.File != record.value(QStringLiteral("source")).toString() ||
            context.Configuration != record.value(QStringLiteral("asset_configuration")).toString() ||
            operation.Kind.isEmpty() == true)
        {
            return false;
        }
        claimed.insert(identity);
        operations.append(operation);
    }
    mContexts = Move(contexts);
    mPasses = Move(operations);
    mRoot = root;
    return true;
}

void RenderGraphExecutionPlan::SetResult(const RenderGraphJobResult& result)
{
    mNavigationFailure.clear();
    if (result.IsCancelled == true || result.IsSuccessful == false)
    {
        mLatestOutcome = result.IsCancelled == true ? QStringLiteral(" · latest job cancelled")
                                                    : QStringLiteral(" · latest job failed");
    }
    else
    {
        const QJsonObject root = mGraphs.value(mDocument.GetRootGraph());
        const QString rootConfiguration = getRecord({mDocument.GetRootGraph(), mSelectedRoot, {}}).isEmpty() == true
                                              ? root.value(QStringLiteral("default")).toString()
                                              : mSelectedRoot;
        QJsonObject plan = result.Payload.value(QStringLiteral("plan")).toObject();
        const bool hasSinglePlan = plan.isEmpty() == false;
        if (hasSinglePlan == false)
        {
            const QJsonArray plans = result.Payload.value(QStringLiteral("plans")).toArray();
            if (plans.size() <= plan_policy::MAX_CONFIGURATIONS)
            {
                for (const QJsonValueConstRef candidate : plans)
                {
                    if (candidate.toObject().value(QStringLiteral("configuration")).toString() == rootConfiguration)
                    {
                        plan = candidate.toObject();
                        break;
                    }
                }
            }
        }
        if (plan.isEmpty() == false && readPlan(plan) == true)
        {
            mInputIdentity = result.Request.InputIdentity;
            mSource = result.Request.Source;
            mPlanRevision = result.Request.Revision;
            mResourceUses->SetPlan(plan, result.Payload, hasSinglePlan);
            mLatestOutcome.clear();
            mHasCachedIdentity = false;
            mRaw->setPlainText(QString::fromUtf8(QJsonDocument(plan).toJson(QJsonDocument::Indented)));
            const QSignalBlocker blocker(mOperations);
            mOperations->clear();
            for (int32 index = 0; index < mPasses.size(); ++index)
            {
                const Operation& operation = mPasses.at(index);
                const Context context = mContexts.value(operation.Prefix);
                QTreeWidgetItem* item = new QTreeWidgetItem(mOperations,
                                                            {QString::number(index + 1),
                                                             operation.Kind,
                                                             operation.Identity,
                                                             context.File + QLatin1Char('#') + context.Configuration});
                item->setData(0, Qt::UserRole, index + 1);
            }
            refreshSelection();
        }
        else
        {
            mLatestOutcome = QStringLiteral(" · latest result has no supported plan provenance");
            if (mRoot.isEmpty() == true)
            {
                mRaw->setPlainText(QString::fromUtf8(QJsonDocument(result.Payload).toJson(QJsonDocument::Indented)));
            }
        }
    }
    mHasCachedIdentity = false;
    Refresh(mSelectedRoot);
}

QJsonObject RenderGraphExecutionPlan::getRecord(const Context& context) const
{
    for (const QJsonValueConstRef value : mGraphs.value(context.File).value(QStringLiteral("configurations")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == context.Configuration)
        {
            return value.toObject();
        }
    }
    return {};
}
QVector<RenderGraphHistoryLocation> RenderGraphExecutionPlan::getPath(const QString& prefix) const
{
    const QStringList segments = prefix.split(QLatin1Char('/'));
    QVector<RenderGraphHistoryLocation> path;
    QString current;
    for (const QString& segment : segments)
    {
        current = current.isEmpty() == true ? segment : current + QLatin1Char('/') + segment;
        if (mContexts.contains(current) == false)
        {
            return {};
        }
        const Context context = mContexts.value(current);
        const QJsonObject record = getRecord(context);
        if (record.isEmpty() == true)
        {
            return {};
        }
        if (path.isEmpty() == false)
        {
            const QJsonObject caller = FindNode(getRecord({path.last().File, path.last().Configuration, {}}), segment);
            if (caller.value(QStringLiteral("kind")).toString() != QStringLiteral("Subgraph") ||
                caller.value(QStringLiteral("asset")).toString() != context.File ||
                caller.value(QStringLiteral("configuration")).toString() != context.Configuration)
            {
                return {};
            }
        }
        else if (context.File != mDocument.GetRootGraph() ||
                 mGraphs.value(context.File).value(QStringLiteral("id")).toString() != mRoot)
        {
            return {};
        }
        path.append({context.File, context.Configuration, path.isEmpty() == true ? QString() : segment, {}, false});
    }
    return path;
}
QVector<RenderGraphHistoryLocation> RenderGraphExecutionPlan::getOperationPath(const Operation& operation) const
{
    const QVector<RenderGraphHistoryLocation> path = getPath(operation.Prefix);
    if (path.isEmpty() == true)
    {
        return {};
    }
    const QJsonObject node = FindNode(getRecord({path.last().File, path.last().Configuration, {}}), operation.Node);
    return node.value(QStringLiteral("kind")).toString() == operation.AuthoredKind
               ? path
               : QVector<RenderGraphHistoryLocation>{};
}

QString RenderGraphExecutionPlan::getCurrentPrefix() const
{
    const QVector<RenderGraphHistoryLocation> path = mCanvas.GetHistory().GetPath();
    if (path.isEmpty() == true || path.last().File != mCanvas.GetFile() ||
        path.last().Configuration != mCanvas.GetConfiguration())
    {
        return {};
    }
    QString prefix = mRoot;
    for (int32 index = 1; index < path.size(); ++index)
    {
        prefix += QLatin1Char('/') + path.at(index).Instance;
    }
    const QVector<RenderGraphHistoryLocation> expected = getPath(prefix);
    if (expected.size() != path.size())
    {
        return {};
    }
    for (int32 index = 0; index < path.size(); ++index)
    {
        if (expected.at(index).File != path.at(index).File ||
            expected.at(index).Configuration != path.at(index).Configuration ||
            expected.at(index).Instance != path.at(index).Instance)
        {
            return {};
        }
    }
    return prefix;
}
QString RenderGraphExecutionPlan::describeFreshness() const
{
    switch (mFreshness)
    {
        case RenderGraphPlanFreshness::Current:
            return QStringLiteral("Current plan");
        case RenderGraphPlanFreshness::Stale:
            return QStringLiteral("Stale plan");
        case RenderGraphPlanFreshness::Unverified:
            return QStringLiteral("Unverified plan");
        case RenderGraphPlanFreshness::Unavailable:
            return QStringLiteral("Plan unavailable");
    }
    return {};
}
void RenderGraphExecutionPlan::Refresh(const QString& selectedRoot)
{
    if (mHasCachedIdentity == true && mDraftRevision == mDocument.GetRevision() &&
        mSavedRevision == mDocument.GetRevision(RenderGraphSource::Saved) && selectedRoot == mSelectedRoot)
    {
        return;
    }
    {
        mSelectedRoot = selectedRoot;
        mDraftRevision = mDocument.GetRevision();
        mSavedRevision = mDocument.GetRevision(RenderGraphSource::Saved);
        mHasCachedIdentity = true;
        mGraphs.clear();
        for (const QString& file : mDocument.GetFiles())
        {
            QJsonObject graph;
            if (file.endsWith(QStringLiteral(".lurender.json")) == true && mDocument.GetGraph(file, graph) == true)
            {
                mGraphs.insert(file, graph);
            }
        }
        mFreshness =
            mRoot.isEmpty() == true            ? RenderGraphPlanFreshness::Unavailable
            : mInputIdentity.isEmpty() == true ? RenderGraphPlanFreshness::Unverified
            : mInputIdentity == ComputeRenderGraphBuildIdentity(mDocument, selectedRoot, RenderGraphSource::Draft) &&
                    mInputIdentity == ComputeRenderGraphBuildIdentity(mDocument, selectedRoot, mSource)
                ? RenderGraphPlanFreshness::Current
                : RenderGraphPlanFreshness::Stale;
    }
    refreshControls();
    Q_EMIT Changed();
}
void RenderGraphExecutionPlan::refreshControls()
{
    const QSignalBlocker blocker(mOperations);
    const QString text = describeFreshness() + mLatestOutcome;
    mState->setText(describeFreshness());
    mState->setToolTip(text);
    mState->setVisible(IsEnabled());
    updatePageState();
    const bool isUnavailable =
        mFreshness == RenderGraphPlanFreshness::Unavailable && mOperations->topLevelItemCount() == 0;
    if (QLabel* emptyOrNull = mPage->findChild<QLabel*>(QStringLiteral("renderGraphPlanEmpty")); emptyOrNull != nullptr)
    {
        emptyOrNull->setVisible(isUnavailable);
    }
    if (QTabWidget* viewsOrNull = mPage->findChild<QTabWidget*>(QStringLiteral("renderGraphPlanViews"));
        viewsOrNull != nullptr)
    {
        viewsOrNull->setVisible(isUnavailable == false);
    }
    const QString snapshot = describeSnapshot();
    mOperations->setAccessibleDescription(snapshot);
    mAvailableOrders.clear();
    for (int32 index = 0; index < mOperations->topLevelItemCount(); ++index)
    {
        const Operation& operation = mPasses.at(index);
        const bool isAvailable = getOperationPath(operation).isEmpty() == false;
        if (isAvailable == true)
        {
            mAvailableOrders.insert(index + 1);
        }
        const QString description =
            isAvailable == true ? snapshot : snapshot + QStringLiteral(" Canvas target unavailable.");
        QTreeWidgetItem* item = mOperations->topLevelItem(index);
        item->setToolTip(0, description);
        item->setData(0, Qt::AccessibleDescriptionRole, description);
    }
    mResourceUses->SetNavigation(mAvailableOrders, snapshot);
    const QTreeWidgetItem* selectedOrNull = mOperations->currentItem();
    mReveal->setEnabled(selectedOrNull != nullptr &&
                        mAvailableOrders.contains(selectedOrNull->data(0, Qt::UserRole).toInt()) == true);
}

void RenderGraphExecutionPlan::refreshSelection()
{
    const QTreeWidgetItem* selectedOrNull = mOperations->currentItem();
    mReveal->setEnabled(selectedOrNull != nullptr &&
                        mAvailableOrders.contains(selectedOrNull->data(0, Qt::UserRole).toInt()) == true);
    mResourceUses->SetOperation(selectedOrNull == nullptr ? 0 : selectedOrNull->data(0, Qt::UserRole).toInt());
}

QString RenderGraphExecutionPlan::describeSnapshot() const
{
    const QString freshness = describeFreshness() + mLatestOutcome;
    if (mRoot.isEmpty() == true)
    {
        return freshness + QLatin1Char('.');
    }
    return QStringLiteral("%1. Accepted configuration %2 · %3 revision %4.")
        .arg(freshness,
             mContexts.value(mRoot).Configuration,
             mSource == RenderGraphSource::Saved ? QStringLiteral("saved") : QStringLiteral("draft"))
        .arg(mPlanRevision);
}

void RenderGraphExecutionPlan::updatePageState()
{
    const QString state = describeSnapshot();
    QString summary = state;
    if (mNavigationFailure.isEmpty() == false)
    {
        // Lead with the navigation failure so the cause stays visible when the row is elided.
        summary = mNavigationFailure.trimmed() + QLatin1Char(' ') + state;
    }
    const QString text =
        state + QStringLiteral(" Serial contract operations include Export/Present and folded processing. "
                               "Logical order gives no GPU timing or allocation retirement information.");
    const QString details =
        mNavigationFailure.isEmpty() == true ? text : mNavigationFailure.trimmed() + QLatin1Char(' ') + text;
    const bool hasStatus =
        mRoot.isEmpty() == false || mLatestOutcome.isEmpty() == false || mNavigationFailure.isEmpty() == false;
    mPageState->setVisible(hasStatus);
    if (mPageState->text() == summary)
    {
        return;
    }
    mPageState->setText(summary);
    mPageState->setToolTip(details.toHtmlEscaped());
    mPageState->setAccessibleDescription(details);
    if (mPage->isVisible() == true)
    {
        announceSnapshot();
    }
}

void RenderGraphExecutionPlan::announceSnapshot() const
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QAccessibleAnnouncementEvent announcement(mPageState, describeSnapshot() + mNavigationFailure);
    QAccessible::updateAccessibility(&announcement);
#endif
}

bool RenderGraphExecutionPlan::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == mPage && event->type() == QEvent::Show)
    {
        announceSnapshot();
    }
    if (watched == mOperations && IsRenderGraphPlanActivationKey(*event) == true)
    {
        const QTreeWidgetItem* itemOrNull = mOperations->currentItem();
        if (itemOrNull != nullptr)
        {
            static_cast<void>(RevealOperation(itemOrNull->data(0, Qt::UserRole).toInt()));
        }
        return true;
    }
    return QObject::eventFilter(watched, event);
}
RenderGraphPlanAnnotation RenderGraphExecutionPlan::GetNodeAnnotation(const QString& node) const
{
    RenderGraphPlanAnnotation annotation;
    const QString prefix = getCurrentPrefix();
    annotation.Label = QStringLiteral("Plan unavailable");
    annotation.Explanation = describeFreshness() + mLatestOutcome;
    if (prefix.isEmpty() == true)
    {
        annotation.Explanation += QStringLiteral(". This view has no exact caller instance in the accepted plan.");
        return annotation;
    }
    const Context context = mContexts.value(prefix);
    if (FindNode(getRecord(context), node).isEmpty() == true)
    {
        return annotation;
    }
    const bool isRetained = context.Retained.contains(node);
    annotation.HasActivity = isRetained == true || mFreshness == RenderGraphPlanFreshness::Current;
    annotation.IsPruned = isRetained == false && mFreshness == RenderGraphPlanFreshness::Current;
    const QString owner = prefix + QLatin1Char('/') + node;
    for (int32 index = 0; index < mPasses.size(); ++index)
    {
        if (mPasses.at(index).Identity == owner ||
            mPasses.at(index).Identity.startsWith(owner + QLatin1Char('/')) == true)
        {
            annotation.Orders.append(index + 1);
        }
    }
    annotation.Label = annotation.Orders.isEmpty() == false ? FormatOrders(annotation.Orders)
                       : isRetained == true                 ? QStringLiteral("Active value")
                       : annotation.IsPruned == true        ? QStringLiteral("Pruned")
                                                            : QStringLiteral("Unknown");
    if (mFreshness != RenderGraphPlanFreshness::Current)
    {
        annotation.Label += mFreshness == RenderGraphPlanFreshness::Stale ? QStringLiteral(" · stale")
                                                                          : QStringLiteral(" · unverified");
    }
    annotation.Explanation += QStringLiteral(" · %1. %2").arg(owner, annotation.Label);
    return annotation;
}
RenderGraphPlanAnnotation RenderGraphExecutionPlan::GetStageAnnotation(const QStringList& nodes) const
{
    RenderGraphPlanAnnotation result;
    QSet<int32> orders;
    int32 pruned = 0;
    int32 known = 0;
    for (const QString& node : nodes)
    {
        const RenderGraphPlanAnnotation annotation = GetNodeAnnotation(node);
        for (const int32 order : annotation.Orders)
        {
            orders.insert(order);
        }
        pruned += annotation.IsPruned == true ? 1 : 0;
        known += annotation.HasActivity == true ? 1 : 0;
    }
    for (int32 index = 0; index < mPasses.size(); ++index)
    {
        if (orders.contains(index + 1) == true)
        {
            result.Orders.append(index + 1);
        }
    }
    result.HasActivity = nodes.isEmpty() == false && known == nodes.size();
    result.IsPruned = nodes.isEmpty() == false && pruned == nodes.size();
    result.Label = getCurrentPrefix().isEmpty() == true ? QStringLiteral("Plan unavailable")
                                                        : QStringLiteral("%1 passes").arg(orders.size()) +
                                                              (mFreshness == RenderGraphPlanFreshness::Current
                                                                   ? QStringLiteral(" · %1 pruned").arg(pruned)
                                                                   : QStringLiteral(" · pruning unknown"));
    if (result.Orders.isEmpty() == false)
    {
        result.Label += QStringLiteral(" · ") + FormatOrders(result.Orders);
    }
    if (mFreshness != RenderGraphPlanFreshness::Current && getCurrentPrefix().isEmpty() == false)
    {
        result.Label += mFreshness == RenderGraphPlanFreshness::Stale ? QStringLiteral(" · stale")
                                                                      : QStringLiteral(" · unverified");
    }
    result.Explanation = describeFreshness() + mLatestOutcome + QStringLiteral(". ") + result.Label;
    return result;
}
bool RenderGraphExecutionPlan::RevealOperation(int32 order)
{
    if (order <= 0 || order > mPasses.size())
    {
        return false;
    }
    const Operation operation = mPasses.at(order - 1);
    const QVector<RenderGraphHistoryLocation> path = getOperationPath(operation);
    const bool hasRevealed = path.isEmpty() == false && mCanvas.GetHistory().VisitNodePath(path, operation.Node);
    mNavigationFailure =
        hasRevealed == true
            ? QString()
            : QStringLiteral(" Plan target unavailable. Its source node or exact caller binding changed. "
                             "Validate the current graph to update the plan.");
    updatePageState();
    return hasRevealed;
}
} // namespace ludus::editor
