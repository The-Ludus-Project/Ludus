#include "internal/play_capture_panel.h"

#include "internal/controller.h"
#include "internal/flow_layout.h"
#include "internal/luau_debug_adapter.h"

#include "design_tokens.h"

#include <ludus/foundation/base/types.h>

#include <QEvent>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionSpinBox>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
const QString PROVIDER = QStringLiteral("luau");
// Spin-box value that means the reviewer has not stated the field.
constexpr int UNSTATED = -1;
constexpr int MAX_EXPECTED_COMMANDS = 64;
constexpr int MAX_EXPECTED_TICK = 4096;
// Leading hexadecimal digits of a package key that a message shows.
constexpr qsizetype SHOWN_PACKAGE_DIGITS = 12;
// Script Debug identifiers are hexadecimal text.
constexpr int HEXADECIMAL = 16;
// Executions whose rule activity the panel keeps.
constexpr qsizetype MAX_RULE_ACTIVITY = 4;

QJsonArray GetDecisions(const QJsonObject& traceOrCapture)
{
    QJsonArray decisions;
    for (const QJsonValue value : traceOrCapture.value(QStringLiteral("events")).toArray())
    {
        if (value.toArray().at(0).toString() == QStringLiteral("decision"))
        {
            decisions.append(value);
        }
    }
    return decisions;
}

/// An expectation field that also fits its special text, which Qt's size hint does not measure.
class ExpectationSpinBox final : public QSpinBox
{
public:
    explicit ExpectationSpinBox(QWidget* parent) : QSpinBox(parent) {}

    [[nodiscard]] QSize sizeHint() const override
    {
        return expandHint(QSpinBox::sizeHint());
    }
    [[nodiscard]] QSize minimumSizeHint() const override
    {
        return expandHint(QSpinBox::minimumSizeHint());
    }

protected:
    void showEvent(QShowEvent* event) override
    {
        QSpinBox::showEvent(event);
        updateMinimumWidth();
    }
    void changeEvent(QEvent* event) override
    {
        QSpinBox::changeEvent(event);
        if (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange)
        {
            updateMinimumWidth();
        }
    }

private:
    [[nodiscard]] foundation::int32 getRequiredWidth(const QSize& size) const
    {
        QStyleOptionSpinBox option;
        initStyleOption(&option);
        option.rect = QRect(QPoint(0, 0), size);
        const QRect field = style()->subControlRect(QStyle::CC_SpinBox, &option, QStyle::SC_SpinBoxEditField, this);
        const foundation::int32 chrome = size.width() - field.width();
        const QMargins margins = lineEdit()->textMargins();
        return fontMetrics().horizontalAdvance(specialValueText()) + chrome + margins.left() + margins.right() +
               design::SPACING_SMALL;
    }
    [[nodiscard]] QSize expandHint(const QSize& hint) const
    {
        const foundation::int32 required = getRequiredWidth(hint);
        return QSize(hint.width() > required ? hint.width() : required, hint.height());
    }
    void updateMinimumWidth()
    {
        setMinimumWidth(sizeHint().width());
        updateGeometry();
        if (parentWidget() != nullptr)
        {
            parentWidget()->updateGeometry();
        }
    }
};

QSpinBox* MakeExpectation(QWidget* parent, const QString& name, int maximum)
{
    QSpinBox* value = new ExpectationSpinBox(parent);
    value->setObjectName(name);
    value->setRange(UNSTATED, maximum);
    value->setValue(UNSTATED);
    value->setSpecialValueText(QStringLiteral("Not stated"));
    return value;
}

/// Keep each expectation beside its label when the controls wrap.
QWidget* MakeLabelledExpectation(QWidget* parent, const QString& caption, QSpinBox* value)
{
    QWidget* group = new QWidget(parent);
    QHBoxLayout* layout = new QHBoxLayout(group);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    QLabel* label = new QLabel(caption, group);
    label->setBuddy(value);
    value->setAccessibleName(caption);
    layout->addWidget(label);
    layout->addWidget(value);
    return group;
}
} // namespace

