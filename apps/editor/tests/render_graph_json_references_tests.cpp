#include "internal/render_graph_document.h"
#include "internal/render_graph_json_references.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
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
[[nodiscard]] QString GetManifest()
{
    return QStringLiteral("main.lushader.json");
}

void WriteSource(const QTemporaryDir& directory, const QString& path, const QByteArray& bytes)
{
    const QString destination = QDir(directory.path()).filePath(path);
    REQUIRE(QDir().mkpath(QFileInfo(destination).absolutePath()) == true);
    QFile file(destination);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

QByteArray MakeRootGraph()
{
    return QByteArrayLiteral(R"json({"version":1,"id":"Main","default":"Default","configurations":[
  {"id":"Default","nodes":[
    {"id":"tint","kind":"GraphicsPipeline","shaders":[{"id":"color","stage":"fragment","program":"ShadeA"}]},
    {"id":"raster","kind":"Subgraph","asset":"library.lurender.json","configuration":"Wide"}]},
  {"id":"Other","nodes":[]}
]})json");
}

/// A root graph that runs a library graph, a manifest with two fragment programs and one vertex
/// program, and a source no program compiles.
void MakePackage(const QTemporaryDir& directory)
{
    WriteSource(directory, GetRootGraph(), MakeRootGraph());
    WriteSource(directory, GetLibrary(), QByteArrayLiteral(R"json({"version":1,"id":"Library","default":"Wide",
"configurations":[
  {"id":"Wide","nodes":[{"id":"a","kind":"GraphicsPipeline","shaders":[]}]},
  {"id":"Narrow","nodes":[]}
]})json"));
    WriteSource(directory, GetManifest(), QByteArrayLiteral(R"json({"version":1,"programs":[
  {"id":"ShadeA","stage":"fragment","source":"shared.slang","function":"MainA"},
  {"id":"ShadeB","stage":"fragment","source":"shared.slang","function":"MainB"},
  {"id":"Lift","stage":"vertex","source":"lift.slang","function":"VSMain"}
],"techniques":[{"id":"Opaque","vertex":"Lift","fragment":"ShadeA"}]})json"));
    WriteSource(directory,
                QStringLiteral("shared.slang"),
                QByteArrayLiteral("// Two entry points\n"
                                  "float4 MainA() : SV_Target { return float4(1, 0, 0, 1); }\n"
                                  "\n"
                                  "float4 MainB() : SV_Target { return float4(0, 1, 0, 1); }\n"));
    WriteSource(directory, QStringLiteral("lift.slang"), QByteArrayLiteral("float4 VSMain() { return 0; }\n"));
    WriteSource(directory, QStringLiteral("unused.slang"), QByteArrayLiteral("float Unused() { return 0; }\n"));
}

/// Records what the provider opens.
class ReferenceHost final : public RenderGraphReferenceHost
{
public:
    [[nodiscard]] bool OpenReferencedFile(const QString& file, int32 line) override
    {
        Opened.append({file, line});
        return true;
    }
    QList<QPair<QString, int32>> Opened;
};

/// The reference whose value is `value`, or a default one with an empty kind.
[[nodiscard]] CodeReference FindReference(const QList<CodeReference>& references, const QString& value)
{
    for (const CodeReference& reference : references)
    {
        if (reference.Value == value)
        {
            return reference;
        }
    }
    return {};
}

[[nodiscard]] QStringList GetValues(const QList<CodeReferenceCandidate>& candidates)
{
    QStringList values;
    for (const CodeReferenceCandidate& candidate : candidates)
    {
        values.append(candidate.Value);
    }
    return values;
}

/// `text` with `before` replaced once by `after`.
[[nodiscard]] QString Replace(const QByteArray& text, const QString& before, const QString& after)
{
    QString result = QString::fromUtf8(text);
    const qsizetype index = result.indexOf(before);
    REQUIRE(index >= 0);
    return result.replace(index, before.size(), after);
}
} // namespace

