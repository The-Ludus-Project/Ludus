#include "internal/render_graph_shader_explorer.h"

#include "internal/render_graph_canvas_feedback.h"
#include "internal/render_graph_document.h"

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QPair>
#include <QSet>

#include <utility>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Bound on the caller chain a target may name, like the preview walk's Subgraph depth.
constexpr qsizetype MAX_TARGET_CALLERS = 64;

QJsonObject FindConfigurationRecord(const RenderGraphDocument& document,
                                    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): graph, then configuration
                                    const QString& graph,
                                    const QString& configuration)
{
    QJsonObject record;
    if (document.GetGraph(graph, record) == false)
    {
        return {};
    }
    for (const QJsonValueConstRef value : record.value(QStringLiteral("configurations")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == configuration)
        {
            return value.toObject();
        }
    }
    return {};
}

QJsonObject FindNodeRecord(const QJsonObject& configuration, const QString& node)
{
    for (const QJsonValueConstRef value : configuration.value(QStringLiteral("nodes")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == node)
        {
            return value.toObject();
        }
    }
    return {};
}

/// Split a caller `file#configuration/node`. False for a malformed entry.
bool ParseCaller(const QString& caller, QString& outFile, QString& outConfiguration, QString& outNode)
{
    const qsizetype hash = caller.indexOf(QLatin1Char('#'));
    const qsizetype slash = caller.lastIndexOf(QLatin1Char('/'));
    if (hash <= 0 || slash <= hash + 1 || slash == caller.size() - 1)
    {
        return false;
    }
    outFile = caller.left(hash);
    outConfiguration = caller.mid(hash + 1, slash - hash - 1);
    outNode = caller.mid(slash + 1);
    return true;
}

QString GetCallerNode(const QString& caller)
{
    return caller.mid(caller.lastIndexOf(QLatin1Char('/')) + 1);
}

QString GetFileName(const QString& path)
{
    return path.mid(path.lastIndexOf(QLatin1Char('/')) + 1);
}

void AddMark(RenderGraphShaderExplorerSource& inoutSource, RenderGraphShaderMark mark, const QString& note)
{
    inoutSource.Marks |= static_cast<uint8>(mark);
    if (note.isEmpty() == false && inoutSource.Note.contains(note) == false)
    {
        inoutSource.Note += (inoutSource.Note.isEmpty() == true ? QString() : QStringLiteral(" ")) + note;
    }
}

void AddMark(RenderGraphShaderExplorerStage& inoutStage, RenderGraphShaderMark mark, const QString& note)
{
    inoutStage.Marks |= static_cast<uint8>(mark);
    if (note.isEmpty() == false && inoutStage.Note.contains(note) == false)
    {
        inoutStage.Note += (inoutStage.Note.isEmpty() == true ? QString() : QStringLiteral(" ")) + note;
    }
}
} // namespace

RenderGraphShaderTarget MakeRenderGraphShaderTarget(const RenderGraphDocument& document,
                                                    const QStringList& callers,
                                                    const QString& graph,
                                                    const QString& configuration,
                                                    const QString& node,
                                                    const RenderGraphNodeStage& stage)
{
    RenderGraphShaderTarget target;
    target.PackageRoot = document.GetPackageRoot();
    target.Callers = callers;
    target.Graph = graph;
    target.Configuration = configuration;
    target.Node = node;
    target.Slot = stage.Slot;
    target.Stage = stage.Stage;
    target.Label = stage.Label;
    target.Program = stage.Program;
    target.Manifest = stage.Manifest;
    target.Function = stage.Function;
    target.Source = stage.Source;
    return target;
}

