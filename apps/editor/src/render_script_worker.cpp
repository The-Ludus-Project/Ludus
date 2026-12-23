#include "internal/render_script_worker.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>

namespace ludus::editor
{
#if QT_CONFIG(process)
namespace
{
/// One answer holds at most 64 commands.
constexpr qsizetype MAX_ANSWER_BYTES = qsizetype{64} * 1024;
} // namespace
#endif

QString FindRenderScriptWorker()
{
#if QT_CONFIG(process)
    QString path = qEnvironmentVariable("LUDUS_RENDER_SCRIPT_WORKER");
    if (path.isEmpty() == true)
    {
        path = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("ludus_render_script_worker"));
#    if defined(Q_OS_WIN)
        path += QStringLiteral(".exe");
#    endif
    }
    const QFileInfo information(path);
    return information.isFile() == true && information.isExecutable() == true ? information.absoluteFilePath()
                                                                              : QString();
#else
    return {};
#endif
}

RenderScriptWorker::RenderScriptWorker(QObject* parentOrNull) : QObject(parentOrNull)
{
    mAnswerTimer.setSingleShot(true);
    mAnswerTimer.setInterval(ANSWER_TIMEOUT_MILLISECONDS);
    connect(&mAnswerTimer, &QTimer::timeout, this, [this]() {
        fail(QStringLiteral("The script provider stopped answering and was ended. Run a script to start it again."));
    });
}

RenderScriptWorker::~RenderScriptWorker()
{
    Stop();
}

bool RenderScriptWorker::IsRunning() const noexcept
{
    return mProcessOrNull != nullptr;
}

#if QT_CONFIG(process)
bool RenderScriptWorker::Start(const QString& executable)
{
    if (mProcessOrNull != nullptr)
    {
        return true;
    }
    if (executable.isEmpty() == true)
    {
        return false;
    }
    mBuffer.clear();
    mOutstanding = 0;
    mProcessOrNull = new QProcess(this);
    mProcessOrNull->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(mProcessOrNull, &QProcess::readyReadStandardOutput, this, &RenderScriptWorker::read);
    connect(mProcessOrNull, &QProcess::finished, this, [this]() {
        fail(QStringLiteral("The script provider ended. Run a script to start it again."));
    });
    connect(mProcessOrNull, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
        {
            fail(QStringLiteral("The script provider could not start. Build ludus_render_script_worker again."));
        }
    });
    mProcessOrNull->start(executable, QStringList());
    return true;
}

void RenderScriptWorker::Send(const QJsonObject& request)
{
    if (mProcessOrNull == nullptr)
    {
        return;
    }
    mProcessOrNull->write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    ++mOutstanding;
    if (mAnswerTimer.isActive() == false)
    {
        mAnswerTimer.start();
    }
}

void RenderScriptWorker::read()
{
    mBuffer += mProcessOrNull->readAllStandardOutput();
    qsizetype end = mBuffer.indexOf('\n');
    while (end >= 0)
    {
        const QJsonDocument answer = QJsonDocument::fromJson(mBuffer.first(end));
        mBuffer.remove(0, end + 1);
        if (answer.isObject() == false || mOutstanding == 0)
        {
            fail(QStringLiteral("The script provider sent an unreadable answer and was ended. Build "
                                "ludus_render_script_worker again."));
            return;
        }
        --mOutstanding;
        if (mOutstanding == 0)
        {
            mAnswerTimer.stop();
        }
        else
        {
            mAnswerTimer.start();
        }
        Q_EMIT Answered(answer.object());
        if (mProcessOrNull == nullptr)
        {
            // The receiver stopped the worker.
            return;
        }
        end = mBuffer.indexOf('\n');
    }
    if (mBuffer.size() > MAX_ANSWER_BYTES)
    {
        fail(QStringLiteral("The script provider sent an oversized answer and was ended. Build "
                            "ludus_render_script_worker again."));
    }
}

void RenderScriptWorker::Stop()
{
    mAnswerTimer.stop();
    if (mProcessOrNull == nullptr)
    {
        return;
    }
    QProcess* process = mProcessOrNull;
    mProcessOrNull = nullptr;
    process->disconnect(this);
    process->kill();
    // The host holds no project state, so ending it needs no goodbye; reap it without blocking for long.
    constexpr foundation::int32 REAP_MILLISECONDS = 1000;
    static_cast<void>(process->waitForFinished(REAP_MILLISECONDS));
    process->deleteLater();
}
#else
bool RenderScriptWorker::Start(const QString&)
{
    return false;
}

void RenderScriptWorker::Send(const QJsonObject&) {}

void RenderScriptWorker::read() {}

void RenderScriptWorker::Stop() {}
#endif

void RenderScriptWorker::fail(const QString& reason)
{
    if (mProcessOrNull != nullptr)
    {
        Stop();
        Q_EMIT Stopped(reason);
    }
}
} // namespace ludus::editor