TEST_CASE("Graph references check Subgraph assets, configurations and slot programs",
          "[editor][render-graph][references]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.GetFiles().contains(GetLibrary()) == true);
    ReferenceHost host;
    RenderGraphJsonReferences references(document, GetRootGraph(), host);

    const QList<CodeReference> found = references.FindReferences(QString::fromUtf8(MakeRootGraph()));
    REQUIRE(found.size() == 4);
    for (const CodeReference& reference : found)
    {
        CHECK(reference.Problem.isEmpty() == true);
    }
    const CodeReference program = FindReference(found, QStringLiteral("ShadeA"));
    CHECK(RenderGraphJsonReferences::GetKind(program) == RenderGraphReferenceKind::Program);
    CHECK(program.Scope == QStringLiteral("fragment"));
    // A fragment slot lists fragment programs only.
    CHECK(GetValues(references.ListCandidates(program)) ==
          QStringList{QStringLiteral("ShadeA"), QStringLiteral("ShadeB")});
    CHECK(references.DescribeReference(program) ==
          QStringLiteral("Shader program ShadeA: fragment stage, entry function MainA in shared.slang, registered in "
                         "main.lushader.json."));
    const CodeReference asset = FindReference(found, GetLibrary());
    CHECK(RenderGraphJsonReferences::GetKind(asset) == RenderGraphReferenceKind::Graph);
    // A graph never suggests itself.
    CHECK(GetValues(references.ListCandidates(asset)) == QStringList{GetLibrary()});
    CHECK(
        references.DescribeReference(asset) ==
        QStringLiteral("Render graph library.lurender.json (id Library): configurations Wide, Narrow; default Wide."));
    const CodeReference configuration = FindReference(found, QStringLiteral("Wide"));
    CHECK(configuration.Scope == GetLibrary());
    const QList<CodeReferenceCandidate> configurations = references.ListCandidates(configuration);
    CHECK(GetValues(configurations) == QStringList{QStringLiteral("Wide"), QStringLiteral("Narrow")});
    CHECK(configurations.first().Detail == QStringLiteral("1 node · default"));
    CHECK(FindReference(found, QStringLiteral("Default")).Scope == GetRootGraph());

    // Opening goes to the entry function, the graph file, and the configuration's line.
    QString message;
    REQUIRE(references.OpenReference(program, message) == true);
    REQUIRE(references.OpenReference(asset, message) == true);
    CodeReference narrow = configuration;
    narrow.Value = QStringLiteral("Narrow");
    REQUIRE(references.OpenReference(narrow, message) == true);
    REQUIRE(host.Opened.size() == 3);
    CHECK(host.Opened.at(0) == QPair<QString, int32>(QStringLiteral("shared.slang"), 2));
    CHECK(host.Opened.at(1) == QPair<QString, int32>(GetLibrary(), 0));
    CHECK(host.Opened.at(2) == QPair<QString, int32>(GetLibrary(), 4));

    // Each broken reference names its cause and repair.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): source text, the reference's value, the expected problem
    const auto checkProblem = [&references](const QString& text, const QString& value, const QString& problem) {
        const CodeReference reference = FindReference(references.FindReferences(text), value);
        CHECK(reference.Kind.isEmpty() == false);
        CHECK(reference.Problem == problem);
    };
    checkProblem(Replace(MakeRootGraph(), QStringLiteral("\"ShadeA\""), QStringLiteral("\"Lift\"")),
                 QStringLiteral("Lift"),
                 QStringLiteral("Lift is a vertex program; this slot needs a fragment program. Choose one with "
                                "Ctrl+Space."));
    checkProblem(Replace(MakeRootGraph(), QStringLiteral("\"ShadeA\""), QStringLiteral("\"ShadeX\"")),
                 QStringLiteral("ShadeX"),
                 QStringLiteral("No shader program \"ShadeX\" in this package's manifests. Choose one with "
                                "Ctrl+Space, or register it in a .lushader.json."));
    checkProblem(Replace(MakeRootGraph(), GetLibrary(), QStringLiteral("missing.lurender.json")),
                 QStringLiteral("missing.lurender.json"),
                 QStringLiteral("This package has no render graph \"missing.lurender.json\". Choose one with "
                                "Ctrl+Space, or add missing.lurender.json to the package."));
    checkProblem(Replace(MakeRootGraph(), GetLibrary(), GetRootGraph()),
                 GetRootGraph(),
                 QStringLiteral("A Subgraph cannot run the graph it is in. Choose another render graph with "
                                "Ctrl+Space."));
    checkProblem(Replace(MakeRootGraph(), QStringLiteral("\"Wide\""), QStringLiteral("\"Tall\"")),
                 QStringLiteral("Tall"),
                 QStringLiteral("library.lurender.json has no configuration \"Tall\". Choose one of Wide, Narrow "
                                "with Ctrl+Space."));
    checkProblem(
        Replace(MakeRootGraph(), QStringLiteral("\"default\":\"Default\""), QStringLiteral("\"default\":\"Gone\"")),
        QStringLiteral("Gone"),
        QStringLiteral("This graph has no configuration \"Gone\". Choose one of Default, Other with "
                       "Ctrl+Space, or add it."));
    // A configuration of a missing graph is not checked; the asset carries the problem.
    const QList<CodeReference> missing =
        references.FindReferences(Replace(MakeRootGraph(), GetLibrary(), QStringLiteral("missing.lurender.json")));
    CHECK(FindReference(missing, QStringLiteral("Wide")).Problem.isEmpty() == true);
    // Checking and suggesting never edits the package.
    CHECK(document.IsDirty() == false);
}

