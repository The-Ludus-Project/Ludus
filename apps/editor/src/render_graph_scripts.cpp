#include "internal/render_graph_scripts.h"

#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Shared with ludus_tools/render_graph_scripts.py and render_graph_endpoints.py.
constexpr int32 SCRIPT_DOCUMENT_VERSION = 1;
constexpr int32 VARIABLE_DOCUMENT_VERSION = 2;
constexpr int32 ENDPOINT_VERSION = 1;
constexpr qsizetype MAX_ATTACHMENTS = 64;
constexpr qsizetype MAX_ENDPOINTS = 64;
constexpr qsizetype MAX_SIDECAR_BYTES = qsizetype{256} * 1024;
constexpr int64 WORD_BYTES = 4;
constexpr int64 HALF_FLOAT_COLOR_BYTES = 8;

const QString ATTACHMENTS = QStringLiteral("attachments");
const QString CONFIGURATIONS = QStringLiteral("configurations");
const QString ENDPOINTS = QStringLiteral("script_endpoints");
const QString PORTS = QStringLiteral("ports");
const QString ID = QStringLiteral("id");
const QString PRODUCER = QStringLiteral("producer");
const QString RESOURCE = QStringLiteral("resource");
const QString CADENCE = QStringLiteral("cadence");
const QString EVERY = QStringLiteral("every");
const QString EVERY_PREFIX = QStringLiteral("every:");
const QString ALL_ELIGIBLE = QStringLiteral("allEligible");
const QString PURPOSE = QStringLiteral("purpose");
const QString DEVELOPMENT = QStringLiteral("Development");

qsizetype FindById(const QJsonArray& rows, const QString& id)
{
    for (qsizetype index = 0; index < rows.size(); ++index)
    {
        if (rows.at(index).toObject().value(ID).toString() == id)
        {
            return index;
        }
    }
    return -1;
}

bool ReadGraph(const RenderGraphSnapshot& snapshot, const QString& file, QJsonObject& outGraph)
{
    const QJsonDocument parsed = QJsonDocument::fromJson(snapshot.Files.value(file));
    outGraph = parsed.object();
    return parsed.isObject();
}

/// Replace the endpoint list of one root configuration; an empty list removes the declaration.
bool WriteEndpoints(RenderGraphSnapshot& inoutSnapshot,
                    const QString& rootGraph,
                    const QString& configuration,
                    const QJsonArray& ports,
                    QString& outError)
{
    QJsonObject graph;
    QJsonArray configurations;
    if (ReadGraph(inoutSnapshot, rootGraph, graph) == true)
    {
        configurations = graph.value(CONFIGURATIONS).toArray();
    }
    const qsizetype index = FindById(configurations, configuration);
    if (index < 0)
    {
        outError = QStringLiteral("%1 has no configuration named %2. Repair the graph source, then retry.")
                       .arg(rootGraph, configuration);
        return false;
    }
    if (ports.size() > MAX_ENDPOINTS)
    {
        outError = QStringLiteral("%1 already exposes %2 script endpoints, the most a configuration can. Remove an "
                                  "unused script first.")
                       .arg(configuration)
                       .arg(MAX_ENDPOINTS);
        return false;
    }
    QJsonObject record = configurations.at(index).toObject();
    if (ports.isEmpty() == true)
    {
        record.remove(ENDPOINTS);
    }
    else
    {
        record.insert(ENDPOINTS, QJsonObject{{QStringLiteral("version"), ENDPOINT_VERSION}, {PORTS, ports}});
    }
    configurations.replace(index, record);
    graph.insert(CONFIGURATIONS, configurations);
    inoutSnapshot.Files.insert(rootGraph, EncodeCanonicalJson(graph));
    return true;
}

/// Two requests name one endpoint when only their contained Buffer ranges differ.
bool IsSameEndpoint(QJsonObject left, QJsonObject right)
{
    for (const QString& range : {QStringLiteral("offset"), QStringLiteral("count")})
    {
        left.remove(range);
        right.remove(range);
    }
    return left == right;
}

bool IsRequested(const QJsonArray& attachments, const RenderScriptAttachment& owner, const QString& endpoint)
{
    for (const QJsonValueConstRef value : attachments)
    {
        const QJsonObject row = value.toObject();
        if (row.value(QStringLiteral("root")).toString() == owner.Root &&
            row.value(QStringLiteral("configuration")).toString() == owner.Configuration &&
            FindById(row.value(PORTS).toArray(), endpoint) >= 0)
        {
            return true;
        }
    }
    return false;
}

