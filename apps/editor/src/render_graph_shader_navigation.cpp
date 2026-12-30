#include "internal/render_graph_shader_navigation.h"

#include <ludus/foundation/base/core.h>

#include "design_tokens.h"
#include "internal/render_graph_stage_bar.h"

#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
/// Split `file#configuration/node`; false when any part is missing.
[[nodiscard]] bool ParseCaller(const QString& caller, QString& outFile, QString& outConfiguration, QString& outNode)
{
    const qsizetype hash = caller.indexOf(QLatin1Char('#'));
    const qsizetype slash = caller.lastIndexOf(QLatin1Char('/'));
    if (hash <= 0 || slash <= hash + 1 || slash + 1 >= caller.size())
    {
        return false;
    }
    outFile = caller.left(hash);
    outConfiguration = caller.mid(hash + 1, slash - hash - 1);
    outNode = caller.mid(slash + 1);
    return true;
}

[[nodiscard]] bool AreSamePaths(const QVector<RenderGraphHistoryLocation>& first,
                                const QVector<RenderGraphHistoryLocation>& second)
{
    if (first.size() != second.size())
    {
        return false;
    }
    for (qsizetype index = 0; index < first.size(); ++index)
    {
        const RenderGraphHistoryLocation& left = first.at(index);
        const RenderGraphHistoryLocation& right = second.at(index);
        if (left.File != right.File || left.Configuration != right.Configuration || left.Instance != right.Instance)
        {
            return false;
        }
    }
    return true;
}
} // namespace

bool IsSameRenderGraphShaderLocation(const RenderGraphShaderLocation& first, const RenderGraphShaderLocation& second)
{
    return AreSamePaths(first.Path, second.Path) == true && first.Node == second.Node && first.File == second.File &&
           first.Line == second.Line && first.Column == second.Column && first.Target.Node == second.Target.Node &&
           first.Target.Slot == second.Target.Slot && first.Target.Callers == second.Target.Callers &&
           first.Target.Graph == second.Target.Graph && first.Target.Configuration == second.Target.Configuration;
}

QStringList MakeRenderGraphShaderCallers(const QVector<RenderGraphHistoryLocation>& path)
{
    QStringList callers;
    for (qsizetype index = 1; index < path.size(); ++index)
    {
        const RenderGraphHistoryLocation& caller = path.at(index - 1);
        callers.append(caller.File + QLatin1Char('#') + caller.Configuration + QLatin1Char('/') +
                       path.at(index).Instance);
    }
    return callers;
}

QVector<RenderGraphHistoryLocation> MakeRenderGraphShaderPath(const RenderGraphShaderTarget& target)
{
    QVector<RenderGraphHistoryLocation> path;
    QString instance;
    for (const QString& caller : target.Callers)
    {
        RenderGraphHistoryLocation location;
        QString node;
        if (ParseCaller(caller, location.File, location.Configuration, node) == false)
        {
            return {};
        }
        location.Instance = instance;
        path.append(location);
        instance = node;
    }
    RenderGraphHistoryLocation location;
    location.File = target.Graph;
    location.Configuration = target.Configuration;
    location.Instance = foundation::Move(instance);
    path.append(location);
    return path;
}

void RenderGraphShaderVisits::Reset()
{
    mBack.clear();
    mForward.clear();
}

void RenderGraphShaderVisits::push(QList<RenderGraphShaderLocation>& inoutEntries,
                                   const RenderGraphShaderLocation& location)
{
    if (inoutEntries.isEmpty() == false && IsSameRenderGraphShaderLocation(inoutEntries.constLast(), location) == true)
    {
        inoutEntries.last() = location;
        return;
    }
    inoutEntries.append(location);
    while (inoutEntries.size() > MAX_VISITS)
    {
        inoutEntries.removeFirst();
    }
}

void RenderGraphShaderVisits::Record(const RenderGraphShaderLocation& current)
{
    mForward.clear();
    push(mBack, current);
}

bool RenderGraphShaderVisits::CanGoBack() const noexcept
{
    return mBack.isEmpty() == false;
}

bool RenderGraphShaderVisits::CanGoForward() const noexcept
{
    return mForward.isEmpty() == false;
}

const RenderGraphShaderLocation* RenderGraphShaderVisits::PeekBackOrNull() const noexcept
{
    return mBack.isEmpty() == true ? nullptr : &mBack.constLast();
}

const RenderGraphShaderLocation* RenderGraphShaderVisits::PeekForwardOrNull() const noexcept
{
    return mForward.isEmpty() == true ? nullptr : &mForward.constLast();
}

