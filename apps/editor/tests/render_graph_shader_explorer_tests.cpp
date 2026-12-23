// Rendering workspace RW2: stage actions, Shader Explorer's inventory and pinnable shader targets
// over the shipped visibility and secondary rays template, read from the draft without tools.
#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_explorer.h"
#include "internal/render_graph_shader_includes.h"
#include "internal/render_graph_shader_usages.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QTemporaryDir>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
[[nodiscard]] QString GetRootGraph()
{
    return QStringLiteral("main.lurender.json");
}
[[nodiscard]] QString GetLibrary()
{
    return QStringLiteral("library.lurender.json");
}
[[nodiscard]] QString GetLibraryConfiguration()
{
    return QStringLiteral("VisibilitySecondaryRays");
}
[[nodiscard]] QString GetGenerateSource()
{
    return QStringLiteral("main_shaders/generate.lusl");
}

QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Copy the shipped visibility and secondary rays package, with a second instance of its transport library.
void MakePackage(const QTemporaryDir& directory)
{
    const QDir source(
        QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/render_graphs/visibility_secondary_rays"));
    for (const QString& file : {GetLibrary(),
                                QStringLiteral("main_shaders/closest.lusl"),
                                QStringLiteral("main_shaders/color.lusl"),
                                QStringLiteral("main_shaders/depth.lusl"),
                                GetGenerateSource(),
                                QStringLiteral("main_shaders/geometry.lusl"),
                                QStringLiteral("main_shaders/miss.lusl")})
    {
        WriteFile(QDir(directory.path()).filePath(file), ReadFile(source.filePath(file)));
    }
    QByteArray manifest = ReadFile(source.filePath(QStringLiteral("main.lushader.json.in")));
    manifest.replace("@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@", "[\"metal\"]");
    WriteFile(QDir(directory.path()).filePath(QStringLiteral("main.lushader.json")), manifest);
    QJsonObject root = QJsonDocument::fromJson(ReadFile(source.filePath(GetRootGraph()))).object();
    QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject configuration = configurations.at(0).toObject();
    QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
    nodes.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("transport2")},
                             {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                             {QStringLiteral("asset"), GetLibrary()},
                             {QStringLiteral("configuration"), GetLibraryConfiguration()}});
    configuration.insert(QStringLiteral("nodes"), nodes);
    configurations.replace(0, configuration);
    // A second root configuration that the World does not build.
    QJsonObject inactive = configuration;
    inactive.insert(QStringLiteral("id"), QStringLiteral("Alternate"));
    configurations.append(inactive);
    root.insert(QStringLiteral("configurations"), configurations);
    WriteFile(QDir(directory.path()).filePath(GetRootGraph()), QJsonDocument(root).toJson());
}

const RenderGraphShaderExplorerStage* FindStage(const RenderGraphShaderExplorer& explorer,
                                                const QString& configuration,
                                                const QString& instance,
                                                const QString& label)
{
    for (const RenderGraphShaderExplorerStage& stage : explorer.Stages)
    {
        if (stage.RootConfiguration == configuration &&
            DescribeRenderGraphShaderTargetInstance(stage.Target) == instance && stage.Target.Label == label)
        {
            return &stage;
        }
    }
    return nullptr;
}

const RenderGraphShaderExplorerSource* FindSource(const RenderGraphShaderExplorer& explorer, const QString& file)
{
    for (const RenderGraphShaderExplorerSource& source : explorer.Sources)
    {
        if (source.File == file)
        {
            return &source;
        }
    }
    return nullptr;
}

bool HasMark(uint8 marks, RenderGraphShaderMark mark)
{
    return (marks & static_cast<uint8>(mark)) != 0;
}

