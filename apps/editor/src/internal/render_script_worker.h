#pragma once

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

class QProcess;

namespace ludus::editor
{
/// The provider process beside the Editor, or the LUDUS_RENDER_SCRIPT_WORKER override. Empty when this build has
/// none: it is built only with LUDUS_BUILD_RENDER_SCRIPTS.
[[nodiscard]] QString FindRenderScriptWorker();

/// @brief Carries RenderScriptSession requests to the provider process and its answers back.
///
/// Requests are written without waiting. A worker that ends, answers with something else, or stays silent for
/// ANSWER_TIMEOUT_MILLISECONDS is ended and reported once with Stopped. GUI thread only.
class RenderScriptWorker final : public QObject
{
    Q_OBJECT
public:
    /// Callbacks are bounded to a few thousand interpreter steps, so a longer silence means the process is stuck.
    static constexpr foundation::int32 ANSWER_TIMEOUT_MILLISECONDS = 5000;

    explicit RenderScriptWorker(QObject* parentOrNull = nullptr);
    ~RenderScriptWorker() override;
    RenderScriptWorker(const RenderScriptWorker&) = delete;
    RenderScriptWorker& operator=(const RenderScriptWorker&) = delete;

    /// Start executable; an already running worker is kept. False when it is missing or processes are unavailable.
    [[nodiscard]] bool Start(const QString& executable);
    [[nodiscard]] bool IsRunning() const noexcept;
    /// Queue one request. Ignored while no worker runs.
    void Send(const QJsonObject& request);
    /// End the worker without reporting it.
    void Stop();

Q_SIGNALS:
    void Answered(const QJsonObject& answer);
    /// The worker ended unexpectedly; reason names the cause and the next step.
    void Stopped(const QString& reason);

private:
    void read();
    void fail(const QString& reason);

    QProcess* mProcessOrNull = nullptr;
    QTimer mAnswerTimer;
    QByteArray mBuffer;
    foundation::int32 mOutstanding = 0;
};
} // namespace ludus::editor
