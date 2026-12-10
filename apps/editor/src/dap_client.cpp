#include "internal/dap_client.h"

#if !defined(Q_OS_WASM)
#    include <ludus/foundation/base/parse_number.hpp>

#    include "ludus_editor_formatter_config.h"

#    include <QDir>
#    include <QFileInfo>
#    include <QJsonDocument>
#    include <QProcess>
#    include <QStandardPaths>
#    include <QSysInfo>
#endif

namespace ludus::editor
{
#if !defined(Q_OS_WASM)
namespace
{
constexpr qsizetype MAX_DAP_BYTES = 4 * 1024 * 1024; // ludus-style: magic-number 4 MiB stdio frame budget
constexpr qsizetype MAX_HEADER_BYTES = 8192;
constexpr qsizetype MAX_PENDING_REQUESTS = 256;
constexpr int REQUEST_TIMEOUT_MILLISECONDS = 10000;
constexpr int DISCONNECT_TIMEOUT_MILLISECONDS = 1500;
constexpr int MAX_SEQUENCE = 2147483647;
constexpr qsizetype FRAMING_END_BYTES = 4;
} // namespace
// Thanks to Microsoft for the Debug Adapter Protocol specification. The editor uses its
// stdio Content-Length framing and correlates responses by request_seq and command.
// https://microsoft.github.io/debug-adapter-protocol/specification
QString FindPinnedLldbDap()
{
    const QString major = QString::fromLatin1(formatter_config::CLANGD_VERSION).section(QLatin1Char('.'), 0, 0);
    const QString program = QStringLiteral("lldb-dap");
    const QString versioned = QStandardPaths::findExecutable(program + QLatin1Char('-') + major);
    if (versioned.isEmpty() == false)
    {
        return versioned;
    }
    const QDir compilerDirectory = QFileInfo(QString::fromUtf8(formatter_config::DEFAULT_CLANGD_PROGRAM)).absoluteDir();
    const QString candidate = compilerDirectory.filePath(
        program + (QSysInfo::productType() == QStringLiteral("windows") ? QStringLiteral(".exe") : QString()));
    return QFileInfo(candidate).isExecutable() == true ? candidate : QString();
}

DapClient::DapClient(QObject* parentOrNull) : QObject(parentOrNull)
{
    mDeadline.setSingleShot(true);
    connect(&mDeadline, &QTimer::timeout, this, [this]() {
        finish(mDisconnectRequest != 0
                   ? QStringLiteral("Disconnected.")
                   : QStringLiteral("The adapter timed out. Reattach to the current Play session."));
    });
}

void DapClient::Start(const QString& program, const QStringList& arguments)
{
    if (mProcessOrNull != nullptr)
    {
        return;
    }
    QProcess* process = new QProcess(this);
    mProcessOrNull = process;
    connect(process, &QProcess::started, this, &DapClient::Started);
    connect(process, &QProcess::readyReadStandardOutput, this, &DapClient::readFrames);
    connect(process, &QProcess::readyReadStandardError, process, [process]() {
        static_cast<void>(process->readAllStandardError());
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError) {
        finish(QStringLiteral("lldb-dap failed: %1. Check the pinned LLVM installation and reattach.")
                   .arg(process->errorString()));
    });
    connect(process, &QProcess::finished, this, [this]() {
        finish(QStringLiteral("lldb-dap exited. Reattach to the current Play session."));
    });
    mDeadline.start(REQUEST_TIMEOUT_MILLISECONDS);
    process->start(program, arguments);
}

bool DapClient::IsActive() const noexcept
{
    return mProcessOrNull != nullptr;
}

qint64 DapClient::GetProcessId() const noexcept
{
    return mProcessOrNull != nullptr ? mProcessOrNull->processId() : 0;
}

int DapClient::Request(const QString& command, const QJsonObject& arguments)
{
    if (mProcessOrNull == nullptr || mIsFinishing == true || mDisconnectRequest != 0 || mSequence == MAX_SEQUENCE ||
        mPending.size() >= MAX_PENDING_REQUESTS)
    {
        return 0;
    }
    const int sequence = ++mSequence;
    mPending.insert(sequence, command);
    if (send({{QStringLiteral("seq"), sequence},
              {QStringLiteral("type"), QStringLiteral("request")},
              {QStringLiteral("command"), command},
              {QStringLiteral("arguments"), arguments}}) == false)
    {
        finish(QStringLiteral("Could not send a bounded DAP request. Reattach to Play."));
        return 0;
    }
    if (mDeadline.isActive() == false)
    {
        mDeadline.start(REQUEST_TIMEOUT_MILLISECONDS);
    }
    return sequence;
}

void DapClient::Disconnect(bool shouldTerminateDebuggee)
{
    if (mDisconnectRequest != 0 || IsActive() == false)
    {
        return;
    }
    mDisconnectRequest =
        Request(QStringLiteral("disconnect"), {{QStringLiteral("terminateDebuggee"), shouldTerminateDebuggee}});
    if (mDisconnectRequest != 0)
    {
        mDeadline.start(DISCONNECT_TIMEOUT_MILLISECONDS);
    }
}

bool DapClient::send(const QJsonObject& message)
{
    const QByteArray body = QJsonDocument(message).toJson(QJsonDocument::Compact);
    if (body.size() > MAX_DAP_BYTES || mProcessOrNull->bytesToWrite() > MAX_DAP_BYTES)
    {
        return false;
    }
    const QByteArray frame =
        QByteArrayLiteral("Content-Length: ") + QByteArray::number(body.size()) + QByteArrayLiteral("\r\n\r\n") + body;
    return mProcessOrNull->write(frame) == frame.size();
}

void DapClient::readFrames()
{
    if (mProcessOrNull->bytesAvailable() + mInput.size() > MAX_DAP_BYTES)
    {
        finish(QStringLiteral("DAP input exceeded its byte budget. Reattach to Play."));
        return;
    }
    mInput += mProcessOrNull->readAllStandardOutput();
    while (mProcessOrNull != nullptr && mInput.isEmpty() == false)
    {
        const qsizetype headerEnd = mInput.indexOf(QByteArrayLiteral("\r\n\r\n"));
        if (headerEnd < 0 && mInput.size() <= MAX_HEADER_BYTES)
        {
            return;
        }
        if (headerEnd < 0 || headerEnd > MAX_HEADER_BYTES)
        {
            finish(QStringLiteral("Invalid DAP header. Reattach to Play."));
            return;
        }
        foundation::uint64 length = 0;
        bool hasLength = false;
        for (const QByteArray& header : mInput.left(headerEnd).split('\n'))
        {
            const QByteArray line = header.trimmed();
            const QByteArray prefix = QByteArrayLiteral("Content-Length: ");
            if (line.startsWith(prefix) == true)
            {
                const QByteArray digits = line.mid(prefix.size());
                if (hasLength == true || foundation::ParseUint64(digits.constData(),
                                                                 static_cast<foundation::usize>(digits.size()),
                                                                 length) != foundation::NumberParseStatus::Success)
                {
                    finish(QStringLiteral("Invalid DAP length. Reattach to Play."));
                    return;
                }
                hasLength = true;
            }
        }
        const qsizetype start = headerEnd + FRAMING_END_BYTES;
        if (hasLength == false || length == 0 || length > static_cast<foundation::uint64>(MAX_DAP_BYTES - start))
        {
            finish(QStringLiteral("Invalid DAP message size. Reattach to Play."));
            return;
        }
        const qsizetype bytes = static_cast<qsizetype>(length);
        if (mInput.size() - start < bytes)
        {
            return;
        }
        const QJsonDocument message = QJsonDocument::fromJson(mInput.mid(start, bytes));
        mInput.remove(0, start + bytes);
        if (message.isObject() == false)
        {
            finish(QStringLiteral("Invalid DAP JSON. Reattach to Play."));
            return;
        }
        receive(message.object());
    }
}

void DapClient::receive(const QJsonObject& message)
{
    const QString type = message.value(QStringLiteral("type")).toString();
    const QString command = message.value(QStringLiteral("command")).toString();
    if (type == QStringLiteral("response"))
    {
        const int request = message.value(QStringLiteral("request_seq")).toInt();
        if (mPending.contains(request) == false || mPending.value(request) != command)
        {
            return;
        }
        mPending.remove(request);
        if (request == mDisconnectRequest)
        {
            finish(QStringLiteral("Disconnected."));
            return;
        }
        if (mPending.isEmpty() == true)
        {
            mDeadline.stop();
        }
        const QString error =
            message.value(QStringLiteral("success")).toBool() == true
                ? QString()
                : message.value(QStringLiteral("message")).toString(QStringLiteral("Request failed."));
        Q_EMIT Reply(request, command, message.value(QStringLiteral("body")).toObject(), error);
    }
    else if (type == QStringLiteral("event") && mDisconnectRequest == 0)
    {
        Q_EMIT Event(message.value(QStringLiteral("event")).toString(),
                     message.value(QStringLiteral("body")).toObject());
    }
    else if (type == QStringLiteral("request") && mSequence < MAX_SEQUENCE)
    {
        // The editor never starts terminals or executes adapter-supplied commands.
        static_cast<void>(send({{QStringLiteral("seq"), ++mSequence},
                                {QStringLiteral("type"), QStringLiteral("response")},
                                {QStringLiteral("request_seq"), message.value(QStringLiteral("seq"))},
                                {QStringLiteral("command"), command},
                                {QStringLiteral("success"), false},
                                {QStringLiteral("message"), QStringLiteral("Reverse requests are unsupported.")}}));
    }
}

void DapClient::finish(const QString& message)
{
    QProcess* processOrNull = mProcessOrNull;
    if (processOrNull == nullptr || mIsFinishing == true)
    {
        return;
    }
    mIsFinishing = true;
    mDeadline.stop();
    mPending.clear();
    mInput.clear();
    processOrNull->disconnect(this);
    const auto complete = [this, processOrNull, message]() {
        mProcessOrNull = nullptr;
        mIsFinishing = false;
        mDisconnectRequest = 0;
        processOrNull->deleteLater();
        Q_EMIT Ended(message);
    };
    if (processOrNull->state() == QProcess::NotRunning)
    {
        complete();
        return;
    }
    connect(processOrNull, &QProcess::finished, this, complete);
    processOrNull->kill();
}
#else
QString FindPinnedLldbDap()
{
    return {};
}
DapClient::DapClient(QObject* parentOrNull) : QObject(parentOrNull) {}
void DapClient::Start(const QString& program, const QStringList& arguments)
{
    static_cast<void>(program);
    static_cast<void>(arguments);
    Q_EMIT Ended(QStringLiteral("Native debugging needs the desktop Editor."));
}
void DapClient::Disconnect(bool shouldTerminateDebuggee)
{
    static_cast<void>(shouldTerminateDebuggee);
}
int DapClient::Request(const QString& command, const QJsonObject& arguments)
{
    static_cast<void>(command);
    static_cast<void>(arguments);
    return 0;
}
qint64 DapClient::GetProcessId() const noexcept
{
    return 0;
}
bool DapClient::IsActive() const noexcept
{
    return false;
}
#endif
} // namespace ludus::editor
