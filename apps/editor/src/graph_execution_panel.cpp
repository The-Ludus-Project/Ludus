#include "internal/graph_execution_panel.h"

#include "internal/renderer_workspace.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QGridLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTreeWidget>

namespace ludus::editor
{
namespace
{
constexpr int DETAIL_COLUMN = 3;
constexpr int MINIMUM_PLAN_HEIGHT = 216;
constexpr int MAX_REPLAY_BYTES = 2 * 1024 * 1024;

QStringList SplitValues(const QString& values)
{
    QStringList result;
    for (const QString& value : values.split(QLatin1Char(',')))
    {
        result.append(value.trimmed());
    }
    return result;
}

QString GetOwner(const QJsonArray& allowed, const QJsonObject& row)
{
    return allowed.at(row.value(QStringLiteral("owner")).toInt()).toString();
}
} // namespace

GraphExecutionPanel::GraphExecutionPanel(RendererWorkspace& inoutWorkspace, QWidget& inoutParent)
    : QWidget(&inoutParent), mWorkspace(inoutWorkspace)
{
    setObjectName(QStringLiteral("graphExecution"));
    QGridLayout* layout = new QGridLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    mPlacement = new QComboBox(this);
    mPlacement->setObjectName(QStringLiteral("graphPlacement"));
    mPlacement->addItem(QStringLiteral("Single device"), QStringLiteral("single"));
    mPlacement->addItem(QStringLiteral("Explicit"), QStringLiteral("explicit"));
    mPlacement->addItem(QStringLiteral("Automatic"), QStringLiteral("automatic"));
    mSchedule = new QComboBox(this);
    mSchedule->setObjectName(QStringLiteral("graphSchedule"));
    mSchedule->addItem(QStringLiteral("Serial"), QStringLiteral("serial"));
    mSchedule->addItem(QStringLiteral("Concurrent"), QStringLiteral("concurrent"));
    mAllowed = new QLineEdit(QStringLiteral("cpu"), this);
    mAllowed->setObjectName(QStringLiteral("graphAllowed"));
    mAllowed->setPlaceholderText(QStringLiteral("cpu, gpu:0, gpu:1"));
    mPins = new QLineEdit(this);
    mPins->setObjectName(QStringLiteral("graphPins"));
    mPins->setPlaceholderText(QStringLiteral("Main/output=gpu:0, group:Main/trace=cpu"));
    mStatus = new QLabel(this);
    mStatus->setObjectName(QStringLiteral("graphPlanStatus"));
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setWordWrap(true);
    mPlan = new QTreeWidget(this);
    mPlan->setObjectName(QStringLiteral("graphAssignment"));
    mPlan->setHeaderLabels({QStringLiteral("Pass or resource"),
                            QStringLiteral("Executor"),
                            QStringLiteral("Reason or route"),
                            QStringLiteral("Waits or bytes")});
    mPlan->setMinimumHeight(MINIMUM_PLAN_HEIGHT);
    mPlan->setAlternatingRowColors(true);
    mPlan->setRootIsDecorated(false);
    mPlan->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    QPushButton* validate = new QPushButton(QStringLiteral("Validate only…"), this);
    validate->setObjectName(QStringLiteral("graphValidate"));
    mCopy = new QPushButton(QStringLiteral("Copy plan"), this);
    mCopy->setObjectName(QStringLiteral("graphCopyPlan"));
    mCopy->setEnabled(false);
    QPushButton* paste = new QPushButton(QStringLiteral("Replay from clipboard"), this);
    paste->setObjectName(QStringLiteral("graphReplay"));
    layout->addWidget(new QLabel(QStringLiteral("Placement"), this), 0, 0);
    layout->addWidget(mPlacement, 0, 1);
    layout->addWidget(new QLabel(QStringLiteral("Schedule"), this), 0, 2);
    layout->addWidget(mSchedule, 0, DETAIL_COLUMN);
    layout->addWidget(new QLabel(QStringLiteral("Allowed"), this), 1, 0);
    layout->addWidget(mAllowed, 1, 1, 1, -1);
    layout->addWidget(new QLabel(QStringLiteral("Pins"), this), 2, 0);
    layout->addWidget(mPins, 2, 1, 1, -1);
    QHBoxLayout* buttons = new QHBoxLayout;
    buttons->addWidget(validate);
    buttons->addWidget(mCopy);
    buttons->addWidget(paste);
    buttons->addStretch();
    layout->addLayout(buttons, layout->rowCount(), 0, 1, -1);
    layout->addWidget(mStatus, layout->rowCount(), 0, 1, -1);
    layout->addWidget(mPlan, layout->rowCount(), 0, 1, -1);
    connect(mPlacement, &QComboBox::currentIndexChanged, this, &GraphExecutionPanel::updateRequest);
    connect(mSchedule, &QComboBox::currentIndexChanged, this, &GraphExecutionPanel::updateRequest);
    connect(mAllowed, &QLineEdit::textChanged, this, &GraphExecutionPanel::updateRequest);
    connect(mPins, &QLineEdit::textChanged, this, &GraphExecutionPanel::updateRequest);
    connect(validate, &QPushButton::clicked, this, &GraphExecutionPanel::ValidateRequested);
    connect(mCopy, &QPushButton::clicked, this, [this]() {
        QApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(mReport).toJson(QJsonDocument::Compact)));
        mStatus->setText(
            QStringLiteral("Last validated plan copied. Use as execution.json or replay from the clipboard."));
    });
    connect(paste, &QPushButton::clicked, this, &GraphExecutionPanel::replay);
    connect(&mWorkspace, &RendererWorkspace::CapturePlanReady, this, &GraphExecutionPanel::display);
    mStatus->setText(QStringLiteral("Host shaders run on cpu. Add gpu:N catalog entries for offscreen exports."));
}

