#include "internal/render_graph_canvas_feedback.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_node_ports.h"
#include "internal/render_graph_pipeline_node.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QStringList>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int32 MAX_EFFECT_STEPS = 4096;
constexpr int32 MAX_EFFECT_DEPTH = 64;
enum class EffectState : uint8
{
    None,
    Present,
    Unknown
};
QJsonObject FindConfiguration(const RenderGraphDocument& document, const QString& file, const QString& identity)
{
    QJsonObject graph;
    if (document.GetGraph(file, graph) == true)
    {
        for (const QJsonValueConstRef value : graph.value(QStringLiteral("configurations")).toArray())
        {
            if (value.toObject().value(QStringLiteral("id")).toString() == identity)
            {
                return value.toObject();
            }
        }
    }
    return {};
}
/// Per-inspection import cache and work bound. No state survives a draft change.
class EffectInspector final
{
public:
    explicit EffectInspector(const RenderGraphDocument& document) : mDocument(document) {}
    EffectState Inspect(const QJsonObject& node, int32 depth = 0)
    {
        if (--mRemainingSteps <= 0 || depth >= MAX_EFFECT_DEPTH)
        {
            return EffectState::Unknown;
        }
        const QString kind = node.value(QStringLiteral("kind")).toString();
        if (IsRenderGraphNodeEnabled(node) == false)
        {
            return EffectState::None;
        }
        if (kind == QStringLiteral("Export") || kind == QStringLiteral("Present") ||
            (kind == QStringLiteral("Camera") && node.value(QStringLiteral("active")).toBool() == true))
        {
            return EffectState::Present;
        }
        if (kind != QStringLiteral("Subgraph"))
        {
            return EffectState::None;
        }
        const QString file = node.value(QStringLiteral("asset")).toString();
        const QString configuration = node.value(QStringLiteral("configuration")).toString();
        const QString key = file + QLatin1Char('#') + configuration;
        if (mCache.contains(key) == true)
        {
            return mCache.value(key);
        }
        // Publish Unknown before descending so cyclic imports never appear effect-free.
        mCache.insert(key, EffectState::Unknown);
        const QJsonObject record = FindConfiguration(mDocument, file, configuration);
        if (record.isEmpty() == true)
        {
            return EffectState::Unknown;
        }
        EffectState result = EffectState::None;
        for (const QJsonValueConstRef value : record.value(QStringLiteral("nodes")).toArray())
        {
            const EffectState child = Inspect(value.toObject(), depth + 1);
            if (child == EffectState::Unknown)
            {
                return EffectState::Unknown;
            }
            if (child == EffectState::Present)
            {
                result = EffectState::Present;
            }
        }
        mCache.insert(key, result);
        return result;
    }

private:
    const RenderGraphDocument& mDocument;
    QHash<QString, EffectState> mCache;
    int32 mRemainingSteps = MAX_EFFECT_STEPS;
};

/// Mirror the compiler's declared pair selection for draft reachability only.
/// Initialization and resource versions require a compiled instance.
QString FindBypassInput(const QJsonObject& node, const RenderGraphNodePorts& ports, const RenderGraphPort& output)
{
    if (IsPipelineNode(node.value(QStringLiteral("kind")).toString()) == true)
    {
        for (const QJsonValueConstRef value : node.value(QStringLiteral("outputs")).toArray())
        {
            if (value.toObject().value(QStringLiteral("id")).toString() == output.Id)
            {
                return value.toObject().value(QStringLiteral("target")).toString();
            }
        }
        return {};
    }
    QStringList matches;
    for (const RenderGraphPort& input : ports.Inputs)
    {
        if (input.Type == output.Type)
        {
            if (input.Id == output.Id)
            {
                return input.Id;
            }
            matches.append(input.Id);
        }
    }
    return matches.size() == 1 ? matches.first() : QString{};
}

bool AreTypesCompatible(const QString& source, const QString& destination)
{
    return source.isEmpty() == false && destination.isEmpty() == false &&
           (source == destination ||
            (destination == QStringLiteral("Texture") &&
             (source == QStringLiteral("ColorTexture") || source == QStringLiteral("DepthTexture"))));
}
} // namespace