/// Declare every port of attachment that the configuration does not have yet.
bool DeclareEndpoints(QJsonArray& inoutEndpoints, const RenderScriptAttachment& attachment, QString& outError)
{
    for (const QJsonValueConstRef value : attachment.Ports)
    {
        const QJsonObject port = value.toObject();
        const qsizetype index = FindById(inoutEndpoints, port.value(ID).toString());
        if (index < 0)
        {
            inoutEndpoints.append(port);
        }
        else if (IsSameEndpoint(inoutEndpoints.at(index).toObject(), port) == false)
        {
            outError = QStringLiteral("The graph already exposes a different endpoint named %1. Choose another name.")
                           .arg(port.value(ID).toString());
            return false;
        }
    }
    return true;
}

void DropUnusedEndpoints(QJsonArray& inoutEndpoints,
                         const QJsonArray& attachments,
                         const RenderScriptAttachment& previous)
{
    for (const QJsonValueConstRef value : previous.Ports)
    {
        const QString id = value.toObject().value(ID).toString();
        const qsizetype index = FindById(inoutEndpoints, id);
        if (index >= 0 && IsRequested(attachments, previous, id) == false)
        {
            inoutEndpoints.removeAt(index);
        }
    }
}

bool ReadAttachment(const QJsonObject& row, RenderScriptAttachment& outAttachment)
{
    RenderScriptAttachment attachment;
    attachment.Id = row.value(ID).toString();
    attachment.Source = row.value(QStringLiteral("source")).toString();
    attachment.Graph = row.value(QStringLiteral("graph")).toString();
    attachment.Root = row.value(QStringLiteral("root")).toString();
    attachment.Configuration = row.value(QStringLiteral("configuration")).toString();
    attachment.Ports = row.value(PORTS).toArray();
    attachment.HasVariableBindings = row.value(QStringLiteral("bindings")).toArray().isEmpty() == false;
    attachment.Cadence = row.value(CADENCE).toString();
    attachment.IsDevelopment = row.value(PURPOSE) == DEVELOPMENT;
    const QJsonValue targets = row.value(QStringLiteral("targets"));
    attachment.IsForAllTargets = targets.toString() == ALL_ELIGIBLE;
    if (attachment.Id.isEmpty() == true || (attachment.IsForAllTargets == false && targets.isArray() == false) ||
        row.value(PORTS).isArray() == false)
    {
        return false;
    }
    for (const QJsonValueConstRef value : targets.toArray())
    {
        const QJsonObject target = value.toObject();
        const bool isWorld = target.contains(QStringLiteral("world"));
        attachment.Targets.append(
            {isWorld == true ? GraphBindingTarget::World : GraphBindingTarget::Scene,
             target.value(isWorld == true ? QStringLiteral("world") : QStringLiteral("scene")).toString()});
    }
    outAttachment = attachment;
    return true;
}

/// Rename the segments of an instance path (root ID, Subgraph callers, node) that name the edited node. The path is
/// walked through the graphs as they are after the rename, so only real instances of the edited configuration change.
QString FollowInstancePath(const RenderGraphSnapshot& snapshot,
                           const QString& rootGraph,
                           const QString& configuration,
                           const QString& path,
                           const RenderGraphNodeSelection& renamed,
                           const QString& name)
{
    QStringList parts = path.split(QLatin1Char('/'));
    QString file = rootGraph;
    QString selected = configuration;
    for (qsizetype index = 1; index < parts.size(); ++index)
    {
        if (file == renamed.File && selected == renamed.Configuration && parts.at(index) == renamed.Node)
        {
            parts.replace(index, name);
        }
        QJsonObject graph;
        if (index + 1 == parts.size() || ReadGraph(snapshot, file, graph) == false)
        {
            break;
        }
        const QJsonArray configurations = graph.value(CONFIGURATIONS).toArray();
        const qsizetype record = FindById(configurations, selected);
        const QJsonArray nodes =
            record < 0 ? QJsonArray{} : configurations.at(record).toObject().value(QStringLiteral("nodes")).toArray();
        const qsizetype caller = FindById(nodes, parts.at(index));
        if (caller < 0)
        {
            break;
        }
        file = nodes.at(caller).toObject().value(QStringLiteral("asset")).toString();
        selected = nodes.at(caller).toObject().value(QStringLiteral("configuration")).toString();
    }
    return parts.join(QLatin1Char('/'));
}