/// Replace the program of `slot` on the library's trace pass.
void SetTraceProgram(RenderGraphDocument& inoutDocument, const QString& slot, const QString& program)
{
    QByteArray library = inoutDocument.GetDraft(GetLibrary());
    QJsonObject graph = QJsonDocument::fromJson(library).object();
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    QJsonObject configuration = configurations.at(0).toObject();
    QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
    for (qsizetype index = 0; index < nodes.size(); ++index)
    {
        QJsonObject node = nodes.at(index).toObject();
        if (node.value(QStringLiteral("id")).toString() != QStringLiteral("trace"))
        {
            continue;
        }
        QJsonArray shaders = node.value(QStringLiteral("shaders")).toArray();
        for (qsizetype shader = 0; shader < shaders.size(); ++shader)
        {
            QJsonObject record = shaders.at(shader).toObject();
            if (record.value(QStringLiteral("id")).toString() == slot)
            {
                record.insert(QStringLiteral("program"), program);
                shaders.replace(shader, record);
            }
        }
        node.insert(QStringLiteral("shaders"), shaders);
        nodes.replace(index, node);
    }
    configuration.insert(QStringLiteral("nodes"), nodes);
    configurations.replace(0, configuration);
    graph.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(inoutDocument.SetText(GetLibrary(), QJsonDocument(graph).toJson()) == RenderGraphDocumentStatus::Ok);
}
} // namespace

TEST_CASE("The nested trace pass offers Generate, Miss and Closest at their entry functions",
          "[editor][render-graph][shader-explorer][rendering-workspace]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    // An unrelated root sorts first and reuses the same IDs. It must not hijack the selected pass.
    QByteArray sibling = ReadFile(QDir(directory.path()).filePath(QStringLiteral("main.lushader.json")));
    sibling.replace("GenerateRay", "OtherEntry");
    WriteFile(QDir(directory.path()).filePath(QStringLiteral("alternate.lushader.json")), sibling);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);

    const QList<RenderGraphNodeStage> stages =
        ListRenderGraphNodeStages(document, GetLibrary(), GetLibraryConfiguration(), QStringLiteral("trace"));
    REQUIRE(stages.size() == 3);
    CHECK(stages.at(0).Label == QStringLiteral("Generate"));
    CHECK(stages.at(0).Slot == QStringLiteral("ray_generation"));
    CHECK(stages.at(0).Program == QStringLiteral("Generate"));
    CHECK(stages.at(0).Manifest == QStringLiteral("main.lushader.json"));
    CHECK(stages.at(0).Function == QStringLiteral("GenerateRay"));
    CHECK(stages.at(0).Source == GetGenerateSource());
    CHECK(stages.at(0).Problem.isEmpty() == true);
    CHECK(stages.at(1).Label == QStringLiteral("Miss"));
    CHECK(stages.at(1).Function == QStringLiteral("ShadeMiss"));
    CHECK(stages.at(2).Label == QStringLiteral("Closest"));
    CHECK(stages.at(2).Function == QStringLiteral("ShadeClosest"));
    const QList<RenderGraphNodeStage> raster =
        ListRenderGraphNodeStages(document, GetLibrary(), GetLibraryConfiguration(), QStringLiteral("raster"));
    REQUIRE(raster.size() == 2);
    CHECK(raster.at(0).Label == QStringLiteral("Vertex"));
    CHECK(raster.at(1).Label == QStringLiteral("Fragment"));
    // Resource nodes, unknown nodes and unknown configurations have no stages.
    CHECK(ListRenderGraphNodeStages(document, GetLibrary(), GetLibraryConfiguration(), QStringLiteral("depth"))
              .isEmpty() == true);
    CHECK(ListRenderGraphNodeStages(document, GetLibrary(), GetLibraryConfiguration(), QStringLiteral("absent"))
              .isEmpty() == true);
    CHECK(GetRenderGraphStageLabel(QStringLiteral("any_hit")) == QStringLiteral("Any Hit"));
    CHECK(GetRenderGraphStageLabel(QStringLiteral("custom")) == QStringLiteral("custom"));

    // An unregistered program keeps its stage and names the repair instead of a source.
    SetTraceProgram(document, QStringLiteral("miss"), QStringLiteral("Missing"));
    const QList<RenderGraphNodeStage> broken =
        ListRenderGraphNodeStages(document, GetLibrary(), GetLibraryConfiguration(), QStringLiteral("trace"));
    REQUIRE(broken.size() == 3);
    CHECK(broken.at(1).Program == QStringLiteral("Missing"));
    CHECK(broken.at(1).Source.isEmpty() == true);
    CHECK(broken.at(1).Problem.contains(QStringLiteral("No package manifest registers program Missing")) == true);
}

