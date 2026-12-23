#include "internal/render_callback_worker.h"

#include <ludus/foundation/base/byte_order.hpp>

#include <QCoreApplication>
#include <QFileInfo>
#include <QProcess>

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
/// Project output kept from one process. The rest is read and dropped so that the pipe never blocks the callback.
constexpr qsizetype MAX_PRINTED_BYTES = qsizetype{64} * 1024;
constexpr int SHUTDOWN_WAIT_MILLISECONDS = 1000;
constexpr foundation::float64 MILLISECONDS_PER_SECOND = 1000.0;

[[nodiscard]] BorrowedView<const uint8> MakeView(const QByteArray& bytes) noexcept
{
    return {reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())};
}

[[nodiscard]] BorrowedView<uint8> MakeWritableView(QByteArray& inoutBytes) noexcept
{
    return {reinterpret_cast<uint8*>(inoutBytes.data()), static_cast<usize>(inoutBytes.size())};
}

[[nodiscard]] QString DescribeSeconds(int32 milliseconds)
{
    return QString::number(milliseconds / MILLISECONDS_PER_SECOND);
}
} // namespace

RenderCallbackWorker::RenderCallbackWorker(QObject* parentOrNull) : QObject(parentOrNull)
{
    mDeadline.setSingleShot(true);
    connect(&mDeadline, &QTimer::timeout, this, [this]() {
        lose(mIsReady == false ? QStringLiteral("The callback worker did not start within %1 s. Look for slow static "
                                                "initialization in the callback sources, then choose Build & Apply.")
                                     .arg(DescribeSeconds(mDeadlines.ReadyMilliseconds))
                               : QStringLiteral("The callback did not return within %1 s and was stopped. Look for an "
                                                "endless loop, then choose Build & Apply.")
                                     .arg(DescribeSeconds(mDeadlines.EvaluationMilliseconds)));
    });
}

RenderCallbackWorker::~RenderCallbackWorker()
{
    stopProcess();
}

void RenderCallbackWorker::SetDeadlines(const RenderCallbackDeadlines& deadlines) noexcept
{
    mDeadlines = deadlines;
}

void RenderCallbackWorker::Launch(const QString& program, const QByteArray& digest, uint32 operationCount)
{
    Shutdown();
    mProgram = program;
    mDigest = digest;
    mOperationCount = operationCount;
    startProcess();
}

void RenderCallbackWorker::Shutdown()
{
    stopProcess();
    mIsRunning = false;
    mPendingFrame.clear();
}

void RenderCallbackWorker::startProcess()
{
    stopProcess();
    QProcess* process = new QProcess(this);
    mProcessOrNull = process;
    // The worker ends when its input closes. An Editor that quits does not leave a hung callback behind either.
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, process, [process]() {
        process->kill();
        static_cast<void>(process->waitForFinished(SHUTDOWN_WAIT_MILLISECONDS));
    });
    connect(process, &QProcess::readyReadStandardOutput, this, &RenderCallbackWorker::read);
    connect(process, &QProcess::readyReadStandardError, this, &RenderCallbackWorker::readErrors);
    // A start can fail inside start(), while the session still hands over the evaluation. Report it afterwards.
    connect(
        process,
        &QProcess::errorOccurred,
        this,
        [this, process](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart && mProcessOrNull == process)
            {
                lose(QStringLiteral("The callback worker could not start. Choose Build & Apply again."));
            }
        },
        Qt::QueuedConnection);
    connect(process, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        lose(status == QProcess::CrashExit
                 ? QStringLiteral("The callback crashed and its worker process ended. Check array bounds and pointers "
                                  "in the callback, then choose Build & Apply.")
                 : QStringLiteral("The callback worker ended early with exit code %1. Remove calls that exit the "
                                  "process, then choose Build & Apply.")
                       .arg(exitCode));
    });
    process->setWorkingDirectory(QFileInfo(mProgram).absolutePath());
    mDeadline.start(mDeadlines.ReadyMilliseconds);
    process->start(mProgram, QStringList());
}

void RenderCallbackWorker::stopProcess()
{
    mDeadline.stop();
    mIsReady = false;
    mReceived.clear();
    mPrintedBytes = 0;
    if (mProcessOrNull == nullptr)
    {
        return;
    }
    QProcess* process = mProcessOrNull;
    mProcessOrNull = nullptr;
    process->disconnect(this);
    if (process->state() == QProcess::NotRunning)
    {
        process->deleteLater();
        return;
    }
    // The application reaps the killed process, so neither a stop nor this object's destruction waits for it.
    process->setParent(QCoreApplication::instance());
    connect(process, &QProcess::finished, process, &QObject::deleteLater);
    process->kill();
}