bool FollowPorts(const RenderGraphSnapshot& snapshot,
                 const QString& rootGraph,
                 const QString& configuration,
                 const RenderGraphNodeSelection& renamed,
                 const QString& name,
                 QJsonArray& inoutPorts)
{
    bool hasChanged = false;
    for (qsizetype index = 0; index < inoutPorts.size(); ++index)
    {
        QJsonObject port = inoutPorts.at(index).toObject();
        for (const QString& field : {PRODUCER, RESOURCE})
        {
            const QString path = port.value(field).toString();
            const QString followed = FollowInstancePath(snapshot, rootGraph, configuration, path, renamed, name);
            if (followed != path)
            {
                port.insert(field, followed);
                hasChanged = true;
            }
        }
        inoutPorts.replace(index, port);
    }
    return hasChanged;
}
} // namespace

bool ReadRenderScriptDocument(const RenderGraphScriptFiles& files, QJsonObject& outDocument, QString& outError)
{
    if (files.IsPresent == false)
    {
        outDocument = {{QStringLiteral("version"), SCRIPT_DOCUMENT_VERSION}, {ATTACHMENTS, QJsonArray{}}};
        return true;
    }
    QJsonParseError error;
    const QJsonDocument parsed = QJsonDocument::fromJson(files.Metadata, &error);
    const int32 version = parsed.object().value(QStringLiteral("version")).toInt();
    if (error.error != QJsonParseError::NoError || parsed.isObject() == false || version < SCRIPT_DOCUMENT_VERSION ||
        version > VARIABLE_DOCUMENT_VERSION || parsed.object().value(ATTACHMENTS).isArray() == false)
    {
        outError = QStringLiteral("%1 cannot be read%2. Repair or restore the file; it was left unchanged.")
                       .arg(GetRenderScriptsFileName(),
                            error.error != QJsonParseError::NoError ? QStringLiteral(" (%1)").arg(error.errorString())
                                                                    : QString());
        return false;
    }
    outDocument = parsed.object();
    return true;
}

/// Encode as the project tools do: sorted keys, compact, one trailing newline.
bool WriteRenderScriptDocument(RenderGraphScriptFiles& outFiles, const QJsonObject& document, QString& outError)
{
    const QByteArray bytes = QJsonDocument(document).toJson(QJsonDocument::Compact) + '\n';
    if (bytes.size() > MAX_SIDECAR_BYTES)
    {
        outError =
            QStringLiteral("%1 would exceed 256 KiB. Remove an unused script first.").arg(GetRenderScriptsFileName());
        return false;
    }
    outFiles.IsPresent = true;
    outFiles.Metadata = bytes;
    return true;
}

QJsonObject WriteRenderScriptAttachment(const RenderScriptAttachment& attachment, const QJsonObject& original)
{
    // Start from the stored row, so the variable bindings of version 2 survive an edit made here.
    QJsonObject row = original;
    row.insert(ID, attachment.Id);
    row.insert(QStringLiteral("source"), attachment.Source);
    row.insert(QStringLiteral("graph"), attachment.Graph);
    row.insert(QStringLiteral("root"), attachment.Root);
    row.insert(QStringLiteral("configuration"), attachment.Configuration);
    row.insert(PORTS, attachment.Ports);
    if (attachment.IsDevelopment == true)
    {
        row.insert(PURPOSE, DEVELOPMENT);
    }
    else if (row.value(PURPOSE) == DEVELOPMENT)
    {
        // Required is the default and stays unwritten.
        row.remove(PURPOSE);
    }
    if (attachment.IsForAllTargets == true)
    {
        row.insert(QStringLiteral("targets"), ALL_ELIGIBLE);
        return row;
    }
    QJsonArray targets;
    for (const GraphBindingScope& target : attachment.Targets)
    {
        targets.append(
            QJsonObject{{target.Kind == GraphBindingTarget::World ? QStringLiteral("world") : QStringLiteral("scene"),
                         target.Path}});
    }
    row.insert(QStringLiteral("targets"), targets);
    return row;
}

QString GetRenderScriptsFileName()
{
    return QStringLiteral("ludus.render-scripts.json");
}

QString GetRenderScriptSuffix()
{
    return QStringLiteral(".luau");
}

QString RenderScriptCandidate::GetName() const
{
    return Producer + QLatin1Char('.') + Port;
}

bool RenderScriptAttachment::IsEligible(const GraphBindingScope& target) const
{
    return IsForAllTargets == true || Targets.contains(target) == true;
}

