#pragma once

// The Editor's side of one preview worker process for project C++ render callbacks (RV4). The worker is a separate
// program with the user's own permissions, not a sandbox. Nothing here waits for it.

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/runtime/render_callbacks/session.hpp>

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTimer>

QT_BEGIN_NAMESPACE
class QProcess;
QT_END_NAMESPACE

namespace ludus::editor
{
inline constexpr foundation::int32 WORKER_READY_MILLISECONDS = 10000;
inline constexpr foundation::int32 WORKER_EVALUATION_MILLISECONDS = 5000;

/// Time limits for one worker process.
struct RenderCallbackDeadlines final
{
    /// From process start to its announcement.
    foundation::int32 ReadyMilliseconds = WORKER_READY_MILLISECONDS;
    /// For one evaluation.
    foundation::int32 EvaluationMilliseconds = WORKER_EVALUATION_MILLISECONDS;
};

/// Runs a session's evaluations in one worker process, restarting it for the next evaluation after a crash, a
/// timeout or a stop. A result of an earlier process or run can never arrive. GUI thread only.
class RenderCallbackWorker final : public QObject, public runtime::render_callbacks::Executor
{
    Q_OBJECT
public:
    explicit RenderCallbackWorker(QObject* parentOrNull = nullptr);
    /// Kills the process without waiting for it.
    ~RenderCallbackWorker() override;
    RenderCallbackWorker(const RenderCallbackWorker&) = delete;
    RenderCallbackWorker& operator=(const RenderCallbackWorker&) = delete;

    void SetDeadlines(const RenderCallbackDeadlines& deadlines) noexcept;
    /// Start program and check that it announces digest and operationCount. Ready or Rejected follows.
    void Launch(const QString& program, const QByteArray& digest, foundation::uint32 operationCount);
    /// Kill the process and drop its work silently.
    void Shutdown();

    /// Send one evaluation, starting the process again when it stopped. Completed always follows unless Stop is
    /// called first.
    [[nodiscard]] bool Start(const runtime::render_callbacks::Request& request,
                             foundation::BorrowedView<foundation::uint8> outOutputs,
                             runtime::render_callbacks::Status& outStatus) noexcept override;
    /// Kill the process if it runs this evaluation. Nothing is reported.
    void Stop(foundation::uint64 run) noexcept override;

    /// Whether the process announced a matching plan and still runs.
    [[nodiscard]] LUDUS_INLINE bool IsReady() const noexcept
    {
        return mIsReady;
    }

Q_SIGNALS:
    /// The process announced the expected plan.
    void Ready();
    /// The process never became ready. The reason names the next step.
    void Rejected(const QString& reason);
    /// One evaluation finished. A crash or timeout is a Failed status without outputs.
    void Completed(foundation::uint64 run,
                   const ludus::runtime::render_callbacks::Status& status,
                   const QByteArray& outputs,
                   bool isProcessLost);
    /// One trace record of the current evaluation.
    void Traced(foundation::uint32 operation,
                foundation::uint64 run,
                const ludus::runtime::render_callbacks::TraceRecord& record);
    /// Text the project printed to standard output or standard error, bounded per process.
    void Printed(const QString& text);

private:
    void startProcess();
    void stopProcess();
    void read();
    void readErrors();
    [[nodiscard]] bool readFrame(const runtime::render_callbacks::FrameHeader& header, const QByteArray& payload);
    void sendPending();
    void lose(const QString& reason);

    QProcess* mProcessOrNull = nullptr;
    QTimer mDeadline;
    RenderCallbackDeadlines mDeadlines;
    QString mProgram;
    QByteArray mDigest;
    foundation::uint32 mOperationCount = 0;
    QByteArray mReceived;
    QByteArray mPendingFrame;
    foundation::uint64 mRun = 0;
    foundation::uint32 mOperation = 0;
    foundation::uint32 mOutputBytes = 0;
    qsizetype mPrintedBytes = 0;
    bool mIsRunning = false;
    bool mIsReady = false;
};
} // namespace ludus::editor
