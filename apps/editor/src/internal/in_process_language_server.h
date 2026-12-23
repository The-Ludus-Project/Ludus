#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// A language server that runs inside the Editor process instead of behind a pipe, for hosts that cannot start one,
/// such as the browser. LanguageClient owns it, queues what it sends and receives, and applies the same capability,
/// revision and cancellation rules as to a server process. GUI thread only.
class InProcessLanguageServer : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    /// Answer one JSON-RPC message, without the base protocol's header. Emits MessageWritten for each message the
    /// server sends, before returning.
    virtual void HandleMessage(const QByteArray& body) = 0;

Q_SIGNALS:
    /// One JSON-RPC message from the server. The receiver must not call HandleMessage before that call returns.
    void MessageWritten(const QByteArray& body);
};

/// Create a server that takes `arguments`, the ones its executable would, as a child of `parentOrNull`. Null, with the
/// reason in outError, when it cannot start.
using InProcessLanguageServerFactory = InProcessLanguageServer* (*)(const QStringList& arguments,
                                                                    QObject* parentOrNull,
                                                                    QString& outError);
} // namespace ludus::editor
