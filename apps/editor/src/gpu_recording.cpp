#include "internal/gpu_recording.h"

#include <ludus/content/render_graph_format/plan.h>

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QMap>
#include <QSet>

namespace ludus::editor
{
namespace
{
using FrameKey = QPair<qint64, qint64>;
using Membership = QMap<qint64, QStringList>;

bool IsDigest(const QString& value)
{
    constexpr qsizetype SHA256_LENGTH = 64;
    if (value.size() != SHA256_LENGTH)
    {
        return false;
    }
    for (const QChar digit : value)
    {
        if (QStringLiteral("0123456789abcdef").contains(digit) == false)
        {
            return false;
        }
    }
    return true;
}

bool ReadMembership(const QJsonArray& scopes, Membership& outMembers)
{
    if (scopes.size() > static_cast<qsizetype>(content::render_graph_format::MAX_PASSES))
    {
        return false;
    }
    QSet<QString> assigned;
    for (const QJsonValue& value : scopes)
    {
        const QJsonObject scope = value.toObject();
        const qint64 identity = scope.value(QStringLiteral("scope_identity")).toInteger();
        const QJsonArray operations = scope.value(QStringLiteral("operations")).toArray();
        if (identity <= 0 || outMembers.contains(identity) == true || operations.isEmpty() == true)
        {
            return false;
        }
        for (const QJsonValue& operation : operations)
        {
            const QString name = operation.toString();
            if (name.contains(QLatin1Char('/')) == false || assigned.contains(name) == true)
            {
                return false;
            }
            assigned.insert(name);
            outMembers[identity].append(name);
        }
    }
    return true;
}

// Preserve the leading scope identity. Each member must resolve independently in this exact cooked package.
bool ApplyGroups(const QJsonArray& groups, Membership& inoutMembers)
{
    for (const QJsonValue& value : groups)
    {
        const QJsonArray group = value.toArray();
        if (group.size() < 2)
        {
            return false;
        }
        const qint64 first = group.first().toInteger();
        QStringList operations;
        for (const QJsonValue& member : group)
        {
            const qint64 identity = member.toInteger();
            if (identity <= 0 || identity - first != operations.size() || inoutMembers.value(identity).size() != 1)
            {
                return false;
            }
            operations.append(inoutMembers.take(identity));
        }
        inoutMembers.insert(first, operations);
    }
    return true;
}

// The exporter writes one duration, optional raster counters, then the identity. Timestamps alone can tie.
qint64 FindDuration(const QJsonArray& events, qsizetype index, const RecordedScope& sample)
{
    const QJsonObject identity = events.at(index).toObject();
    const QJsonObject arguments = identity.value(QStringLiteral("args")).toObject();
    const QString kind = arguments.value(QStringLiteral("isRayTracing")).toBool() == true ? QStringLiteral("NativeRT")
                         : arguments.value(QStringLiteral("isCompute")).toBool() == true  ? QStringLiteral("Compute")
                                                                                          : QStringLiteral("Raster");
    const QString prefix =
        QStringLiteral("GPU/Pass/%1 [%2:%3:%4]/").arg(sample.Name).arg(sample.Identity).arg(sample.PassIndex).arg(kind);
    while (index > 0)
    {
        const QJsonObject counter = events.at(--index).toObject();
        const QString name = counter.value(QStringLiteral("name")).toString();
        if (counter.value(QStringLiteral("ph")) != QStringLiteral("C") || name.startsWith(prefix) == false ||
            counter.value(QStringLiteral("pid")) != identity.value(QStringLiteral("pid")) ||
            counter.value(QStringLiteral("tid")) != identity.value(QStringLiteral("tid")) ||
            identity.value(QStringLiteral("ts")).isDouble() == false ||
            counter.value(QStringLiteral("ts")) != identity.value(QStringLiteral("ts")))
        {
            break;
        }
        if (name == prefix + QStringLiteral("DurationNanoseconds"))
        {
            return counter.value(QStringLiteral("args")).toObject().value(QStringLiteral("value")).toInteger(-1);
        }
    }
    return -1;
}

void ResolveFrame(RecordedFrame& inoutFrame, const QJsonObject& plan, bool isUnsupported)
{
    if (inoutFrame.Problem.isEmpty() == false)
    {
        return;
    }
    if (IsDigest(inoutFrame.Runtime) == false || plan.isEmpty() == true)
    {
        inoutFrame.Problem =
            QStringLiteral("Recorded plan unavailable. Record the World again with its cooked sidecar.");
        return;
    }
    Membership members;
    if (plan.value(QStringLiteral("runtime_sha256")).toString() != inoutFrame.Runtime ||
        plan.value(QStringLiteral("gpu_scopes")).isArray() == false ||
        ReadMembership(plan.value(QStringLiteral("gpu_scopes")).toArray(), members) == false ||
        ApplyGroups(inoutFrame.MergedScopes, members) == false)
    {
        inoutFrame.Problem = QStringLiteral("Stale or invalid plan. Record again with matching package and names.");
        return;
    }
    inoutFrame.Context = plan.value(QStringLiteral("timing_context")).toObject();
    QSet<qint64> sampled;
    for (RecordedScope& scope : inoutFrame.Scopes)
    {
        sampled.insert(scope.Identity);
        const QStringList operations = members.value(scope.Identity);
        if (operations.isEmpty() == true || operations.size() != scope.LogicalCount || operations.first() != scope.Name)
        {
            scope.Problem = QStringLiteral("Unmapped scope. Check the captured plan and pass count.");
            continue;
        }
        scope.Members = operations;
    }
    for (const qint64 identity : members.keys())
    {
        if (sampled.contains(identity) == false)
        {
            RecordedScope missing;
            missing.Identity = identity;
            missing.Members = members.value(identity);
            missing.LogicalCount = missing.Members.size();
            missing.Name = missing.Members.first();
            inoutFrame.Scopes.append(missing);
        }
    }
    if (isUnsupported == true)
    {
        inoutFrame.Problem =
            QStringLiteral("Pass timing unsupported on this device. Try a device with timestamp queries.");
    }
    else if (inoutFrame.Scopes.isEmpty() == true)
    {
        inoutFrame.Problem =
            QStringLiteral("No mapped GPU scopes in this plan. Use frame capture to inspect execution.");
    }
}
} // namespace

QList<RecordedFrame> ReadRecordedFrames(const QJsonObject& trace)
{
    QMap<FrameKey, RecordedFrame> frames;
    for (const QJsonValue& value : trace.value(QStringLiteral("ludusGpuGraphFrames")).toArray())
    {
        const QJsonObject row = value.toObject();
        const FrameKey key{row.value(QStringLiteral("deviceSession")).toInteger(-1),
                           row.value(QStringLiteral("frameId")).toInteger(-1)};
        const QString runtime = row.value(QStringLiteral("runtime_sha256")).toString();
        RecordedFrame& frame = frames[key];
        const QJsonValue groups = row.value(QStringLiteral("mergedScopes"));
        if (key.first <= 0 || key.second <= 0 || IsDigest(runtime) == false ||
            (groups.isUndefined() == false && groups.isArray() == false) ||
            (frame.Runtime.isEmpty() == false && (frame.Runtime != runtime || frame.MergedScopes != groups.toArray())))
        {
            frame.Problem = QStringLiteral("Conflicting or invalid frame identity. Record the World again.");
        }
        frame.Runtime = runtime;
        frame.MergedScopes = groups.toArray();
    }
    const QJsonArray events = trace.value(QStringLiteral("traceEvents")).toArray();
    QSet<QPair<FrameKey, FrameKey>> seen;
    for (qsizetype index = 0; index < events.size(); ++index)
    {
        const QJsonObject event = events.at(index).toObject();
        if (event.value(QStringLiteral("pid")).toInteger() != 2 ||
            event.value(QStringLiteral("ph")) != QStringLiteral("i") ||
            event.value(QStringLiteral("name")) != QStringLiteral("GPU sample identity"))
        {
            continue;
        }
        const QJsonObject row = event.value(QStringLiteral("args")).toObject();
        RecordedScope sample;
        sample.Identity = row.value(QStringLiteral("scopeIdentity")).toInteger();
        if (sample.Identity <= 0)
        {
            continue;
        }
        const FrameKey key{row.value(QStringLiteral("deviceSession")).toInteger(-1),
                           row.value(QStringLiteral("frameId")).toInteger(-1)};
        sample.PassIndex = row.value(QStringLiteral("scopePassIndex")).toInteger(-1);
        sample.Name = row.value(QStringLiteral("passName")).toString();
        sample.LogicalCount = row.value(QStringLiteral("logicalPassCount")).toInteger();
        RecordedFrame& frame = frames[key];
        const QPair<FrameKey, FrameKey> physical{key, {sample.Identity, sample.PassIndex}};
        if (sample.PassIndex < 0 || seen.contains(physical) == true)
        {
            frame.Problem = QStringLiteral("Ambiguous physical sample. Record the World again.");
            frame.Scopes.clear();
            continue;
        }
        seen.insert(physical);
        sample.Nanoseconds = FindDuration(events, index, sample);
        frame.Scopes.append(sample);
    }
    const QJsonObject plans = trace.value(QStringLiteral("ludusGpuGraphPlans")).toObject();
    const bool isUnsupported = trace.value(QStringLiteral("ludusGpuTiming"))
                                   .toObject()
                                   .value(QStringLiteral("passTimingSupported"))
                                   .toBool(true) == false;
    for (const FrameKey& key : frames.keys())
    {
        RecordedFrame& frame = frames[key];
        frame.Device = key.first;
        frame.Frame = key.second;
        ResolveFrame(frame, plans.value(frame.Runtime).toObject(), isUnsupported);
    }
    return frames.values();
}

bool ReadRecordedSource(const QString& path, const QString& digest, QString& outText)
{
    constexpr qint64 MAX_SOURCE_BYTES = 2 * 1024 * 1024;
    QFile file(path);
    if (IsDigest(digest) == false || QFileInfo(path).isFile() == false || file.open(QIODevice::ReadOnly) == false)
    {
        return false;
    }
    const QByteArray bytes = file.read(MAX_SOURCE_BYTES + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() > MAX_SOURCE_BYTES ||
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() != digest.toLatin1())
    {
        return false;
    }
    outText = QString::fromUtf8(bytes);
    return true;
}
} // namespace ludus::editor
