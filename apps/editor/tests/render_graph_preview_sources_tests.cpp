#include "internal/render_graph_document.h"
#include "internal/render_graph_live_build.h"
#include "internal/render_graph_preview_sources.h"
#include "internal/render_graph_shader_usages.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QObject>
#include <QPushButton>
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
         "overrides":{"Look":"ShadeB"}}]},
      {"id":"Other","nodes":[
        {"id":"solo","kind":"GraphicsPipeline","shaders":[{"id":"color","stage":"fragment","program":"ShadeB"}]}]}
    ]})json");
}

/// Two programs share shared.slang with different entry functions, as in the issue's fixture.
void MakePackage(const QTemporaryDir& directory)
{
    WriteSource(directory, GetRootGraph(), MakeRootGraph(QByteArrayLiteral("ShadeA")));
    WriteSource(directory, QStringLiteral("main.lushader.json"), R"json({"version":1,"programs":[
      {"id":"ShadeA","stage":"fragment","source":"shared.slang","function":"MainA"},
      {"id":"ShadeB","stage":"fragment","source":"shared.slang","function":"MainB"}
    ]})json");
    WriteSource(directory,
                GetShared(),
                QByteArrayLiteral("// Two entry points\n"
                                  "float4 MainA() : SV_Target { return float4(1, 0, 0, 1); }\n"
                                  "\n"
                                  "float4 MainB() : SV_Target { return float4(0, 1, 0, 1); }\n"));
}

/// A workspace stand-in over a real document: the presented preview is whatever the test sets.
class PreviewHost final : public QObject, public RenderGraphPreviewSourceHost
{
public:
    explicit PreviewHost(RenderGraphDocument& inoutDocument) : mDocument(inoutDocument) {}

    /// Present `configuration` as built from the current draft, as a successful Build & Preview does.
    void PresentCurrentDraft(uint64 generation, const QString& configuration)
    {
        Preview.Generation = generation;
        Preview.RootFile = mDocument.GetRootGraph();
        Preview.Configuration = configuration;
        Preview.SourceRevision = mDocument.GetRevision();
        Preview.InputIdentity = ComputeRenderGraphBuildIdentity(mDocument, configuration, RenderGraphSource::Draft);
    }

    [[nodiscard]] RenderGraphPreviewIdentity GetPresentedPreview() const override
    {
        return Preview;
    }
    [[nodiscard]] uint64 GetDraftRevision() const override
    {
        return mDocument.GetRevision();
    }
    [[nodiscard]] bool IsPreviewCurrent(const RenderGraphPreviewIdentity& preview) const override
    {
        return preview.InputIdentity.isEmpty() == false &&
               preview.InputIdentity ==
                   ComputeRenderGraphBuildIdentity(mDocument, preview.Configuration, RenderGraphSource::Draft);
    }
    [[nodiscard]] RenderGraphPreviewPrograms
    FindPreviewPrograms(const RenderGraphPreviewIdentity& preview) const override
    {
        return FindRenderGraphPreviewPrograms(mDocument, preview.RootFile, preview.Configuration);
    }
    [[nodiscard]] bool IsPreviewProgramCurrent(const RenderGraphPreviewPrograms& programs,
                                               const RenderGraphPreviewProgram& program) const override
    {
        return IsRenderGraphPreviewProgramCurrent(mDocument, programs, program);
    }
    [[nodiscard]] bool OpenPreviewSource(const RenderGraphPreviewProgram& program, bool& outHasEntryLine) override
    {
        const int32 line =
            FindRenderGraphEntryFunctionLine(mDocument.GetDraft(program.Use.Source), program.Use.Function);
        outHasEntryLine = line > 0;
        OpenedLines.append(line);
        Opened.append(program);
        return true;
    }
    [[nodiscard]] bool ShowPreviewNode(const RenderGraphPreviewProgram& program) override
    {
        ShownNodes.append(program.Use.Node);
        return true;
    }
    void RequestPreviewBuild() override
    {
        ++BuildRequestCount;
    }

    RenderGraphPreviewIdentity Preview;
    QList<RenderGraphPreviewProgram> Opened;
    QList<int32> OpenedLines;
    QStringList ShownNodes;
    int32 BuildRequestCount = 0;

private:
    RenderGraphDocument& mDocument;
};
} // namespace

