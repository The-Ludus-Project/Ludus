#include "internal/render_graph_plan_resource_uses.h"
#include "render_graph_plan_policy.h"

#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSplitter>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
QString DescribeAccess(const QJsonObject& use)
{
    QStringList access;
    if (use.contains(QStringLiteral("read")) == true)
    {
        access.append(QStringLiteral("Reads @%1").arg(use.value(QStringLiteral("read")).toInt()));
    }
    if (use.contains(QStringLiteral("write")) == true)
    {
        access.append(QStringLiteral("Writes @%1%2")
                          .arg(use.value(QStringLiteral("write")).toInt())
                          .arg(use.value(QStringLiteral("defined")).toBool() == true ? QString()
                                                                                     : QStringLiteral(" (undefined)")));
    }
    return access.join(QStringLiteral(", "));
}

QString DescribeOperation(const QJsonArray& operations, int32 order)
{
    const QJsonObject operation = operations.at(order - 1).toObject();
    return QStringLiteral("#%1 %2 %3 [%4#%5]")
        .arg(order)
        .arg(operation.value(QStringLiteral("kind")).toString(),
             operation.value(QStringLiteral("id")).toString(),
             operation.value(QStringLiteral("source")).toString(),
             operation.value(QStringLiteral("asset_configuration")).toString());
}

bool IsSupportedUse(const QJsonObject& use, int32 operationCount, int32 previousIndex)
{
    const int32 index = use.value(QStringLiteral("operation")).toInt(-1);
    const QJsonValue read = use.value(QStringLiteral("read"));
    const QJsonValue write = use.value(QStringLiteral("write"));
    return index >= 0 && index >= previousIndex && index < operationCount &&
           (read.isUndefined() == false || write.isUndefined() == false) &&
           (read.isUndefined() == true || read.toInt(-1) >= 0) &&
           (write.isUndefined() == true || (write.toInt(-1) >= 0 && use.value(QStringLiteral("defined")).isBool()));
}

bool IsSupportedSummary(const QJsonArray& rows,
                        const QJsonObject& resources,
                        int32 operationCount,
                        const QJsonArray& planRoots)
{
    if (rows.size() != resources.size() || rows.size() > plan_policy::MAX_EXPANDED_NODES)
    {
        return false;
    }
    QSet<QString> seenResources;
    QHash<QString, QJsonObject> roots;
    for (const QJsonValueConstRef value : planRoots)
    {
        const QJsonObject root = value.toObject();
        const QString identity = root.value(QStringLiteral("id")).toString();
        if (identity.isEmpty() == true || roots.contains(identity) == true)
        {
            return false;
        }
        roots.insert(identity, root);
    }
    for (const QJsonValueConstRef value : rows)
    {
        const QJsonObject row = value.toObject();
        const QString resource = row.value(QStringLiteral("resource")).toString();
        const QString type = row.value(QStringLiteral("type")).toString();
        if (resource.isEmpty() == true || seenResources.contains(resource) == true || type.isEmpty() == true ||
            type != resources.value(resource).toObject().value(QStringLiteral("type")).toString() ||
            row.value(QStringLiteral("uses")).isArray() == false ||
            row.value(QStringLiteral("roots")).isArray() == false)
        {
            return false;
        }
        seenResources.insert(resource);
        int32 previousIndex = -1;
        for (const QJsonValueConstRef use : row.value(QStringLiteral("uses")).toArray())
        {
            const QJsonObject record = use.toObject();
            if (IsSupportedUse(record, operationCount, previousIndex) == false)
            {
                return false;
            }
            previousIndex = record.value(QStringLiteral("operation")).toInt();
        }
        for (const QJsonValueConstRef root : row.value(QStringLiteral("roots")).toArray())
        {
            const QJsonObject record = root.toObject();
            const QString identity = record.value(QStringLiteral("id")).toString();
            const QString kind = record.value(QStringLiteral("kind")).toString();
            const int32 version = record.value(QStringLiteral("version")).toInt(-1);
            const QJsonObject expected = roots.take(identity);
            if (version < 0 || (kind != QStringLiteral("Export") && kind != QStringLiteral("Present")) ||
                expected.value(QStringLiteral("kind")).toString() != kind ||
                expected.value(QStringLiteral("resource")).toString() != resource ||
                expected.value(QStringLiteral("version")).toInt(-1) != version)
            {
                return false;
            }
        }
    }
    return roots.isEmpty();
}