bool RenderScriptAttachment::IsReader() const
{
    return Ports.isEmpty() == false &&
           Ports.first().toObject().value(QStringLiteral("access")).toString() == QStringLiteral("Read");
}

bool ParseRenderScripts(const RenderGraphScriptFiles& files,
                        QVector<RenderScriptAttachment>& outScripts,
                        QString& outError)
{
    QJsonObject document;
    if (ReadRenderScriptDocument(files, document, outError) == false)
    {
        return false;
    }
    QVector<RenderScriptAttachment> scripts;
    for (const QJsonValueConstRef value : document.value(ATTACHMENTS).toArray())
    {
        RenderScriptAttachment attachment;
        if (ReadAttachment(value.toObject(), attachment) == false)
        {
            outError = QStringLiteral("%1 attachments[%2] is incomplete. Repair it in the file; it was left unchanged.")
                           .arg(GetRenderScriptsFileName())
                           .arg(scripts.size());
            return false;
        }
        scripts.append(attachment);
    }
    outScripts = scripts;
    outError.clear();
    return true;
}

RenderScriptIdentity GetRenderScriptIdentity(const RenderScriptAttachment& attachment)
{
    RenderScriptIdentity identity;
    identity.Attachment = attachment.Id;
    for (const QJsonValueConstRef port : attachment.Ports)
    {
        identity.Endpoints.append(port.toObject().value(ID).toString());
    }
    const QString trigger = attachment.Ports.isEmpty() == false
                                ? GetRenderScriptTrigger(attachment.Ports.first().toObject().value(CADENCE))
                                : attachment.Cadence;
    if (trigger.isEmpty() == false)
    {
        identity.Trigger = attachment.Id + QLatin1Char('/') + trigger;
    }
    return identity;
}

QString GetRenderScriptTrigger(const QJsonValue& cadence)
{
    return cadence.isObject() == true ? EVERY_PREFIX + QString::number(cadence.toObject().value(EVERY).toInt())
                                      : cadence.toString();
}

QJsonValue MakeRenderScriptCadence(const QString& trigger)
{
    return trigger.startsWith(EVERY_PREFIX) == true
               ? QJsonValue(QJsonObject{{EVERY, trigger.mid(EVERY_PREFIX.size()).toInt()}})
               : QJsonValue(trigger);
}

QString DescribeRenderScriptTrigger(const QString& trigger)
{
    if (trigger.startsWith(EVERY_PREFIX) == true)
    {
        return QStringLiteral("Every %1 renders").arg(trigger.mid(EVERY_PREFIX.size()));
    }
    if (trigger == QStringLiteral("Activated"))
    {
        return QStringLiteral("Once when the graph starts");
    }
    if (trigger == QStringLiteral("HostFrame"))
    {
        return QStringLiteral("Once per frame");
    }
    if (trigger == QStringLiteral("BeforeRender"))
    {
        return QStringLiteral("Before each render");
    }
    if (trigger == QStringLiteral("InputsChanged"))
    {
        return QStringLiteral("When inputs change");
    }
    if (trigger == QStringLiteral("RunOnce"))
    {
        return QStringLiteral("Only on Run");
    }
    if (trigger == QStringLiteral("OnDemand"))
    {
        return QStringLiteral("On Run");
    }
    if (trigger == QStringLiteral("AfterAccumulation"))
    {
        return QStringLiteral("Once after accumulation");
    }
    return trigger == QStringLiteral("EveryRender") ? QStringLiteral("After every render") : trigger;
}

QString DescribeRenderScriptBuilds(bool isDevelopment)
{
    return isDevelopment == true ? QStringLiteral("Development builds only") : QStringLiteral("Every build");
}

int64 GetRenderScriptPortBytes(const QJsonObject& port)
{
    const QJsonValue layout = port.value(QStringLiteral("layout"));
    const QString kind = port.value(QStringLiteral("kind")).toString();
    if (kind == QStringLiteral("Buffer"))
    {
        return port.value(QStringLiteral("count")).toInteger() *
               layout.toObject().value(QStringLiteral("stride")).toInteger();
    }
    if (kind == QStringLiteral("Export"))
    {
        const QJsonArray extent = layout.toObject().value(QStringLiteral("extent")).toArray();
        const int64 pixel =
            layout.toObject().value(QStringLiteral("format")).toString() == QStringLiteral("RGBA16Float")
                ? HALF_FLOAT_COLOR_BYTES
                : WORD_BYTES;
        return extent.at(0).toInteger() * extent.at(1).toInteger() * pixel;
    }
    return WORD_BYTES;
}