void GraphExecutionPanel::SetRunning(bool isRunning)
{
    setEnabled(isRunning == false);
}

void GraphExecutionPanel::updateRequest()
{
    QJsonArray pins;
    if (mPins->text().trimmed().isEmpty() == false)
    {
        const QString group = QStringLiteral("group:");
        for (const QString& entry : SplitValues(mPins->text()))
        {
            const qsizetype split = entry.lastIndexOf(QLatin1Char('='));
            const bool isGroup = entry.startsWith(group);
            const QString name = entry.left(split).mid(isGroup == true ? group.size() : 0).trimmed();
            const QString owner = split < 0 ? QString{} : entry.mid(split + 1).trimmed();
            pins.append(QJsonObject{{isGroup == true ? QStringLiteral("group") : QStringLiteral("pass"), name},
                                    {QStringLiteral("executor"), owner}});
        }
    }
    mWorkspace.SetCaptureExecution(
        {{QStringLiteral("placement"), mPlacement->currentData().toString()},
         {QStringLiteral("schedule"), mSchedule->currentData().toString()},
         {QStringLiteral("allowed"), QJsonArray::fromStringList(SplitValues(mAllowed->text()))},
         {QStringLiteral("pins"), pins}});
    mStatus->setText(
        QStringLiteral("Applies to CPU steps and Reference CPU captures. Validate to refresh the last plan."));
}

void GraphExecutionPanel::replay()
{
    const QByteArray bytes = QApplication::clipboard()->text().toUtf8();
    const QJsonObject report =
        bytes.size() <= MAX_REPLAY_BYTES ? QJsonDocument::fromJson(bytes).object() : QJsonObject{};
    const QJsonArray allowed = report.value(QStringLiteral("allowed")).toArray();
    const QJsonArray passes = report.value(QStringLiteral("passes")).toArray();
    if (report.value(QStringLiteral("digest")).isArray() == false || allowed.isEmpty() == true ||
        passes.isEmpty() == true)
    {
        mStatus->setText(
            QStringLiteral("Copy a complete execution.json report first. The current settings are unchanged."));
        return;
    }
    QStringList pins;
    for (const QJsonValue& value : passes)
    {
        const QJsonObject row = value.toObject();
        pins.append(row.value(QStringLiteral("pass")).toString() + QLatin1Char('=') + GetOwner(allowed, row));
    }
    mPlacement->setCurrentIndex(mPlacement->findData(QStringLiteral("explicit")));
    mSchedule->setCurrentIndex(mSchedule->findData(report.value(QStringLiteral("schedule")).toString()));
    mAllowed->setText(report.value(QStringLiteral("allowed")).toVariant().toStringList().join(QStringLiteral(", ")));
    mPins->setText(pins.join(QStringLiteral(", ")));
    mWorkspace.SetCaptureExecution(report);
    mStatus->setText(
        QStringLiteral("Frozen assignment loaded. Validate to check targets. Editing any field leaves replay."));
}

void GraphExecutionPanel::display(const QJsonObject& report)
{
    mReport = report;
    mCopy->setEnabled(true);
    mPlan->clear();
    const QJsonArray allowed = report.value(QStringLiteral("allowed")).toArray();
    const QJsonArray passes = report.value(QStringLiteral("passes")).toArray();
    for (const QJsonValue& value : passes)
    {
        const QJsonObject row = value.toObject();
        QStringList waits;
        const QJsonArray dependencies = row.value(QStringLiteral("waits")).toArray();
        for (const QJsonValue& dependency : dependencies)
        {
            waits.append(passes.at(dependency.toInt()).toObject().value(QStringLiteral("pass")).toString());
        }
        new QTreeWidgetItem(mPlan,
                            {row.value(QStringLiteral("pass")).toString(),
                             GetOwner(allowed, row),
                             row.value(QStringLiteral("reason")).toString(),
                             waits.join(QStringLiteral(", "))});
    }
    const QJsonArray copies = report.value(QStringLiteral("copies")).toArray();
    for (const QJsonValue& value : copies)
    {
        const QJsonObject row = value.toObject();
        const QString resource = QStringLiteral("%1 · v%2")
                                     .arg(row.value(QStringLiteral("resource")).toString())
                                     .arg(row.value(QStringLiteral("version")).toInteger());
        QString route = row.value(QStringLiteral("route")).toString();
        if (row.contains(QStringLiteral("source")) == true)
        {
            route += QStringLiteral(" from ") +
                     GetOwner(allowed, copies.at(row.value(QStringLiteral("source")).toInt()).toObject());
        }
        new QTreeWidgetItem(mPlan,
                            {resource,
                             GetOwner(allowed, row),
                             route,
                             QStringLiteral("%1 B").arg(row.value(QStringLiteral("bytes")).toInteger())});
    }
    QString status = QStringLiteral("%1 · %2 · %3 passes · %4 B staging")
                         .arg(report.value(QStringLiteral("configuration")).toString(),
                              report.value(QStringLiteral("schedule")).toString())
                         .arg(passes.size())
                         .arg(report.value(QStringLiteral("staging_bytes")).toInteger());
    if (report.contains(QStringLiteral("automatic")) == true)
    {
        status +=
            QStringLiteral(" · %1 missing costs")
                .arg(report.value(QStringLiteral("automatic")).toObject().value(QStringLiteral("missing")).toInteger());
    }
    mStatus->setText(status);
}
} // namespace ludus::editor