QString DescribeRootWithoutOperation()
{
    return QStringLiteral("This root has no authored operation to reveal.");
}

QString DescribeUnavailable()
{
    return QStringLiteral("Canvas target unavailable. Its source node or exact caller binding changed. "
                          "Validate the current graph to update the plan.");
}
} // namespace

bool IsRenderGraphPlanActivationKey(const QEvent& event)
{
    if (event.type() != QEvent::KeyPress)
    {
        return false;
    }
    const QKeyEvent& key = static_cast<const QKeyEvent&>(event);
    return (key.key() == Qt::Key_Return || key.key() == Qt::Key_Enter) &&
           (key.modifiers() == Qt::NoModifier || key.modifiers() == Qt::KeypadModifier);
}

RenderGraphPlanResourceUses::RenderGraphPlanResourceUses(QWidget& inoutParent)
    : QWidget(&inoutParent), mResources(new QListWidget(this)), mUses(new QListWidget(this)),
      mOperationUses(new QListWidget(&inoutParent)), mSummary(new QLabel(this)), mSelection(new QLabel(this)),
      mFirstUse(new QPushButton(QStringLiteral("Reveal First Use"), this)),
      mLastUse(new QPushButton(QStringLiteral("Reveal Last Use"), this)),
      mReveal(new QPushButton(QStringLiteral("Reveal on Canvas"), this)),
      mWriter(new QPushButton(QStringLiteral("Go to Writer"), this))
{
    mResources->installEventFilter(this);
    mUses->installEventFilter(this);
    mOperationUses->installEventFilter(this);
    mResources->setObjectName(QStringLiteral("renderGraphPlanResources"));
    mResources->setAccessibleName(QStringLiteral("Qualified resources in the accepted plan"));
    mResources->setToolTip(QStringLiteral("Press Enter on a resource to move to its uses and roots."));
    // Thanks to The Qt Company, Qt 6.12 accessible item views:
    // https://github.com/qt/qtbase/blob/v6.12.0/src/widgets/accessible/itemviews.cpp
    // Qt's accessible tree selection uses model row numbers for nested items.
    // Use linked single-level lists so selecting a use exposes that exact row.
    mUses->setObjectName(QStringLiteral("renderGraphPlanResourceUses"));
    mUses->setAccessibleName(QStringLiteral("Declared uses and roots of the selected resource"));
    mOperationUses->setObjectName(QStringLiteral("renderGraphPlanOperationUses"));
    mOperationUses->setAccessibleName(QStringLiteral("Declared resources for the selected operation"));
    mOperationUses->setToolTip(QStringLiteral("Press Enter on a read, write or root to inspect that resource."));
    for (QListWidget* list : {mResources, mUses, mOperationUses})
    {
        list->setTextElideMode(Qt::ElideNone);
    }
    mSummary->setObjectName(QStringLiteral("renderGraphPlanResourceSummary"));
    mSummary->setWordWrap(true);
    mSelection->setObjectName(QStringLiteral("renderGraphPlanResourceSelection"));
    mSelection->setWordWrap(true);
    mSelection->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mSelection->setTextFormat(Qt::PlainText);
    mSelection->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mReveal->setObjectName(QStringLiteral("renderGraphRevealResourceUse"));
    mWriter->setObjectName(QStringLiteral("renderGraphResourceWriter"));
    QHBoxLayout* actions = new QHBoxLayout();
    actions->addWidget(mFirstUse);
    actions->addWidget(mLastUse);
    actions->addWidget(mReveal);
    actions->addWidget(mWriter);
    actions->addStretch();
    QSplitter* split = new QSplitter(Qt::Vertical, this);
    split->addWidget(mResources);
    split->addWidget(mUses);
    split->setChildrenCollapsible(false);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addWidget(mSummary);
    layout->addWidget(split, 1);
    layout->addWidget(mSelection);
    layout->addLayout(actions);

    connect(mResources, &QListWidget::currentRowChanged, this, [this]() { refreshUses(); });
    connect(mResources, &QListWidget::itemActivated, this, [this]() { selectUse(mUses->currentRow()); });
    connect(mUses, &QListWidget::currentRowChanged, this, [this]() { refreshSelection(); });
    connect(mUses, &QListWidget::itemActivated, mReveal, &QPushButton::click);
    connect(mFirstUse, &QPushButton::clicked, this, [this]() {
        const Resource* resourceOrNull = getResourceOrNull();
        if (resourceOrNull != nullptr)
        {
            requestReveal(resourceOrNull->First);
        }
    });
    connect(mLastUse, &QPushButton::clicked, this, [this]() {
        const Resource* resourceOrNull = getResourceOrNull();
        if (resourceOrNull != nullptr)
        {
            requestReveal(resourceOrNull->Last);
        }
    });
    connect(mReveal, &QPushButton::clicked, this, [this]() {
        const Use* useOrNull = getUseOrNull();
        if (useOrNull != nullptr)
        {
            requestReveal(useOrNull->Order);
        }
    });
    connect(mWriter, &QPushButton::clicked, this, [this]() {
        const Use* useOrNull = getUseOrNull();
        if (useOrNull != nullptr)
        {
            selectUse(useOrNull->Writer);
        }
    });
    connect(mOperationUses, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        openOperationUse(mOperationUses->row(item));
    });
}