QString DescribeRenderScriptPort(const QJsonObject& port)
{
    const bool isWrite = port.value(QStringLiteral("access")).toString() == QStringLiteral("Write");
    return QStringLiteral("%1 %2 %3.%4")
        .arg(port.value(ID).toString(),
             isWrite == true ? QStringLiteral("→") : QStringLiteral("←"),
             port.value(PRODUCER).toString(),
             port.value(QStringLiteral("port")).toString());
}

QVector<RenderScriptCandidate> ParseRenderScriptCandidates(const QJsonArray& rows)
{
    QVector<RenderScriptCandidate> candidates;
    for (const QJsonValueConstRef value : rows)
    {
        const QJsonObject row = value.toObject();
        RenderScriptCandidate candidate;
        candidate.Kind = row.value(QStringLiteral("kind")).toString();
        candidate.Producer = row.value(PRODUCER).toString();
        candidate.Port = row.value(QStringLiteral("port")).toString();
        candidate.Resource = row.value(RESOURCE).toString();
        candidate.Layout = row.value(QStringLiteral("layout"));
        candidate.Authored = row.value(QStringLiteral("authored"));
        candidate.Pass = row.value(QStringLiteral("pass")).toString();
        candidate.UnsupportedReason = row.value(QStringLiteral("unsupported")).toString();
        candidate.PreviewReason = row.value(QStringLiteral("preview")).toString();
        candidate.Bytes = row.value(QStringLiteral("bytes")).toInteger();
        candidate.Version = static_cast<uint32>(row.value(QStringLiteral("version")).toInt());
        candidate.IsWrite = row.value(QStringLiteral("access")).toArray().contains(QStringLiteral("Write"));
        for (const QJsonValueConstRef cadence : row.value(QStringLiteral("cadences")).toArray())
        {
            candidate.Cadences.append(cadence.toString());
        }
        if (candidate.Kind.isEmpty() == false && candidate.Producer.isEmpty() == false)
        {
            candidates.append(candidate);
        }
    }
    return candidates;
}

QJsonObject MakeRenderScriptPort(const RenderScriptCandidate& candidate,
                                 const QString& id,
                                 const QString& trigger,
                                 const QString& fieldType,
                                 int32 count)
{
    QJsonObject port{
        {ID, id},
        {QStringLiteral("kind"), candidate.Kind},
        {PRODUCER, candidate.Producer},
        {QStringLiteral("port"), candidate.Port},
        {QStringLiteral("version"), static_cast<int32>(candidate.Version)},
        {QStringLiteral("layout"), candidate.Layout},
        {QStringLiteral("access"), candidate.IsWrite == true ? QStringLiteral("Write") : QStringLiteral("Read")},
        {CADENCE, MakeRenderScriptCadence(trigger)},
    };
    if (candidate.Kind != QStringLiteral("Input"))
    {
        port.insert(RESOURCE, candidate.Resource);
    }
    if (candidate.Kind == QStringLiteral("Buffer"))
    {
        port.insert(
            QStringLiteral("layout"),
            QJsonObject{{QStringLiteral("stride"), static_cast<int32>(WORD_BYTES)},
                        {QStringLiteral("fields"),
                         QJsonArray{QJsonObject{{ID, QStringLiteral("value")}, {QStringLiteral("type"), fieldType}}}}});
        port.insert(QStringLiteral("offset"), 0);
        port.insert(QStringLiteral("count"), count);
    }
    return port;
}

QString GetAvailableRenderScriptId(const QString& proposed, const QStringList& taken)
{
    static const QRegularExpression INVALID(QStringLiteral("[^A-Za-z0-9_-]+"));
    QString base = proposed;
    base.replace(INVALID, QStringLiteral("_"));
    while (base.isEmpty() == false && base.at(0).isLetter() == false)
    {
        base.remove(0, 1);
    }
    // Leave room for a numeric suffix within the graph identifier limit.
    constexpr qsizetype SUFFIX_CHARACTERS = 4;
    base = base.isEmpty() == true ? QStringLiteral("script")
                                  : base.left(RenderGraphDocument::MAX_IDENTIFIER_LENGTH - SUFFIX_CHARACTERS);
    QString candidate = base;
    for (int32 suffix = 2; taken.contains(candidate, Qt::CaseInsensitive) == true; ++suffix)
    {
        candidate = base + QString::number(suffix);
    }
    return candidate;
}

