#include "internal/render_logic_panel.h"

#include "design_tokens.h"
#include "internal/action_strip.h"
#include "internal/render_logic_sources.h"
#include "internal/render_result_baselines.h"
#include "internal/render_script_panel.h"

#include <QApplication>
#include <QDrag>
#include <QDragEnterEvent>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Below this width the lists and the details take turns.
constexpr int32 NARROW_WIDTH = 760;
constexpr int32 LIST_WIDTH = 520;
constexpr int32 DETAIL_WIDTH = 420;
constexpr int32 LOG_HEIGHT = 140;
constexpr int32 LATENCY_DIGITS = 2;
constexpr int32 ID_ROLE = Qt::UserRole;
const QString EVENT_MIME = QStringLiteral("application/x-ludus-render-event");

enum VariableColumn : int32
{
    NameColumn,
    ScopeColumn,
    ValueColumn,
    VariableStateColumn,
    VariableColumnCount,
};
enum EventColumn : int32
{
    EventNameColumn,
    TriggerColumn,
    ResultColumn,
    EventStateColumn,
    EventColumnCount,
};
enum Page : int32
{
    VariablesPage,
    EventsPage,
    DetailsPage,
};

[[nodiscard]] QPushButton* MakeButton(const QString& text, const QString& name, QWidget& inoutParent)
{
    QPushButton* button = new QPushButton(text, &inoutParent);
    button->setObjectName(name);
    button->setProperty("visualRole", QStringLiteral("secondary"));
    return button;
}

[[nodiscard]] QLabel* MakeText(const QString& name, QWidget& inoutParent)
{
    QLabel* label = new QLabel(&inoutParent);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}

void ShowText(QLabel& inoutLabel, const QString& text)
{
    inoutLabel.setText(text);
    inoutLabel.setVisible(text.isEmpty() == false);
}

[[nodiscard]] QString JoinTitles(const QStringList& ids, const QVector<RenderVariable>& variables)
{
    QStringList titles;
    for (const QString& id : ids)
    {
        QString title = id;
        for (const RenderVariable& variable : variables)
        {
            title = variable.Id == id ? variable.Name : title;
        }
        titles.append(title);
    }
    return titles.join(QStringLiteral(", "));
}

/// Match the rows of a list to a count without losing the current one.
void ResizeRows(QTreeWidget& inoutTree, qsizetype count)
{
    while (inoutTree.topLevelItemCount() > count)
    {
        delete inoutTree.takeTopLevelItem(inoutTree.topLevelItemCount() - 1);
    }
    while (inoutTree.topLevelItemCount() < count)
    {
        inoutTree.addTopLevelItem(new QTreeWidgetItem);
    }
}
} // namespace

QString GetRenderVariableMimeType()
{
    return QStringLiteral("application/x-ludus-render-variable");
}

QString ReadRenderVariableDrag(const QMimeData& data)
{
    return QString::fromUtf8(data.data(GetRenderVariableMimeType()));
}

RenderLogicTree::RenderLogicTree(bool isEvents, QWidget* parentOrNull) : QTreeWidget(parentOrNull), mIsEvents(isEvents)
{
    setRootIsDecorated(false);
    setDragEnabled(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDragDropMode(QAbstractItemView::DragDrop);
    setContextMenuPolicy(Qt::CustomContextMenu);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    header()->setStretchLastSection(true);
}

QString RenderLogicTree::GetSelected() const
{
    const QTreeWidgetItem* itemOrNull = currentItem();
    return itemOrNull == nullptr ? QString() : itemOrNull->data(0, ID_ROLE).toString();
}

void RenderLogicTree::Select(const QString& id)
{
    for (int32 index = 0; index < topLevelItemCount(); ++index)
    {
        if (topLevelItem(index)->data(0, ID_ROLE).toString() == id)
        {
            setCurrentItem(topLevelItem(index));
            return;
        }
    }
    setCurrentItem(nullptr);
    clearSelection();
}

QStringList RenderLogicTree::mimeTypes() const
{
    return {mIsEvents == true ? EVENT_MIME : GetRenderVariableMimeType()};
}

QMimeData* RenderLogicTree::mimeData(const QList<QTreeWidgetItem*>& items) const
{
    QMimeData* dragged = new QMimeData;
    if (items.isEmpty() == false)
    {
        dragged->setData(mimeTypes().first(), items.first()->data(0, ID_ROLE).toString().toUtf8());
        dragged->setText(items.first()->text(0));
    }
    return dragged;
}

Qt::DropActions RenderLogicTree::supportedDropActions() const
{
    return Qt::LinkAction | Qt::CopyAction;
}

bool RenderLogicTree::canDrop(const QMimeData& dragged, QPoint position) const
{
    return dragged.hasFormat(mIsEvents == true ? GetRenderVariableMimeType() : EVENT_MIME) == true &&
           itemAt(position) != nullptr;
}

void RenderLogicTree::dragEnterEvent(QDragEnterEvent* event)
{
    if (event->mimeData()->hasFormat(mIsEvents == true ? GetRenderVariableMimeType() : EVENT_MIME) == true)
    {
        event->acceptProposedAction();
    }
}

void RenderLogicTree::dragMoveEvent(QDragMoveEvent* event)
{
    canDrop(*event->mimeData(), event->position().toPoint()) == true ? event->acceptProposedAction() : event->ignore();
}

void RenderLogicTree::dropEvent(QDropEvent* event)
{
    if (canDrop(*event->mimeData(), event->position().toPoint()) == false)
    {
        event->ignore();
        return;
    }
    const QString id = itemAt(event->position().toPoint())->data(0, ID_ROLE).toString();
    const QString dragged =
        QString::fromUtf8(event->mimeData()->data(mIsEvents == true ? GetRenderVariableMimeType() : EVENT_MIME));
    event->acceptProposedAction();
    Q_EMIT Dropped(id, dragged);
}

void RenderLogicTree::keyPressEvent(QKeyEvent* event)
{
    const QString id = GetSelected();
    if (id.isEmpty() == false && event->key() == Qt::Key_F2)
    {
        Q_EMIT RenameRequested(id);
        return;
    }
    if (id.isEmpty() == false && (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace))
    {
        Q_EMIT RemoveRequested(id);
        return;
    }
    if (id.isEmpty() == false && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter))
    {
        // macOS does not activate a row on Return.
        Q_EMIT itemActivated(currentItem(), 0);
        return;
    }
    QTreeWidget::keyPressEvent(event);
}