TEST_CASE("Shader Explorer lists passes, stages, entries and includes with their marks",
          "[editor][render-graph][shader-explorer][rendering-workspace]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);

    RenderGraphShaderExplorer explorer =
        BuildRenderGraphShaderExplorer(document, GetRootGraph(), QStringLiteral("Default"));
    CHECK(explorer.PackageRoot == document.GetPackageRoot());
    CHECK(explorer.Message.isEmpty() == true);
    // Two instances of the transport library in each of two root configurations, five stages each.
    CHECK(explorer.Stages.size() == 20);
    const RenderGraphShaderExplorerStage* generate =
        FindStage(explorer, QStringLiteral("Default"), QStringLiteral("transport / trace"), QStringLiteral("Generate"));
    REQUIRE(generate != nullptr);
    CHECK(generate->Kind == QStringLiteral("RayTracingPipeline"));
    CHECK(generate->Target.Callers == QStringList{QStringLiteral("main.lurender.json#Default/transport")});
    CHECK(generate->Target.Graph == GetLibrary());
    CHECK(generate->Target.Function == QStringLiteral("GenerateRay"));
    CHECK(generate->Target.Source == GetGenerateSource());
    CHECK(DescribeRenderGraphShaderTarget(generate->Target) ==
          QStringLiteral("transport / trace · Generate · generate.lusl › GenerateRay"));
    CHECK(DescribeRenderGraphProgramIdentity(generate->Target) == QStringLiteral("Generate in main.lushader.json"));
    CHECK(HasMark(generate->Marks, RenderGraphShaderMark::Inactive) == false);
    // The second instance names the same library node through another caller.
    const RenderGraphShaderExplorerStage* second = FindStage(explorer,
                                                             QStringLiteral("Default"),
                                                             QStringLiteral("transport2 / trace"),
                                                             QStringLiteral("Generate"));
    REQUIRE(second != nullptr);
    CHECK(second->Target.Node == generate->Target.Node);
    CHECK((second->Target == generate->Target) == false);
    // A configuration the World does not build is inactive.
    const RenderGraphShaderExplorerStage* alternate = FindStage(explorer,
                                                                QStringLiteral("Alternate"),
                                                                QStringLiteral("transport / trace"),
                                                                QStringLiteral("Generate"));
    REQUIRE(alternate != nullptr);
    CHECK(HasMark(alternate->Marks, RenderGraphShaderMark::Inactive) == true);
    CHECK(alternate->Note.contains(QStringLiteral("not the one the World builds")) == true);

    // Generated headers are named as includes, outside the package.
    const RenderGraphShaderExplorerSource* source = FindSource(explorer, GetGenerateSource());
    REQUIRE(source != nullptr);
    CHECK(source->Programs == QStringList{QStringLiteral("Generate")});
    REQUIRE(source->Includes.size() == 1);
    CHECK(source->Includes.first().Name == QStringLiteral("scene_payload.luslh"));
    CHECK(source->Includes.first().Kind == RenderGraphShaderIncludeKind::Provided);
    const RenderGraphShaderExplorerSource* payload = FindSource(explorer, QStringLiteral("scene_payload.luslh"));
    REQUIRE(payload != nullptr);
    CHECK(HasMark(payload->Marks, RenderGraphShaderMark::Generated) == true);
    CHECK(HasMark(payload->Marks, RenderGraphShaderMark::Shared) == true);
    CHECK(payload->IncludedBy.size() == 3);

    // A second program on the same source makes it shared, and a missing program is unavailable.
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    programs.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("GenerateAgain")},
                                {QStringLiteral("stage"), QStringLiteral("ray_generation")},
                                {QStringLiteral("source"), GetGenerateSource()},
                                {QStringLiteral("function"), QStringLiteral("GenerateRay")},
                                {QStringLiteral("input"), QStringLiteral("RayLaunch")},
                                {QStringLiteral("output"), QStringLiteral("Radiance")},
                                {QStringLiteral("bindings"), QJsonArray{}}});
    manifest.insert(QStringLiteral("programs"), programs);
    REQUIRE(document.SetText(QStringLiteral("main.lushader.json"), QJsonDocument(manifest).toJson()) ==
            RenderGraphDocumentStatus::Ok);
    SetTraceProgram(document, QStringLiteral("miss"), QStringLiteral("Missing"));
    explorer = BuildRenderGraphShaderExplorer(document, GetRootGraph(), QStringLiteral("Default"));
    generate =
        FindStage(explorer, QStringLiteral("Default"), QStringLiteral("transport / trace"), QStringLiteral("Generate"));
    REQUIRE(generate != nullptr);
    CHECK(HasMark(generate->Marks, RenderGraphShaderMark::Shared) == true);
    CHECK(DescribeRenderGraphShaderMarks(generate->Marks) == QStringLiteral("shared"));
    const RenderGraphShaderExplorerStage* miss =
        FindStage(explorer, QStringLiteral("Default"), QStringLiteral("transport / trace"), QStringLiteral("Miss"));
    REQUIRE(miss != nullptr);
    CHECK(HasMark(miss->Marks, RenderGraphShaderMark::Unavailable) == true);
    CHECK(miss->Target.Program == QStringLiteral("Missing"));
    CHECK(miss->Note.contains(QStringLiteral("Register it in the manifest")) == true);
}

