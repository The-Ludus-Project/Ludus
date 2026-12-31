#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QStringList>

namespace ludus::editor
{
/// A physical counter retains one duration, even when several logical operations contributed.
struct RecordedScope final
{
    qint64 Identity = 0;
    qint64 PassIndex = -1;
    qint64 Nanoseconds = -1;
    qint64 LogicalCount = 0;
    QString Name;
    QStringList Members;
    QString Problem;
};

struct RecordedFrame final
{
    qint64 Device = 0;
    qint64 Frame = 0;
    QString Runtime;
    QString Problem;
    QJsonObject Context;
    QJsonArray MergedScopes;
    QList<RecordedScope> Scopes;
};

/// Resolve only within this trace, following render_graph_timing_lookup.py. Never consult the current graph.
[[nodiscard]] QList<RecordedFrame> ReadRecordedFrames(const QJsonObject& trace);
/// Read a user-selected file only if its bytes match the recorded source. Leaves the output intact on failure.
[[nodiscard]] bool ReadRecordedSource(const QString& path, const QString& digest, QString& outText);
} // namespace ludus::editor