QJsonArray
GetRenderScriptEndpoints(const RenderGraphSnapshot& snapshot, const QString& rootGraph, const QString& configuration)
{
    QJsonObject graph;
    if (ReadGraph(snapshot, rootGraph, graph) == false)
    {
        return {};
    }
    const QJsonArray configurations = graph.value(CONFIGURATIONS).toArray();
    const qsizetype index = FindById(configurations, configuration);
    return index < 0 ? QJsonArray{}
                     : configurations.at(index).toObject().value(ENDPOINTS).toObject().value(PORTS).toArray();
}

bool AddRenderScript(RenderGraphSnapshot& inoutSnapshot,
                     const QString& rootGraph,
                     const RenderScriptAttachment& attachment,
                     const QByteArray& newSource,
                     QString& outError)
{
    RenderGraphSnapshot candidate = inoutSnapshot;
    QJsonObject document;
    if (ReadRenderScriptDocument(candidate.Scripts, document, outError) == false)
    {
        return false;
    }
    QJsonArray attachments = document.value(ATTACHMENTS).toArray();
    for (const QJsonValueConstRef row : attachments)
    {
        if (row.toObject().value(ID).toString().compare(attachment.Id, Qt::CaseInsensitive) == 0)
        {
            outError = QStringLiteral("The project already has a render script named %1. Choose another name.")
                           .arg(attachment.Id);
            return false;
        }
    }
    if (attachments.size() >= MAX_ATTACHMENTS)
    {
        outError = QStringLiteral("The project already has %1 render scripts. Remove an unused one first.")
                       .arg(MAX_ATTACHMENTS);
        return false;
    }
    if ((attachment.Ports.isEmpty() == true && attachment.HasVariableBindings == false) ||
        (attachment.IsForAllTargets == false && attachment.Targets.isEmpty() == true))
    {
        outError = QStringLiteral("Choose at least one endpoint and one World or scene for the script.");
        return false;
    }
    QJsonArray endpoints = GetRenderScriptEndpoints(candidate, rootGraph, attachment.Configuration);
    if (DeclareEndpoints(endpoints, attachment, outError) == false ||
        WriteEndpoints(candidate, rootGraph, attachment.Configuration, endpoints, outError) == false)
    {
        return false;
    }
    attachments.append(WriteRenderScriptAttachment(attachment, {}));
    document.insert(ATTACHMENTS, attachments);
    if (WriteRenderScriptDocument(candidate.Scripts, document, outError) == false)
    {
        return false;
    }
    if (newSource.isNull() == false)
    {
        candidate.Scripts.NewSources.insert(attachment.Source, newSource);
    }
    inoutSnapshot = candidate;
    outError.clear();
    return true;
}

bool ReplaceRenderScript(RenderGraphSnapshot& inoutSnapshot,
                         const QString& rootGraph,
                         const QString& id,
                         const RenderScriptAttachment& attachment,
                         QString& outError)
{
    RenderGraphSnapshot candidate = inoutSnapshot;
    QJsonObject document;
    if (ReadRenderScriptDocument(candidate.Scripts, document, outError) == false)
    {
        return false;
    }
    QJsonArray attachments = document.value(ATTACHMENTS).toArray();
    const qsizetype index = FindById(attachments, id);
    RenderScriptAttachment previous;
    if (index < 0 || ReadAttachment(attachments.at(index).toObject(), previous) == false)
    {
        outError = QStringLiteral("The render script %1 is no longer in the project.").arg(id);
        return false;
    }
    if (attachment.Id != id || attachment.Configuration != previous.Configuration)
    {
        outError = QStringLiteral("A render script keeps its ID and configuration. Add another script instead.");
        return false;
    }
    if (attachment.IsForAllTargets == false && attachment.Targets.isEmpty() == true)
    {
        outError = QStringLiteral("Choose at least one World or scene, or every eligible target.");
        return false;
    }
    attachments.replace(index, WriteRenderScriptAttachment(attachment, attachments.at(index).toObject()));
    QJsonArray endpoints = GetRenderScriptEndpoints(candidate, rootGraph, attachment.Configuration);
    for (const QJsonValueConstRef value : attachment.Ports)
    {
        // An endpoint only this script requests follows its new trigger, layout or range.
        const QJsonObject port = value.toObject();
        const QString endpoint = port.value(ID).toString();
        QJsonArray others = attachments;
        others.removeAt(index);
        const qsizetype declared = FindById(endpoints, endpoint);
        if (declared >= 0 && FindById(previous.Ports, endpoint) >= 0 &&
            IsRequested(others, attachment, endpoint) == false)
        {
            endpoints.replace(declared, port);
        }
    }
    DropUnusedEndpoints(endpoints, attachments, previous);
    if (DeclareEndpoints(endpoints, attachment, outError) == false ||
        WriteEndpoints(candidate, rootGraph, attachment.Configuration, endpoints, outError) == false)
    {
        return false;
    }
    document.insert(ATTACHMENTS, attachments);
    if (WriteRenderScriptDocument(candidate.Scripts, document, outError) == false)
    {
        return false;
    }
    inoutSnapshot = candidate;
    outError.clear();
    return true;
}