TEST_CASE("Manifest references check program sources and technique stages", "[editor][render-graph][references]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    ReferenceHost host;
    RenderGraphJsonReferences references(document, GetManifest(), host);
    const QByteArray manifest = document.GetDraft(GetManifest());

    const QList<CodeReference> found = references.FindReferences(QString::fromUtf8(manifest));
    // Three sources and the technique's two stages.
    REQUIRE(found.size() == 5);
    for (const CodeReference& reference : found)
    {
        CHECK(reference.Problem.isEmpty() == true);
    }
    const CodeReference source = FindReference(found, QStringLiteral("lift.slang"));
    CHECK(RenderGraphJsonReferences::GetKind(source) == RenderGraphReferenceKind::Source);
    const QList<CodeReferenceCandidate> sources = references.ListCandidates(source);
    REQUIRE(sources.size() == 3);
    CHECK(GetValues(sources).contains(QStringLiteral("unused.slang")) == true);
    for (const CodeReferenceCandidate& candidate : sources)
    {
        if (candidate.Value == QStringLiteral("shared.slang"))
        {
            CHECK(candidate.Detail == QStringLiteral("Compiled by ShadeA, ShadeB"));
        }
        if (candidate.Value == QStringLiteral("unused.slang"))
        {
            CHECK(candidate.Detail == QStringLiteral("Not compiled by a program yet"));
        }
    }
    CHECK(references.DescribeReference(source) == QStringLiteral("Shader source lift.slang: compiled by Lift."));
    QString message;
    REQUIRE(references.OpenReference(source, message) == true);
    CHECK(host.Opened.constLast() == QPair<QString, int32>(QStringLiteral("lift.slang"), 0));

    const CodeReference vertex = FindReference(found, QStringLiteral("Lift"));
    CHECK(vertex.Scope == QStringLiteral("vertex"));
    CHECK(GetValues(references.ListCandidates(vertex)) == QStringList{QStringLiteral("Lift")});

    const QList<CodeReference> broken = references.FindReferences(
        Replace(Replace(manifest, QStringLiteral("lift.slang"), QStringLiteral("missing.slang")).toUtf8(),
                QStringLiteral("\"fragment\":\"ShadeA\""),
                QStringLiteral("\"fragment\":\"Lift\"")));
    CHECK(FindReference(broken, QStringLiteral("missing.slang")).Problem ==
          QStringLiteral("This package has no shader source \"missing.slang\". Choose one with Ctrl+Space, or add "
                         "the file."));
    const CodeReference& wrongStage = broken.constLast();
    CHECK(wrongStage.Value == QStringLiteral("Lift"));
    CHECK(wrongStage.Problem == QStringLiteral("Lift is a vertex program; this slot needs a fragment program. Choose "
                                               "one with Ctrl+Space."));
    CHECK(FindReference(
              references.FindReferences(Replace(manifest, QStringLiteral("lift.slang"), QStringLiteral("notes.txt"))),
              QStringLiteral("notes.txt"))
              .Problem == QStringLiteral("\"notes.txt\" is not a shader source. Choose a .slang or .lusl file with "
                                         "Ctrl+Space."));

    // Shader sources have no package references.
    CHECK(IsRenderGraphReferenceDocument(GetManifest()) == true);
    CHECK(IsRenderGraphReferenceDocument(QStringLiteral("shared.slang")) == false);
    RenderGraphJsonReferences shader(document, QStringLiteral("shared.slang"), host);
    CHECK(shader.FindReferences(QString::fromUtf8(document.GetDraft(QStringLiteral("shared.slang")))).isEmpty() ==
          true);
}
