#include "internal/render_graph_new_input.h"

#include <ludus/foundation/base/core.h>

#include "internal/render_graph_canvas.h"
#include "internal/render_graph_configuration_editor.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_node_ports.h"
#include "internal/render_graph_pipeline_node.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>

namespace ludus::editor
{
using namespace foundation;
namespace
{
const QString GRAPH_SUFFIX = QStringLiteral(".lurender.json");
/// Display key of the configuration outputs box; not a valid authored identifier.
const QString OUTPUTS_NODE = QStringLiteral("#outputs");
/// Source key of configuration inputs; reserved as a node identity.
const QString INPUT_NODE = QStringLiteral("input");
/// Subgraph callers that a rejection names before summarizing the rest.
constexpr qsizetype MAX_NAMED_USES = 3;

QJsonObject FindRecord(const QJsonArray& records, const QString& identity)
{
    for (const QJsonValueConstRef value : records)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return value.toObject();
        }
    }
    return {};
}

/// Port names already taken in ports, which a new port must not repeat.
QStringList GetPortNames(const QJsonArray& ports)
{
    QStringList names;
    for (const QJsonValueConstRef port : ports)
    {
        names.append(port.toObject().value(QStringLiteral("id")).toString());
    }
    return names;
}

/// The source port's name, numbered from 2 until it is free; `input` when it is not a graph identifier.
QString MakePortName(const QString& from, const QStringList& usedNames)
{
    static const QRegularExpression IDENTIFIER(QStringLiteral("\\A[A-Za-z][A-Za-z0-9_-]{0,62}\\z"));
    const QString source = from.section(QLatin1Char('.'), 1);
    const QString base = IDENTIFIER.match(source).hasMatch() == true ? source : QStringLiteral("input");
    QString name = base;
    for (int32 suffix = 2; usedNames.contains(name) == true; ++suffix)
    {
        const QString number = QString::number(suffix);
        name = base.left(RenderGraphDocument::MAX_IDENTIFIER_LENGTH - number.size()) + number;
    }
    return name;
}

/// Type of the output `from` in record: a configuration input or a node output; empty when there is none.
QString GetSourceType(const RenderGraphDocument& document, const QJsonObject& record, const QString& from)
{
    const QString node = from.section(QLatin1Char('.'), 0, 0);
    const QString port = from.section(QLatin1Char('.'), 1);
    QVector<RenderGraphPort> outputs;
    if (node == INPUT_NODE)
    {
        outputs = ReadRenderGraphInterfacePorts(record.value(QStringLiteral("inputs")).toArray());
    }
    else
    {
        RenderGraphNodePorts ports;
        if (GetRenderGraphNodePorts(document,
                                    FindRecord(record.value(QStringLiteral("nodes")).toArray(), node),
                                    ports) == true)
        {
            outputs = ports.Outputs;
        }
    }
    for (const RenderGraphPort& output : outputs)
    {
        if (output.Id == port)
        {
            return output.Type;
        }
    }
    return {};
}

/// Pipeline input types a dropped wire may add. A Scene input turns a compute pass into a scene pass and baked
/// lighting must stay optional, so both are added through Properties instead.
bool CanAddPipelineInput(const QString& type)
{
    static const QStringList TYPES{QStringLiteral("SceneGeometry"),
                                   QStringLiteral("SceneMaterials"),
                                   QStringLiteral("SceneLights"),
                                   QStringLiteral("View"),
                                   QStringLiteral("ColorTexture"),
                                   QStringLiteral("DepthTexture"),
                                   QStringLiteral("Buffer"),
                                   QStringLiteral("AccelerationStructure"),
                                   QStringLiteral("Float32"),
                                   QStringLiteral("Float2"),
                                   QStringLiteral("Float3"),
                                   QStringLiteral("Float4"),
                                   QStringLiteral("UInt32")};
    return TYPES.contains(type);
}

/// `file#configuration/node` of every node in the package that satisfies isMatch, except the one being edited.
template <typename Predicate>
QStringList FindOtherNodes(const RenderGraphDocument& document,
                           const QString& file,
                           const QString& configuration,
                           const QString& node,
                           const Predicate& isMatch)
{
    QStringList matches;
    for (const QString& source : document.GetFiles())
    {
        QJsonObject graph;
        if (source.endsWith(GRAPH_SUFFIX) == false || document.GetGraph(source, graph) == false)
        {
            continue;
        }
        for (const QJsonValueConstRef value : graph.value(QStringLiteral("configurations")).toArray())
        {
            const QString identity = value.toObject().value(QStringLiteral("id")).toString();
            for (const QJsonValueConstRef candidate : value.toObject().value(QStringLiteral("nodes")).toArray())
            {
                const QString candidateId = candidate.toObject().value(QStringLiteral("id")).toString();
                if ((source == file && identity == configuration && candidateId == node) == false &&
                    isMatch(candidate.toObject()) == true)
                {
                    matches.append(source + QLatin1Char('#') + identity + QLatin1Char('/') + candidateId);
                }
            }
        }
    }
    return matches;
}