bool RebindRenderScriptEndpoint(RenderGraphSnapshot& inoutSnapshot,
                                const QString& rootGraph,
                                const RenderScriptAttachment& attachment,
                                const QJsonObject& port,
                                QString& outError)
{
    RenderGraphSnapshot candidate = inoutSnapshot;
    QJsonObject document;
    if (ReadRenderScriptDocument(candidate.Scripts, document, outError) == false)
    {
        return false;
    }
    const QString endpoint = port.value(ID).toString();
    QJsonArray attachments = document.value(ATTACHMENTS).toArray();
    bool hasFound = false;
    for (qsizetype index = 0; index < attachments.size(); ++index)
    {
        QJsonObject row = attachments.at(index).toObject();
        QJsonArray ports = row.value(PORTS).toArray();
        const qsizetype request = FindById(ports, endpoint);
        if (request < 0 || row.value(QStringLiteral("root")).toString() != attachment.Root ||
            row.value(QStringLiteral("configuration")).toString() != attachment.Configuration)
        {
            continue;
        }
        ports.replace(request, port);
        row.insert(PORTS, ports);
        attachments.replace(index, row);
        hasFound = true;
    }
    QJsonArray endpoints = GetRenderScriptEndpoints(candidate, rootGraph, attachment.Configuration);
    const qsizetype declared = FindById(endpoints, endpoint);
    if (declared < 0)
    {
        endpoints.append(port);
    }
    else
    {
        endpoints.replace(declared, port);
    }
    document.insert(ATTACHMENTS, attachments);
    if (hasFound == false)
    {
        outError = QStringLiteral("No script requests the endpoint %1 any more.").arg(endpoint);
        return false;
    }
    if (WriteEndpoints(candidate, rootGraph, attachment.Configuration, endpoints, outError) == false ||
        WriteRenderScriptDocument(candidate.Scripts, document, outError) == false)
    {
        return false;
    }
    inoutSnapshot = candidate;
    outError.clear();
    return true;
}

bool RemoveRenderScript(RenderGraphSnapshot& inoutSnapshot,
                        const QString& rootGraph,
                        const QString& id,
                        QString& outError)
{
    RenderGraphSnapshot candidate = inoutSnapshot;
    QJsonObject document;
    if (ReadRenderScriptDocument(candidate.Scripts, document, outError) == false)
    {
        return false;
    }
    QJsonArray attachments = document.value(ATTACHMENTS).toArray();
    const qsizetype index = FindById(attachments, id);
    RenderScriptAttachment previous;
    if (index < 0 || ReadAttachment(attachments.at(index).toObject(), previous) == false)
    {
        outError = QStringLiteral("The render script %1 is no longer in the project.").arg(id);
        return false;
    }
    attachments.removeAt(index);
    QJsonArray endpoints = GetRenderScriptEndpoints(candidate, rootGraph, previous.Configuration);
    const qsizetype declared = endpoints.size();
    DropUnusedEndpoints(endpoints, attachments, previous);
    // A configuration that no longer exists has nothing left to clean.
    if (endpoints.size() != declared &&
        WriteEndpoints(candidate, rootGraph, previous.Configuration, endpoints, outError) == false)
    {
        return false;
    }
    document.insert(ATTACHMENTS, attachments);
    if (WriteRenderScriptDocument(candidate.Scripts, document, outError) == false)
    {
        return false;
    }
    inoutSnapshot = candidate;
    outError.clear();
    return true;
}