bool RenderGraphPlanResourceUses::eventFilter(QObject* watched, QEvent* event)
{
    if (IsRenderGraphPlanActivationKey(*event) == true)
    {
        if (watched == mResources)
        {
            selectUse(mUses->currentRow());
            return true;
        }
        if (watched == mUses)
        {
            mReveal->click();
            return true;
        }
        if (watched == mOperationUses)
        {
            openOperationUse(mOperationUses->currentRow());
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

QWidget* RenderGraphPlanResourceUses::GetOperationUses() const noexcept
{
    return mOperationUses;
}

void RenderGraphPlanResourceUses::SetPlan(const QJsonObject& plan, const QJsonObject& payload, bool hasSinglePlan)
{
    const QSignalBlocker blockRows(mResources);
    mUsesByOperation.clear();
    mRows.clear();
    mResources->clear();
    mAvailableOrders.clear();
    mSnapshot.clear();
    mUnavailable = plan.isEmpty() == true ? QStringLiteral("Validate the graph to inspect logical resource uses.")
                   : hasSinglePlan == true && payload.value(QStringLiteral("resource_uses_omitted")).toBool() == true
                       ? QStringLiteral("Logical resource uses exceeded the Editor response budget. "
                                        "Use the CLI dump with --resource-uses for the full report.")
                       : QStringLiteral("This plan has no supported resource-use report. "
                                        "Validate with current tooling to inspect logical resource uses.");
    const QJsonValue summary = hasSinglePlan == true ? payload.value(QStringLiteral("resource_uses")) : QJsonValue();
    const QJsonArray operations = plan.value(QStringLiteral("passes")).toArray();
    const QJsonArray rows = summary.toArray();
    if (summary.isArray() == true && IsSupportedSummary(rows,
                                                        plan.value(QStringLiteral("resources")).toObject(),
                                                        static_cast<int32>(operations.size()),
                                                        plan.value(QStringLiteral("roots")).toArray()) == true)
    {
        mUnavailable.clear();
        QHash<QString, int32> orders;
        for (int32 index = 0; index < operations.size(); ++index)
        {
            orders.insert(operations.at(index).toObject().value(QStringLiteral("id")).toString(), index + 1);
        }
        for (const QJsonValueConstRef value : rows)
        {
            const QJsonObject row = value.toObject();
            const QString identity = row.value(QStringLiteral("resource")).toString();
            const QString type = row.value(QStringLiteral("type")).toString();
            const QJsonArray uses = row.value(QStringLiteral("uses")).toArray();
            const QJsonArray roots = row.value(QStringLiteral("roots")).toArray();
            Resource resource;
            const int32 resourceIndex = static_cast<int32>(mRows.size());
            if (uses.isEmpty() == false)
            {
                resource.First = uses.first().toObject().value(QStringLiteral("operation")).toInt() + 1;
                resource.Last = uses.last().toObject().value(QStringLiteral("operation")).toInt() + 1;
            }
            const QString span = resource.First == 0
                                     ? QStringLiteral("No pass use")
                                     : QStringLiteral("First #%1, last #%2").arg(resource.First).arg(resource.Last);
            resource.Label = QStringLiteral("%1 [%2] · %3 · Pass uses (%4), roots (%5)")
                                 .arg(identity, type, span)
                                 .arg(uses.size())
                                 .arg(roots.size());
            QHash<int32, int32> writers;
            for (const QJsonValueConstRef entry : uses)
            {
                const QJsonObject record = entry.toObject();
                const int32 order = record.value(QStringLiteral("operation")).toInt() + 1;
                const QString access = DescribeAccess(record);
                const int32 readVersion = record.value(QStringLiteral("read")).toInt(-1);
                const int32 writeVersion = record.value(QStringLiteral("write")).toInt(-1);
                const int32 useIndex = static_cast<int32>(resource.Uses.size());
                resource.Uses.append(
                    {QStringLiteral("%1 %2 · %3").arg(access, identity, DescribeOperation(operations, order)),
                     QStringLiteral("%1 %2 [%3]").arg(access, identity, type),
                     order,
                     writers.value(readVersion, -1)});
                mUsesByOperation[order].append({resourceIndex, useIndex});
                if (writeVersion >= 0)
                {
                    writers.insert(writeVersion, useIndex);
                }
            }
            for (const QJsonValueConstRef entry : roots)
            {
                const QJsonObject root = entry.toObject();
                const QString rootIdentity = root.value(QStringLiteral("id")).toString();
                const int32 order = orders.value(rootIdentity);
                const int32 version = root.value(QStringLiteral("version")).toInt();
                const QString relationship = QStringLiteral("%1 root reads %2@%3")
                                                 .arg(root.value(QStringLiteral("kind")).toString(), identity)
                                                 .arg(version);
                const QString target = order == 0 ? rootIdentity : DescribeOperation(operations, order);
                if (order > 0)
                {
                    mUsesByOperation[order].append({resourceIndex, static_cast<int32>(resource.Uses.size())});
                }
                resource.Uses.append(
                    {relationship + QStringLiteral(" · ") + target, relationship, order, writers.value(version, -1)});
            }
            mResources->addItem(resource.Label);
            mRows.append(resource);
        }
    }
    SetOperation(0);
    refreshUses();
}

void RenderGraphPlanResourceUses::SetOperation(int32 order)
{
    mOperationUses->clear();
    mOperationLinks = mUsesByOperation.value(order);
    if (mUnavailable.isEmpty() == false)
    {
        mOperationUses->addItem(mUnavailable);
        return;
    }
    for (const Link& link : mOperationLinks)
    {
        mOperationUses->addItem(mRows.at(link.ResourceIndex).Uses.at(link.UseIndex).Relationship);
    }
    if (mOperationLinks.isEmpty() == true)
    {
        mOperationUses->addItem(order == 0
                                    ? QStringLiteral("Select an operation to inspect its reads, writes and roots.")
                                    : QStringLiteral("This operation has no declared resource uses or roots."));
    }
}

void RenderGraphPlanResourceUses::SetNavigation(const QSet<int32>& availableOrders, const QString& snapshot)
{
    if (mSnapshot != snapshot || mAvailableOrders != availableOrders)
    {
        mSnapshot = snapshot;
        mAvailableOrders = availableOrders;
        for (int32 index = 0; index < mResources->count(); ++index)
        {
            mResources->item(index)->setData(Qt::AccessibleDescriptionRole, snapshot);
        }
        mResources->setAccessibleDescription(snapshot);
        mUses->setAccessibleDescription(snapshot);
        mOperationUses->setAccessibleDescription(snapshot);
        refreshUseDescriptions();
    }
    mSummary->setText(mUnavailable.isEmpty() == false ? mUnavailable
                      : mRows.isEmpty() == true
                          ? QStringLiteral("This plan declares no resource uses.")
                          : QStringLiteral("Spans show first and last declared pass uses in logical plan order. "
                                           "Select a resource to list its uses and roots."));
    refreshSelection();
}

RenderGraphPlanResourceUses::Resource* RenderGraphPlanResourceUses::getResourceOrNull()
{
    const int32 row = mResources->currentRow();
    return row < 0 ? nullptr : &mRows[row];
}

const RenderGraphPlanResourceUses::Use* RenderGraphPlanResourceUses::getUseOrNull() const
{
    const int32 resource = mResources->currentRow();
    const int32 use = mUses->currentRow();
    return resource < 0 || use < 0 ? nullptr : &mRows.at(resource).Uses.at(use);
}

void RenderGraphPlanResourceUses::refreshUses()
{
    const QSignalBlocker blocker(mUses);
    mUses->clear();
    const Resource* resourceOrNull = getResourceOrNull();
    if (resourceOrNull != nullptr)
    {
        for (const Use& use : resourceOrNull->Uses)
        {
            mUses->addItem(use.Label);
        }
        mUses->setCurrentRow(resourceOrNull->SelectedUse);
    }
    refreshUseDescriptions();
    refreshSelection();
}

void RenderGraphPlanResourceUses::refreshUseDescriptions()
{
    const Resource* resourceOrNull = getResourceOrNull();
    if (resourceOrNull == nullptr)
    {
        return;
    }
    for (int32 index = 0; index < mUses->count(); ++index)
    {
        const int32 order = resourceOrNull->Uses.at(index).Order;
        QString description = mSnapshot;
        if (order == 0)
        {
            description += QLatin1Char(' ') + DescribeRootWithoutOperation();
        }
        else if (mAvailableOrders.contains(order) == false)
        {
            description += QLatin1Char(' ') + DescribeUnavailable();
        }
        mUses->item(index)->setData(Qt::AccessibleDescriptionRole, description);
    }
}

void RenderGraphPlanResourceUses::openOperationUse(int32 row)
{
    if (row >= 0 && row < mOperationLinks.size())
    {
        const Link link = mOperationLinks.at(row);
        Q_EMIT ResourceSelected();
        mResources->setCurrentRow(link.ResourceIndex);
        selectUse(link.UseIndex);
    }
}

void RenderGraphPlanResourceUses::selectUse(int32 row)
{
    if (mUses->count() > 0)
    {
        mUses->setCurrentRow(qMax(0, row));
        mUses->setFocus();
    }
}

void RenderGraphPlanResourceUses::requestReveal(int32 order)
{
    if (order > 0 && mAvailableOrders.contains(order) == true)
    {
        Q_EMIT RevealRequested(order);
    }
}

void RenderGraphPlanResourceUses::refreshSelection()
{
    Resource* resourceOrNull = getResourceOrNull();
    const Use* useOrNull = getUseOrNull();
    const int32 first = resourceOrNull == nullptr ? 0 : resourceOrNull->First;
    const int32 last = resourceOrNull == nullptr ? 0 : resourceOrNull->Last;
    const int32 order = useOrNull == nullptr ? 0 : useOrNull->Order;
    const int32 writer = useOrNull == nullptr ? -1 : useOrNull->Writer;
    mFirstUse->setEnabled(first > 0 && mAvailableOrders.contains(first) == true);
    mLastUse->setEnabled(last > 0 && mAvailableOrders.contains(last) == true);
    mReveal->setEnabled(order > 0 && mAvailableOrders.contains(order) == true);
    mWriter->setEnabled(writer >= 0);
    mFirstUse->setAccessibleDescription(first == 0 ? QString() : QStringLiteral("Operation #%1").arg(first));
    mLastUse->setAccessibleDescription(last == 0 ? QString() : QStringLiteral("Operation #%1").arg(last));
    if (resourceOrNull == nullptr)
    {
        mSelection->clear();
        mSelection->hide();
        return;
    }
    resourceOrNull->SelectedUse = mUses->currentRow();
    mWriter->setAccessibleDescription(writer < 0 ? QString() : resourceOrNull->Uses.at(writer).Label);
    QString detail = useOrNull == nullptr ? resourceOrNull->Label : useOrNull->Label;
    if (useOrNull != nullptr && order == 0)
    {
        detail += QLatin1Char('\n') + DescribeRootWithoutOperation();
    }
    else if ((order > 0 && mReveal->isEnabled() == false) ||
             (useOrNull == nullptr && first > 0 && (mFirstUse->isEnabled() == false || mLastUse->isEnabled() == false)))
    {
        detail += QLatin1Char('\n') + DescribeUnavailable();
    }
    mSelection->setText(detail);
    mSelection->show();
}
} // namespace ludus::editor