TEST_CASE("A shader target follows its instance and reports rebound, removed and unrelated packages",
          "[editor][render-graph][shader-explorer][rendering-workspace]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    const QList<RenderGraphNodeStage> stages =
        ListRenderGraphNodeStages(document, GetLibrary(), GetLibraryConfiguration(), QStringLiteral("trace"));
    REQUIRE(stages.isEmpty() == false);
    const RenderGraphShaderTarget target =
        MakeRenderGraphShaderTarget(document,
                                    {QStringLiteral("main.lurender.json#Default/transport")},
                                    GetLibrary(),
                                    GetLibraryConfiguration(),
                                    QStringLiteral("trace"),
                                    stages.first());
    QString reason;
    CHECK(ResolveRenderGraphShaderTarget(document, target, reason) == RenderGraphShaderTargetState::Current);
    CHECK(reason.isEmpty() == true);

    // An unrelated edit keeps the target current.
    const QByteArray miss = document.GetDraft(QStringLiteral("main_shaders/miss.lusl"));
    REQUIRE(document.SetText(QStringLiteral("main_shaders/miss.lusl"), miss + "// edit\n") ==
            RenderGraphDocumentStatus::Ok);
    CHECK(ResolveRenderGraphShaderTarget(document, target, reason) == RenderGraphShaderTargetState::Current);

    // The slot now compiles another program: the target is rebound, never silently retargeted.
    SetTraceProgram(document, QStringLiteral("ray_generation"), QStringLiteral("Miss"));
    CHECK(ResolveRenderGraphShaderTarget(document, target, reason) == RenderGraphShaderTargetState::Rebound);
    CHECK(reason.contains(QStringLiteral("now compiles Miss instead of Generate")) == true);
    SetTraceProgram(document, QStringLiteral("ray_generation"), QStringLiteral("Generate"));
    CHECK(ResolveRenderGraphShaderTarget(document, target, reason) == RenderGraphShaderTargetState::Current);

    // The caller now imports another configuration of the library.
    const QByteArray root = document.GetDraft(GetRootGraph());
    QJsonObject rebound = QJsonDocument::fromJson(root).object();
    QJsonArray configurations = rebound.value(QStringLiteral("configurations")).toArray();
    QJsonObject first = configurations.at(0).toObject();
    QJsonArray nodes = first.value(QStringLiteral("nodes")).toArray();
    for (qsizetype index = 0; index < nodes.size(); ++index)
    {
        QJsonObject node = nodes.at(index).toObject();
        if (node.value(QStringLiteral("id")).toString() == QStringLiteral("transport"))
        {
            node.insert(QStringLiteral("configuration"), QStringLiteral("Other"));
            nodes.replace(index, node);
        }
    }
    first.insert(QStringLiteral("nodes"), nodes);
    configurations.replace(0, first);
    rebound.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(document.SetText(GetRootGraph(), QJsonDocument(rebound).toJson()) == RenderGraphDocumentStatus::Ok);
    CHECK(ResolveRenderGraphShaderTarget(document, target, reason) == RenderGraphShaderTargetState::Rebound);
    CHECK(reason.contains(QStringLiteral("Subgraph node transport now imports")) == true);

    // The caller is gone: a renamed instance is a different target.
    QByteArray renamed = root;
    renamed.replace("\"transport\"", "\"lighting\"");
    REQUIRE(document.SetText(GetRootGraph(), renamed) == RenderGraphDocumentStatus::Ok);
    CHECK(ResolveRenderGraphShaderTarget(document, target, reason) == RenderGraphShaderTargetState::Removed);
    CHECK(reason.contains(QStringLiteral("Subgraph node transport no longer exists")) == true);
    REQUIRE(document.SetText(GetRootGraph(), root) == RenderGraphDocumentStatus::Ok);
    CHECK(ResolveRenderGraphShaderTarget(document, target, reason) == RenderGraphShaderTargetState::Current);

    // The node itself is removed from the library.
    QByteArray library = document.GetDraft(GetLibrary());
    library.replace("\"trace\"", "\"traced\"");
    REQUIRE(document.SetText(GetLibrary(), library) == RenderGraphDocumentStatus::Ok);
    CHECK(ResolveRenderGraphShaderTarget(document, target, reason) == RenderGraphShaderTargetState::Removed);
    CHECK(reason.contains(QStringLiteral("Node trace no longer exists")) == true);

    RenderGraphShaderTarget foreign = target;
    foreign.PackageRoot = QStringLiteral("/elsewhere");
    CHECK(ResolveRenderGraphShaderTarget(document, foreign, reason) == RenderGraphShaderTargetState::Unrelated);
}