RenderLogicPanel::RenderLogicPanel(RenderLogicActions& inoutActions, QWidget* parentOrNull)
    : QWidget(parentOrNull), mActions(inoutActions), mStatus(MakeText(QStringLiteral("renderLogicStatus"), *this)),
      mStatusRepair(MakeButton({}, QStringLiteral("renderLogicStatusRepair"), *this)),
      mReplay(MakeText(QStringLiteral("renderLogicReplay"), *this)),
      mReturnToLive(MakeButton(QStringLiteral("Return to Live"), QStringLiteral("renderLogicReturnToLive"), *this)),
      mPages(new QTabBar(this)), mSplit(new QSplitter(Qt::Horizontal, this)), mLists(new QSplitter(Qt::Vertical, this)),
      mVariablePage(new QWidget(this)), mEventPage(new QWidget(this)), mDetailPage(new QWidget(this)),
      mVariableTree(new RenderLogicTree(false, mVariablePage)), mEventTree(new RenderLogicTree(true, mEventPage)),
      mVariablesEmpty(MakeText(QStringLiteral("renderVariablesEmpty"), *mVariablePage)),
      mEventsEmpty(MakeText(QStringLiteral("renderEventsEmpty"), *mEventPage)),
      mAddVariable(
          MakeButton(QStringLiteral("New Variable..."), QStringLiteral("renderLogicNewVariable"), *mVariablePage)),
      mAddEvent(MakeButton(QStringLiteral("New Event..."), QStringLiteral("renderLogicNewEvent"), *mEventPage)),
      mTitle(MakeText(QStringLiteral("renderLogicTitle"), *mDetailPage)),
      mRowProblemText(MakeText(QStringLiteral("renderLogicProblem"), *mDetailPage)),
      mRowRepair(MakeButton({}, QStringLiteral("renderLogicRepair"), *mDetailPage)),
      mCommands(new ActionStrip(mDetailPage)),
      mEdit(MakeButton(QStringLiteral("Edit..."), QStringLiteral("renderLogicEdit"), *mDetailPage)),
      mConnect(MakeButton(QStringLiteral("Connect"), QStringLiteral("renderLogicConnect"), *mDetailPage)),
      mRun(MakeButton(QStringLiteral("Run Once"), QStringLiteral("renderLogicRun"), *mDetailPage)),
      mReplayLast(
          MakeButton(QStringLiteral("Replay Last Inputs"), QStringLiteral("renderLogicReplayLast"), *mDetailPage)),
      mSaveBaseline(
          MakeButton(QStringLiteral("Save as Baseline..."), QStringLiteral("renderLogicSaveBaseline"), *mDetailPage)),
      mCompareBaseline(MakeButton(QStringLiteral("Compare Baseline..."),
                                  QStringLiteral("renderLogicCompareBaseline"),
                                  *mDetailPage)),
      mBypass(MakeButton(QStringLiteral("Bypass"), QStringLiteral("renderLogicBypass"), *mDetailPage)),
      mCode(MakeButton(QStringLiteral("Edit Code"), QStringLiteral("renderLogicCode"), *mDetailPage)),
      mRemove(MakeButton(QStringLiteral("Remove..."), QStringLiteral("renderLogicRemove"), *mDetailPage)),
      mComparisonSummaryText(MakeText(QStringLiteral("renderLogicComparisonSummary"), *mDetailPage)),
      mFacts(MakeText(QStringLiteral("renderLogicFacts"), *mDetailPage)), mLog(new QPlainTextEdit(mDetailPage))
{
    setObjectName(QStringLiteral("renderLogicPanel"));
    mStatus->setProperty("visualRole", QStringLiteral("error"));
    mRowProblemText->setProperty("visualRole", QStringLiteral("error"));
    mPages->setObjectName(QStringLiteral("renderLogicPages"));
    mPages->addTab(QStringLiteral("Variables"));
    mPages->addTab(QStringLiteral("Events"));
    mPages->addTab(QStringLiteral("Details"));
    mPages->setExpanding(false);
    mSplit->setObjectName(QStringLiteral("renderLogicSplit"));
    mVariableTree->setObjectName(QStringLiteral("renderVariables"));
    mEventTree->setObjectName(QStringLiteral("renderEvents"));
    mVariableTree->setAccessibleName(QStringLiteral("Variables"));
    mEventTree->setAccessibleName(QStringLiteral("Events"));
    mVariableTree->setColumnCount(VariableColumnCount);
    mVariableTree->setHeaderLabels(
        {QStringLiteral("Variable"), QStringLiteral("One per"), QStringLiteral("Value"), QStringLiteral("State")});
    mEventTree->setColumnCount(EventColumnCount);
    mEventTree->setHeaderLabels(
        {QStringLiteral("Event"), QStringLiteral("Runs"), QStringLiteral("Result"), QStringLiteral("State")});
    mVariablesEmpty->setText(QStringLiteral("No variables yet. A variable keeps a value that events share, such as an "
                                            "exposure or the power a sensor measured."));
    mEventsEmpty->setText(QStringLiteral("No events yet. An event computes a variable, supplies a graph input, or "
                                         "compares and logs results. Drag a variable onto an event to read it."));
    mConnect->setMenu(new QMenu(mConnect));
    mConnect->setToolTip(QStringLiteral("Choose what this reads or writes. Dragging between the lists does the same."));
    mRun->setToolTip(QStringLiteral("Run now with the current inputs."));
    mReplayLast->setToolTip(QStringLiteral("Evaluate the last run's frozen inputs again, privately. Nothing in the "
                                           "render changes."));
    mSaveBaseline->setToolTip(QStringLiteral("Save a completed live run as an immutable project baseline. Replays "
                                             "cannot be promoted to a baseline."));
    mCompareBaseline->setToolTip(QStringLiteral("Compare the current result or a recorded candidate file against a "
                                                "saved baseline without rendering or uploading."));
    mComparisonSummaryText->setVisible(false);
    mBypass->setCheckable(true);
    mBypass->setToolTip(QStringLiteral("Draw with the authored graph values in this session. The project does not "
                                       "change."));
    mLog->setObjectName(QStringLiteral("renderLogicLog"));
    mLog->setReadOnly(true);
    mLog->setTabChangesFocus(true);
    mLog->setMaximumHeight(LOG_HEIGHT);

    QVBoxLayout* variables = new QVBoxLayout(mVariablePage);
    variables->setSpacing(design::SPACING_SMALL);
    variables->addWidget(mAddVariable, 0, Qt::AlignLeft);
    variables->addWidget(mVariablesEmpty);
    variables->addWidget(mVariableTree, 1);
    QVBoxLayout* events = new QVBoxLayout(mEventPage);
    events->setSpacing(design::SPACING_SMALL);
    events->addWidget(mAddEvent, 0, Qt::AlignLeft);
    events->addWidget(mEventsEmpty);
    events->addWidget(mEventTree, 1);
    QFont bold = mTitle->font();
    bold.setBold(true);
    mTitle->setFont(bold);
    for (QPushButton* button :
         {mEdit, mConnect, mRun, mReplayLast, mSaveBaseline, mCompareBaseline, mBypass, mCode, mRemove})
    {
        mCommands->AddAction(*button);
    }
    QScrollArea* scroll = new QScrollArea(mDetailPage);
    scroll->setObjectName(QStringLiteral("renderLogicFactsScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    mFacts->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    scroll->setWidget(mFacts);
    QVBoxLayout* details = new QVBoxLayout(mDetailPage);
    details->setSpacing(design::SPACING_SMALL);
    details->addWidget(mTitle);
    details->addWidget(mRowProblemText);
    details->addWidget(mRowRepair, 0, Qt::AlignLeft);
    details->addWidget(mCommands);
    details->addWidget(mComparisonSummaryText);
    details->addWidget(scroll, 1);
    details->addWidget(mLog);

    mLists->addWidget(mVariablePage);
    mLists->addWidget(mEventPage);
    mLists->setChildrenCollapsible(false);
    mSplit->addWidget(mLists);
    mSplit->addWidget(mDetailPage);
    mSplit->setChildrenCollapsible(false);
    mSplit->setSizes({LIST_WIDTH, DETAIL_WIDTH});
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    layout->addWidget(mStatus);
    layout->addWidget(mStatusRepair, 0, Qt::AlignLeft);
    layout->addWidget(mReplay);
    layout->addWidget(mReturnToLive, 0, Qt::AlignLeft);
    layout->addWidget(mPages);
    layout->addWidget(mSplit, 1);

    connect(mAddVariable, &QPushButton::clicked, this, [this]() { mActions.AddVariable(*this); });
    connect(mAddEvent, &QPushButton::clicked, this, [this]() {
        RenderEventPreset preset;
        if (mIsEvent == false && mSelected.isEmpty() == false)
        {
            preset.Reads = {mSelected};
        }
        mActions.AddEvent(*this, preset);
    });
    for (RenderLogicTree* tree : {mVariableTree, mEventTree})
    {
        const bool isEvents = tree == mEventTree;
        connect(tree, &QTreeWidget::currentItemChanged, this, [this, tree, isEvents]() {
            if (mIsRefreshing == false && tree->GetSelected().isEmpty() == false)
            {
                select(tree->GetSelected(), isEvents);
            }
        });
        connect(tree, &QTreeWidget::itemActivated, this, [this, tree, isEvents]() {
            isEvents == true ? mActions.EditEvent(*this, tree->GetSelected())
                             : mActions.EditVariable(*this, tree->GetSelected());
        });
        connect(tree, &RenderLogicTree::RenameRequested, this, [this, isEvents](const QString& id) {
            isEvents == true ? mActions.EditEvent(*this, id) : mActions.EditVariable(*this, id, true);
        });
        connect(tree, &RenderLogicTree::RemoveRequested, this, [this, isEvents](const QString& id) {
            isEvents == true ? mActions.RemoveEvent(*this, id) : mActions.RemoveVariable(*this, id);
        });
        connect(tree, &QWidget::customContextMenuRequested, this, [this, tree](const QPoint& position) {
            showMenu(*tree, position);
        });
        connect(tree, &RenderLogicTree::Dropped, this, [this, isEvents](const QString& id, const QString& dragged) {
            isEvents == true ? mActions.ConnectForReading(*this, dragged, id)
                             : mActions.Connect(*this, id, dragged, RenderVariableAccess::Write);
        });
    }
    connect(mEdit, &QPushButton::clicked, this, [this]() {
        mIsEvent == true ? mActions.EditEvent(*this, mSelected) : mActions.EditVariable(*this, mSelected);
    });
    connect(mConnect->menu(), &QMenu::aboutToShow, this, [this]() {
        mConnect->menu()->clear();
        mActions.AddConnectionMenu(*mConnect->menu(), *this, mSelected, mIsEvent);
    });
    connect(mRun, &QPushButton::clicked, this, [this]() {
        mActions.GetController().GetEventRow(mSelected).Report.IsRunning == true
            ? mActions.GetScripts().Cancel(mSelected)
            : mActions.GetScripts().Run(mSelected);
    });
    connect(mReplayLast, &QPushButton::clicked, this, [this]() {
        if (mActions.GetController().GetLogic().Replay(mSelected) == false)
        {
            ShowProblem(QStringLiteral("%1 has no finished run to replay. Run it once first.").arg(mSelected));
        }
        refresh();
    });
    connect(mReturnToLive, &QPushButton::clicked, this, [this]() {
        mActions.GetController().GetLogic().ReturnToLive();
        refresh();
    });
    connect(mSaveBaseline, &QPushButton::clicked, this, [this]() {
        const RenderScriptController& controller = mActions.GetController();
        const RenderLogicSession& logic = controller.GetLogic();
        if (logic.GetReplay().Id.isEmpty() == false)
        {
            ShowProblem(QStringLiteral("A replay cannot be saved as a baseline. Return to Live first."));
            return;
        }
        for (const RenderEvent& event : mEvents)
        {
            if (event.Attachment.Id == mSelected)
            {
                RenderBaselineSaveDialog dialog(controller.GetTooling(),
                                                controller.GetContext(),
                                                event,
                                                logic.GetEvent(event.Attachment.Id),
                                                mVariables,
                                                false,
                                                this);
                if (dialog.exec() == QDialog::Accepted)
                {
                    mComparisonSummary =
                        QStringLiteral("Saved baseline '%1' (%2).").arg(dialog.GetSavedName(), dialog.GetSavedPath());
                    refreshDetails();
                }
                return;
            }
        }
    });
    connect(mCompareBaseline, &QPushButton::clicked, this, [this]() {
        const RenderScriptController& controller = mActions.GetController();
        const RenderLogicSession& logic = controller.GetLogic();
        for (const RenderEvent& event : mEvents)
        {
            if (event.Attachment.Id == mSelected)
            {
                RenderBaselineCompareDialog dialog(controller.GetTooling(),
                                                   controller.GetContext(),
                                                   event,
                                                   logic.GetEvent(event.Attachment.Id),
                                                   mVariables,
                                                   logic.GetReplay().Id.isEmpty() == false,
                                                   this);
                static_cast<void>(dialog.exec());
                const RenderBaselineComparisonResult& result = dialog.GetLastResult();
                if (result.IsOk == true)
                {
                    mComparisonSummary = result.SummaryText;
                    refreshDetails();
                }
                return;
            }
        }
    });
    connect(mBypass, &QPushButton::clicked, this, [this](bool isBypassed) {
        mActions.GetController().SetBypassed(mSelected, isBypassed);
    });
    connect(mCode, &QPushButton::clicked, this, [this]() { mActions.GetScripts().GoToCode(mSelected); });
    connect(mRemove, &QPushButton::clicked, this, [this]() {
        mIsEvent == true ? mActions.RemoveEvent(*this, mSelected) : mActions.RemoveVariable(*this, mSelected);
    });
    connect(mStatusRepair, &QPushButton::clicked, this, [this]() { mActions.Repair(*this, mDraftProblem); });
    connect(mRowRepair, &QPushButton::clicked, this, [this]() { mActions.Repair(*this, mRowProblem); });
    connect(mPages, &QTabBar::currentChanged, this, &RenderLogicPanel::refreshLayout);
    connect(&mActions.GetScripts(), &RenderScriptActions::Edited, this, [this]() {
        mProblem.clear();
        scheduleRefresh();
    });
    connect(&mActions.GetController(), &RenderScriptController::Changed, this, &RenderLogicPanel::scheduleRefresh);
    refresh();
    refreshLayout();
}

void RenderLogicPanel::ShowProblem(const QString& message)
{
    mProblem = message;
    refreshStatus();
}

void RenderLogicPanel::Show(const QString& id, bool isEvent)
{
    refreshLists();
    select(id, isEvent);
    if (mIsNarrow == true)
    {
        mPages->setCurrentIndex(DetailsPage);
    }
}

void RenderLogicPanel::select(const QString& id, bool isEvent)
{
    mSelected = id;
    mIsEvent = isEvent;
    mProblem.clear();
    mComparisonSummary.clear();
    mIsRefreshing = true;
    mVariableTree->Select(isEvent == true ? QString() : id);
    mEventTree->Select(isEvent == true ? id : QString());
    mIsRefreshing = false;
    refreshDetails();
    refreshStatus();
}

void RenderLogicPanel::scheduleRefresh()
{
    // A hidden view costs nothing; it catches up when it is shown.
    mHasPendingRefresh = true;
    if (isVisible() == true)
    {
        refresh();
    }
}

void RenderLogicPanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (mHasPendingRefresh == true)
    {
        refresh();
    }
}

void RenderLogicPanel::refresh()
{
    mHasPendingRefresh = false;
    refreshLists();
    refreshDetails();
    refreshStatus();
}

void RenderLogicPanel::refreshLists()
{
    QString error;
    if (mActions.ReadDraft(mVariables, mEvents, error) == false)
    {
        mVariables.clear();
        mEvents.clear();
        mProblem = error;
    }
    const RenderLogicSession& logic = mActions.GetController().GetLogic();
    mIsRefreshing = true;
    ResizeRows(*mVariableTree, mVariables.size());
    bool hasSelected = false;
    for (int32 index = 0; index < mVariables.size(); ++index)
    {
        const RenderVariable& variable = mVariables.at(index);
        const RenderLogicValue value = logic.GetVariable(variable.Id);
        QTreeWidgetItem& item = *mVariableTree->topLevelItem(index);
        item.setData(NameColumn, ID_ROLE, variable.Id);
        item.setText(NameColumn, variable.GetTitle());
        item.setText(ScopeColumn, GetRenderVariableScopeLabel(variable.Scope));
        item.setText(ValueColumn,
                     value.Text.isEmpty() == true
                         ? QStringLiteral("—")
                         : value.Text +
                               (variable.Unit.isEmpty() == true ? QString() : QLatin1Char(' ') + variable.Unit));
        item.setText(VariableStateColumn, DescribeRenderLogicState(value.State));
        item.setToolTip(ScopeColumn, DescribeRenderVariableScope(variable.Scope));
        item.setToolTip(VariableStateColumn, value.Problem.isEmpty() == true ? value.Reason : value.Problem);
        hasSelected = hasSelected == true || (mIsEvent == false && variable.Id == mSelected);
    }
    ResizeRows(*mEventTree, mEvents.size());
    for (int32 index = 0; index < mEvents.size(); ++index)
    {
        const RenderEvent& event = mEvents.at(index);
        const RenderLogicReport report = logic.GetEvent(event.Attachment.Id);
        QTreeWidgetItem& item = *mEventTree->topLevelItem(index);
        item.setData(EventNameColumn, ID_ROLE, event.Attachment.Id);
        item.setText(EventNameColumn, event.Attachment.Id);
        item.setText(TriggerColumn, DescribeRenderScriptTrigger(event.GetTrigger()));
        item.setText(ResultColumn,
                     report.Runs == 0 ? QStringLiteral("—")
                                      : DescribeRenderScriptValues(report.Outputs.isEmpty() == true ? report.Reports
                                                                                                    : report.Outputs));
        item.setText(EventStateColumn, DescribeRenderLogicState(report.State));
        item.setToolTip(EventStateColumn, report.Message.isEmpty() == true ? report.Reason : report.Message);
        hasSelected = hasSelected == true || (mIsEvent == true && event.Attachment.Id == mSelected);
    }
    if (hasSelected == false)
    {
        mIsEvent = mVariables.isEmpty() == true && mEvents.isEmpty() == false;
        mSelected = mIsEvent == true                ? mEvents.first().Attachment.Id
                    : mVariables.isEmpty() == false ? mVariables.first().Id
                                                    : QString();
    }
    mVariableTree->Select(mIsEvent == true ? QString() : mSelected);
    mEventTree->Select(mIsEvent == true ? mSelected : QString());
    mIsRefreshing = false;
    mVariablesEmpty->setVisible(mVariables.isEmpty());
    mVariableTree->setVisible(mVariables.isEmpty() == false);
    mEventsEmpty->setVisible(mEvents.isEmpty());
    mEventTree->setVisible(mEvents.isEmpty() == false);
}

void RenderLogicPanel::refreshStatus()
{
    const RenderScriptController& controller = mActions.GetController();
    const RenderLogicSession& logic = controller.GetLogic();
    mDraftProblem = logic.GetDraftProblem();
    QString status = mProblem;
    QString repair;
    if (status.isEmpty() == true && mEvents.isEmpty() == false && controller.GetSetupCommands().isEmpty() == false)
    {
        status =
            controller.GetSetupMessage() + QLatin1Char('\n') + controller.GetSetupCommands().join(QLatin1Char('\n'));
    }
    if (status.isEmpty() == true && controller.GetProblem().isEmpty() == false && mEvents.isEmpty() == false)
    {
        status = controller.GetProblem();
    }
    if (status.isEmpty() == true && mDraftProblem.isEmpty() == false)
    {
        const QString message = mDraftProblem.value(QStringLiteral("message")).toString();
        status =
            logic.HasPlan() == true
                ? QStringLiteral("Your last edit is not live. %1 The version before it keeps running.").arg(message)
                : message;
        repair = mActions.DescribeRepair(mDraftProblem);
    }
    if (status.isEmpty() == true && logic.IsPreparingDraft() == true)
    {
        status = QStringLiteral("Loading your last edit. The version before it keeps running.");
    }
    ShowText(*mStatus, status);
    mStatusRepair->setText(repair);
    mStatusRepair->setVisible(repair.isEmpty() == false);
    const RenderLogicReplay& replay = logic.GetReplay();
    QString text;
    if (replay.Id.isEmpty() == false)
    {
        text = QStringLiteral("Replay of %1 with the inputs of %2. The render is unchanged.")
                   .arg(replay.Id, DescribeRenderScriptRender(replay.Source));
        text += replay.IsRunning == true ? QStringLiteral(" Running…")
                : replay.Message.isEmpty() == false
                    ? QLatin1Char('\n') + replay.Message
                    : QStringLiteral("\nResult: %1. Reported: %2.")
                          .arg(DescribeRenderScriptValues(replay.Outputs), DescribeRenderScriptValues(replay.Reports));
    }
    ShowText(*mReplay, text);
    mReturnToLive->setVisible(text.isEmpty() == false);
}

QString RenderLogicPanel::describeVariable(const RenderVariable& variable) const
{
    const RenderLogicSession& logic = mActions.GetController().GetLogic();
    const RenderLogicValue value = logic.GetVariable(variable.Id);
    QStringList lines;
    lines.append(QStringLiteral("Value: %1%2 · %3")
                     .arg(value.Text.isEmpty() == true ? QStringLiteral("none") : value.Text,
                          variable.Unit.isEmpty() == true ? QString() : QLatin1Char(' ') + variable.Unit,
                          DescribeRenderLogicState(value.State)));
    if (value.Reason.isEmpty() == false)
    {
        lines.append(QStringLiteral("Changed by: %1").arg(value.Reason));
    }
    if (value.Source.Frame != 0)
    {
        lines.append(QStringLiteral("From: %1").arg(DescribeRenderScriptRender(value.Source)));
    }
    const QString carried = JoinTitles({variable.CarryFrom}, mVariables);
    lines.append(QStringLiteral("Written by: %1")
                     .arg(variable.Writer.isEmpty() == false ? variable.Writer
                          : variable.Field.Entity.isEmpty() == false
                              ? DescribeRenderEventWatch(MakeRenderEventFieldWatch(variable.Field.Entity,
                                                                                   variable.Field.Component,
                                                                                   variable.Field.Field),
                                                         mActions.GetController().GetWorld())
                          : variable.CarryFrom.isEmpty() == false
                              ? QStringLiteral("%1 of the last completed render").arg(carried)
                              : QStringLiteral("nothing; it keeps its default")));
    lines.append(QStringLiteral("Read by: %1")
                     .arg(variable.Readers.isEmpty() == true ? QStringLiteral("nothing yet")
                                                             : variable.Readers.join(QStringLiteral(", "))));
    lines.append(DescribeRenderVariableScope(variable.Scope));
    lines.append(QStringLiteral("%1 · %2 bytes · version %3")
                     .arg(DescribeRenderVariableType(variable.Type))
                     .arg(GetRenderVariableBytes(variable.Type))
                     .arg(value.Version));
    lines.append(QStringLiteral("ID: %1").arg(variable.Id));
    if (variable.Owner.isEmpty() == false)
    {
        lines.append(QStringLiteral("Declared in: %1").arg(variable.Owner));
    }
    return lines.join(QLatin1Char('\n'));
}

QString RenderLogicPanel::describeEvent(const RenderEvent& event) const
{
    const RenderScriptController& controller = mActions.GetController();
    const RenderLogicReport report = controller.GetLogic().GetEvent(event.Attachment.Id);
    QStringList lines;
    lines.append(QStringLiteral("Runs: %1").arg(DescribeRenderScriptTrigger(event.GetTrigger())));
    lines.append(QStringLiteral("Last run: %1")
                     .arg(report.Reason.isEmpty() == true ? QStringLiteral("not yet") : report.Reason));
    if (report.SkipReason.isEmpty() == false)
    {
        lines.append(QStringLiteral("Skipped: %1, which it does not use").arg(report.SkipReason));
    }
    if (report.Source.Frame != 0)
    {
        lines.append(QStringLiteral("From: %1").arg(DescribeRenderScriptRender(report.Source)));
    }
    // The numbers match event.Inputs and the write calls of the callback.
    const QStringList reads =
        event.GetVariables(RenderVariableAccess::Read) + event.GetVariables(RenderVariableAccess::Previous);
    const qsizetype current = event.GetVariables(RenderVariableAccess::Read).size();
    for (qsizetype index = 0; index < reads.size(); ++index)
    {
        lines.append(QStringLiteral("Input %1: %2%3%4")
                         .arg(index + 1)
                         .arg(JoinTitles({reads.at(index)}, mVariables),
                              index < current ? QString() : QStringLiteral(" (previous)"),
                              index < report.Inputs.size()
                                  ? QStringLiteral(" = %1").arg(DescribeRenderScriptValues({report.Inputs.at(index)}))
                                  : QString()));
    }
    for (const QJsonValueConstRef port : event.Attachment.Ports)
    {
        lines.append(DescribeRenderScriptPort(port.toObject()));
    }
    const QStringList writes = event.GetVariables(RenderVariableAccess::Write);
    if (writes.isEmpty() == false)
    {
        lines.append(QStringLiteral("Writes: %1").arg(JoinTitles(writes, mVariables)));
    }
    if (report.Results.isEmpty() == false)
    {
        lines.append(QStringLiteral("Read results: %1").arg(DescribeRenderScriptValues(report.Results)));
    }
    if (report.Outputs.isEmpty() == false)
    {
        lines.append(QStringLiteral("Wrote: %1").arg(DescribeRenderScriptValues(report.Outputs)));
    }
    if (report.Reports.isEmpty() == false)
    {
        lines.append(QStringLiteral("Reported: %1").arg(DescribeRenderScriptValues(report.Reports)));
    }
    for (const QJsonValueConstRef watch : event.Watch)
    {
        lines.append(
            QStringLiteral("Watches: %1").arg(DescribeRenderEventWatch(watch.toObject(), controller.GetWorld())));
    }
    if (report.Runs != 0)
    {
        lines.append(
            QStringLiteral("Work: %1 runs, %2 renders reused the last result").arg(report.Runs).arg(report.Reused));
        lines.append(QStringLiteral("Cost: %1 bytes, %2 ms on the CPU side")
                         .arg(report.Bytes)
                         .arg(report.LatencyMilliseconds, 0, 'f', LATENCY_DIGITS));
    }
    QStringList targets;
    for (const GraphBindingScope& target : event.Attachment.Targets)
    {
        targets.append(DescribeGraphBindingScope(target));
    }
    lines.append(QStringLiteral("Runs for: %1")
                     .arg(event.Attachment.IsForAllTargets == true
                              ? QStringLiteral("every World and scene that can use the graph")
                              : targets.join(QStringLiteral(", "))));
    lines.append(QStringLiteral("Included in: %1").arg(DescribeRenderScriptBuilds(event.Attachment.IsDevelopment)));
    lines.append(QStringLiteral("Source: %1").arg(event.Attachment.Source));
    return lines.join(QLatin1Char('\n'));
}

void RenderLogicPanel::refreshDetails()
{
    const RenderScriptController& controller = mActions.GetController();
    const RenderLogicSession& logic = controller.GetLogic();
    mRowProblem = {};
    QString problem;
    QString facts;
    QString title = QStringLiteral("Select a variable or event");
    QStringList log;
    bool isNative = false;
    bool isOwned = false;
    for (const RenderVariable& variable : mVariables)
    {
        if (mIsEvent == false && variable.Id == mSelected)
        {
            title = variable.GetTitle();
            problem = logic.GetVariable(variable.Id).Problem;
            facts = describeVariable(variable);
            isOwned = variable.Owner.isEmpty() == false;
        }
    }
    for (const RenderEvent& event : mEvents)
    {
        if (mIsEvent == false || event.Attachment.Id != mSelected)
        {
            continue;
        }
        const RenderLogicReport report = logic.GetEvent(event.Attachment.Id);
        const RenderScriptRow row = controller.GetEventRow(event.Attachment.Id);
        title = event.Attachment.Id;
        isNative = event.IsNative();
        problem = row.Report.Message;
        if (row.Action.isEmpty() == false)
        {
            mRowProblem = {{QStringLiteral("action"), row.Action}, {QStringLiteral("subject"), event.Attachment.Id}};
        }
        facts = describeEvent(event);
        mRun->setText(row.Report.IsRunning == true ? QStringLiteral("Cancel Run") : QStringLiteral("Run Once"));
        mBypass->setChecked(controller.IsBypassed(event.Attachment.Id));
        for (const RenderLogicEntry& entry : report.Log)
        {
            log.append(QStringLiteral("%1 · %2 · %3")
                           .arg(DescribeRenderScriptRender(entry.Source),
                                DescribeRenderScriptValues(entry.Values),
                                entry.Reason));
        }
    }
    const bool hasSelected = facts.isEmpty() == false;
    mTitle->setText(title);
    ShowText(*mRowProblemText, problem);
    const QString repair = mActions.DescribeRepair(mRowProblem);
    mRowRepair->setText(repair);
    mRowRepair->setVisible(repair.isEmpty() == false);
    mFacts->setText(facts);
    mCommands->setVisible(hasSelected);
    mCommands->SetActionVisible(*mEdit, isOwned == false && isNative == false);
    mCommands->SetActionVisible(*mConnect, isOwned == false && isNative == false);
    mCommands->SetActionVisible(*mRun, mIsEvent == true && isNative == false);
    mCommands->SetActionVisible(*mReplayLast, mIsEvent == true && isNative == false);
    mCommands->SetActionVisible(*mSaveBaseline, mIsEvent == true);
    mCommands->SetActionVisible(*mCompareBaseline, mIsEvent == true);
    mCommands->SetActionVisible(*mBypass, mIsEvent == true && isNative == false);
    mCommands->SetActionVisible(*mCode, mIsEvent == true && isNative == false);
    mCommands->SetActionVisible(*mRemove, isOwned == false && isNative == false);
    mReplayLast->setEnabled(mIsEvent == true && logic.GetEvent(mSelected).Runs != 0);
    const RenderLogicReport selectedReport = logic.GetEvent(mSelected);
    const bool isCompletedLive =
        mIsEvent == true && logic.GetReplay().Id.isEmpty() == true && selectedReport.Runs != 0 &&
        (selectedReport.State == RenderLogicState::Current || selectedReport.State == RenderLogicState::Previous);
    mSaveBaseline->setEnabled(isCompletedLive);
    mCompareBaseline->setEnabled(mIsEvent == true);
    ShowText(*mComparisonSummaryText, mIsEvent == true ? mComparisonSummary : QString());
    const QString text = log.join(QLatin1Char('\n'));
    if (mLog->toPlainText() != text)
    {
        mLog->setPlainText(text);
        mLog->moveCursor(QTextCursor::End);
    }
    // Several runs are worth a list; one is already above.
    mLog->setVisible(log.size() > 1);
}

void RenderLogicPanel::addCommands(QMenu& inoutMenu)
{
    for (QPushButton* button : {mEdit, mRun, mReplayLast, mSaveBaseline, mCompareBaseline, mBypass, mCode, mRemove})
    {
        const bool isForEvent = button == mRun || button == mReplayLast || button == mSaveBaseline ||
                                button == mCompareBaseline || button == mBypass || button == mCode;
        if (isForEvent == true && mIsEvent == false)
        {
            continue;
        }
        QAction* action = inoutMenu.addAction(button->text());
        action->setObjectName(button->objectName() + QStringLiteral("Action"));
        action->setEnabled(button->isEnabled());
        action->setCheckable(button->isCheckable());
        action->setChecked(button->isChecked());
        connect(action, &QAction::triggered, button, &QPushButton::click);
    }
    QMenu* connections = inoutMenu.addMenu(QStringLiteral("Connect"));
    mActions.AddConnectionMenu(*connections, *this, mSelected, mIsEvent);
}

void RenderLogicPanel::showMenu(RenderLogicTree& inoutTree, const QPoint& position)
{
    QMenu menu(this);
    menu.setObjectName(QStringLiteral("renderLogicRowMenu"));
    if (inoutTree.GetSelected().isEmpty() == false)
    {
        addCommands(menu);
        menu.addSeparator();
    }
    if (mIsEvent == false && mSelected.isEmpty() == false)
    {
        const QString id = mSelected;
        connect(menu.addAction(QStringLiteral("New Event with This...")), &QAction::triggered, this, [this, id]() {
            RenderEventPreset preset;
            preset.Reads = {id};
            mActions.AddEvent(*this, preset);
        });
        connect(menu.addAction(QStringLiteral("Supply a Graph Input...")), &QAction::triggered, this, [this, id]() {
            RenderEventPreset preset;
            preset.Operation = QStringLiteral("Supply");
            preset.Reads = {id};
            mActions.AddEvent(*this, preset);
        });
    }
    connect(menu.addAction(QStringLiteral("New Variable...")), &QAction::triggered, mAddVariable, &QPushButton::click);
    connect(menu.addAction(QStringLiteral("New Event...")), &QAction::triggered, mAddEvent, &QPushButton::click);
    static_cast<void>(menu.exec(inoutTree.viewport()->mapToGlobal(position)));
}

void RenderLogicPanel::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    const bool isNarrow = width() < NARROW_WIDTH;
    if (isNarrow != mIsNarrow)
    {
        mIsNarrow = isNarrow;
        if (isNarrow == true)
        {
            // Keep showing the list that holds the focus or the selection.
            const QSignalBlocker blocker(mPages);
            mPages->setCurrentIndex(mDetailPage->isAncestorOf(QApplication::focusWidget()) == true ? DetailsPage
                                    : mIsEvent == true                                             ? EventsPage
                                                                                                   : VariablesPage);
        }
        refreshLayout();
    }
}

void RenderLogicPanel::refreshLayout()
{
    const int32 page = mPages->currentIndex();
    mPages->setVisible(mIsNarrow);
    mLists->setVisible(mIsNarrow == false || page != DetailsPage);
    mVariablePage->setVisible(mIsNarrow == false || page == VariablesPage);
    mEventPage->setVisible(mIsNarrow == false || page == EventsPage);
    mDetailPage->setVisible(mIsNarrow == false || page == DetailsPage);
}
} // namespace ludus::editor
