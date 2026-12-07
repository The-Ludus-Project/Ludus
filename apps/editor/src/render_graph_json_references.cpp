#include "internal/render_graph_json_references.h"

#include "internal/code_json_strings.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_includes.h"
#include "internal/render_graph_shader_language.h"
#include "internal/render_graph_shader_usages.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

namespace ludus::editor
{
using foundation::int32;

namespace
{
[[nodiscard]] QString GetGraphExtension()
{
    return QStringLiteral(".lurender.json");
}
[[nodiscard]] QString GetManifestExtension()
{
    return QStringLiteral(".lushader.json");
}

/// What a reference's Kind says, in the words messages use.
[[nodiscard]] QString GetKindName(RenderGraphReferenceKind kind)
{
    switch (kind)
    {
        case RenderGraphReferenceKind::Graph:
            return QStringLiteral("render graph");
        case RenderGraphReferenceKind::Configuration:
            return QStringLiteral("configuration");
        case RenderGraphReferenceKind::Program:
            return QStringLiteral("shader program");
        case RenderGraphReferenceKind::Source:
            return QStringLiteral("shader source");
    }
    return {};
}

/// The configurations of one graph draft.
struct GraphSummary final
{
    bool IsReadable = false;
    QString Id;
    QString Default;
    QStringList Configurations;
    QList<int32> NodeCounts;
};

[[nodiscard]] GraphSummary ReadGraph(const RenderGraphDocument& document, const QString& file)
{
    GraphSummary summary;
    if (document.GetFiles().contains(file) == false)
    {
        return summary;
    }
    QJsonParseError error{};
    const QJsonDocument graph = QJsonDocument::fromJson(document.GetDraft(file), &error);
    if (error.error != QJsonParseError::NoError || graph.isObject() == false)
    {
        return summary;
    }
    summary.IsReadable = true;
    summary.Id = graph.object().value(QStringLiteral("id")).toString();
    summary.Default = graph.object().value(QStringLiteral("default")).toString();
    for (const QJsonValueConstRef value : graph.object().value(QStringLiteral("configurations")).toArray())
    {
        const QJsonObject configuration = value.toObject();
        summary.Configurations.append(configuration.value(QStringLiteral("id")).toString());
        summary.NodeCounts.append(static_cast<int32>(configuration.value(QStringLiteral("nodes")).toArray().size()));
    }
    return summary;
}

/// The one-based line of configuration `identity`'s `id` value in graph text `text`; 0 when absent.
[[nodiscard]] int32 FindConfigurationLine(QStringView text, const QString& identity)
{
    for (const CodeJsonString& string : FindCodeJsonStrings(text))
    {
        if (string.Value == identity && IsCodeJsonPointerMatch(string.Pointer, u"/configurations/*/id") == true)
        {
            return static_cast<int32>(text.first(string.Start).count(QLatin1Char('\n'))) + 1;
        }
    }
    return 0;
}

[[nodiscard]] QString DescribeNodeCount(int32 count)
{
    return count == 1 ? QStringLiteral("1 node") : QStringLiteral("%1 nodes").arg(count);
}

[[nodiscard]] const RenderGraphProgramEntry* FindProgramOrNull(const QList<RenderGraphProgramEntry>& programs,
                                                               const QString& identity)
{
    for (const RenderGraphProgramEntry& program : programs)
    {
        if (program.Id == identity)
        {
            return &program;
        }
    }
    return nullptr;
}

/// The programs that compile package source `source`.
[[nodiscard]] QStringList FindSourcePrograms(const QList<RenderGraphProgramEntry>& programs, const QString& source)
{
    QStringList names;
    for (const RenderGraphProgramEntry& program : programs)
    {
        if (program.Source == source)
        {
            names.append(program.Id);
        }
    }
    return names;
}

[[nodiscard]] QString GetDirectory(const QString& file)
{
    const qsizetype slash = file.lastIndexOf(QLatin1Char('/'));
    return slash < 0 ? QString() : file.left(slash);
}

[[nodiscard]] QString CheckProgram(const QList<RenderGraphProgramEntry>& programs,
                                   const QString& manifestMessage,
                                   const QString& identity,
                                   const QString& stage)
{
    if (identity.isEmpty() == true)
    {
        return QStringLiteral("Name the shader program this slot runs. Press Ctrl+Space inside the quotes to "
                              "choose one.");
    }
    const RenderGraphProgramEntry* programOrNull = FindProgramOrNull(programs, identity);
    if (programOrNull == nullptr)
    {
        QString problem = QStringLiteral("No shader program \"%1\" in this package's manifests. Choose one with "
                                         "Ctrl+Space, or register it in a .lushader.json.")
                              .arg(identity);
        if (manifestMessage.isEmpty() == false)
        {
            problem += QLatin1Char(' ') + manifestMessage;
        }
        return problem;
    }
    if (stage.isEmpty() == false && programOrNull->Stage != stage)
    {
        return QStringLiteral("%1 is a %2 program; this slot needs a %3 program. Choose one with Ctrl+Space.")
            .arg(identity, programOrNull->Stage, stage);
    }
    return {};
}

[[nodiscard]] QString
CheckConfiguration(const QStringList& configurations, const QString& identity, const QString& owner, bool isOwnGraph)
{
    if (identity.isEmpty() == true)
    {
        return QStringLiteral("Name a configuration of %1. Press Ctrl+Space inside the quotes to choose one.")
            .arg(owner);
    }
    if (configurations.contains(identity) == true || configurations.isEmpty() == true)
    {
        return {};
    }
    return QStringLiteral("%1 has no configuration \"%2\". Choose one of %3 with Ctrl+Space%4.")
        .arg(isOwnGraph == true ? QStringLiteral("This graph") : owner,
             identity,
             configurations.join(QStringLiteral(", ")),
             isOwnGraph == true ? QStringLiteral(", or add it") : QString());
}
} // namespace

bool IsRenderGraphReferenceDocument(const QString& file)
{
    return file.endsWith(GetGraphExtension()) == true || file.endsWith(GetManifestExtension()) == true;
}

RenderGraphJsonReferences::RenderGraphJsonReferences(const RenderGraphDocument& document,
                                                     const QString& file,
                                                     RenderGraphReferenceHost& inoutHost)
    : mDocument(document), mFile(file), mHost(inoutHost)
{
}

RenderGraphReferenceKind RenderGraphJsonReferences::GetKind(const CodeReference& reference)
{
    for (const RenderGraphReferenceKind kind : {RenderGraphReferenceKind::Graph,
                                                RenderGraphReferenceKind::Configuration,
                                                RenderGraphReferenceKind::Program,
                                                RenderGraphReferenceKind::Source})
    {
        if (reference.Kind == GetKindName(kind))
        {
            return kind;
        }
    }
    return RenderGraphReferenceKind::Graph;
}

QList<CodeReference> RenderGraphJsonReferences::FindReferences(const QString& text) const
{
    const bool isGraph = mFile.endsWith(GetGraphExtension());
    const bool isManifest = mFile.endsWith(GetManifestExtension());
    if (isGraph == false && isManifest == false)
    {
        return {};
    }
    const QList<CodeJsonString> strings = FindCodeJsonStrings(text);
    QHash<QString, QString> values;
    QStringList ownConfigurations;
    for (const CodeJsonString& string : strings)
    {
        values.insert(string.Pointer, string.Value);
        if (isGraph == true && IsCodeJsonPointerMatch(string.Pointer, u"/configurations/*/id") == true)
        {
            ownConfigurations.append(string.Value);
        }
    }
    QString manifestMessage;
    const QList<RenderGraphProgramEntry> programs = ListRenderGraphPrograms(mDocument, manifestMessage);
    const QStringList files = mDocument.GetFiles();
    QList<CodeReference> references;
    for (const CodeJsonString& string : strings)
    {
        CodeReference reference;
        reference.Start = string.Start;
        reference.End = string.End;
        reference.Value = string.Value;
        reference.IsTerminated = string.IsTerminated;
        const QString parent = GetCodeJsonParentPointer(string.Pointer);
        const bool isSubgraph = values.value(parent + QStringLiteral("/kind")) == QStringLiteral("Subgraph");
        if (isGraph == true && isSubgraph == true &&
            IsCodeJsonPointerMatch(string.Pointer, u"/configurations/*/nodes/*/asset") == true)
        {
            reference.Kind = GetKindName(RenderGraphReferenceKind::Graph);
            if (string.Value.isEmpty() == true)
            {
                reference.Problem = QStringLiteral("Name the render graph this Subgraph runs. Press Ctrl+Space "
                                                   "inside the quotes to choose one.");
            }
            else if (string.Value.endsWith(GetGraphExtension()) == false)
            {
                reference.Problem =
                    QStringLiteral("\"%1\" is not a render graph. Choose a .lurender.json with Ctrl+Space.")
                        .arg(string.Value);
            }
            else if (string.Value == mFile)
            {
                reference.Problem = QStringLiteral("A Subgraph cannot run the graph it is in. Choose another "
                                                   "render graph with Ctrl+Space.");
            }
            else if (files.contains(string.Value) == false)
            {
                reference.Problem = QStringLiteral("This package has no render graph \"%1\". Choose one with "
                                                   "Ctrl+Space, or add %1 to the package.")
                                        .arg(string.Value);
            }
        }
        else if (isGraph == true && isSubgraph == true &&
                 IsCodeJsonPointerMatch(string.Pointer, u"/configurations/*/nodes/*/configuration") == true)
        {
            reference.Kind = GetKindName(RenderGraphReferenceKind::Configuration);
            reference.Scope = values.value(parent + QStringLiteral("/asset"));
            // A missing graph is reported on the asset; its configurations are unknown.
            const GraphSummary graph = ReadGraph(mDocument, reference.Scope);
            if (graph.IsReadable == true && reference.Scope != mFile)
            {
                reference.Problem = CheckConfiguration(graph.Configurations, string.Value, reference.Scope, false);
            }
        }
        else if (isGraph == true && string.Pointer == QStringLiteral("/default"))
        {
            reference.Kind = GetKindName(RenderGraphReferenceKind::Configuration);
            reference.Scope = mFile;
            reference.Problem = CheckConfiguration(ownConfigurations, string.Value, mFile, true);
        }
        else if (isGraph == true &&
                 IsCodeJsonPointerMatch(string.Pointer, u"/configurations/*/nodes/*/shaders/*/program") == true)
        {
            reference.Kind = GetKindName(RenderGraphReferenceKind::Program);
            reference.Scope = values.value(parent + QStringLiteral("/stage"));
            reference.Problem = CheckProgram(programs, manifestMessage, string.Value, reference.Scope);
        }
        else if (isManifest == true && IsCodeJsonPointerMatch(string.Pointer, u"/programs/*/source") == true)
        {
            reference.Kind = GetKindName(RenderGraphReferenceKind::Source);
            const QString resolved = ResolveRenderGraphSourcePath(mFile, string.Value);
            if (string.Value.isEmpty() == true)
            {
                reference.Problem = QStringLiteral("Name the shader source this program compiles. Press "
                                                   "Ctrl+Space inside the quotes to choose one.");
            }
            else if (IsRenderGraphShaderSource(resolved) == false)
            {
                reference.Problem =
                    QStringLiteral("\"%1\" is not a shader source. Choose a .slang or .lusl file with Ctrl+Space.")
                        .arg(string.Value);
            }
            else if (files.contains(resolved) == false)
            {
                reference.Problem = QStringLiteral("This package has no shader source \"%1\". Choose one with "
                                                   "Ctrl+Space, or add the file.")
                                        .arg(string.Value);
            }
        }
        else if (isManifest == true && (IsCodeJsonPointerMatch(string.Pointer, u"/techniques/*/vertex") == true ||
                                        IsCodeJsonPointerMatch(string.Pointer, u"/techniques/*/fragment") == true))
        {
            reference.Kind = GetKindName(RenderGraphReferenceKind::Program);
            reference.Scope = string.Pointer.mid(string.Pointer.lastIndexOf(QLatin1Char('/')) + 1);
            reference.Problem = CheckProgram(programs, manifestMessage, string.Value, reference.Scope);
        }
        else
        {
            continue;
        }
        references.append(reference);
    }
    return references;
}

QList<CodeReferenceCandidate> RenderGraphJsonReferences::ListCandidates(const CodeReference& reference) const
{
    QList<CodeReferenceCandidate> candidates;
    switch (GetKind(reference))
    {
        case RenderGraphReferenceKind::Graph:
            for (const QString& file : mDocument.GetFiles())
            {
                if (file.endsWith(GetGraphExtension()) == true && file != mFile)
                {
                    const GraphSummary graph = ReadGraph(mDocument, file);
                    candidates.append({file,
                                       QStringLiteral("Render graph · configurations %1")
                                           .arg(graph.Configurations.join(QStringLiteral(", ")))});
                }
            }
            break;
        case RenderGraphReferenceKind::Configuration: {
            const GraphSummary graph = ReadGraph(mDocument, reference.Scope);
            for (qsizetype index = 0; index < graph.Configurations.size(); ++index)
            {
                const QString& configuration = graph.Configurations.at(index);
                candidates.append({configuration,
                                   DescribeNodeCount(graph.NodeCounts.at(index)) +
                                       (configuration == graph.Default ? QStringLiteral(" · default") : QString())});
            }
            break;
        }
        case RenderGraphReferenceKind::Program: {
            QString message;
            for (const RenderGraphProgramEntry& program : ListRenderGraphPrograms(mDocument, message))
            {
                if (reference.Scope.isEmpty() == true || program.Stage == reference.Scope)
                {
                    candidates.append(
                        {program.Id,
                         QStringLiteral("%1 · %2 in %3").arg(program.Stage, program.Function, program.Source)});
                }
            }
            break;
        }
        case RenderGraphReferenceKind::Source: {
            QString message;
            const QList<RenderGraphProgramEntry> programs = ListRenderGraphPrograms(mDocument, message);
            const QString directory = GetDirectory(mFile);
            for (const QString& file : mDocument.GetFiles())
            {
                if (IsRenderGraphShaderSource(file) == false)
                {
                    continue;
                }
                // Manifest sources are written relative to the manifest.
                QString value = file;
                if (directory.isEmpty() == false)
                {
                    if (file.startsWith(directory + QLatin1Char('/')) == false)
                    {
                        continue;
                    }
                    value = file.mid(directory.size() + 1);
                }
                const QStringList users = FindSourcePrograms(programs, file);
                candidates.append({value,
                                   users.isEmpty() == true
                                       ? QStringLiteral("Not compiled by a program yet")
                                       : QStringLiteral("Compiled by %1").arg(users.join(QStringLiteral(", ")))});
            }
            break;
        }
    }
    return candidates;
}

QString RenderGraphJsonReferences::DescribeReference(const CodeReference& reference) const
{
    if (reference.Problem.isEmpty() == false)
    {
        return {};
    }
    switch (GetKind(reference))
    {
        case RenderGraphReferenceKind::Graph: {
            const GraphSummary graph = ReadGraph(mDocument, reference.Value);
            if (graph.IsReadable == false)
            {
                return QStringLiteral("Render graph %1. Its draft is not valid JSON.").arg(reference.Value);
            }
            return QStringLiteral("Render graph %1 (id %2): configurations %3; default %4.")
                .arg(reference.Value, graph.Id, graph.Configurations.join(QStringLiteral(", ")), graph.Default);
        }
        case RenderGraphReferenceKind::Configuration: {
            const GraphSummary graph = ReadGraph(mDocument, reference.Scope);
            const qsizetype index = graph.Configurations.indexOf(reference.Value);
            if (index < 0)
            {
                return QStringLiteral("Configuration %1 of %2.").arg(reference.Value, reference.Scope);
            }
            return QStringLiteral("Configuration %1 of %2: %3.")
                .arg(reference.Value, reference.Scope, DescribeNodeCount(graph.NodeCounts.at(index)));
        }
        case RenderGraphReferenceKind::Program: {
            QString message;
            const QList<RenderGraphProgramEntry> programs = ListRenderGraphPrograms(mDocument, message);
            const RenderGraphProgramEntry* programOrNull = FindProgramOrNull(programs, reference.Value);
            if (programOrNull == nullptr)
            {
                return {};
            }
            return QStringLiteral("Shader program %1: %2 stage, entry function %3 in %4, registered in %5.")
                .arg(programOrNull->Id,
                     programOrNull->Stage,
                     programOrNull->Function,
                     programOrNull->Source,
                     programOrNull->Manifest);
        }
        case RenderGraphReferenceKind::Source: {
            QString message;
            const QString resolved = ResolveRenderGraphSourcePath(mFile, reference.Value);
            const QStringList users = FindSourcePrograms(ListRenderGraphPrograms(mDocument, message), resolved);
            return QStringLiteral("Shader source %1: %2.")
                .arg(resolved,
                     users.isEmpty() == true ? QStringLiteral("not compiled by a program yet")
                                             : QStringLiteral("compiled by %1").arg(users.join(QStringLiteral(", "))));
        }
    }
    return {};
}

bool RenderGraphJsonReferences::OpenReference(const CodeReference& reference, QString& outMessage)
{
    QString file;
    int32 line = 0;
    switch (GetKind(reference))
    {
        case RenderGraphReferenceKind::Graph:
            file = reference.Value;
            break;
        case RenderGraphReferenceKind::Configuration:
            file = reference.Scope;
            line = FindConfigurationLine(QString::fromUtf8(mDocument.GetDraft(file)), reference.Value);
            break;
        case RenderGraphReferenceKind::Program: {
            QString message;
            const QList<RenderGraphProgramEntry> programs = ListRenderGraphPrograms(mDocument, message);
            const RenderGraphProgramEntry* programOrNull = FindProgramOrNull(programs, reference.Value);
            if (programOrNull == nullptr)
            {
                outMessage = QStringLiteral("Shader program %1 is no longer registered. Choose another with "
                                            "Ctrl+Space.")
                                 .arg(reference.Value);
                return false;
            }
            file = programOrNull->Source;
            line = FindRenderGraphEntryFunctionLine(mDocument.GetDraft(file), programOrNull->Function);
            break;
        }
        case RenderGraphReferenceKind::Source:
            file = ResolveRenderGraphSourcePath(mFile, reference.Value);
            break;
    }
    if (mDocument.GetFiles().contains(file) == false || mHost.OpenReferencedFile(file, line) == false)
    {
        outMessage = QStringLiteral("Could not open %1. Open the render graph's package again, then retry.").arg(file);
        return false;
    }
    return true;
}
} // namespace ludus::editor