TEST_CASE("Include directives are classified as package, generated or unavailable",
          "[editor][render-graph][shader-explorer]")
{
    QMap<QString, QByteArray> files;
    files.insert(QStringLiteral("shaders/main.lusl"),
                 QByteArrayLiteral("#include \"common.luslh\"\n#include \"graph_schemas.luslh\"\n"
                                   "#include \"absent.luslh\"\n#include MACRO\n"));
    files.insert(QStringLiteral("shaders/common.luslh"), QByteArrayLiteral("// shared\n"));
    const QList<RenderGraphShaderInclude> includes =
        ListRenderGraphShaderIncludes(files, QStringLiteral("shaders/main.lusl"));
    REQUIRE(includes.size() == 4);
    CHECK(includes.at(0).Kind == RenderGraphShaderIncludeKind::Package);
    CHECK(includes.at(0).File == QStringLiteral("shaders/common.luslh"));
    CHECK(includes.at(1).Kind == RenderGraphShaderIncludeKind::Provided);
    CHECK(includes.at(2).Kind == RenderGraphShaderIncludeKind::Unavailable);
    CHECK(includes.at(3).Kind == RenderGraphShaderIncludeKind::Unavailable);
    CHECK(includes.at(3).Name.isEmpty() == true);
    QStringList resolved;
    CHECK(GetRenderGraphShaderIncludes(files, QStringLiteral("shaders/main.lusl"), resolved) == false);
    CHECK(resolved == QStringList{QStringLiteral("shaders/common.luslh")});
}