PlayCapturePanel::PlayCapturePanel(EditorController& inoutController, QWidget* parentOrNull)
    : QWidget(parentOrNull), mController(inoutController)
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    // The expectations and capture buttons wrap in a narrow window instead of squeezing the spin boxes.
    FlowLayout* row = new FlowLayout(nullptr, design::SPACING_SMALL);
    row->setContentsMargins(0, 0, 0, 0);
    row->SetKeepsNaturalWidths(true);
    row->SetCentresItemsVertically(true);
    layout->addLayout(row);
    mCommands = MakeExpectation(this, QStringLiteral("playCaptureCommands"), MAX_EXPECTED_COMMANDS);
    row->addWidget(MakeLabelledExpectation(this, QStringLiteral("Expected commands"), mCommands));
    mTick = MakeExpectation(this, QStringLiteral("playCaptureTick"), MAX_EXPECTED_TICK);
    row->addWidget(MakeLabelledExpectation(this, QStringLiteral("at tick"), mTick));
    mCapture = new QPushButton(QStringLiteral("Capture Play"), this);
    mCapture->setToolTip(QStringLiteral("Save this Play run's inputs and decisions, the stated expectation and a "
                                        "bookmark at the selected rule or line before the last interaction."));
    row->addWidget(mCapture);
    mReplay = new QPushButton(QStringLiteral("Replay to Bookmark"), this);
    mReplay->setToolTip(QStringLiteral("Restart behavior, replay the captured interactions before the bookmark and "
                                       "stop at its line."));
    row->addWidget(mReplay);
    mSummarize = new QPushButton(QStringLiteral("Summarize Rule Activity"), this);
    mSummarize->setToolTip(QStringLiteral("Count this execution's fresh inputs, door rule evaluations and admitted "
                                          "door commands. Reading the trace does not change the game."));
    row->addWidget(mSummarize);
    mStatus = new QLabel(this);
    mStatus->setObjectName(QStringLiteral("playCaptureStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(mStatus);
    mActivityText = new QLabel(this);
    mActivityText->setObjectName(QStringLiteral("playRuleActivity"));
    mActivityText->setWordWrap(true);
    mActivityText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mActivityText->hide();
    layout->addWidget(mActivityText);
    connect(mCapture, &QPushButton::clicked, this, &PlayCapturePanel::capture);
    connect(mReplay, &QPushButton::clicked, this, &PlayCapturePanel::replay);
    connect(mSummarize, &QPushButton::clicked, this, [this]() { send(Step::Summary); });
    connect(&mController, &EditorController::StateChanged, this, &PlayCapturePanel::advance);
    refreshButtons();
}

void PlayCapturePanel::SetContext(const PlayCaptureContext& context)
{
    mContext = context;
    refreshButtons();
}

QString PlayCapturePanel::GetStatus() const
{
    return mStatus->text();
}

void PlayCapturePanel::refreshButtons()
{
    const bool isIdle = mStep == Step::Idle || mStep == Step::AwaitResume;
    mCapture->setEnabled(mContext.IsReady == true && isIdle == true && mContext.Root.isEmpty() == false);
    // Reading the trace works on a suspended script under Editor Pause. A replay restarts the behavior, and the
    // host takes no further debugger command until Play resumes.
    mReplay->setEnabled(mCapture->isEnabled() == true && mController.PlayState().Phase == PlayPhase::Running);
    mSummarize->setEnabled(mCapture->isEnabled() == true);
}

void PlayCapturePanel::setStatus(const QString& message)
{
    mStatus->setText(message);
}

void PlayCapturePanel::fail(const QString& message)
{
    mStep = Step::Idle;
    mIsAwaiting = false;
    setStatus(message);
    refreshButtons();
}

void PlayCapturePanel::capture()
{
    send(Step::Capture);
}

void PlayCapturePanel::replay()
{
    QString message;
    QJsonObject capture;
    if (ReadPlayCapture(GetPlayCapturePath(mContext.Root), capture, message) == false)
    {
        fail(message);
        return;
    }
    const PlayCaptureCheck check = CheckPlayCapture(capture, mContext.Package, PROVIDER);
    if (check.State != PlayCaptureState::Complete)
    {
        fail((check.State == PlayCaptureState::Mismatch ? QStringLiteral("Capture does not match this package. ")
                                                        : QStringLiteral("Capture is incomplete. ")) +
             check.Reasons.join(QLatin1Char(' ')));
        return;
    }
    const QString replayError = GetBookmarkReplayError(capture);
    if (replayError.isEmpty() == false)
    {
        fail(replayError);
        return;
    }
    mCaptureFile = capture;
    mBookmark = GetPlayCaptureBookmark(capture);
    send(mController.PlayState().ScriptStatus.isEmpty() == true ? Step::Inspect : Step::Restart);
}

void PlayCapturePanel::send(Step step)
{
    const QJsonObject& status = mController.PlayState().ScriptStatus;
    QJsonObject command;
    switch (step)
    {
        case Step::Capture:
        case Step::Summary:
        case Step::Compare:
            command = {{QStringLiteral("version"), 1}, {QStringLiteral("action"), QStringLiteral("trace")}};
            break;
        case Step::Inspect:
            command = {{QStringLiteral("version"), 1}, {QStringLiteral("action"), QStringLiteral("inspect")}};
            break;
        case Step::Restart:
            command = LuauDebugAdapter::MakeExecutionCommand(QStringLiteral("restart"), status);
            break;
        case Step::Interact:
        case Step::Stop:
            command = {
                {QStringLiteral("version"), 1},
                {QStringLiteral("action"), QStringLiteral("interact")},
                {QStringLiteral("session"), status.value(QStringLiteral("session"))},
                {QStringLiteral("execution"), status.value(QStringLiteral("execution"))},
                {QStringLiteral("stop"), status.value(QStringLiteral("stop"))},
                {QStringLiteral("asset"), mBookmark.Asset},
                {QStringLiteral("amount"), 1},
            };
            break;
        case Step::Breakpoint:
            command = LuauDebugAdapter::MakeBreakpointChange(
                mBookmark.Asset,
                QJsonObject{{QStringLiteral("line"), static_cast<qint64>(mBookmark.Line)}},
                true,
                status);
            break;
        case Step::Idle:
        case Step::AwaitResume:
            return;
    }
    mStep = step;
    mIsAwaiting = true;
    refreshButtons();
    mController.ScriptCommand(command);
    if (mStep == step && mIsAwaiting == true && mController.PlayState().ScriptBusy == false)
    {
        fail(QStringLiteral("Script Debug did not accept the request; wait for the current one, then try again."));
    }
}

void PlayCapturePanel::advance()
{
    if (mStep == Step::Idle)
    {
        return;
    }
    const PlaySnapshot& play = mController.PlayState();
    if (play.CanDebugScripts() == false)
    {
        fail(play.Phase == PlayPhase::Paused
                 ? QStringLiteral("Play was paused before the replay finished; resume Play and replay again.")
                 : QStringLiteral("Play stopped before the replay finished; start Play and replay again."));
        return;
    }
    if (mStep == Step::AwaitResume)
    {
        if (play.ScriptBusy == true || play.ScriptPaused == true)
        {
            return;
        }
        if (play.ScriptStatus.value(QStringLiteral("execution")).toString() != mResumeExecution)
        {
            mStep = Step::Idle;
            refreshButtons();
            return;
        }
        send(Step::Compare);
        return;
    }
    if (mIsAwaiting == false || play.ScriptBusy == true)
    {
        return;
    }
    mIsAwaiting = false;
    if (play.ScriptMessage.isEmpty() == false)
    {
        fail(QStringLiteral("Script Debug rejected the request: %1").arg(play.ScriptMessage));
        return;
    }
    finishStep(mStep);
}

void PlayCapturePanel::finishStep(Step step)
{
    const PlaySnapshot& play = mController.PlayState();
    const QJsonObject& status = play.ScriptStatus;
    switch (step)
    {
        case Step::Capture: {
            const QJsonObject& trace = play.ScriptTrace;
            const QJsonObject capture = MakePlayCapture(trace,
                                                        { .Commands = mCommands->value(), .Tick = mTick->value() },
                                                        {
                                                            .Interaction = CountPlayInteractions(trace),
                                                            .Asset = mContext.Asset,
                                                            .Line = mContext.BookmarkLine,
                                                        });
            const QString path = GetPlayCapturePath(mContext.Root);
            QString message;
            if (WritePlayCapture(path, capture, message) == false)
            {
                fail(message);
                return;
            }
            const PlayCaptureCheck check = CheckPlayCapture(capture, mContext.Package, PROVIDER);
            mStep = Step::Idle;
            setStatus(check.State == PlayCaptureState::Complete
                          ? QStringLiteral("Play capture saved to %1: %2 interactions, complete.")
                                .arg(path)
                                .arg(CountPlayInteractions(capture))
                          : QStringLiteral("Play capture saved to %1 but marked incomplete; it is not evidence. %2")
                                .arg(path, check.Reasons.join(QLatin1Char(' '))));
            break;
        }
        case Step::Summary: {
            const PlayRuleActivity activity = SummarizePlayTrace(play.ScriptTrace);
            for (qsizetype i = 0; i < mActivity.size(); ++i)
            {
                if (mActivity.at(i).Execution == activity.Execution)
                {
                    mActivity.removeAt(i);
                    break;
                }
            }
            mActivity.prepend(activity);
            if (mActivity.size() > MAX_RULE_ACTIVITY)
            {
                mActivity.removeLast();
            }
            QStringList lines;
            for (const PlayRuleActivity& entry : mActivity)
            {
                lines.append(DescribePlayRuleActivity(entry));
            }
            mActivityText->setText(lines.join(QLatin1Char('\n')));
            mActivityText->show();
            mStep = Step::Idle;
            break;
        }
        case Step::Inspect:
            send(Step::Restart);
            return;
        case Step::Restart:
            if (status.value(QStringLiteral("package")).toString() !=
                mCaptureFile.value(QStringLiteral("package")).toString())
            {
                fail(QStringLiteral("Play runs package %1, but the capture recorded %2. Capture Play again.")
                         .arg(status.value(QStringLiteral("package")).toString().left(SHOWN_PACKAGE_DIGITS),
                              mCaptureFile.value(QStringLiteral("package")).toString().left(SHOWN_PACKAGE_DIGITS)));
                return;
            }
            mRemainingInteractions = mBookmark.Interaction - 1;
            send(mRemainingInteractions > 0 ? Step::Interact : Step::Breakpoint);
            return;
        case Step::Interact:
            if (play.ScriptPaused == true)
            {
                fail(QStringLiteral(
                    "The replay stopped before the bookmark; clear other breakpoints and replay again."));
                return;
            }
            --mRemainingInteractions;
            send(mRemainingInteractions > 0 ? Step::Interact : Step::Breakpoint);
            return;
        case Step::Breakpoint:
            send(Step::Stop);
            return;
        case Step::Stop: {
            const QJsonObject frame = status.value(QStringLiteral("frames")).toArray().at(0).toObject();
            if (play.ScriptPaused == false || frame.value(QStringLiteral("line")).toInteger() != mBookmark.Line)
            {
                fail(QStringLiteral("The replay did not stop at line %1 before interaction %2; select a line the "
                                    "rule runs, capture again and replay.")
                         .arg(mBookmark.Line)
                         .arg(mBookmark.Interaction));
                return;
            }
            mStep = Step::AwaitResume;
            mResumeExecution = status.value(QStringLiteral("execution")).toString();
            setStatus(
                QStringLiteral("Stopped at the bookmark before interaction %1: line %2, invocation tick %3, "
                               "interactions %4, staged commands %5. Continue to compare with the capture.")
                    .arg(mBookmark.Interaction)
                    .arg(mBookmark.Line)
                    .arg(status.value(QStringLiteral("invocation_tick")).toString().toULongLong(nullptr, HEXADECIMAL))
                    .arg(status.value(QStringLiteral("interactions")).toInteger())
                    .arg(status.value(QStringLiteral("staged_commands")).toInteger()));
            break;
        }
        case Step::Compare: {
            const QJsonArray expected = GetDecisions(mCaptureFile);
            const QJsonArray resumed = GetDecisions(play.ScriptTrace);
            mStep = Step::Idle;
            setStatus(
                resumed == expected
                    ? QStringLiteral("Resumed replay matches the capture: %1 decisions.").arg(resumed.size())
                    : QStringLiteral("Resumed replay differs from the capture: %1 decisions recorded, %2 replayed.")
                          .arg(expected.size())
                          .arg(resumed.size()));
            break;
        }
        case Step::Idle:
        case Step::AwaitResume:
            break;
    }
    refreshButtons();
}
} // namespace ludus::editor