bool RenderCallbackWorker::Start(const callbacks::Request& request,
                                 [[maybe_unused]] BorrowedView<uint8> outOutputs,
                                 [[maybe_unused]] callbacks::Status& outStatus) noexcept
{
    const usize payload = callbacks::EVENT_BYTES + request.Inputs.GetSize();
    mPendingFrame = QByteArray(static_cast<qsizetype>(callbacks::FRAME_HEADER_BYTES + payload), Qt::Uninitialized);
    const BorrowedView<uint8> frame = MakeWritableView(mPendingFrame);
    const bool isEncoded =
        callbacks::WriteFrameHeader(
            {
                .Kind = callbacks::FrameKind::Evaluate,
                .Operation = request.Operation,
                .PayloadBytes = static_cast<uint32>(payload),
                .Run = request.Context.Run,
            },
            frame) == true &&
        callbacks::WriteEvent(request.Context,
                              {frame.GetDataOrNull() + callbacks::FRAME_HEADER_BYTES, callbacks::EVENT_BYTES}) == true;
    if (isEncoded == false)
    {
        mPendingFrame.clear();
        outStatus = callbacks::Fail(callbacks::Outcome::Failed, "The inputs exceed one worker request.");
        return true;
    }
    for (usize index = 0; index < request.Inputs.GetSize(); ++index)
    {
        frame[callbacks::FRAME_HEADER_BYTES + callbacks::EVENT_BYTES + index] = request.Inputs[index];
    }
    mRun = request.Context.Run;
    mOperation = request.Operation;
    mOutputBytes = request.OutputBytes;
    mIsRunning = true;
    if (mProcessOrNull == nullptr)
    {
        startProcess();
    }
    else if (mIsReady == true)
    {
        sendPending();
    }
    return false;
}

void RenderCallbackWorker::Stop(uint64 run) noexcept
{
    if (mIsRunning == true && run == mRun)
    {
        Shutdown();
    }
}

void RenderCallbackWorker::sendPending()
{
    // A write to a process that just ended is lost; its finished signal then reports the evaluation.
    static_cast<void>(mProcessOrNull->write(mPendingFrame));
    mPendingFrame.clear();
    mDeadline.start(mDeadlines.EvaluationMilliseconds);
}

void RenderCallbackWorker::readErrors()
{
    const QByteArray chunk = mProcessOrNull->readAllStandardError();
    const QByteArray kept = chunk.left(MAX_PRINTED_BYTES - mPrintedBytes);
    mPrintedBytes += kept.size();
    if (kept.isEmpty() == false)
    {
        Q_EMIT Printed(QString::fromUtf8(kept));
    }
}

void RenderCallbackWorker::read()
{
    mReceived += mProcessOrNull->readAllStandardOutput();
    const QProcess* process = mProcessOrNull;
    // A receiver may stop or replace the process, which also clears the buffer.
    while (mProcessOrNull == process && mReceived.isEmpty() == false)
    {
        callbacks::FrameHeader header;
        const callbacks::HeaderStatus status = callbacks::ReadFrameHeader(MakeView(mReceived), header);
        const qsizetype size = static_cast<qsizetype>(callbacks::FRAME_HEADER_BYTES) + header.PayloadBytes;
        if (status == callbacks::HeaderStatus::Incomplete ||
            (status == callbacks::HeaderStatus::Ready && mReceived.size() < size))
        {
            return;
        }
        const QByteArray payload =
            mReceived.mid(static_cast<qsizetype>(callbacks::FRAME_HEADER_BYTES), header.PayloadBytes);
        mReceived.remove(0, size);
        if (status == callbacks::HeaderStatus::Invalid || readFrame(header, payload) == false)
        {
            lose(QStringLiteral(
                "The callback worker does not match this Editor or its plan. Choose Build & Apply again."));
            return;
        }
    }
}

bool RenderCallbackWorker::readFrame(const callbacks::FrameHeader& header, const QByteArray& payload)
{
    if (header.Kind == callbacks::FrameKind::Hello)
    {
        uint32 count = 0;
        const QByteArray encoded = payload.mid(static_cast<qsizetype>(callbacks::DIGEST_BYTES));
        if (mIsReady == true || payload.startsWith(mDigest) == false || encoded.size() != sizeof(count) ||
            foundation::TryReadLittleEndian(MakeView(encoded), count) == false || count != mOperationCount)
        {
            return false;
        }
        mIsReady = true;
        mDeadline.stop();
        if (mIsRunning == true)
        {
            sendPending();
        }
        Q_EMIT Ready();
        return true;
    }
    if (mIsReady == false || mIsRunning == false || header.Run != mRun || header.Operation != mOperation)
    {
        return false;
    }
    if (header.Kind == callbacks::FrameKind::TraceRecord)
    {
        callbacks::TraceRecord record;
        if (callbacks::ReadTraceRecord(MakeView(payload), record) == false)
        {
            return false;
        }
        Q_EMIT Traced(header.Operation, header.Run, record);
        return true;
    }
    callbacks::Status status;
    const usize prefix = callbacks::ReadStatus(MakeView(payload), status);
    const QByteArray outputs = payload.mid(static_cast<qsizetype>(prefix));
    if (header.Kind != callbacks::FrameKind::Result || prefix == 0 ||
        static_cast<uint32>(outputs.size()) != (status.Code == callbacks::Outcome::Ready ? mOutputBytes : 0))
    {
        return false;
    }
    mDeadline.stop();
    mIsRunning = false;
    Q_EMIT Completed(header.Run, status, outputs, false);
    return true;
}

void RenderCallbackWorker::lose(const QString& reason)
{
    // Show what the project printed before it stopped.
    if (mProcessOrNull != nullptr)
    {
        readErrors();
    }
    const bool wasReady = mIsReady;
    const bool wasRunning = mIsRunning;
    const uint64 run = mRun;
    Shutdown();
    if (wasRunning == true)
    {
        const QByteArray text = reason.toUtf8();
        Q_EMIT Completed(
            run,
            callbacks::Fail(callbacks::Outcome::Failed, {text.constData(), static_cast<usize>(text.size())}, "", 0),
            {},
            true);
        return;
    }
    if (wasReady == false)
    {
        Q_EMIT Rejected(reason);
    }
}
} // namespace ludus::editor