TEST_CASE("Shader sources link the presented preview to each program's entry function and node",
          "[editor][render-graph][preview-sources]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    PreviewHost host(document);
    RenderGraphPreviewSources sources(host, host);

    // No frame yet: nothing to link, and the repair is Build & Preview.
    sources.Refresh();
    CHECK(sources.GetState() == RenderGraphPreviewSourcesState::NoPreview);
    QPushButton* build = sources.findChild<QPushButton*>(QStringLiteral("renderGraphPreviewSourcesBuild"));
    REQUIRE(build != nullptr);
    CHECK(build->isHidden() == false);
    build->click();
    CHECK(host.BuildRequestCount == 1);

    // A preview with no recorded inputs (the engine's prebuilt default) cannot be linked.
    host.Preview.Generation = 2;
    sources.Refresh();
    CHECK(sources.GetState() == RenderGraphPreviewSourcesState::Unverified);
    CHECK(sources.GetPrograms().Programs.isEmpty() == true);

    host.PresentCurrentDraft(3, QStringLiteral("Default"));
    sources.Refresh();
    REQUIRE(sources.GetState() == RenderGraphPreviewSourcesState::Linked);
    CHECK(build->isHidden() == true);
    REQUIRE(sources.GetPrograms().Programs.size() == 2);
    CHECK(sources.GetSummary().startsWith(QStringLiteral("2 package programs in the preview (generation 3 of "
                                                         "main.lurender.json · Default)")) == true);
    // Both programs use shared.slang; each row opens its own entry function.
    REQUIRE(sources.OpenSource(0) == true);
    REQUIRE(sources.OpenSource(1) == true);
    REQUIRE(host.Opened.size() == 2);
    CHECK(host.Opened.at(0).Use.Program == QStringLiteral("ShadeA"));
    CHECK(host.OpenedLines.at(0) == 2);
    CHECK(host.Opened.at(1).Use.Program == QStringLiteral("ShadeB"));
    CHECK(host.Opened.at(1).Use.Variant == QStringLiteral("Look = ShadeB"));
    CHECK(host.OpenedLines.at(1) == 4);
    REQUIRE(sources.ShowNode(1) == true);
    CHECK(host.ShownNodes == QStringList{QStringLiteral("variant")});
    CHECK(sources.GetStatus().isEmpty() == true);
    // Following the links edits nothing.
    CHECK(document.IsDirty() == false);
}

TEST_CASE("Shader sources reject a row from an earlier preview or a changed draft",
          "[editor][render-graph][preview-sources]")
{
    QTemporaryDir directory;
    MakePackage(directory);
    RenderGraphDocument document;
    REQUIRE(document.Load(directory.path(), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    PreviewHost host(document);
    RenderGraphPreviewSources sources(host, host);
    host.PresentCurrentDraft(3, QStringLiteral("Default"));
    sources.Refresh();
    REQUIRE(sources.GetState() == RenderGraphPreviewSourcesState::Linked);
    REQUIRE(sources.GetPrograms().Programs.size() == 2);

    // The author switches to another configuration; its generation presents before the list
    // refreshes. The old row must not open as the new context.
    host.PresentCurrentDraft(4, QStringLiteral("Other"));
    CHECK(sources.OpenSource(0) == false);
    CHECK(host.Opened.isEmpty() == true);
    CHECK(sources.GetStatus().startsWith(QStringLiteral("The preview changed from generation 3 to 4")) == true);
    REQUIRE(sources.GetPrograms().Programs.size() == 1);
    CHECK(sources.GetPreview().Configuration == QStringLiteral("Other"));
    CHECK(sources.GetPrograms().Programs.first().Instance == QStringLiteral("solo"));

    // An unsaved edit after the build: the preview no longer shows the draft, so links are off.
    REQUIRE(document.SetText(GetRootGraph(), MakeRootGraph(QByteArrayLiteral("ShadeB"))) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(sources.ShowNode(0) == false);
    CHECK(host.ShownNodes.isEmpty() == true);
    CHECK(sources.GetStatus().startsWith(QStringLiteral("The draft changed after this preview was built")) == true);
    CHECK(sources.GetState() == RenderGraphPreviewSourcesState::Stale);
    CHECK(sources.GetSummary().contains(QStringLiteral("was built from draft revision")) == true);

    // Build & Preview of the edited draft links again, with the program the edit selects.
    host.PresentCurrentDraft(5, QStringLiteral("Default"));
    sources.Refresh();
    REQUIRE(sources.GetState() == RenderGraphPreviewSourcesState::Linked);
    REQUIRE(sources.GetPrograms().Programs.size() == 2);
    CHECK(sources.GetPrograms().Programs.first().Use.Program == QStringLiteral("ShadeB"));
    REQUIRE(sources.OpenSource(0) == true);
    CHECK(host.OpenedLines.last() == 4);
}