QHash<QString, RenderGraphActivityFeedback>
InspectRenderGraphActivity(const RenderGraphDocument& document, const QString& file, const QString& configuration)
{
    const QJsonObject record = FindConfiguration(document, file, configuration);
    const QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
    const QJsonArray edges = record.value(QStringLiteral("edges")).toArray();
    if (nodes.size() > RenderGraphDocument::MAX_NODES || edges.size() > RenderGraphDocument::MAX_EDGES)
    {
        return {};
    }
    QHash<QString, QSet<QString>> dependencies;
    QHash<QString, QString> sources;
    QHash<QString, QString> destinations;
    QSet<QString> selected;
    QHash<QString, QString> switchInputs;
    QHash<QString, QString> bypasses;
    QHash<QString, QString> bypassProblems;
    QSet<QString> emptyTargets;
    QHash<QString, QStringList> incoming;
    bool hasUnknown = record.isEmpty() == true || nodes.size() > RenderGraphDocument::MAX_NODES ||
                      edges.size() > RenderGraphDocument::MAX_EDGES;
    for (const QJsonValueConstRef value : record.value(QStringLiteral("inputs")).toArray())
    {
        const QJsonObject port = value.toObject();
        sources.insert(QStringLiteral("input.") + port.value(QStringLiteral("id")).toString(),
                       port.value(QStringLiteral("type")).toString());
    }
    EffectInspector effects(document);
    for (const QJsonValueConstRef value : nodes)
    {
        const QJsonObject node = value.toObject();
        const QString identity = node.value(QStringLiteral("id")).toString();
        const QString kind = node.value(QStringLiteral("kind")).toString();
        hasUnknown = hasUnknown == true || CanDisableRenderGraphNode(kind) == false;
        hasUnknown = hasUnknown == true || identity.isEmpty() == true || dependencies.contains(identity) == true;
        dependencies.insert(identity, {});
        if (kind == QStringLiteral("Switch"))
        {
            switchInputs.insert(identity, identity + QLatin1Char('.') + GetSelectedSwitchInput(node));
        }
        if (kind == QStringLiteral("Target") && node.value(QStringLiteral("initialized")) == QJsonValue(false))
        {
            emptyTargets.insert(identity + QStringLiteral(".texture"));
        }
        RenderGraphNodePorts ports;
        if (GetRenderGraphNodePorts(document, node, ports) == false)
        {
            hasUnknown = true;
        }
        for (const RenderGraphPort& port : ports.Inputs)
        {
            destinations.insert(identity + QLatin1Char('.') + port.Id, port.Type);
        }
        for (const RenderGraphPort& port : ports.Outputs)
        {
            const QString endpoint = identity + QLatin1Char('.') + port.Id;
            sources.insert(endpoint, port.Type);
            if (IsRenderGraphNodeEnabled(node) == false)
            {
                const QString input = FindBypassInput(node, ports, port);
                bypasses.insert(endpoint, input.isEmpty() == true ? QString{} : identity + QLatin1Char('.') + input);
            }
        }
        const EffectState effect = effects.Inspect(node);
        hasUnknown = hasUnknown == true || effect == EffectState::Unknown;
        if (effect == EffectState::Present)
        {
            selected.insert(identity);
        }
    }
    QHash<QString, QString> writers;
    QStringList pending;
    for (const QJsonValueConstRef value : edges)
    {
        const QJsonObject edge = value.toObject();
        const QString from = edge.value(QStringLiteral("from")).toString();
        const QString to = edge.value(QStringLiteral("to")).toString();
        hasUnknown = hasUnknown == true || writers.contains(to) == true ||
                     AreTypesCompatible(sources.value(from), destinations.value(to)) == false;
        writers.insert(to, from);
        const QString consumer = to.section(QLatin1Char('.'), 0, 0);
        if (switchInputs.contains(consumer) == false || switchInputs.value(consumer) == to)
        {
            incoming[consumer].append(from);
        }
        const QString producer = from.section(QLatin1Char('.'), 0, 0);
        if (producer != QStringLiteral("input"))
        {
            dependencies[to.section(QLatin1Char('.'), 0, 0)].insert(producer);
        }
    }
    for (const QJsonValueConstRef value : record.value(QStringLiteral("outputs")).toArray())
    {
        const QJsonObject output = value.toObject();
        const QString source = output.value(QStringLiteral("source")).toString();
        hasUnknown = hasUnknown == true || sources.value(source).isEmpty() == true ||
                     sources.value(source) != output.value(QStringLiteral("type")).toString();
        pending.append(source);
    }
    // Structural cycles anywhere remain validation errors, including unused branches.
    QSet<QString> ordered;
    for (qsizetype pass = 0; pass < nodes.size(); ++pass)
    {
        for (QHash<QString, QSet<QString>>::const_iterator node = dependencies.constBegin();
             node != dependencies.constEnd();
             ++node)
        {
            if ((node.value() - ordered).isEmpty() == true)
            {
                ordered.insert(node.key());
            }
        }
    }
    hasUnknown = hasUnknown == true || ordered.size() != dependencies.size();
    // A disabled node needs only the paired inputs of its requested outputs.
    for (const QString& identity : selected)
    {
        pending.append(incoming.value(identity));
    }
    QSet<QString> visited;
    while (pending.isEmpty() == false)
    {
        const QString endpoint = pending.takeLast();
        if (visited.contains(endpoint) == true)
        {
            continue;
        }
        visited.insert(endpoint);
        if (bypasses.contains(endpoint) == true)
        {
            const QString input = bypasses.value(endpoint);
            const QString source = writers.value(input);
            const QString node = endpoint.section(QLatin1Char('.'), 0, 0);
            if (source.isEmpty() == true)
            {
                hasUnknown = true;
                bypassProblems.insert(
                    node,
                    input.isEmpty() == true
                        ? QStringLiteral("%1 has no unambiguous input. Re-enable %2 or reconnect its consumers.")
                              .arg(endpoint, node)
                        : QStringLiteral("Connect %1 to bypass %2, or re-enable %3.").arg(input, endpoint, node));
                continue;
            }
            if (emptyTargets.contains(source) == true)
            {
                bypassProblems.insert(
                    node,
                    QStringLiteral("%1 cannot forward the uninitialized target %2. "
                                   "Re-enable %3 or connect another producer's output to its consumers.")
                        .arg(endpoint, source, node));
            }
            pending.append(source);
            continue;
        }
        const QString identity = endpoint.section(QLatin1Char('.'), 0, 0);
        if (selected.contains(identity) == false)
        {
            selected.insert(identity);
            pending.append(incoming.value(identity));
        }
    }
    QHash<QString, RenderGraphActivityFeedback> feedback;
    const QString scope =
        file != document.GetRootGraph()
            ? QStringLiteral(
                  " Library inspection assumes all exposed outputs are requested; a caller instance may use fewer.")
            : QString();
    for (const QJsonValueConstRef value : nodes)
    {
        const QString identity = value.toObject().value(QStringLiteral("id")).toString();
        RenderGraphActivityFeedback annotation;
        if (IsRenderGraphNodeEnabled(value.toObject()) == false)
        {
            // An authored fact, so it holds even where dependency inspection is unknown.
            annotation.Activity = RenderGraphActivity::Disabled;
            const QString kind = value.toObject().value(QStringLiteral("kind")).toString();
            annotation.Label = QStringLiteral("Disabled");
            if (kind == QStringLiteral("Export"))
            {
                annotation.Label = QStringLiteral("Disabled · not exported");
            }
            else if (kind == QStringLiteral("Accumulate") || kind == QStringLiteral("Denoise") ||
                     kind == QStringLiteral("ToneMap") || kind == QStringLiteral("Antialias"))
            {
                annotation.Label = QStringLiteral("Disabled · bypassed");
            }
            annotation.Explanation = DescribeDisabledNode(kind);
            if (bypassProblems.contains(identity) == true)
            {
                annotation.Label = QStringLiteral("Disabled · needs source");
                annotation.Explanation = bypassProblems.value(identity);
            }
            annotation.Explanation +=
                QStringLiteral(" Settings and wires are kept. Re-enable from the context menu or Properties.");
        }
        else if (hasUnknown == true)
        {
            annotation.Label = QStringLiteral("Activity unknown");
            annotation.Explanation = QStringLiteral("Draft structure or imports are invalid, unresolved or exceed the "
                                                    "inspection bound. Validate the graph to locate the problem.");
        }
        else if (selected.contains(identity) == true && switchInputs.contains(identity) == true &&
                 (writers.contains(switchInputs.value(identity)) == false ||
                  emptyTargets.contains(writers.value(switchInputs.value(identity))) == true))
        {
            annotation.Label = QStringLiteral("Needs color source");
            annotation.Explanation =
                QStringLiteral("Connect a rendered color to %1 or choose another input with Select Input.")
                    .arg(switchInputs.value(identity));
        }
        else if (selected.contains(identity) == true)
        {
            annotation.Activity = RenderGraphActivity::Retained;
            annotation.Label = QStringLiteral("On draft route");
            annotation.Explanation =
                QStringLiteral("Required by an exposed output, Export/Present effect or active-camera obligation. This "
                               "is dependency feedback; Validate still checks execution support and required inputs.");
        }
        else
        {
            annotation.Activity = RenderGraphActivity::Inactive;
            annotation.Label = QStringLiteral("Inactive branch");
            annotation.Explanation = QStringLiteral(
                "No route to an exposed output, Export/Present effect or active camera in this configuration. The "
                "compiler skips this branch. Structural validation still checks its declarations and wires.");
        }
        annotation.Explanation += scope;
        feedback.insert(identity, annotation);
    }
    return feedback;
}
} // namespace ludus::editor