void RenderGraphShaderVisits::CommitBack(const RenderGraphShaderLocation& current)
{
    if (mBack.isEmpty() == false)
    {
        mBack.removeLast();
        push(mForward, current);
    }
}

void RenderGraphShaderVisits::CommitForward(const RenderGraphShaderLocation& current)
{
    if (mForward.isEmpty() == false)
    {
        mForward.removeLast();
        push(mBack, current);
    }
}

void RenderGraphShaderVisits::DropBack()
{
    if (mBack.isEmpty() == false)
    {
        mBack.removeLast();
    }
}

void RenderGraphShaderVisits::DropForward()
{
    if (mForward.isEmpty() == false)
    {
        mForward.removeLast();
    }
}

RenderGraphShaderNavigationBar::RenderGraphShaderNavigationBar(QWidget* parentOrNull)
    : QFrame(parentOrNull), mBack(new QToolButton(this)), mForward(new QToolButton(this)), mLocation(new QLabel(this)),
      mStages(new RenderGraphStageBar(this)), mPin(new QToolButton(this)), mPinProblem(new QLabel(this)),
      mReselect(new QToolButton(this)), mUnpin(new QToolButton(this)), mMessage(new QLabel(this))
{
    setObjectName(QStringLiteral("renderGraphShaderNavigation"));
    setAccessibleName(QStringLiteral("Shader location"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    QHBoxLayout* row = new QHBoxLayout;
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(design::SPACING_SMALL);
    mBack->setObjectName(QStringLiteral("renderGraphShaderBack"));
    mBack->setText(QStringLiteral("Back"));
    mBack->setToolTip(QStringLiteral("Return to the previous shader location: its pass, canvas framing, caret and "
                                     "shader context"));
    mForward->setObjectName(QStringLiteral("renderGraphShaderForward"));
    mForward->setText(QStringLiteral("Forward"));
    mForward->setToolTip(QStringLiteral("Go to the next shader location"));
    for (QToolButton* button : {mBack, mForward})
    {
        button->setAutoRaise(true);
        button->setEnabled(false);
        row->addWidget(button);
    }
    mLocation->setObjectName(QStringLiteral("renderGraphShaderLocation"));
    mLocation->setTextFormat(Qt::PlainText);
    mLocation->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mLocation->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mLocation->installEventFilter(this);
    row->addWidget(mLocation, 1);
    mPin->setObjectName(QStringLiteral("renderGraphShaderPin"));
    mPin->setText(QStringLiteral("Pin"));
    mPin->setCheckable(true);
    mPin->setAutoRaise(true);
    mPin->setToolTip(QStringLiteral("Keep this shader and its pass while you select other nodes. Canvas selection "
                                    "stops following into this tab; Back returns here."));
    row->addWidget(mPin);
    layout->addLayout(row);
    // Stages take their own row so a narrow code pane keeps the location readable.
    QHBoxLayout* stageRow = new QHBoxLayout;
    stageRow->setContentsMargins(0, 0, 0, 0);
    mStages->setFrameShape(QFrame::NoFrame);
    mStages->setAutoFillBackground(false);
    stageRow->addWidget(mStages);
    stageRow->addStretch(1);
    layout->addLayout(stageRow);
    QHBoxLayout* problemRow = new QHBoxLayout;
    problemRow->setContentsMargins(0, 0, 0, 0);
    mPinProblem->setObjectName(QStringLiteral("renderGraphShaderPinProblem"));
    mPinProblem->setWordWrap(true);
    mPinProblem->setTextFormat(Qt::PlainText);
    mPinProblem->setTextInteractionFlags(Qt::TextSelectableByMouse);
    problemRow->addWidget(mPinProblem, 1);
    mReselect->setObjectName(QStringLiteral("renderGraphShaderPinReselect"));
    mReselect->setText(QStringLiteral("Reselect"));
    mReselect->setToolTip(QStringLiteral("Pin the program this pass compiles now"));
    problemRow->addWidget(mReselect);
    mUnpin->setObjectName(QStringLiteral("renderGraphShaderUnpin"));
    mUnpin->setText(QStringLiteral("Unpin"));
    mUnpin->setToolTip(QStringLiteral("Release the pin; canvas selection follows again"));
    problemRow->addWidget(mUnpin);
    layout->addLayout(problemRow);
    mMessage->setObjectName(QStringLiteral("renderGraphShaderNavigationMessage"));
    mMessage->setWordWrap(true);
    mMessage->setTextFormat(Qt::PlainText);
    mMessage->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(mMessage);
    SetPinProblem({}, false);
    ShowMessage({});
    connect(mBack, &QToolButton::clicked, this, &RenderGraphShaderNavigationBar::BackRequested);
    connect(mForward, &QToolButton::clicked, this, &RenderGraphShaderNavigationBar::ForwardRequested);
    connect(mPin, &QToolButton::toggled, this, &RenderGraphShaderNavigationBar::PinToggled);
    connect(mStages, &RenderGraphStageBar::StageRequested, this, &RenderGraphShaderNavigationBar::StageRequested);
    connect(mReselect, &QToolButton::clicked, this, &RenderGraphShaderNavigationBar::ReselectRequested);
    connect(mUnpin, &QToolButton::clicked, this, &RenderGraphShaderNavigationBar::UnpinRequested);
}

void RenderGraphShaderNavigationBar::SetTarget(const RenderGraphShaderTarget& target,
                                               const QList<RenderGraphNodeStage>& stages,
                                               const QString& file)
{
    if (target.Node.isEmpty() == true)
    {
        mLocationText = file;
        mLocation->setToolTip(file.isEmpty() == true
                                  ? QString()
                                  : QStringLiteral("%1\nOpened without a pass: choose a stage on the canvas or in "
                                                   "Shader Explorer to show its pass here.")
                                        .arg(file));
    }
    else
    {
        mLocationText = DescribeRenderGraphShaderTarget(target);
        mLocation->setToolTip(QStringLiteral("%1\nProgram ID: %2\nManifest: %3\nGraph: %4 · %5")
                                  .arg(DescribeRenderGraphShaderTarget(target),
                                       target.Program,
                                       target.Manifest,
                                       target.Graph,
                                       target.Configuration));
    }
    mLocation->setAccessibleName(mLocationText);
    elideLocation();
    mStages->SetStages(target.Node, stages);
    mStages->setVisible(stages.size() > 1);
    // The Code header combines rows according to the location shown here.
    updateGeometry();
}

bool RenderGraphShaderNavigationBar::eventFilter(QObject* watched, QEvent* event)
{
    // The label's width changes with the window and with the Pin and history buttons' text.
    if (watched == mLocation && event->type() == QEvent::Resize)
    {
        elideLocation();
    }
    return QFrame::eventFilter(watched, event);
}

void RenderGraphShaderNavigationBar::elideLocation()
{
    mLocation->setText(mLocation->fontMetrics().elidedText(mLocationText, Qt::ElideMiddle, mLocation->width()));
}

void RenderGraphShaderNavigationBar::SetHistory(bool canGoBack, bool canGoForward)
{
    mBack->setEnabled(canGoBack);
    mForward->setEnabled(canGoForward);
}

void RenderGraphShaderNavigationBar::SetPin(bool isPinned, const QString& pin)
{
    {
        const QSignalBlocker blocker(mPin);
        mPin->setChecked(isPinned);
    }
    mPin->setText(isPinned == true ? QStringLiteral("Pinned") : QStringLiteral("Pin"));
    mPin->setAccessibleDescription(pin);
    if (isPinned == true && pin.isEmpty() == false)
    {
        mPin->setToolTip(QStringLiteral("Pinned: %1\nClick to release the pin.").arg(pin));
    }
    else
    {
        mPin->setToolTip(QStringLiteral("Keep this shader and its pass while you select other nodes. Canvas "
                                        "selection stops following into this tab; Back returns here."));
    }
}

void RenderGraphShaderNavigationBar::SetPinProblem(const QString& problem, bool canReselect)
{
    mPinProblem->setText(problem);
    mPinProblem->setVisible(problem.isEmpty() == false);
    mReselect->setVisible(problem.isEmpty() == false && canReselect == true);
    mUnpin->setVisible(problem.isEmpty() == false);
}

void RenderGraphShaderNavigationBar::ShowMessage(const QString& message)
{
    mMessage->setText(message);
    mMessage->setVisible(message.isEmpty() == false);
}

QString RenderGraphShaderNavigationBar::GetLocationText() const
{
    return mLocationText;
}

QString RenderGraphShaderNavigationBar::GetPinProblem() const
{
    return mPinProblem->text();
}

QString RenderGraphShaderNavigationBar::GetMessage() const
{
    return mMessage->text();
}

bool RenderGraphShaderNavigationBar::IsPinned() const
{
    return mPin->isChecked();
}
} // namespace ludus::editor
