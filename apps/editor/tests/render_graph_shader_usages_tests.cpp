#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_usages.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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
[[nodiscard]] QString GetChildGraph()
{
    return QStringLiteral("nested/child.lurender.json");
}
[[nodiscard]] QString GetManifest()
{
    return QStringLiteral("main.lushader.json");
}
[[nodiscard]] QString GetShared()
{
    return QStringLiteral("shared.slang");
}

void WriteSource(const QTemporaryDir& directory, const QString& path, const QByteArray& bytes)
{
    const QString destination = QDir(directory.path()).filePath(path);
    REQUIRE(QDir().mkpath(QFileInfo(destination).absolutePath()) == true);
    QFile file(destination);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

QByteArray MakeRootGraph(const QByteArray& tintProgram)
{
    return QByteArrayLiteral(R"json({"version":1,"id":"Main","default":"Default","configurations":[
      {"id":"Default","nodes":[
        {"id":"tint","kind":"GraphicsPipeline","shaders":[{"id":"color","stage":"fragment","program":")json") +
           tintProgram + QByteArrayLiteral(R"json("}]},
        {"id":"variant","kind":"GraphicsPipeline","shaders":[{"id":"color","stage":"fragment","program":"ShadeA"}],
         "options":[{"id":"Look","label":"Look","type":"Enum","target":"shaders.color.program",
                     "values":["ShadeA","ShadeB"],"default":"ShadeA"}],
         "overrides":{"Look":"ShadeB"}},
        {"id":"draw","kind":"Raster","material":"DefaultOpaque","mode":"ColorAndDepth"},
        {"id":"child","kind":"Subgraph","asset":"nested/child.lurender.json","configuration":"Child"}]}
    ]})json");
}

/// Two programs (ShadeA, ShadeB) share shared.slang; a third registration of it is unused.
/// shared.slang and geometry.slang both include common.slang.
void MakePackage(const QTemporaryDir& directory)
{
    WriteSource(directory, GetRootGraph(), MakeRootGraph(QByteArrayLiteral("ShadeA")));
    WriteSource(directory, GetChildGraph(), R"json({"version":1,"configurations":[
      {"id":"Child","nodes":[{"id":"pass","kind":"GraphicsPipeline","shaders":[{"id":"main","stage":"fragment","program":"ShadeB"}]}]}
    ]})json");
    WriteSource(directory, GetManifest(), R"json({"version":1,"programs":[
      {"id":"ShadeA","stage":"fragment","source":"shared.slang","function":"MainA"},
      {"id":"ShadeB","stage":"fragment","source":"shared.slang","function":"MainB"},
      {"id":"Geometry","stage":"vertex","source":"geometry.slang","function":"VertexMain"},
      {"id":"Unused","stage":"fragment","source":"shared.slang","function":"MainC"},
      {"id":"Lone","stage":"compute","source":"lone.slang","function":"Run"}
    ],"techniques":[{"id":"DefaultStaticOpaque.ColorAndDepth","vertex":"Geometry","fragment":"ShadeA"}]})json");
    WriteSource(directory, GetShared(), QByteArrayLiteral("#include \"common.slang\"\nfloat4 MainA();\n"));
    WriteSource(directory, QStringLiteral("geometry.slang"), QByteArrayLiteral("#include \"common.slang\"\n"));
    WriteSource(directory, QStringLiteral("common.slang"), QByteArrayLiteral("// shared helpers\n"));
    WriteSource(directory, QStringLiteral("lone.slang"), QByteArrayLiteral("// alone\n"));
}

RenderGraphShaderUse MakeNodeUse(RenderGraphShaderUseKind kind,
                                 const QString& graph,
                                 const QString& configuration,
                                 const QString& node,
                                 const QString& slot,
                                 const QString& program,
                                 const QString& function)
{
    RenderGraphShaderUse use;
    use.Kind = kind;
    use.Graph = graph;
    use.Configuration = configuration;
    use.Node = node;
    use.Slot = slot;
    use.Manifest = GetManifest();
    use.Program = program;
    use.Stage = QStringLiteral("fragment");
    use.Function = function;
    use.Source = GetShared();
    return use;
}
} // namespace