QString NameUses(const QStringList& uses)
{
    QString names = uses.mid(0, MAX_NAMED_USES).join(QStringLiteral(", "));
    if (uses.size() > MAX_NAMED_USES)
    {
        names += QStringLiteral(" and %1 more").arg(uses.size() - MAX_NAMED_USES);
    }
    return names;
}

RenderGraphNewInputPlan Reject(const QString& code, const QString& reason)
{
    RenderGraphNewInputPlan plan;
    plan.Code = code;
    plan.Reason = reason;
    return plan;
}

RenderGraphNewInputPlan
PlanConfigurationOutput(const QJsonObject& graph, const QJsonObject& record, const QString& from, const QString& type)
{
    const int32 version = graph.value(QStringLiteral("version")).toInt();
    const QJsonArray outputs = record.value(QStringLiteral("outputs")).toArray();
    if (GetConfigurationPortTypes(version, true).contains(type) == false)
    {
        return Reject(QStringLiteral("TypeMismatch"),
                      QStringLiteral("A version %1 configuration cannot expose a %2 output.").arg(version).arg(type));
    }
    if (outputs.size() >= MAX_CONFIGURATION_PORTS)
    {
        return Reject(QStringLiteral("Capacity"),
                      QStringLiteral("The configuration already has %1 outputs, the most it can declare. Remove one "
                                     "in Configuration Inputs/Outputs first.")
                          .arg(MAX_CONFIGURATION_PORTS));
    }
    RenderGraphNewInputPlan plan;
    plan.Port = MakePortName(from, GetPortNames(outputs));
    return plan;
}

RenderGraphNewInputPlan PlanPipelineInput(const RenderGraphDocument& document,
                                          const QString& file,
                                          const QString& configuration,
                                          const QJsonObject& node,
                                          const QString& from,
                                          const QString& type)
{
    const QString identity = node.value(QStringLiteral("id")).toString();
    if (CanAddPipelineInput(type) == false)
    {
        return Reject(QStringLiteral("TypeMismatch"),
                      QStringLiteral("Add a %1 input to %2 in Read Inputs; dropping a wire adds texture, buffer, "
                                     "view, scene member and value inputs.")
                          .arg(type, identity));
    }
    const QJsonArray inputs = node.value(QStringLiteral("inputs")).toArray();
    if (inputs.size() >= MAX_PIPELINE_PORTS)
    {
        return Reject(QStringLiteral("Capacity"),
                      QStringLiteral("%1 already has %2 Read Inputs, the most a pipeline can declare. Remove one in "
                                     "Read Inputs first.")
                          .arg(identity)
                          .arg(MAX_PIPELINE_PORTS));
    }
    QStringList programs;
    for (const QJsonValueConstRef shader : node.value(QStringLiteral("shaders")).toArray())
    {
        programs.append(shader.toObject().value(QStringLiteral("program")).toString());
    }
    const QStringList sharing =
        FindOtherNodes(document, file, configuration, identity, [&programs](const QJsonObject& candidate) {
            if (IsPipelineNode(candidate.value(QStringLiteral("kind")).toString()) == false)
            {
                return false;
            }
            for (const QJsonValueConstRef shader : candidate.value(QStringLiteral("shaders")).toArray())
            {
                if (programs.contains(shader.toObject().value(QStringLiteral("program")).toString()) == true)
                {
                    return true;
                }
            }
            return false;
        });
    if (sharing.isEmpty() == false)
    {
        return Reject(QStringLiteral("SharedProgram"),
                      QStringLiteral("%1 shares a shader program with %2, and a shared shader function needs the same "
                                     "resources on every node. Add the input to each of them in Read Inputs, or "
                                     "give %1 its own program in Shaders.")
                          .arg(identity, NameUses(sharing)));
    }
    RenderGraphNodePorts ports;
    QStringList used = GetPortNames(inputs) + GetPortNames(node.value(QStringLiteral("outputs")).toArray());
    if (GetRenderGraphNodePorts(document, node, ports) == true)
    {
        for (const RenderGraphPort& port : ports.Inputs)
        {
            used.append(port.Id);
        }
    }
    RenderGraphNewInputPlan plan;
    plan.Port = MakePortName(from, used);
    return plan;
}

