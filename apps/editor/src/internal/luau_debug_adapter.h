#pragma once

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
/// Translates DAP requests for the editor's single hosted Luau invocation.
/// The Play controller owns transport and correlates replies to the current GameHost generation.
class LuauDebugAdapter final
{
public:
    static constexpr int INVOCATION_THREAD_ID = 1;

    /// Bind an immutable provider snapshot to a session and stop identity before issuing inspection requests.
    void SetSnapshot(const QString& stop, const QJsonObject& snapshot);
    /// Return a DAP response to a local inspection request (initialize, threads, stackTrace, scopes, variables).
    /// Stack frames and scope handles are valid only for the supplied stop.
    [[nodiscard]] QJsonObject Request(const QJsonObject& request, const QString& stop);
    /// Translate a DAP execution request to GameHost debug v1. Empty means the capability is unavailable.
    [[nodiscard]] static QJsonObject MakeExecutionCommand(const QString& command, const QJsonObject& cursor);
    /// Translate a single compiled breakpoint change after the editor has reconciled the source's set.
    [[nodiscard]] static QJsonObject MakeBreakpointChange(const QString& asset,
                                                          const QJsonObject& breakpoint,
                                                          const QJsonObject& cursor,
                                                          bool shouldEnable);

private:
    [[nodiscard]] QJsonObject
    makeResponse(const QJsonObject& request, const QJsonObject& body, const QString& error = {});

    qint64 mSequence = 0;
    QString mStop;
    QJsonObject mSnapshot;
};
} // namespace ludus::editor