TEST_CASE("Used By lists every graph node, variant and registration that compiles a shared source",
          "[editor][render-graph][shader-usages]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);

    const RenderGraphShaderUsages usages = FindRenderGraphShaderUsages(document, GetShared());
    CHECK(usages.Source == GetShared());
    CHECK(usages.PackageRoot == document.GetPackageRoot());
    CHECK(usages.Message.isEmpty() == true);
    const QString defaultConfiguration = QStringLiteral("Default");
    RenderGraphShaderUse tint = MakeNodeUse(RenderGraphShaderUseKind::PipelineShader,
                                            GetRootGraph(),
                                            defaultConfiguration,
                                            QStringLiteral("tint"),
                                            QStringLiteral("color"),
                                            QStringLiteral("ShadeA"),
                                            QStringLiteral("MainA"));
    RenderGraphShaderUse authoredVariant = MakeNodeUse(RenderGraphShaderUseKind::PipelineShader,
                                                       GetRootGraph(),
                                                       defaultConfiguration,
                                                       QStringLiteral("variant"),
                                                       QStringLiteral("color"),
                                                       QStringLiteral("ShadeA"),
                                                       QStringLiteral("MainA"));
    // The node's override selects ShadeB, so its authored ShadeA is an unselected use.
    authoredVariant.IsSelected = false;
    RenderGraphShaderUse optionVariant = MakeNodeUse(RenderGraphShaderUseKind::PipelineOption,
                                                     GetRootGraph(),
                                                     defaultConfiguration,
                                                     QStringLiteral("variant"),
                                                     QStringLiteral("color"),
                                                     QStringLiteral("ShadeB"),
                                                     QStringLiteral("MainB"));
    optionVariant.Variant = QStringLiteral("Look = ShadeB");
    RenderGraphShaderUse raster = MakeNodeUse(RenderGraphShaderUseKind::RasterTechnique,
                                              GetRootGraph(),
                                              defaultConfiguration,
                                              QStringLiteral("draw"),
                                              QStringLiteral("fragment"),
                                              QStringLiteral("ShadeA"),
                                              QStringLiteral("MainA"));
    raster.Variant = QStringLiteral("DefaultStaticOpaque.ColorAndDepth");
    const RenderGraphShaderUse child = MakeNodeUse(RenderGraphShaderUseKind::PipelineShader,
                                                   GetChildGraph(),
                                                   QStringLiteral("Child"),
                                                   QStringLiteral("pass"),
                                                   QStringLiteral("main"),
                                                   QStringLiteral("ShadeB"),
                                                   QStringLiteral("MainB"));
    RenderGraphShaderUse unused = MakeNodeUse(RenderGraphShaderUseKind::Registration,
                                              {},
                                              {},
                                              {},
                                              {},
                                              QStringLiteral("Unused"),
                                              QStringLiteral("MainC"));
    REQUIRE(usages.Uses.size() == 6);
    CHECK(usages.Uses.at(0) == tint);
    CHECK(usages.Uses.at(1) == authoredVariant);
    CHECK(usages.Uses.at(2) == optionVariant);
    CHECK(usages.Uses.at(3) == raster);
    CHECK(usages.Uses.at(4) == child);
    CHECK(usages.Uses.at(5) == unused);
    CHECK(DescribeRenderGraphShaderUse(tint) ==
          QStringLiteral("Default / tint · slot color · ShadeA (fragment, MainA)"));
    CHECK(
        DescribeRenderGraphShaderUse(optionVariant) ==
        QStringLiteral("Default / variant · slot color · variant Look = ShadeB · ShadeB (fragment, MainB) · selected"));
    CHECK(DescribeRenderGraphShaderUse(unused) ==
          QStringLiteral("Unused (fragment, MainC) · registered in main.lushader.json, used by no graph node"));
    for (const RenderGraphShaderUse& use : usages.Uses)
    {
        CHECK(IsRenderGraphShaderUseCurrent(document, usages, use) == true);
    }
}