RenderGraphNewInputPlan PlanSubgraphInput(const RenderGraphDocument& document,
                                          const QString& file,
                                          const QString& configuration,
                                          const QJsonObject& node,
                                          const QString& from,
                                          const QString& type)
{
    const QString identity = node.value(QStringLiteral("id")).toString();
    const QString asset = node.value(QStringLiteral("asset")).toString();
    const QString child = node.value(QStringLiteral("configuration")).toString();
    QJsonObject childGraph;
    const QJsonObject childRecord =
        document.GetGraph(asset, childGraph) == true
            ? FindRecord(childGraph.value(QStringLiteral("configurations")).toArray(), child)
            : QJsonObject{};
    if (childRecord.isEmpty() == true)
    {
        return Reject(QStringLiteral("Port"),
                      QStringLiteral("%1 references %2#%3, which is not in the package.").arg(identity, asset, child));
    }
    const int32 version = childGraph.value(QStringLiteral("version")).toInt();
    if (GetConfigurationPortTypes(version, false).contains(type) == false)
    {
        return Reject(QStringLiteral("TypeMismatch"),
                      QStringLiteral("%1#%2 is a version %3 graph, which cannot declare a %4 input.")
                          .arg(asset, child)
                          .arg(version)
                          .arg(type));
    }
    const QJsonArray inputs = childRecord.value(QStringLiteral("inputs")).toArray();
    if (inputs.size() >= MAX_CONFIGURATION_PORTS)
    {
        return Reject(QStringLiteral("Capacity"),
                      QStringLiteral("%1#%2 already has %3 inputs, the most a configuration can declare.")
                          .arg(asset, child)
                          .arg(MAX_CONFIGURATION_PORTS));
    }
    const QStringList callers =
        FindOtherNodes(document, file, configuration, identity, [&asset, &child](const QJsonObject& candidate) {
            return candidate.value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph") &&
                   candidate.value(QStringLiteral("asset")).toString() == asset &&
                   candidate.value(QStringLiteral("configuration")).toString() == child;
        });
    if (callers.isEmpty() == false)
    {
        return Reject(QStringLiteral("SharedConfiguration"),
                      QStringLiteral("%1#%2 is also used by %3, and every caller must connect each of its inputs. Add "
                                     "the input in its Configuration Inputs/Outputs and connect it in each caller.")
                          .arg(asset, child, NameUses(callers)));
    }
    RenderGraphNewInputPlan plan;
    plan.Port = MakePortName(from, GetPortNames(inputs));
    return plan;
}
} // namespace

// File, configuration, source and node are distinct named identities.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
RenderGraphNewInputPlan PlanRenderGraphNewInput(const RenderGraphDocument& document,
                                                const QString& file,
                                                const QString& configuration,
                                                const QString& from,
                                                const QString& node)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    QJsonObject graph;
    if (document.GetGraph(file, graph) == false)
    {
        return Reject(QStringLiteral("Schema"), QStringLiteral("the draft graph is not a JSON object"));
    }
    const QJsonObject record = FindRecord(graph.value(QStringLiteral("configurations")).toArray(), configuration);
    if (record.isEmpty() == true)
    {
        return Reject(QStringLiteral("Configuration"),
                      QStringLiteral("configuration %1 is not declared").arg(configuration));
    }
    const QString type = GetSourceType(document, record, from);
    if (type.isEmpty() == true)
    {
        return Reject(QStringLiteral("Port"), QStringLiteral("unknown output %1").arg(from));
    }
    RenderGraphNewInputPlan plan;
    if (node == OUTPUTS_NODE)
    {
        plan = PlanConfigurationOutput(graph, record, from, type);
    }
    else if (node == INPUT_NODE)
    {
        return Reject(QStringLiteral("Port"),
                      QStringLiteral("Configuration inputs are sources. Drop on a node, or on the configuration "
                                     "outputs to expose %1.")
                          .arg(from));
    }
    else
    {
        const QJsonObject target = FindRecord(record.value(QStringLiteral("nodes")).toArray(), node);
        const QString kind = target.value(QStringLiteral("kind")).toString();
        if (target.isEmpty() == true)
        {
            return Reject(QStringLiteral("Port"), QStringLiteral("unknown node %1").arg(node));
        }
        if (IsPipelineNode(kind) == true)
        {
            plan = PlanPipelineInput(document, file, configuration, target, from, type);
        }
        else if (kind == QStringLiteral("Subgraph"))
        {
            plan = PlanSubgraphInput(document, file, configuration, target, from, type);
        }
        else
        {
            return Reject(
                QStringLiteral("Port"),
                QStringLiteral("%1 nodes have fixed inputs. Drop on one of %2's input ports.").arg(kind, node));
        }
    }
    if (plan.IsLegal() == false)
    {
        return plan;
    }
    plan.Type = type;
    plan.To = node + QLatin1Char('.') + plan.Port;
    const RenderGraphLinkCheck check =
        CheckRenderGraphLinkToNewInput(document, file, configuration, from, plan.To, plan.Type);
    if (check.IsLegal() == false)
    {
        return Reject(check.Code, check.Reason);
    }
    return plan;
}

QString DescribeRenderGraphNewInput(const RenderGraphNewInputPlan& plan, const QString& from)
{
    if (plan.IsLegal() == false)
    {
        return plan.Code + QStringLiteral(": ") + plan.Reason;
    }
    const QString owner = plan.To.section(QLatin1Char('.'), 0, 0);
    if (owner == OUTPUTS_NODE)
    {
        return QStringLiteral("Add configuration output %1 (%2) from %3").arg(plan.Port, plan.Type, from);
    }
    return QStringLiteral("Add input %1 (%2) to %3 and connect %4").arg(plan.Port, plan.Type, owner, from);
}

} // namespace ludus::editor
