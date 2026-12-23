#include "internal/render_graph_document.h"

#include <ludus/foundation/base/core.h>

#include "internal/render_graph_pipeline_node.h"
#include "internal/render_graph_scripts.h"
#include "internal/render_graph_shader_transfer.h"
#include "internal/render_graph_wire_routes.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace ludus::editor
{
using namespace foundation;
namespace
{
const QString TRANSFER_KIND = QStringLiteral("ludus.render-graph.nodes");

bool IsIdentifier(const QString& value)
{
    static const QRegularExpression EXPRESSION(
        QStringLiteral("\\A[A-Za-z][A-Za-z0-9_-]{0,%1}\\z").arg(RenderGraphDocument::MAX_IDENTIFIER_LENGTH - 1));
    return EXPRESSION.match(value).hasMatch();
}

qsizetype FindConfiguration(const QJsonArray& configurations, const QString& identity)
{
    for (qsizetype i = 0; i < configurations.size(); ++i)
    {
        if (configurations.at(i).toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return i;
        }
    }
    return -1;
}

QString GetEndpointNode(const QString& endpoint)
{
    return endpoint.section(QLatin1Char('.'), 0, 0);
}

QByteArray ComputeDigest(const QByteArray& bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

QString GetRootManifest(const RenderGraphDocument& document)
{
    QString manifest = document.GetRootGraph();
    manifest.chop(QStringLiteral(".lurender.json").size());
    return manifest + QStringLiteral(".lushader.json");
}

bool CollectDependencies(const RenderGraphDocument& document,
                         const QJsonArray& nodes,
                         QJsonObject& inoutDependencies,
                         QSet<QString>& inoutVisited)
{
    for (const QJsonValueConstRef value : nodes)
    {
        const QJsonObject node = value.toObject();
        const QString kind = node.value(QStringLiteral("kind")).toString();
        if (kind == QStringLiteral("Subgraph"))
        {
            const QString asset = node.value(QStringLiteral("asset")).toString();
            if (asset.isEmpty() == true)
            {
                continue;
            }
            QJsonObject graph;
            if (document.GetGraph(asset, graph) == false)
            {
                return false;
            }
            inoutDependencies.insert(asset, QString::fromLatin1(ComputeDigest(document.GetDraft(asset))));
            const QString key = asset + QLatin1Char('#') + node.value(QStringLiteral("configuration")).toString();
            if (inoutVisited.contains(key) == true)
            {
                continue;
            }
            inoutVisited.insert(key);
            const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
            const qsizetype index =
                FindConfiguration(configurations, node.value(QStringLiteral("configuration")).toString());
            if (index < 0 ||
                CollectDependencies(document,
                                    configurations.at(index).toObject().value(QStringLiteral("nodes")).toArray(),
                                    inoutDependencies,
                                    inoutVisited) == false)
            {
                return false;
            }
        }
        if (kind == QStringLiteral("Raster"))
        {
            // Pipeline programs travel with the payload (CaptureRenderGraphShaderTransfer). A Raster
            // node selects manifest techniques by material and mode instead, which paste does not
            // import: across packages it requires the same manifest contract and shader bytes.
            const QString manifest = GetRootManifest(document);
            if (document.GetDraft(manifest).isEmpty() == true)
            {
                return false;
            }
            for (const QString& file : document.GetFiles())
            {
                if (file == manifest || IsRenderGraphShaderSource(file) == true)
                {
                    inoutDependencies.insert(file, QString::fromLatin1(ComputeDigest(document.GetDraft(file))));
                }
            }
        }
    }
    return true;
}
} // namespace

RenderGraphDocumentStatus RenderGraphDocument::RenameNode(const QString& file,
                                                          const QString& configuration,
                                                          const QString& node,
                                                          const QString& name,
                                                          QString& outError)
{
    outError = QStringLiteral("Select an existing node and configuration before renaming it.");
    QJsonObject graph;
    if (GetGraph(file, graph) == false)
    {
        return RenderGraphDocumentStatus::Malformed;
    }
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    const qsizetype configurationIndex = FindConfiguration(configurations, configuration);
    if (configurationIndex < 0)
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    QJsonObject record = configurations.at(configurationIndex).toObject();
    QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
    qsizetype nodeIndex = -1;
    for (qsizetype index = 0; index < nodes.size(); ++index)
    {
        const QString identity = nodes.at(index).toObject().value(QStringLiteral("id")).toString();
        if (identity == node)
        {
            if (nodeIndex >= 0)
            {
                outError = QStringLiteral("Resolve the duplicate node ID in Source before renaming it.");
                return RenderGraphDocumentStatus::InvalidEdit;
            }
            nodeIndex = index;
        }
        if (identity == name && name != node)
        {
            outError = QStringLiteral("A node named '%1' already exists in this configuration.").arg(name);
            return RenderGraphDocumentStatus::InvalidEdit;
        }
    }
    if (nodeIndex < 0)
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    if (IsIdentifier(name) == false || name == QStringLiteral("input"))
    {
        outError = QStringLiteral("Use 1–%1 ASCII letters, digits, underscores or hyphens, starting with a letter. "
                                  "The name 'input' is reserved.")
                       .arg(MAX_IDENTIFIER_LENGTH);
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    if (name == node)
    {
        outError.clear();
        return RenderGraphDocumentStatus::Ok;
    }
    QJsonObject renamed = nodes.at(nodeIndex).toObject();
    renamed.insert(QStringLiteral("id"), name);
    nodes.replace(nodeIndex, renamed);
    record.insert(QStringLiteral("nodes"), nodes);
    const auto renameEndpoint = [&node, &name](const QString& endpoint) {
        return GetEndpointNode(endpoint) == node && endpoint.contains(QLatin1Char('.')) == true
                   ? name + endpoint.mid(node.size())
                   : endpoint;
    };
    QJsonArray edges = record.value(QStringLiteral("edges")).toArray();
    for (qsizetype index = 0; index < edges.size(); ++index)
    {
        QJsonObject edge = edges.at(index).toObject();
        for (const QString& field : {QStringLiteral("from"), QStringLiteral("to")})
        {
            edge.insert(field, renameEndpoint(edge.value(field).toString()));
        }
        edges.replace(index, edge);
    }
    record.insert(QStringLiteral("edges"), edges);
    if (record.contains(QStringLiteral("options")) == true)
    {
        QJsonArray options = record.value(QStringLiteral("options")).toArray();
        for (qsizetype index = 0; index < options.size(); ++index)
        {
            QJsonObject option = options.at(index).toObject();
            option.insert(QStringLiteral("target"), renameEndpoint(option.value(QStringLiteral("target")).toString()));
            options[index] = option;
        }
        record.insert(QStringLiteral("options"), options);
    }

    QJsonArray outputs = record.value(QStringLiteral("outputs")).toArray();
    for (qsizetype index = 0; index < outputs.size(); ++index)
    {
        QJsonObject output = outputs.at(index).toObject();
        if (output.contains(QStringLiteral("source")) == true)
        {
            output.insert(QStringLiteral("source"), renameEndpoint(output.value(QStringLiteral("source")).toString()));
            outputs.replace(index, output);
        }
    }
    record.insert(QStringLiteral("outputs"), outputs);
    if (record.contains(QStringLiteral("layout")) == true)
    {
        QJsonObject layout = record.value(QStringLiteral("layout")).toObject();
        QJsonArray positions = layout.value(QStringLiteral("positions")).toArray();
        for (qsizetype index = 0; index < positions.size(); ++index)
        {
            QJsonObject position = positions.at(index).toObject();
            if (position.value(QStringLiteral("node")).toString() == node)
            {
                position.insert(QStringLiteral("node"), name);
                positions.replace(index, position);
            }
        }
        layout.insert(QStringLiteral("positions"), positions);
        if (layout.value(QStringLiteral("routes")).isArray() == true &&
            AreRenderGraphWireRoutesValid(layout.value(QStringLiteral("routes")).toArray(), record, false) == true)
        {
            QJsonArray routes = layout.value(QStringLiteral("routes")).toArray();
            for (qsizetype index = 0; index < routes.size(); ++index)
            {
                QJsonObject route = routes.at(index).toObject();
                for (const QString& field : {QStringLiteral("from"), QStringLiteral("to")})
                {
                    route.insert(field, renameEndpoint(route.value(field).toString()));
                }
                routes.replace(index, route);
            }
            layout.insert(QStringLiteral("routes"), routes);
        }
        record.insert(QStringLiteral("layout"), layout);
    }
    configurations.replace(configurationIndex, record);
    graph.insert(QStringLiteral("configurations"), configurations);
    RenderGraphSnapshot candidate = mDraft;
    candidate.Files.insert(file, EncodeCanonicalJson(graph));
    FollowRenamedRenderScriptNode(candidate, mRootGraph, GetScriptRootPath(), {file, configuration, node}, name);
    const RenderGraphDocumentStatus status =
        commit(candidate, "Rename Node", false, {}, {}, {file, configuration, node}, {file, configuration, name});
    if (status == RenderGraphDocumentStatus::Ok)
    {
        mLastMove.clear();
        outError.clear();
    }
    else
    {
        outError = QStringLiteral("The renamed graph exceeds the source or package limits. The draft was preserved.");
    }
    return status;
}

RenderGraphDocumentStatus RenderGraphDocument::AddConfiguration(const QString& file, const QString& name)
{
    QJsonObject graph;
    if (GetGraph(file, graph) == false)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    if (IsIdentifier(name) == false || FindConfiguration(configurations, name) >= 0)
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    if (configurations.size() >= MAX_CONFIGURATIONS)
    {
        return RenderGraphDocumentStatus::Capacity;
    }
    configurations.append(QJsonObject{{QStringLiteral("id"), name},
                                      {QStringLiteral("inputs"), QJsonArray{}},
                                      {QStringLiteral("outputs"), QJsonArray{}},
                                      {QStringLiteral("nodes"), QJsonArray{}},
                                      {QStringLiteral("edges"), QJsonArray{}}});
    graph.insert(QStringLiteral("configurations"), configurations);
    if (configurations.size() == 1)
    {
        graph.insert(QStringLiteral("default"), name);
    }
    RenderGraphSnapshot candidate = mDraft;
    candidate.Files.insert(file, EncodeCanonicalJson(graph));
    mLastMove.clear();
    return commit(candidate, "Add Configuration", false);
}

RenderGraphDocumentStatus
RenderGraphDocument::RemoveConfiguration(const QString& file, const QString& configuration, QString& outError)
{
    outError = QStringLiteral("Select an existing configuration before deleting it.");
    QJsonObject graph;
    if (GetGraph(file, graph) == false)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    const qsizetype index = FindConfiguration(configurations, configuration);
    if (index < 0)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    if (configurations.size() == 1)
    {
        outError =
            QStringLiteral("Cannot delete the last configuration in %1. Add another configuration first.").arg(file);
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    for (const QString& source : GetFiles())
    {
        QJsonObject callerGraph;
        if (GetGraph(source, callerGraph) == false)
        {
            continue;
        }
        const QJsonArray callers = callerGraph.value(QStringLiteral("configurations")).toArray();
        for (const QJsonValueConstRef value : callers)
        {
            const QJsonObject caller = value.toObject();
            const QString callerConfiguration = caller.value(QStringLiteral("id")).toString();
            if (source == file && callerConfiguration == configuration)
            {
                continue;
            }
            for (const QJsonValueConstRef nodeValue : caller.value(QStringLiteral("nodes")).toArray())
            {
                const QJsonObject node = nodeValue.toObject();
                if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph") &&
                    node.value(QStringLiteral("asset")).toString() == file &&
                    node.value(QStringLiteral("configuration")).toString() == configuration)
                {
                    outError = QStringLiteral("Cannot delete %1#%2: Subgraph %3#%4/%5 references it. "
                                              "Remove or rebind that node first.")
                                   .arg(file,
                                        configuration,
                                        source,
                                        callerConfiguration,
                                        node.value(QStringLiteral("id")).toString());
                    return RenderGraphDocumentStatus::InvalidEdit;
                }
            }
        }
    }
    configurations.removeAt(index);
    graph.insert(QStringLiteral("configurations"), configurations);
    const QString transportField = QStringLiteral("light_transport");
    const QJsonObject transport = graph.value(transportField).toObject();
    if (transport.value(QStringLiteral("rgb")) == configuration ||
        transport.value(QStringLiteral("wave")) == configuration)
    {
        graph.remove(transportField);
    }
    if (graph.value(QStringLiteral("default")).toString() == configuration)
    {
        graph.insert(QStringLiteral("default"), configurations.first().toObject().value(QStringLiteral("id")));
    }
    RenderGraphSnapshot candidate = mDraft;
    candidate.Files.insert(file, EncodeCanonicalJson(graph));
    const RenderGraphDocumentStatus status = commit(candidate,
                                                    "Delete Configuration",
                                                    false,
                                                    {},
                                                    {},
                                                    {file, configuration, {}},
                                                    {file, graph.value(QStringLiteral("default")).toString(), {}});
    if (status == RenderGraphDocumentStatus::Ok)
    {
        mLastMove.clear();
        outError.clear();
    }
    else
    {
        outError = QStringLiteral(
            "The configuration could not be deleted within the package limits. The draft was preserved.");
    }
    return status;
}

RenderGraphDocumentStatus RenderGraphDocument::DuplicateConfiguration(const QString& file,
                                                                      const QString& configuration,
                                                                      const QString& name,
                                                                      QString& outError)
{
    outError = QStringLiteral("Select an existing configuration before duplicating it.");
    QJsonObject graph;
    if (GetGraph(file, graph) == false)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    const qsizetype index = FindConfiguration(configurations, configuration);
    if (index < 0)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    if (IsIdentifier(name) == false || FindConfiguration(configurations, name) >= 0)
    {
        outError = QStringLiteral("Cannot duplicate %1#%2: use a unique name beginning with a letter, up to %3 ASCII "
                                  "letters, digits, '_' or '-'.")
                       .arg(file, configuration)
                       .arg(MAX_IDENTIFIER_LENGTH);
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    if (configurations.size() >= MAX_CONFIGURATIONS)
    {
        outError = QStringLiteral("Cannot duplicate %1#%2: a graph file holds at most %3 configurations. "
                                  "Delete one first.")
                       .arg(file, configuration)
                       .arg(MAX_CONFIGURATIONS);
        return RenderGraphDocumentStatus::Capacity;
    }
    QJsonObject copy = configurations.at(index).toObject();
    copy.insert(QStringLiteral("id"), name);
    configurations.insert(index + 1, copy);
    graph.insert(QStringLiteral("configurations"), configurations);
    RenderGraphSnapshot candidate = mDraft;
    candidate.Files.insert(file, EncodeCanonicalJson(graph));
    const RenderGraphDocumentStatus status =
        commit(candidate, "Duplicate Configuration", false, {}, {}, {file, configuration, {}}, {file, name, {}});
    if (status == RenderGraphDocumentStatus::Ok)
    {
        mLastMove.clear();
        outError.clear();
    }
    else
    {
        outError = QStringLiteral("The duplicate exceeds the source or package limits. The draft was preserved.");
    }
    return status;
}

RenderGraphDocumentStatus RenderGraphDocument::RenameConfiguration(const QString& file,
                                                                   const QString& configuration,
                                                                   const QString& name,
                                                                   QString& outError)
{
    outError = QStringLiteral("Select an existing configuration before renaming it.");
    QJsonObject graph;
    if (GetGraph(file, graph) == false)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    const qsizetype index = FindConfiguration(configurations, configuration);
    if (index < 0)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    if (name == configuration)
    {
        outError.clear();
        return RenderGraphDocumentStatus::Ok;
    }
    if (IsIdentifier(name) == false)
    {
        outError = QStringLiteral("Cannot rename %1#%2 to '%3': use a name beginning with a letter, up to %4 ASCII "
                                  "letters, digits, '_' or '-'.")
                       .arg(file, configuration, name)
                       .arg(MAX_IDENTIFIER_LENGTH);
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    if (FindConfiguration(configurations, name) >= 0)
    {
        outError = QStringLiteral("Cannot rename %1#%2 to %3: %1 already has a configuration named %3. Choose "
                                  "another name, or delete or rename that configuration first.")
                       .arg(file, configuration, name);
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    QJsonObject renamed = configurations.at(index).toObject();
    renamed.insert(QStringLiteral("id"), name);
    configurations.replace(index, renamed);
    graph.insert(QStringLiteral("configurations"), configurations);
    if (graph.value(QStringLiteral("default")).toString() == configuration)
    {
        graph.insert(QStringLiteral("default"), name);
    }
    // The render modes keep naming the same configurations, so the World viewport keeps its choices.
    const QString transportField = QStringLiteral("light_transport");
    if (graph.value(transportField).isObject() == true)
    {
        QJsonObject transport = graph.value(transportField).toObject();
        for (const QString& mode : {QStringLiteral("rgb"), QStringLiteral("wave")})
        {
            if (transport.value(mode).toString() == configuration)
            {
                transport.insert(mode, name);
            }
        }
        graph.insert(transportField, transport);
    }
    RenderGraphSnapshot candidate = mDraft;
    candidate.Files.insert(file, EncodeCanonicalJson(graph));
    // Callers anywhere in the package, including the renamed file itself, follow the new name.
    for (const QString& source : GetFiles())
    {
        // Read the candidate, so a file that calls its own renamed configuration keeps the new id.
        const QJsonDocument parsed = QJsonDocument::fromJson(candidate.Files.value(source));
        if (source.endsWith(QStringLiteral(".lurender.json")) == false || parsed.isObject() == false)
        {
            continue;
        }
        QJsonObject callerGraph = parsed.object();
        QJsonArray callers = callerGraph.value(QStringLiteral("configurations")).toArray();
        bool hasChanged = false;
        for (qsizetype callerIndex = 0; callerIndex < callers.size(); ++callerIndex)
        {
            QJsonObject caller = callers.at(callerIndex).toObject();
            QJsonArray nodes = caller.value(QStringLiteral("nodes")).toArray();
            bool hasChangedNodes = false;
            for (qsizetype nodeIndex = 0; nodeIndex < nodes.size(); ++nodeIndex)
            {
                QJsonObject node = nodes.at(nodeIndex).toObject();
                if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph") &&
                    node.value(QStringLiteral("asset")).toString() == file &&
                    node.value(QStringLiteral("configuration")).toString() == configuration)
                {
                    node.insert(QStringLiteral("configuration"), name);
                    nodes.replace(nodeIndex, node);
                    hasChangedNodes = true;
                }
            }
            if (hasChangedNodes == true)
            {
                caller.insert(QStringLiteral("nodes"), nodes);
                callers.replace(callerIndex, caller);
                hasChanged = true;
            }
        }
        if (hasChanged == true)
        {
            callerGraph.insert(QStringLiteral("configurations"), callers);
            candidate.Files.insert(source, EncodeCanonicalJson(callerGraph));
        }
    }
    if (file == mRootGraph)
    {
        FollowRenamedRenderScriptConfiguration(candidate, GetScriptRootPath(), configuration, name);
    }
    const RenderGraphDocumentStatus status =
        commit(candidate, "Rename Configuration", false, {}, {}, {file, configuration, {}}, {file, name, {}});
    if (status == RenderGraphDocumentStatus::Ok)
    {
        mLastMove.clear();
        outError.clear();
    }
    else
    {
        outError = QStringLiteral("The renamed graph exceeds the source or package limits. The draft was preserved.");
    }
    return status;
}

// Named source file, new name and outputs.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
RenderGraphDocumentStatus
RenderGraphDocument::DuplicateGraph(const QString& file, const QString& name, QString& outAsset, QString& outError)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    outError = QStringLiteral("Select an existing graph file before duplicating it.");
    QJsonObject graph;
    if (GetGraph(file, graph) == false)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    const QString asset = name + QStringLiteral(".lurender.json");
    const RenderGraphDocumentStatus available =
        IsIdentifier(name) == true ? checkNewGraphAsset(name) : RenderGraphDocumentStatus::InvalidEdit;
    if (available != RenderGraphDocumentStatus::Ok)
    {
        outError = QStringLiteral("Cannot duplicate %1 as %2: use a name beginning with a letter, up to %3 ASCII "
                                  "letters, digits, '_' or '-', that no graph id or file in the package uses.")
                       .arg(file, asset)
                       .arg(MAX_IDENTIFIER_LENGTH);
        return available;
    }
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    for (qsizetype index = 0; index < configurations.size(); ++index)
    {
        QJsonObject record = configurations.at(index).toObject();
        QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
        for (qsizetype nodeIndex = 0; nodeIndex < nodes.size(); ++nodeIndex)
        {
            QJsonObject node = nodes.at(nodeIndex).toObject();
            // Same-file Subgraph calls stay inside the copy instead of reaching back to the original.
            if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph") &&
                node.value(QStringLiteral("asset")).toString() == file)
            {
                node.insert(QStringLiteral("asset"), asset);
                nodes.replace(nodeIndex, node);
            }
        }
        record.insert(QStringLiteral("nodes"), nodes);
        configurations.replace(index, record);
    }
    graph.insert(QStringLiteral("configurations"), configurations);
    graph.insert(QStringLiteral("id"), name);
    RenderGraphSnapshot candidate = mDraft;
    candidate.Files.insert(asset, EncodeCanonicalJson(graph));
    const QString selected = graph.value(QStringLiteral("default")).toString();
    const RenderGraphDocumentStatus status =
        commit(candidate, "Duplicate Graph", false, {}, {}, {file, selected, {}}, {asset, selected, {}});
    if (status == RenderGraphDocumentStatus::Ok)
    {
        mLastMove.clear();
        outAsset = asset;
        outError.clear();
    }
    else
    {
        outError = DescribePackageCapacity();
    }
    return status;
}

RenderGraphDocumentStatus RenderGraphDocument::CopyNodes(const QString& file,
                                                         const QString& configuration,
                                                         const QStringList& nodes,
                                                         const QVector<RenderGraphNodePosition>& positions,
                                                         QJsonObject& outPayload,
                                                         QString& outError) const
{
    outError = QStringLiteral("Select authored nodes from one configuration to copy.");
    QJsonObject graph;
    if (nodes.isEmpty() == true || GetGraph(file, graph) == false)
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    const qsizetype index = FindConfiguration(configurations, configuration);
    if (index < 0)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    const QJsonObject record = configurations.at(index).toObject();
    QJsonArray copied;
    QJsonArray layout;
    QSet<QString> identities;
    const QJsonArray originalNodes = record.value(QStringLiteral("nodes")).toArray();
    for (const QJsonValueConstRef value : originalNodes)
    {
        const QString identity = value.toObject().value(QStringLiteral("id")).toString();
        if (nodes.contains(identity) == true)
        {
            copied.append(value);
            identities.insert(identity);
        }
    }
    if (identities.size() != nodes.size())
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    QSet<QString> positioned;
    for (const RenderGraphNodePosition& position : positions)
    {
        if (identities.contains(position.Node) == true)
        {
            if (positioned.contains(position.Node) == true || position.X < -MAX_COORDINATE ||
                position.X > MAX_COORDINATE || position.Y < -MAX_COORDINATE || position.Y > MAX_COORDINATE)
            {
                return RenderGraphDocumentStatus::InvalidEdit;
            }
            positioned.insert(position.Node);
            layout.append(QJsonObject{{QStringLiteral("node"), position.Node},
                                      {QStringLiteral("x"), position.X},
                                      {QStringLiteral("y"), position.Y}});
        }
    }
    if (positioned.size() != identities.size())
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    QJsonArray edges;
    const QJsonArray originalEdges = record.value(QStringLiteral("edges")).toArray();
    for (const QJsonValueConstRef value : originalEdges)
    {
        const QJsonObject edge = value.toObject();
        if (identities.contains(GetEndpointNode(edge.value(QStringLiteral("from")).toString())) == true &&
            identities.contains(GetEndpointNode(edge.value(QStringLiteral("to")).toString())) == true)
        {
            edges.append(edge);
        }
    }
    QJsonObject dependencies;
    QSet<QString> visited;
    if (CollectDependencies(*this, copied, dependencies, visited) == false)
    {
        outError = QStringLiteral("A copied node references an unavailable subgraph or shader manifest.");
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    QJsonObject payload{{QStringLiteral("kind"), TRANSFER_KIND},
                        {QStringLiteral("version"), 1},
                        {QStringLiteral("package"), mPackageRoot},
                        {QStringLiteral("nodes"), copied},
                        {QStringLiteral("edges"), edges},
                        {QStringLiteral("positions"), layout},
                        {QStringLiteral("dependencies"), dependencies}};
    const QJsonObject shaders = CaptureRenderGraphShaderTransfer(mDraft, GetRootManifest(*this), copied);
    if (shaders.isEmpty() == false)
    {
        payload.insert(QStringLiteral("shaders"), shaders);
    }
    if (QJsonDocument(payload).toJson(QJsonDocument::Compact).size() > MAX_NODE_TRANSFER_BYTES)
    {
        outError = QStringLiteral("The selected group exceeds the clipboard payload limit.");
        return RenderGraphDocumentStatus::Capacity;
    }
    outPayload = Move(payload);
    outError.clear();
    return RenderGraphDocumentStatus::Ok;
}

RenderGraphDocumentStatus RenderGraphDocument::PasteNodes(const QString& file,
                                                          const QString& configuration,
                                                          const QJsonObject& payload,
                                                          int32 x,
                                                          int32 y,
                                                          QStringList& outNodes,
                                                          QString& outError,
                                                          RenderGraphShaderImport* outImportOrNull,
                                                          RenderGraphTemplateBudgetIncrease* inoutBudgetOrNull)
{
    outError = QStringLiteral("The clipboard does not contain a valid render-graph node group.");
    QJsonArray copied = payload.value(QStringLiteral("nodes")).toArray();
    const QJsonArray copiedEdges = payload.value(QStringLiteral("edges")).toArray();
    const QJsonArray copiedPositions = payload.value(QStringLiteral("positions")).toArray();
    if (payload.value(QStringLiteral("kind")).toString() != TRANSFER_KIND ||
        payload.value(QStringLiteral("version")).toInt() != 1 || copied.isEmpty() == true ||
        copied.size() > MAX_NODES || copiedEdges.size() > MAX_EDGES || copiedPositions.size() != copied.size() ||
        QJsonDocument(payload).toJson(QJsonDocument::Compact).size() > MAX_NODE_TRANSFER_BYTES)
    {
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    QJsonObject graph;
    if (GetGraph(file, graph) == false)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    const qsizetype index = FindConfiguration(configurations, configuration);
    if (index < 0)
    {
        return RenderGraphDocumentStatus::NotFound;
    }
    QJsonObject record = configurations.at(index).toObject();
    QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
    QJsonArray edges = record.value(QStringLiteral("edges")).toArray();
    if (nodes.size() + copied.size() > MAX_NODES || edges.size() + copiedEdges.size() > MAX_EDGES)
    {
        outError = QStringLiteral("The pasted group exceeds this configuration's node or connection limit.");
        return RenderGraphDocumentStatus::Capacity;
    }
    const bool isSamePackage = payload.value(QStringLiteral("package")).toString() == mPackageRoot;
    const QJsonObject dependencies = payload.value(QStringLiteral("dependencies")).toObject();
    for (QJsonObject::const_iterator dependency = dependencies.begin(); dependency != dependencies.end(); ++dependency)
    {
        if (mDraft.Files.contains(dependency.key()) == false ||
            (isSamePackage == false &&
             QString::fromLatin1(ComputeDigest(mDraft.Files.value(dependency.key()))) != dependency.value().toString()))
        {
            outError = QStringLiteral("Paste needs matching project asset %1. Sources are reused, not imported.")
                           .arg(dependency.key());
            return RenderGraphDocumentStatus::InvalidEdit;
        }
    }
    // Within one package the pasted nodes keep naming the shared programs; another package receives
    // copies of the programs they use, under numbered names where its own differ.
    RenderGraphSnapshot candidate = mDraft;
    RenderGraphShaderImport imported;
    if (isSamePackage == false)
    {
        const RenderGraphDocumentStatus importStatus =
            ImportRenderGraphShaderTransfer(candidate,
                                            GetRootManifest(*this),
                                            payload.value(QStringLiteral("shaders")).toObject(),
                                            copied,
                                            imported,
                                            outError,
                                            inoutBudgetOrNull);
        if (importStatus != RenderGraphDocumentStatus::Ok)
        {
            return importStatus;
        }
    }
    QSet<QString> used;
    used.insert(QStringLiteral("input"));
    for (const QJsonValueConstRef value : nodes)
    {
        used.insert(value.toObject().value(QStringLiteral("id")).toString());
    }
    QMap<QString, QString> mapping;
    QStringList created;
    for (const QJsonValueConstRef value : copied)
    {
        QJsonObject node = value.toObject();
        const QString previous = node.value(QStringLiteral("id")).toString();
        if (IsIdentifier(previous) == false || previous == QStringLiteral("input") ||
            mapping.contains(previous) == true || node.value(QStringLiteral("kind")).toString().isEmpty() == true)
        {
            return RenderGraphDocumentStatus::InvalidEdit;
        }
        QString identity = previous;
        for (int32 suffix = 2; used.contains(identity) == true; ++suffix)
        {
            const QString ending = QLatin1Char('_') + QString::number(suffix);
            identity = previous.left(MAX_IDENTIFIER_LENGTH - ending.size()) + ending;
        }
        mapping.insert(previous, identity);
        used.insert(identity);
        created.append(identity);
        node.insert(QStringLiteral("id"), identity);
        nodes.append(node);
        if (IsPipelineNode(node.value(QStringLiteral("kind")).toString()) == true ||
            node.value(QStringLiteral("kind")).toString() == QStringLiteral("Upscale") ||
            node.value(QStringLiteral("kind")).toString() == QStringLiteral("OutputSize") ||
            node.value(QStringLiteral("kind")).toString() == QStringLiteral("RenderSize"))
        {
            graph.insert(QStringLiteral("version"), 2);
        }
    }
    for (const QJsonValueConstRef value : copiedEdges)
    {
        QJsonObject edge = value.toObject();
        for (const QString& field : {QStringLiteral("from"), QStringLiteral("to")})
        {
            const QString endpoint = edge.value(field).toString();
            const QString identity = GetEndpointNode(endpoint);
            const QString port = endpoint.section(QLatin1Char('.'), 1);
            if (mapping.contains(identity) == false || IsIdentifier(port) == false)
            {
                return RenderGraphDocumentStatus::InvalidEdit;
            }
            edge.insert(field, mapping.value(identity) + QLatin1Char('.') + port);
        }
        edges.append(edge);
    }
    int32 minimumX = MAX_COORDINATE;
    int32 minimumY = MAX_COORDINATE;
    QSet<QString> positioned;
    for (const QJsonValueConstRef value : copiedPositions)
    {
        const QJsonObject position = value.toObject();
        const QString identity = position.value(QStringLiteral("node")).toString();
        const QJsonValue horizontal = position.value(QStringLiteral("x"));
        const QJsonValue vertical = position.value(QStringLiteral("y"));
        if (mapping.contains(identity) == false || positioned.contains(identity) == true ||
            horizontal.isDouble() == false || vertical.isDouble() == false ||
            horizontal.toDouble() != horizontal.toInt() || vertical.toDouble() != vertical.toInt() ||
            horizontal.toInt() < -MAX_COORDINATE || horizontal.toInt() > MAX_COORDINATE ||
            vertical.toInt() < -MAX_COORDINATE || vertical.toInt() > MAX_COORDINATE)
        {
            return RenderGraphDocumentStatus::InvalidEdit;
        }
        positioned.insert(identity);
        minimumX = qMin(minimumX, horizontal.toInt());
        minimumY = qMin(minimumY, vertical.toInt());
    }
    QJsonObject layout = record.value(QStringLiteral("layout")).toObject();
    QJsonArray positions = layout.value(QStringLiteral("positions")).toArray();
    for (const QJsonValueConstRef value : copiedPositions)
    {
        QJsonObject position = value.toObject();
        const int64 horizontal = int64{x} + position.value(QStringLiteral("x")).toInt() - minimumX;
        const int64 vertical = int64{y} + position.value(QStringLiteral("y")).toInt() - minimumY;
        if (horizontal < -MAX_COORDINATE || horizontal > MAX_COORDINATE || vertical < -MAX_COORDINATE ||
            vertical > MAX_COORDINATE)
        {
            outError = QStringLiteral("Paste would place nodes outside the canvas coordinate limits.");
            return RenderGraphDocumentStatus::InvalidEdit;
        }
        position.insert(QStringLiteral("node"), mapping.value(position.value(QStringLiteral("node")).toString()));
        position.insert(QStringLiteral("x"), static_cast<int32>(horizontal));
        position.insert(QStringLiteral("y"), static_cast<int32>(vertical));
        positions.append(position);
    }
    layout.insert(QStringLiteral("positions"), positions);
    record.insert(QStringLiteral("layout"), layout);
    record.insert(QStringLiteral("nodes"), nodes);
    record.insert(QStringLiteral("edges"), edges);
    configurations.replace(index, record);
    graph.insert(QStringLiteral("configurations"), configurations);
    candidate.Files.insert(file, EncodeCanonicalJson(graph));
    mLastMove.clear();
    const RenderGraphDocumentStatus status = commit(candidate, "Paste Nodes", false);
    if (status == RenderGraphDocumentStatus::Ok)
    {
        outNodes = created;
        outError.clear();
        if (outImportOrNull != nullptr)
        {
            *outImportOrNull = Move(imported);
        }
    }
    else
    {
        outError = imported.Sources.isEmpty() == true
                       ? QStringLiteral("The pasted group cannot fit in the current graph source or package limits.")
                       : DescribePackageCapacity();
    }
    return status;
}
} // namespace ludus::editor