TEST_CASE("Used By follows literal includes to the programs whose sources include a header",
          "[editor][render-graph][shader-usages]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);

    const RenderGraphShaderUsages common = FindRenderGraphShaderUsages(document, QStringLiteral("common.slang"));
    REQUIRE(common.Uses.size() == 7);
    // The Raster node's vertex stage reaches common.slang through geometry.slang.
    const RenderGraphShaderUse& vertex = common.Uses.at(3);
    CHECK(vertex.Kind == RenderGraphShaderUseKind::RasterTechnique);
    CHECK(vertex.Node == QStringLiteral("draw"));
    CHECK(vertex.Program == QStringLiteral("Geometry"));
    CHECK(vertex.Source == QStringLiteral("geometry.slang"));
    CHECK(common.Uses.at(4).Program == QStringLiteral("ShadeA"));
    CHECK(common.Uses.at(4).Source == GetShared());

    const RenderGraphShaderUsages lone = FindRenderGraphShaderUsages(document, QStringLiteral("lone.slang"));
    REQUIRE(lone.Uses.size() == 1);
    CHECK(lone.Uses.first().Kind == RenderGraphShaderUseKind::Registration);
    CHECK(lone.Uses.first().Program == QStringLiteral("Lone"));

    const RenderGraphShaderUsages missing = FindRenderGraphShaderUsages(document, QStringLiteral("absent.slang"));
    CHECK(missing.Uses.isEmpty() == true);
    CHECK(missing.Message == QStringLiteral("absent.slang is not part of this render-graph package."));
}