RenderGraphShaderTargetState ResolveRenderGraphShaderTarget(const RenderGraphDocument& document,
                                                            const RenderGraphShaderTarget& target,
                                                            QString& outReason)
{
    outReason.clear();
    if (target.PackageRoot.isEmpty() == true || target.PackageRoot != document.GetPackageRoot() ||
        target.Program.isEmpty() == true || target.Callers.size() > MAX_TARGET_CALLERS)
    {
        outReason = QStringLiteral("The target belongs to another render-graph package. Open it from this package.");
        return RenderGraphShaderTargetState::Unrelated;
    }
    const QString instance = DescribeRenderGraphShaderTargetInstance(target);
    for (qsizetype index = 0; index < target.Callers.size(); ++index)
    {
        QString file;
        QString configuration;
        QString node;
        if (ParseCaller(target.Callers.at(index), file, configuration, node) == false)
        {
            outReason = QStringLiteral("The instance path of %1 is malformed. Choose the stage again.").arg(instance);
            return RenderGraphShaderTargetState::Unrelated;
        }
        const QJsonObject caller = FindNodeRecord(FindConfigurationRecord(document, file, configuration), node);
        if (caller.value(QStringLiteral("kind")).toString() != QStringLiteral("Subgraph"))
        {
            outReason = QStringLiteral("Subgraph node %1 no longer exists in %2#%3. Unpin, or choose the stage "
                                       "again from its new instance.")
                            .arg(node, file, configuration);
            return RenderGraphShaderTargetState::Removed;
        }
        QString nextFile = target.Graph;
        QString nextConfiguration = target.Configuration;
        QString nextNode;
        if (index + 1 < target.Callers.size())
        {
            static_cast<void>(ParseCaller(target.Callers.at(index + 1), nextFile, nextConfiguration, nextNode));
        }
        if (caller.value(QStringLiteral("asset")).toString() != nextFile ||
            caller.value(QStringLiteral("configuration")).toString() != nextConfiguration)
        {
            outReason = QStringLiteral("Subgraph node %1 now imports %2#%3 instead of %4#%5. The pin keeps the "
                                       "last result; Reselect follows the new import, Unpin releases it.")
                            .arg(node,
                                 caller.value(QStringLiteral("asset")).toString(),
                                 caller.value(QStringLiteral("configuration")).toString(),
                                 nextFile,
                                 nextConfiguration);
            return RenderGraphShaderTargetState::Rebound;
        }
    }
    if (FindNodeRecord(FindConfigurationRecord(document, target.Graph, target.Configuration), target.Node).isEmpty() ==
        true)
    {
        outReason = QStringLiteral("Node %1 no longer exists in %2#%3. Unpin, or choose a stage of another node.")
                        .arg(target.Node, target.Graph, target.Configuration);
        return RenderGraphShaderTargetState::Removed;
    }
    for (const RenderGraphNodeStage& stage :
         ListRenderGraphNodeStages(document, target.Graph, target.Configuration, target.Node))
    {
        if (stage.Slot != target.Slot)
        {
            continue;
        }
        if (stage.Program != target.Program || stage.Source != target.Source)
        {
            outReason = QStringLiteral("Slot %1 of %2 now compiles %3 instead of %4. The pin keeps %4; Reselect "
                                       "follows the slot, Unpin releases it.")
                            .arg(target.Slot,
                                 instance,
                                 stage.Program.isEmpty() == true ? QStringLiteral("no program") : stage.Program,
                                 target.Program);
            return RenderGraphShaderTargetState::Rebound;
        }
        if (stage.Problem.isEmpty() == false)
        {
            outReason = stage.Problem;
            return RenderGraphShaderTargetState::Removed;
        }
        return RenderGraphShaderTargetState::Current;
    }
    outReason =
        QStringLiteral("Slot %1 no longer exists on %2. Unpin, or choose another stage.").arg(target.Slot, instance);
    return RenderGraphShaderTargetState::Removed;
}

QString DescribeRenderGraphShaderTargetInstance(const RenderGraphShaderTarget& target)
{
    QStringList path;
    for (const QString& caller : target.Callers)
    {
        path.append(GetCallerNode(caller));
    }
    path.append(target.Node);
    return path.join(QStringLiteral(" / "));
}

QString DescribeRenderGraphShaderTarget(const RenderGraphShaderTarget& target)
{
    const QString entry =
        target.Source.isEmpty() == true
            ? QStringLiteral("no package source")
            : GetFileName(target.Source) + QStringLiteral(" › ") +
                  (target.Function.isEmpty() == true ? QStringLiteral("(no entry)") : target.Function);
    return QStringLiteral("%1 · %2 · %3")
        .arg(DescribeRenderGraphShaderTargetInstance(target),
             target.Label.isEmpty() == true ? GetRenderGraphStageLabel(target.Stage) : target.Label,
             entry);
}

QString DescribeRenderGraphProgramIdentity(const RenderGraphShaderTarget& target)
{
    if (target.Program.isEmpty() == true)
    {
        return QStringLiteral("(no program)");
    }
    return target.Manifest.isEmpty() == true ? QStringLiteral("%1 (unregistered)").arg(target.Program)
                                             : QStringLiteral("%1 in %2").arg(target.Program, target.Manifest);
}

