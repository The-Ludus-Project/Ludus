#pragma once

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

QT_BEGIN_NAMESPACE
class QProcess;
QT_END_NAMESPACE

namespace ludus::editor
{
[[nodiscard]] QString FindPinnedLldbDap();

/// Native stdio transport. A process owns one DAP connection and its outstanding requests.
class DapClient final : public QObject
{
    Q_OBJECT
public:
    explicit DapClient(QObject* parentOrNull = nullptr);
    void Start(const QString& program, const QStringList& arguments = {});
    void Disconnect(bool shouldTerminateDebuggee);
    [[nodiscard]] int Request(const QString& command, const QJsonObject& arguments = {});
    [[nodiscard]] bool IsActive() const noexcept;
    [[nodiscard]] qint64 GetProcessId() const noexcept;

Q_SIGNALS:
    void Started();
    void Reply(int request, const QString& command, const QJsonObject& body, const QString& error);
    void Event(const QString& event, const QJsonObject& body);
    void Ended(const QString& message);

private:
#if !defined(Q_OS_WASM)
    void readFrames();
    void receive(const QJsonObject& message);
    void finish(const QString& message);
    [[nodiscard]] bool send(const QJsonObject& message);

    QProcess* mProcessOrNull = nullptr;
    QByteArray mInput;
    QHash<int, QString> mPending;
    QTimer mDeadline;
    int mSequence = 0;
    int mDisconnectRequest = 0;
    bool mIsFinishing = false;
#endif
};
} // namespace ludus::editor