TEST_CASE("A Used By result goes stale when its node names another program or disappears",
          "[editor][render-graph][shader-usages]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    const RenderGraphShaderUsages usages = FindRenderGraphShaderUsages(document, GetShared());
    REQUIRE(usages.Uses.size() == 6);
    const RenderGraphShaderUse tint = usages.Uses.at(0);
    const RenderGraphShaderUse child = usages.Uses.at(4);

    // An unrelated edit keeps every use current.
    const QByteArray original = document.GetDraft(QStringLiteral("lone.slang"));
    REQUIRE(document.SetText(QStringLiteral("lone.slang"), original + "// edit\n") == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() != usages.Revision);
    CHECK(IsRenderGraphShaderUseCurrent(document, usages, tint) == true);

    // The tint node now compiles ShadeB from the same source: the old ShadeA row must not open it.
    REQUIRE(document.SetText(GetRootGraph(), MakeRootGraph(QByteArrayLiteral("ShadeB"))) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(IsRenderGraphShaderUseCurrent(document, usages, tint) == false);
    CHECK(IsRenderGraphShaderUseCurrent(document, usages, child) == true);
    const RenderGraphShaderUsages renamed = FindRenderGraphShaderUsages(document, GetShared());
    REQUIRE(renamed.Uses.isEmpty() == false);
    CHECK(renamed.Uses.first().Program == QStringLiteral("ShadeB"));
    CHECK(renamed.Uses.first().Function == QStringLiteral("MainB"));

    // Removing the child's reference stales its row too.
    REQUIRE(
        document.SetText(GetChildGraph(), R"json({"version":1,"configurations":[{"id":"Child","nodes":[]}]})json") ==
        RenderGraphDocumentStatus::Ok);
    CHECK(IsRenderGraphShaderUseCurrent(document, usages, child) == false);

    // A result from another package never matches.
    RenderGraphShaderUsages foreign = usages;
    foreign.PackageRoot = QStringLiteral("/elsewhere");
    CHECK(IsRenderGraphShaderUseCurrent(document, foreign, child) == false);
}

TEST_CASE("A preview lists the program each slot of its configuration runs, through Subgraph instances",
          "[editor][render-graph][shader-usages][preview-sources]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);

    const RenderGraphPreviewPrograms programs =
        FindRenderGraphPreviewPrograms(document, GetRootGraph(), QStringLiteral("Default"));
    CHECK(programs.PackageRoot == document.GetPackageRoot());
    CHECK(programs.RootFile == GetRootGraph());
    CHECK(programs.Configuration == QStringLiteral("Default"));
    CHECK(programs.Message.isEmpty() == true);
    CHECK(programs.EngineProgramCount == 0);
    REQUIRE(programs.Programs.size() == 5);

    // The authored program, without an option.
    const RenderGraphPreviewProgram& tint = programs.Programs.at(0);
    CHECK(tint.Instance == QStringLiteral("tint"));
    CHECK(tint.Use.Kind == RenderGraphShaderUseKind::PipelineShader);
    CHECK(tint.Use.Program == QStringLiteral("ShadeA"));
    CHECK(tint.Use.Function == QStringLiteral("MainA"));
    CHECK(tint.Use.Source == GetShared());
    // The override selects ShadeB: only the variant that runs is listed, from the same source.
    const RenderGraphPreviewProgram& variant = programs.Programs.at(1);
    CHECK(variant.Instance == QStringLiteral("variant"));
    CHECK(variant.Use.Kind == RenderGraphShaderUseKind::PipelineOption);
    CHECK(variant.Use.Variant == QStringLiteral("Look = ShadeB"));
    CHECK(variant.Use.Program == QStringLiteral("ShadeB"));
    CHECK(variant.Use.Function == QStringLiteral("MainB"));
    CHECK(variant.Use.Source == GetShared());
    CHECK(variant.Use.IsSelected == true);
    // Raster stages, in technique stage order.
    CHECK(programs.Programs.at(2).Use.Kind == RenderGraphShaderUseKind::RasterTechnique);
    CHECK(programs.Programs.at(2).Use.Program == QStringLiteral("Geometry"));
    CHECK(programs.Programs.at(2).Use.Source == QStringLiteral("geometry.slang"));
    CHECK(programs.Programs.at(3).Use.Slot == QStringLiteral("fragment"));
    CHECK(programs.Programs.at(3).Use.Program == QStringLiteral("ShadeA"));
    // The Subgraph instance names its path from the root; the node belongs to the library.
    const RenderGraphPreviewProgram& nested = programs.Programs.at(4);
    CHECK(nested.Instance == QStringLiteral("child / pass"));
    CHECK(nested.Use.Graph == GetChildGraph());
    CHECK(nested.Use.Configuration == QStringLiteral("Child"));
    CHECK(nested.Use.Node == QStringLiteral("pass"));
    CHECK(nested.Use.Program == QStringLiteral("ShadeB"));
    CHECK(DescribeRenderGraphPreviewProgram(variant) ==
          QStringLiteral("variant · slot color · variant Look = ShadeB · ShadeB (fragment, MainB) · shared.slang"));
    CHECK(DescribeRenderGraphPreviewProgram(programs.Programs.at(2)) ==
          QStringLiteral("draw · technique DefaultStaticOpaque.ColorAndDepth · Geometry (vertex, VertexMain) · "
                         "geometry.slang"));
    for (const RenderGraphPreviewProgram& program : programs.Programs)
    {
        CHECK(IsRenderGraphPreviewProgramCurrent(document, programs, program) == true);
    }

    const RenderGraphPreviewPrograms missing =
        FindRenderGraphPreviewPrograms(document, GetRootGraph(), QStringLiteral("Absent"));
    CHECK(missing.Programs.isEmpty() == true);
    CHECK(missing.Message ==
          QStringLiteral("main.lurender.json has no configuration Absent; its programs are not listed."));
}

TEST_CASE("A preview program row goes stale when its node selects another variant",
          "[editor][render-graph][shader-usages][preview-sources]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    const RenderGraphPreviewPrograms programs =
        FindRenderGraphPreviewPrograms(document, GetRootGraph(), QStringLiteral("Default"));
    REQUIRE(programs.Programs.size() == 5);
    const RenderGraphPreviewProgram tint = programs.Programs.at(0);
    const RenderGraphPreviewProgram nested = programs.Programs.at(4);

    // An unrelated edit keeps every row current.
    const QByteArray lone = document.GetDraft(QStringLiteral("lone.slang"));
    REQUIRE(document.SetText(QStringLiteral("lone.slang"), lone + "// edit\n") == RenderGraphDocumentStatus::Ok);
    CHECK(IsRenderGraphPreviewProgramCurrent(document, programs, tint) == true);

    // Both programs share shared.slang: the old ShadeA row must not open the node that now runs ShadeB.
    REQUIRE(document.SetText(GetRootGraph(), MakeRootGraph(QByteArrayLiteral("ShadeB"))) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(IsRenderGraphPreviewProgramCurrent(document, programs, tint) == false);
    CHECK(IsRenderGraphPreviewProgramCurrent(document, programs, nested) == true);

    RenderGraphPreviewPrograms foreign = programs;
    foreign.PackageRoot = QStringLiteral("/elsewhere");
    CHECK(IsRenderGraphPreviewProgramCurrent(document, foreign, nested) == false);
}

TEST_CASE("A preview walk reports Subgraph cycles and engine programs instead of listing them",
          "[editor][render-graph][shader-usages][preview-sources]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    // The child imports itself, and a Raster node uses a technique no package manifest registers.
    REQUIRE(document.SetText(GetChildGraph(), R"json({"version":1,"configurations":[
      {"id":"Child","nodes":[
        {"id":"again","kind":"Subgraph","asset":"nested/child.lurender.json","configuration":"Child"},
        {"id":"masked","kind":"Raster","material":"DefaultMasked","mode":"DepthOnly"},
        {"id":"pass","kind":"GraphicsPipeline","shaders":[{"id":"main","stage":"fragment","program":"EngineOnly"}]}]}
    ]})json") == RenderGraphDocumentStatus::Ok);

    const RenderGraphPreviewPrograms programs =
        FindRenderGraphPreviewPrograms(document, GetRootGraph(), QStringLiteral("Default"));
    REQUIRE(programs.Programs.size() == 4);
    // The engine technique and the unregistered program run without a package source.
    CHECK(programs.EngineProgramCount == 2);
    CHECK(programs.Message == QStringLiteral("nested/child.lurender.json#Child imports itself through Subgraph "
                                             "nodes; the repeated instance is not listed."));
}

TEST_CASE("The entry function line is the declaration, not a call or a prototype",
          "[editor][render-graph][shader-usages][preview-sources]")
{
    const QByteArray source = QByteArrayLiteral("// MainA() is the entry\n"
                                                "float4 MainA();\n"
                                                "float3 Helper() { return MainA().rgb; }\n"
                                                "[shader(\"fragment\")]\n"
                                                "float4 MainA(float4 position : SV_Position) : SV_Target\n"
                                                "{\n"
                                                "    return float4(1, 0, 0, 1);\n"
                                                "}\n"
                                                "[shader(\"fragment\")] float4 MainB(float4 p : SV_Position)\n");
    CHECK(FindRenderGraphEntryFunctionLine(source, QStringLiteral("MainA")) == 5);
    CHECK(FindRenderGraphEntryFunctionLine(source, QStringLiteral("MainB")) == 9);
    // Only a call: no declaration.
    CHECK(FindRenderGraphEntryFunctionLine(QByteArrayLiteral("x = Main(1);\nreturn Main(2);\n"),
                                           QStringLiteral("Main")) == 0);
    // A prototype alone is better than nothing.
    CHECK(FindRenderGraphEntryFunctionLine(QByteArrayLiteral("\nfloat4 MainA();\n"), QStringLiteral("MainA")) == 2);
    CHECK(FindRenderGraphEntryFunctionLine(source, QString()) == 0);
    CHECK(FindRenderGraphEntryFunctionLine(source, QStringLiteral("Absent")) == 0);
}