QString DescribeRenderGraphShaderMarks(uint8 marks)
{
    QStringList words;
    for (const QPair<RenderGraphShaderMark, QString>& mark :
         {QPair<RenderGraphShaderMark, QString>{RenderGraphShaderMark::Inactive, QStringLiteral("inactive")},
          QPair<RenderGraphShaderMark, QString>{RenderGraphShaderMark::Generated, QStringLiteral("generated")},
          QPair<RenderGraphShaderMark, QString>{RenderGraphShaderMark::Shared, QStringLiteral("shared")},
          QPair<RenderGraphShaderMark, QString>{RenderGraphShaderMark::Unavailable, QStringLiteral("unavailable")}})
    {
        if ((marks & static_cast<uint8>(mark.first)) != 0)
        {
            words.append(mark.second);
        }
    }
    return words.join(QStringLiteral(", "));
}

RenderGraphShaderExplorer BuildRenderGraphShaderExplorer(const RenderGraphDocument& document,
                                                         const QString& rootFile,
                                                         const QString& activeConfiguration)
{
    RenderGraphShaderExplorer explorer;
    explorer.PackageRoot = document.GetPackageRoot();
    explorer.RootFile = rootFile;
    explorer.ActiveConfiguration = activeConfiguration;
    explorer.Revision = document.GetRevision();
    QMap<QString, QByteArray> files;
    for (const QString& file : document.GetFiles())
    {
        files.insert(file, document.GetDraft(file));
    }

    // Sources: every registered program source, then what they include.
    QString catalogMessage;
    const QList<RenderGraphProgramEntry> programs = ListRenderGraphPrograms(document, catalogMessage);
    QHash<QString, qsizetype> sourceIndex;
    const auto findSource = [&explorer, &sourceIndex](const QString& file) -> RenderGraphShaderExplorerSource& {
        if (sourceIndex.contains(file) == false)
        {
            sourceIndex.insert(file, explorer.Sources.size());
            explorer.Sources.append(RenderGraphShaderExplorerSource{});
            explorer.Sources.last().File = file;
        }
        return explorer.Sources[sourceIndex.value(file)];
    };
    for (const RenderGraphProgramEntry& program : programs)
    {
        RenderGraphShaderExplorerSource& source = findSource(program.Source);
        source.Programs.append(program.Id);
        if (files.contains(program.Source) == false)
        {
            AddMark(source,
                    RenderGraphShaderMark::Unavailable,
                    QStringLiteral("%1 is not in the package. Restore it or correct the manifest's source path.")
                        .arg(program.Source));
        }
    }
    QStringList pending;
    for (const RenderGraphShaderExplorerSource& source : std::as_const(explorer.Sources))
    {
        pending.append(source.File);
    }
    QSet<QString> visited;
    while (pending.isEmpty() == false)
    {
        const QString file = pending.takeFirst();
        if (visited.contains(file) == true || files.contains(file) == false)
        {
            continue;
        }
        visited.insert(file);
        const QList<RenderGraphShaderInclude> includes = ListRenderGraphShaderIncludes(files, file);
        findSource(file).Includes = includes;
        for (const RenderGraphShaderInclude& include : includes)
        {
            const QString key = include.Kind == RenderGraphShaderIncludeKind::Package ? include.File
                                : include.Name.isEmpty() == true ? QStringLiteral("(computed include)")
                                                                 : include.Name;
            RenderGraphShaderExplorerSource& included = findSource(key);
            if (included.IncludedBy.contains(file) == false)
            {
                included.IncludedBy.append(file);
            }
            if (include.Kind == RenderGraphShaderIncludeKind::Package)
            {
                pending.append(include.File);
            }
            else if (include.Kind == RenderGraphShaderIncludeKind::Provided)
            {
                AddMark(included,
                        RenderGraphShaderMark::Generated,
                        QStringLiteral("The SDK supplies or the build generates this header; it is not a package file "
                                       "and opens read-only from Shader API."));
            }
            else
            {
                AddMark(included,
                        RenderGraphShaderMark::Unavailable,
                        include.Name.isEmpty() == true
                            ? QStringLiteral("A computed include cannot be followed; uses through it are not listed.")
                            : QStringLiteral("Neither the package nor the SDK provides this header. Add it to the "
                                             "package or correct the include."));
            }
        }
    }
    for (RenderGraphShaderExplorerSource& source : explorer.Sources)
    {
        if (source.Programs.size() > 1)
        {
            AddMark(source,
                    RenderGraphShaderMark::Shared,
                    QStringLiteral("%1 programs compile this source: %2. An edit changes each of them.")
                        .arg(source.Programs.size())
                        .arg(source.Programs.join(QStringLiteral(", "))));
        }
        if (source.IncludedBy.size() > 1)
        {
            AddMark(source,
                    RenderGraphShaderMark::Shared,
                    QStringLiteral("%1 sources include it: %2.")
                        .arg(source.IncludedBy.size())
                        .arg(source.IncludedBy.join(QStringLiteral(", "))));
        }
    }

    // Stages: each root configuration, through Subgraph instances.
    QJsonObject root;
    if (document.GetGraph(rootFile, root) == false)
    {
        explorer.Message = QStringLiteral("%1 is not a readable graph of this package.").arg(rootFile);
        return explorer;
    }
    QHash<QString, QHash<QString, RenderGraphActivityFeedback>> activities;
    QHash<QString, QList<RenderGraphNodeStage>> nodeStages;
    const auto appendStage = [&](const QString& rootConfiguration, const RenderGraphPreviewProgram& program) {
        const RenderGraphShaderUse& use = program.Use;
        const QString nodeKey = use.Graph + QLatin1Char('#') + use.Configuration + QLatin1Char('/') + use.Node;
        if (nodeStages.contains(nodeKey) == false)
        {
            nodeStages.insert(nodeKey, ListRenderGraphNodeStages(document, use.Graph, use.Configuration, use.Node));
        }
        RenderGraphNodeStage stage;
        stage.Slot = use.Slot;
        stage.Stage = use.Stage;
        stage.Label = GetRenderGraphStageLabel(use.Stage);
        for (const RenderGraphNodeStage& candidate : nodeStages.value(nodeKey))
        {
            if (candidate.Slot == use.Slot)
            {
                stage = candidate;
                break;
            }
        }
        // The walk's program is authoritative for this instance: it applied the same option override.
        stage.Program = use.Program;
        stage.Manifest = use.Manifest;
        stage.Function = use.Function;
        stage.Source = use.Source;
        RenderGraphShaderExplorerStage row;
        row.RootConfiguration = rootConfiguration;
        row.Kind = FindNodeRecord(FindConfigurationRecord(document, use.Graph, use.Configuration), use.Node)
                       .value(QStringLiteral("kind"))
                       .toString();
        row.Target =
            MakeRenderGraphShaderTarget(document, program.Callers, use.Graph, use.Configuration, use.Node, stage);
        if (rootConfiguration != activeConfiguration)
        {
            AddMark(row,
                    RenderGraphShaderMark::Inactive,
                    QStringLiteral("Configuration %1 is not the one the World builds (%2).")
                        .arg(rootConfiguration, activeConfiguration));
        }
        const QString configurationKey = use.Graph + QLatin1Char('#') + use.Configuration;
        if (activities.contains(configurationKey) == false)
        {
            activities.insert(configurationKey, InspectRenderGraphActivity(document, use.Graph, use.Configuration));
        }
        const RenderGraphActivityFeedback activity = activities.value(configurationKey).value(use.Node);
        if (activity.Activity == RenderGraphActivity::Inactive || activity.Activity == RenderGraphActivity::Disabled)
        {
            AddMark(row, RenderGraphShaderMark::Inactive, activity.Explanation);
        }
        if (program.Problem.isEmpty() == false)
        {
            AddMark(row, RenderGraphShaderMark::Unavailable, program.Problem);
        }
        else if (sourceIndex.contains(use.Source) == true && (explorer.Sources.at(sourceIndex.value(use.Source)).Marks &
                                                              static_cast<uint8>(RenderGraphShaderMark::Shared)) != 0)
        {
            AddMark(row, RenderGraphShaderMark::Shared, explorer.Sources.at(sourceIndex.value(use.Source)).Note);
        }
        explorer.Stages.append(row);
    };
    for (const QJsonValueConstRef value : root.value(QStringLiteral("configurations")).toArray())
    {
        const QString configuration = value.toObject().value(QStringLiteral("id")).toString();
        const RenderGraphPreviewPrograms walk = FindRenderGraphPreviewPrograms(document, rootFile, configuration);
        for (const RenderGraphPreviewProgram& program : walk.Programs)
        {
            appendStage(configuration, program);
        }
        for (const RenderGraphPreviewProgram& program : walk.UnavailablePrograms)
        {
            appendStage(configuration, program);
        }
        if (walk.Message.isEmpty() == false && explorer.Message.contains(walk.Message) == false)
        {
            explorer.Message += (explorer.Message.isEmpty() == true ? QString() : QStringLiteral(" ")) + walk.Message;
        }
    }
    if (catalogMessage.isEmpty() == false && explorer.Message.contains(catalogMessage) == false)
    {
        explorer.Message += (explorer.Message.isEmpty() == true ? QString() : QStringLiteral(" ")) + catalogMessage;
    }
    return explorer;
}
} // namespace ludus::editor
