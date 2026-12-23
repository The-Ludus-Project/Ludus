#include "internal/render_graph_resource_repair.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_usages.h"

#include <QJsonArray>
#include <QMessageBox>
#include <QPushButton>
#include <QStringList>

namespace ludus::editor
{
namespace
{
// Returned RGB and a single sampled texture can use the legacy entry.
// Additional sampled textures, storage textures and read-only buffers need named access.
QStringList GetNamedInputs(const QJsonObject& node)
{
    QStringList targets;
    QStringList names;
    for (const QJsonValueConstRef value : node.value(QStringLiteral("outputs")).toArray())
    {
        const QJsonObject output = value.toObject();
        const QString target = output.value(QStringLiteral("target")).toString();
        targets.append(target);
        if (output.value(QStringLiteral("access")) == QStringLiteral("ShaderReadWrite"))
        {
            names.append(target);
        }
    }
    QStringList sampled;
    bool hasDepth = false;
    for (const QJsonValueConstRef value : node.value(QStringLiteral("inputs")).toArray())
    {
        const QJsonObject input = value.toObject();
        const QString name = input.value(QStringLiteral("id")).toString();
        const QString type = input.value(QStringLiteral("type")).toString();
        hasDepth = hasDepth == true || type == QStringLiteral("DepthTexture");
        if (targets.contains(name) == false)
        {
            if (type == QStringLiteral("Buffer"))
            {
                names.append(name);
            }
            else if (type == QStringLiteral("ColorTexture"))
            {
                sampled.append(name);
            }
        }
    }
    if (hasDepth == false && sampled.size() > 1 &&
        node.value(QStringLiteral("kind")) == QStringLiteral("ComputePipeline"))
    {
        names.append(sampled);
    }
    return names;
}

QStringList ListPassLinks(const QJsonObject& graph, const QString& configuration, const QString& node)
{
    QStringList links;
    const QString prefix = node + QLatin1Char('.');
    for (const QJsonValueConstRef entry : graph.value(QStringLiteral("configurations")).toArray())
    {
        const QJsonObject record = entry.toObject();
        if (record.value(QStringLiteral("id")) != configuration)
        {
            continue;
        }
        for (const QJsonValueConstRef value : record.value(QStringLiteral("edges")).toArray())
        {
            const QString from = value.toObject().value(QStringLiteral("from")).toString();
            const QString to = value.toObject().value(QStringLiteral("to")).toString();
            if (from.startsWith(prefix) == true || to.startsWith(prefix) == true)
            {
                links.append(QStringLiteral("  %1 → %2").arg(from, to));
            }
        }
        for (const QJsonValueConstRef value : record.value(QStringLiteral("outputs")).toArray())
        {
            const QString from = value.toObject().value(QStringLiteral("source")).toString();
            if (from.startsWith(prefix) == true)
            {
                links.append(QStringLiteral("  %1 → output %2")
                                 .arg(from, value.toObject().value(QStringLiteral("id")).toString()));
            }
        }
    }
    return links;
}
} // namespace

QString DescribeResourceRepair(const RenderGraphDocument& document, const QString& file, const QByteArray& updated)
{
    QStringList lines{QStringLiteral("Changes to %1").arg(file)};
    const QStringList before = QString::fromUtf8(document.GetDraft(file)).split(QLatin1Char('\n'));
    const QStringList after = QString::fromUtf8(updated).split(QLatin1Char('\n'));
    // AddShaderBufferParameter inserts an include and extends one signature. Skip unchanged lines.
    qsizetype index = 0;
    for (const QString& line : after)
    {
        if (index < before.size() && line == before.at(index))
        {
            ++index;
            continue;
        }
        if (index < before.size() && line.contains(QStringLiteral("Resources resources")) == true)
        {
            lines.append(QStringLiteral("- ") + before.at(index++));
        }
        lines.append(QStringLiteral("+ ") + line);
    }
    lines.append(QStringLiteral("\nUsers and links"));
    const RenderGraphShaderUsages usages = FindRenderGraphShaderUsages(document, file);
    for (const RenderGraphShaderUse& use : usages.Uses)
    {
        lines.append(QStringLiteral("%1 · %2 · %3").arg(use.Manifest, use.Graph, DescribeRenderGraphShaderUse(use)));
        QJsonObject graph;
        if (use.Graph.isEmpty() == false && document.GetGraph(use.Graph, graph) == true)
        {
            lines.append(ListPassLinks(graph, use.Configuration, use.Node));
        }
    }
    if (usages.Message.isEmpty() == false)
    {
        lines.append(usages.Message);
    }
    return lines.join(QLatin1Char('\n'));
}

bool ReviewPipelineResourceEdit(QWidget& inoutParent,
                                const RenderGraphDocument& document,
                                const QString& graph,
                                const QString& configuration,
                                const QJsonObject& before,
                                const QJsonObject& after,
                                ShaderResourceEdit& outRepair,
                                QString& outError)
{
    outRepair = {};
    const QStringList inputs = GetNamedInputs(after);
    if (inputs.isEmpty() == true || inputs == GetNamedInputs(before))
    {
        return true;
    }
    const QString node = after.value(QStringLiteral("id")).toString();
    for (const RenderGraphNodeStage& stage : ListRenderGraphNodeStages(document, graph, configuration, node))
    {
        if (stage.Stage != QStringLiteral("compute") && stage.Stage != QStringLiteral("ray_generation"))
        {
            continue;
        }
        const QByteArray manifest = document.GetDraft(stage.Manifest);
        for (const QJsonValueConstRef entry : FindShaderBufferCallbacks(manifest, stage.Source))
        {
            if (entry.toObject().value(QStringLiteral("id")) != stage.Program)
            {
                continue;
            }
            const QByteArray source = document.GetDraft(stage.Source);
            const QByteArray updated = AddShaderBufferParameter(source,
                                                                stage.Function,
                                                                stage.Source.endsWith(QStringLiteral(".lusl")),
                                                                outError);
            if (updated.isNull() == true)
            {
                outError =
                    QStringLiteral("%1 in %2 needs resource access. %3").arg(stage.Program, stage.Source, outError);
                return false;
            }
            const bool hasOptOut = entry.toObject().value(QStringLiteral("graph_resources")) == QJsonValue(false);
            if (updated == source && hasOptOut == false)
            {
                return true;
            }
            const foundation::uint64 revision = document.GetRevision();
            const QString package = document.GetPackageRoot();
            QMessageBox confirm(
                QMessageBox::Question,
                QStringLiteral("Repair shader bindings"),
                QStringLiteral("Apply %1 / %2 in %3 and enable %4 in %5 for %6?")
                    .arg(configuration, node, graph, stage.Function, stage.Source, inputs.join(QStringLiteral(", "))),
                QMessageBox::Cancel,
                &inoutParent);
            confirm.setTextFormat(Qt::PlainText);
            QString summary = QStringLiteral("Adds named resource access without replacing the callback body. Review "
                                             "the source diff, users and links in Details.");
            if (hasOptOut == true)
            {
                summary += QStringLiteral(" Removes the graph_resources opt-out in %1.").arg(stage.Manifest);
            }
            confirm.setInformativeText(summary);
            confirm.setDetailedText(DescribeResourceRepair(document, stage.Source, updated));
            QPushButton* apply = confirm.addButton(QStringLiteral("Repair and apply"), QMessageBox::AcceptRole);
            confirm.setDefaultButton(QMessageBox::Cancel);
            confirm.exec();
            if (confirm.clickedButton() != apply || revision != document.GetRevision() ||
                package != document.GetPackageRoot())
            {
                outError =
                    QStringLiteral(
                        "Binding edit cancelled. Review %1 in %2 and retry the port edit to add resource access.")
                        .arg(stage.Function, stage.Source);
                return false;
            }
            outRepair = {stage.Source, stage.Function};
            return true;
        }
    }
    return true;
}
} // namespace ludus::editor
