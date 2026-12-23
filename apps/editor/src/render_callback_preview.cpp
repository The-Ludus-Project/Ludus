#include "internal/render_callback_preview.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalBlocker>

namespace ludus::editor
{
namespace callbacks = runtime::render_callbacks;
using foundation::BorrowedView;
using foundation::int32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

namespace
{
/// Rows kept in the trace view.
constexpr qsizetype MAX_TRACE_ROWS = 1000;
/// Time for the replay program, which evaluates every callback up to a few times.
constexpr int32 REPLAY_EVALUATIONS = 4;
constexpr int SHOWN_DIGITS = 9;
constexpr uint64 ONE_BIT = 1;

[[nodiscard]] QString MakeText(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

[[nodiscard]] QByteArray MakeBytes(BorrowedView<const uint8> view)
{
    return {reinterpret_cast<const char*>(view.GetDataOrNull()), static_cast<qsizetype>(view.GetSize())};
}

template <typename Object, typename... Arguments>
[[nodiscard]] foundation::core::UniquePtr<Object> MakeOwned(Arguments&&... arguments)
{
    Object* created = new Object(foundation::Forward<Arguments>(arguments)...);
    return foundation::core::UniquePtr<Object>(created);
}
} // namespace

RenderCallbackPreview::RenderCallbackPreview(QObject* parentOrNull) : QObject(parentOrNull)
{
    mReplayDeadline.setSingleShot(true);
    connect(&mReplayDeadline, &QTimer::timeout, this, [this]() {
        endComparison(false,
                      QStringLiteral("The player check did not finish in time. Look for an endless loop in a callback "
                                     "that uses static state."));
    });
}

RenderCallbackPreview::~RenderCallbackPreview()
{
    const QSignalBlocker blocker(this);
    Clear();
}

void RenderCallbackPreview::SetDeadlines(const RenderCallbackDeadlines& deadlines) noexcept
{
    mDeadlines = deadlines;
}

RenderCallbackPreview::Instance& RenderCallbackPreview::getInstance(Role role) noexcept
{
    return role == Role::Accepted ? mAccepted : role == Role::Candidate ? mCandidate : mComparison;
}

void RenderCallbackPreview::retire(Instance& inoutInstance)
{
    // The session stops its run through the worker, so it goes first. The worker may be the sender of the signal
    // being handled, so it is deleted from the event loop.
    inoutInstance.Session = nullptr;
    if (inoutInstance.Worker.Get() != nullptr)
    {
        inoutInstance.Worker->disconnect();
        inoutInstance.Worker->Shutdown();
        inoutInstance.Worker.Release()->deleteLater();
    }
    inoutInstance.Generation = nullptr;
}

bool RenderCallbackPreview::makeInstance(Instance& outInstance, const QString& directory, Role role, QString& outError)
{
    outInstance.Generation = RenderCallbackGeneration::Load(directory, outError);
    if (outInstance.Generation.Get() == nullptr)
    {
        return false;
    }
    outInstance.Worker = MakeOwned<RenderCallbackWorker>(this);
    outInstance.Worker->SetDeadlines(mDeadlines);
    outInstance.Session = MakeOwned<callbacks::Session>();
    connectWorker(*outInstance.Worker, role);
    if (outInstance.Session->Activate(outInstance.Generation->GetPlan(), *outInstance.Worker) !=
        callbacks::SessionStatus::Idle)
    {
        outError =
            QStringLiteral("The built callback plan does not match this Editor. Choose Project > Set Up Project, "
                           "select this Editor's engine, then choose Build & Apply.");
        return false;
    }
    return true;
}

void RenderCallbackPreview::connectWorker(RenderCallbackWorker& inoutWorker, Role role)
{
    const RenderCallbackWorker* sender = &inoutWorker;
    // An accepted candidate changes its role, so the role is looked up when a signal arrives.
    const auto find = [this, sender, role]() {
        return role == Role::Candidate && mAccepted.Worker.Get() == sender ? Role::Accepted : role;
    };
    connect(&inoutWorker,
            &RenderCallbackWorker::Completed,
            this,
            [this, find](uint64 run, const callbacks::Status& status, const QByteArray& outputs, bool isProcessLost) {
                const Role current = find();
                callbacks::Session& session = *getInstance(current).Session;
                static_cast<void>(session.Complete(
                    run,
                    status,
                    {reinterpret_cast<const uint8*>(outputs.constData()), static_cast<usize>(outputs.size())}));
                if (isProcessLost == true && current == Role::Candidate)
                {
                    rejectCandidate(MakeText(status.Message.GetView()));
                    return;
                }
                advance(current);
            });
    connect(&inoutWorker, &RenderCallbackWorker::Ready, this, [this, find]() {
        // The first launch of a candidate or comparison only checks the plan. Later starts serve an evaluation.
        const Role current = find();
        if (current != Role::Accepted && getInstance(current).Session->GetEvaluationCount() == 0)
        {
            advance(current);
        }
    });
    connect(&inoutWorker, &RenderCallbackWorker::Rejected, this, [this, find](const QString& reason) {
        const Role current = find();
        if (current == Role::Candidate)
        {
            rejectCandidate(reason);
        }
        else if (current == Role::Comparison)
        {
            endComparison(false, reason);
        }
        // An idle accepted worker that ends starts again with the next evaluation.
    });
    connect(&inoutWorker,
            &RenderCallbackWorker::Traced,
            this,
            [this, find](uint32 operation, uint64 run, const callbacks::TraceRecord& record) {
                const Role current = find();
                if (current == Role::Comparison)
                {
                    return;
                }
                const RenderCallbackGeneration& generation = *getInstance(current).Generation;
                addTrace(
                {
                    .Operation = generation.GetOperations().value(operation).Id,
                    .Run = run,
                    .Label = MakeText(record.Label.GetView()),
                    .Value = record.HasValue == true ? QString::number(record.Value, 'g', SHOWN_DIGITS) : QString(),
                    .File = MakeText(record.File.GetView()),
                    .Line = static_cast<int32>(record.Line),
                });
            });
    connect(&inoutWorker, &RenderCallbackWorker::Printed, this, [this, find](const QString& text) {
        if (find() == Role::Comparison)
        {
            return;
        }
        for (const QString& line : text.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
        {
            RenderCallbackTrace trace;
            trace.Label = line;
            addTrace(trace);
        }
    });
}

void RenderCallbackPreview::addTrace(const RenderCallbackTrace& trace)
{
    if (mTrace.size() >= MAX_TRACE_ROWS)
    {
        mTrace.removeFirst();
    }
    mTrace.append(trace);
    Q_EMIT Changed();
}

void RenderCallbackPreview::advance(Role role)
{
    if (getInstance(role).Session->Advance() == callbacks::SessionStatus::Waiting)
    {
        Q_EMIT Changed();
        return;
    }
    if (role == Role::Candidate)
    {
        finishCandidate();
    }
    else if (role == Role::Comparison)
    {
        mIsComparisonReady = true;
        finishComparison();
    }
    else
    {
        Q_EMIT Changed();
    }
}

void RenderCallbackPreview::Apply(const QString& directory)
{
    static_cast<void>(Cancel());
    retire(mCandidate);
    mTrace.clear();
    mKept.clear();
    mReset.clear();
    QString error;
    if (makeInstance(mCandidate, directory, Role::Candidate, error) == false)
    {
        rejectCandidate(error);
        return;
    }
    const RenderCallbackGeneration& generation = *mCandidate.Generation;
    const uint64 kept = mAccepted.Session.Get() != nullptr ? mCandidate.Session->Retain(*mAccepted.Session) : 0;
    for (qsizetype index = 0; index < generation.GetVariables().size(); ++index)
    {
        const QString& id = generation.GetVariables().at(index).Id;
        if ((kept & (ONE_BIT << index)) != 0)
        {
            mKept.append(id);
        }
        else if (mAccepted.Generation.Get() != nullptr)
        {
            // A value is reset when it existed and its declaration changed. An input shows its new default.
            const int32 previous = mAccepted.Generation->FindVariable(id);
            const callbacks::SessionPlan before = mAccepted.Generation->GetPlan();
            if (previous >= 0 && before.Slots[static_cast<usize>(previous)].Contract !=
                                     generation.GetPlan().Slots[static_cast<usize>(index)].Contract)
            {
                mReset.append(id);
            }
        }
    }
    if (mAccepted.Generation.Get() != nullptr)
    {
        for (const RenderCallbackVariable& variable : mAccepted.Generation->GetVariables())
        {
            if (generation.FindVariable(variable.Id) < 0)
            {
                mReset.append(variable.Id);
            }
        }
    }
    mCandidate.Worker->Launch(generation.GetWorkerPath(),
                              generation.GetDigest(),
                              static_cast<uint32>(generation.GetOperations().size()));
    Q_EMIT Changed();
}

void RenderCallbackPreview::finishCandidate()
{
    retire(mAccepted);
    mAccepted.Generation = foundation::Move(mCandidate.Generation);
    mAccepted.Worker = foundation::Move(mCandidate.Worker);
    mAccepted.Session = foundation::Move(mCandidate.Session);
    Q_EMIT Changed();
    Q_EMIT Applied(mKept, mReset);
}

void RenderCallbackPreview::rejectCandidate(const QString& reason)
{
    retire(mCandidate);
    Q_EMIT Changed();
    Q_EMIT CandidateRejected(reason);
}

void RenderCallbackPreview::Clear()
{
    if (mReplayOrNull != nullptr)
    {
        endComparison(false, {});
    }
    retire(mCandidate);
    retire(mAccepted);
    mTrace.clear();
    Q_EMIT Changed();
}

RenderCallbackPreviewState RenderCallbackPreview::GetState() const noexcept
{
    if (mCandidate.Session.Get() != nullptr)
    {
        return RenderCallbackPreviewState::Checking;
    }
    if (mComparison.Session.Get() != nullptr)
    {
        return RenderCallbackPreviewState::Comparing;
    }
    if (mAccepted.Session.Get() == nullptr)
    {
        return RenderCallbackPreviewState::Empty;
    }
    return mAccepted.Session->IsBusy() == true ? RenderCallbackPreviewState::Running
                                               : RenderCallbackPreviewState::Ready;
}

bool RenderCallbackPreview::beginCommand()
{
    if (GetState() != RenderCallbackPreviewState::Ready)
    {
        return false;
    }
    mTrace.clear();
    return true;
}

bool RenderCallbackPreview::Run(const QString& operation)
{
    if (beginCommand() == false)
    {
        return false;
    }
    const int32 index = mAccepted.Generation->FindOperation(operation);
    if (index < 0 || mAccepted.Generation->GetOperations().at(index).IsNative == false ||
        mAccepted.Session->RequestRun(static_cast<uint32>(index)) == false)
    {
        return false;
    }
    advance(Role::Accepted);
    return true;
}

bool RenderCallbackPreview::Retry(const QString& operation)
{
    if (beginCommand() == false)
    {
        return false;
    }
    const int32 index = mAccepted.Generation->FindOperation(operation);
    if (index < 0 || mAccepted.Session->RequestRetry(static_cast<uint32>(index)) == false)
    {
        return false;
    }
    advance(Role::Accepted);
    return true;
}

bool RenderCallbackPreview::Reset()
{
    if (beginCommand() == false)
    {
        return false;
    }
    // A new process also forgets static variables of the project.
    mAccepted.Session->Retire();
    mAccepted.Worker->Shutdown();
    static_cast<void>(mAccepted.Session->Activate(mAccepted.Generation->GetPlan(), *mAccepted.Worker));
    advance(Role::Accepted);
    return true;
}

bool RenderCallbackPreview::Cancel()
{
    switch (GetState())
    {
        case RenderCallbackPreviewState::Checking:
            rejectCandidate(QStringLiteral("Stopped before the new build was accepted. Choose Build & Apply to try "
                                           "again."));
            return true;
        case RenderCallbackPreviewState::Comparing:
            endComparison(false, QStringLiteral("The player check was stopped."));
            return true;
        case RenderCallbackPreviewState::Running:
            static_cast<void>(mAccepted.Session->Cancel());
            Q_EMIT Changed();
            return true;
        case RenderCallbackPreviewState::Empty:
        case RenderCallbackPreviewState::Ready:
            break;
    }
    return false;
}

bool RenderCallbackPreview::CheckPlayerPath()
{
    if (GetState() != RenderCallbackPreviewState::Ready)
    {
        return false;
    }
    mIsComparisonReady = false;
    mIsReplayReady = false;
    QString error;
    if (makeInstance(mComparison, mAccepted.Generation->GetDirectory(), Role::Comparison, error) == false ||
        mComparison.Session->RequestReplay() == false)
    {
        endComparison(false, error);
        return true;
    }
    const RenderCallbackGeneration& generation = *mComparison.Generation;
    QProcess* process = new QProcess(this);
    mReplayOrNull = process;
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, process, &QProcess::kill);
    connect(process, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        if (status == QProcess::CrashExit || exitCode != 0)
        {
            endComparison(false,
                          QStringLiteral("The statically registered program stopped before it finished. Fix the "
                                         "callback that depends on its process, then choose Build & Apply."));
            return;
        }
        mIsReplayReady = true;
        finishComparison();
    });
    // A start can fail inside start(), so the report waits for the event loop.
    connect(
        process,
        &QProcess::errorOccurred,
        this,
        [this, process](QProcess::ProcessError problem) {
            if (problem == QProcess::FailedToStart && mReplayOrNull == process)
            {
                endComparison(false, QStringLiteral("The player check could not start. Choose Build & Apply again."));
            }
        },
        Qt::QueuedConnection);
    process->setProcessChannelMode(QProcess::SeparateChannels);
    process->setStandardErrorFile(QProcess::nullDevice());
    process->setWorkingDirectory(generation.GetDirectory());
    const int32 operations = static_cast<int32>(generation.GetOperations().size());
    mReplayDeadline.start(mDeadlines.ReadyMilliseconds +
                          mDeadlines.EvaluationMilliseconds * REPLAY_EVALUATIONS * operations);
    process->start(generation.GetReplayPath(), QStringList());
    mComparison.Worker->Launch(generation.GetWorkerPath(), generation.GetDigest(), static_cast<uint32>(operations));
    Q_EMIT Changed();
    return true;
}

void RenderCallbackPreview::finishComparison()
{
    if (mIsComparisonReady == false || mIsReplayReady == false)
    {
        return;
    }
    // Project text may precede the report, which is the last line.
    const QJsonObject report =
        QJsonDocument::fromJson(mReplayOrNull->readAllStandardOutput().trimmed().split('\n').last()).object();
    const callbacks::Session& session = *mComparison.Session;
    const RenderCallbackGeneration& generation = *mComparison.Generation;
    const QJsonArray values = report.value(QStringLiteral("values")).toArray();
    const QJsonArray states = report.value(QStringLiteral("operations")).toArray();
    if (report.value(QStringLiteral("digest")).toString().toLatin1() != generation.GetDigest() ||
        values.size() != generation.GetVariables().size() || states.size() != generation.GetOperations().size())
    {
        endComparison(false, QStringLiteral("The player check reported another build. Choose Build & Apply again."));
        return;
    }
    for (qsizetype index = 0; index < states.size(); ++index)
    {
        if (states.at(index).toInt() != static_cast<int>(session.GetOperationState(static_cast<uint32>(index))))
        {
            endComparison(false,
                          QStringLiteral("%1 finished differently in the player and in the preview. Remove static "
                                         "state, time or random input from it.")
                              .arg(generation.GetOperations().at(index).Id));
            return;
        }
    }
    for (qsizetype index = 0; index < values.size(); ++index)
    {
        if (QByteArray::fromHex(values.at(index).toString().toLatin1()) !=
            MakeBytes(session.GetValue(static_cast<uint32>(index))))
        {
            endComparison(false,
                          QStringLiteral("%1 differs between the player and the preview. Remove static state, time or "
                                         "random input from its callback.")
                              .arg(generation.GetVariables().at(index).Id));
            return;
        }
    }
    endComparison(true,
                  QStringLiteral("The statically registered callbacks produced the same %1 values as the preview in "
                                 "%2 evaluations.")
                      .arg(values.size())
                      .arg(session.GetEvaluationCount()));
}

void RenderCallbackPreview::endComparison(bool isEqual, const QString& message)
{
    mReplayDeadline.stop();
    if (mReplayOrNull != nullptr)
    {
        QProcess* process = mReplayOrNull;
        mReplayOrNull = nullptr;
        process->disconnect(this);
        process->setParent(QCoreApplication::instance());
        if (process->state() == QProcess::NotRunning)
        {
            process->deleteLater();
        }
        else
        {
            connect(process, &QProcess::finished, process, &QObject::deleteLater);
            process->kill();
        }
    }
    retire(mComparison);
    Q_EMIT Changed();
    Q_EMIT PlayerPathChecked(isEqual, message);
}

QString RenderCallbackPreview::DescribeValue(const QString& variable) const
{
    const int32 index = mAccepted.Generation.Get() != nullptr ? mAccepted.Generation->FindVariable(variable) : -1;
    return index < 0
               ? QString()
               : mAccepted.Generation->DescribeValue(index, mAccepted.Session->GetValue(static_cast<uint32>(index)));
}
} // namespace ludus::editor