QString DescribeRenderScriptRemoval(const RenderGraphSnapshot& snapshot,
                                    const QString& rootGraph,
                                    const RenderScriptAttachment& attachment)
{
    RenderGraphSnapshot after = snapshot;
    QString error;
    QStringList removed;
    if (RemoveRenderScript(after, rootGraph, attachment.Id, error) == true)
    {
        const QJsonArray remaining = GetRenderScriptEndpoints(after, rootGraph, attachment.Configuration);
        for (const QJsonValueConstRef value : GetRenderScriptEndpoints(snapshot, rootGraph, attachment.Configuration))
        {
            const QString endpoint = value.toObject().value(ID).toString();
            if (FindById(remaining, endpoint) < 0)
            {
                removed.append(endpoint);
            }
        }
    }
    QString text = QStringLiteral("This removes the script %1 from %2").arg(attachment.Id, GetRenderScriptsFileName());
    if (removed.isEmpty() == false)
    {
        text += QStringLiteral(" and its endpoint %1 from the graph configuration %2")
                    .arg(removed.join(QStringLiteral(", ")), attachment.Configuration);
    }
    return text + QStringLiteral(". The file %1 stays in the project. Undo restores both.").arg(attachment.Source);
}

void FollowRenamedRenderScriptNode(RenderGraphSnapshot& inoutSnapshot,
                                   const QString& rootGraph,
                                   const QString& rootPath,
                                   const RenderGraphNodeSelection& renamed,
                                   const QString& name)
{
    QJsonObject graph;
    if (ReadGraph(inoutSnapshot, rootGraph, graph) == false)
    {
        return;
    }
    bool hasChanged = false;
    QJsonArray configurations = graph.value(CONFIGURATIONS).toArray();
    for (qsizetype index = 0; index < configurations.size(); ++index)
    {
        QJsonObject record = configurations.at(index).toObject();
        QJsonObject declaration = record.value(ENDPOINTS).toObject();
        QJsonArray ports = declaration.value(PORTS).toArray();
        if (FollowPorts(inoutSnapshot, rootGraph, record.value(ID).toString(), renamed, name, ports) == true)
        {
            declaration.insert(PORTS, ports);
            record.insert(ENDPOINTS, declaration);
            configurations.replace(index, record);
            hasChanged = true;
        }
    }
    if (hasChanged == true)
    {
        graph.insert(CONFIGURATIONS, configurations);
        inoutSnapshot.Files.insert(rootGraph, EncodeCanonicalJson(graph));
    }
    QJsonObject document;
    QString error;
    if (inoutSnapshot.Scripts.IsPresent == false ||
        ReadRenderScriptDocument(inoutSnapshot.Scripts, document, error) == false)
    {
        return;
    }
    hasChanged = false;
    QJsonArray attachments = document.value(ATTACHMENTS).toArray();
    for (qsizetype index = 0; index < attachments.size(); ++index)
    {
        QJsonObject row = attachments.at(index).toObject();
        QJsonArray ports = row.value(PORTS).toArray();
        if (row.value(QStringLiteral("root")).toString() == rootPath &&
            FollowPorts(inoutSnapshot,
                        rootGraph,
                        row.value(QStringLiteral("configuration")).toString(),
                        renamed,
                        name,
                        ports) == true)
        {
            row.insert(PORTS, ports);
            attachments.replace(index, row);
            hasChanged = true;
        }
    }
    if (hasChanged == true)
    {
        document.insert(ATTACHMENTS, attachments);
        // An oversized result keeps the old names, which the project tools then report with Rebind.
        static_cast<void>(WriteRenderScriptDocument(inoutSnapshot.Scripts, document, error));
    }
}

void FollowRenamedRenderScriptConfiguration(RenderGraphSnapshot& inoutSnapshot,
                                            const QString& rootPath,
                                            const QString& configuration,
                                            const QString& name)
{
    QJsonObject document;
    QString error;
    if (inoutSnapshot.Scripts.IsPresent == false ||
        ReadRenderScriptDocument(inoutSnapshot.Scripts, document, error) == false)
    {
        return;
    }
    bool hasChanged = false;
    QJsonArray attachments = document.value(ATTACHMENTS).toArray();
    for (qsizetype index = 0; index < attachments.size(); ++index)
    {
        QJsonObject row = attachments.at(index).toObject();
        if (row.value(QStringLiteral("root")).toString() == rootPath &&
            row.value(QStringLiteral("configuration")).toString() == configuration)
        {
            row.insert(QStringLiteral("configuration"), name);
            attachments.replace(index, row);
            hasChanged = true;
        }
    }
    if (hasChanged == true)
    {
        document.insert(ATTACHMENTS, attachments);
        static_cast<void>(WriteRenderScriptDocument(inoutSnapshot.Scripts, document, error));
    }
}
} // namespace ludus::editor
