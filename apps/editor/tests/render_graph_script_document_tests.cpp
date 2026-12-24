// Render-script attachments in the graph document (RS5, issue 3894): one undo step and one Save cover the graph's
// endpoint, the sidecar and a new callback; renames follow; rejected edits and conflicts keep the accepted draft.
#include "internal/render_graph_document.h"
#include "internal/render_graph_recovery_store.h"
#include "internal/render_graph_scripts.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
constexpr QLatin1StringView ROOT_GRAPH{"main.lurender.json"};
constexpr QLatin1StringView CONFIGURATION{"Default"};
constexpr QLatin1StringView NEW_SOURCE{"scripts/render/exposure_fade.luau"};
const QByteArray BODY = "api.WriteFloat32(1, 2)\n";

QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteBytes(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// A project whose Main graph tone-maps through `map`, without scripts or endpoints.
struct ScriptProject final
{
    QTemporaryDir Folder;
    RenderGraphDocument Document;

    ScriptProject()
    {
        QJsonObject root =
            QJsonDocument::fromJson(
                ReadBytes(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/world_graph_bindings.json")))
                .object()
                .value(QStringLiteral("root"))
                .toObject();
        QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
        QJsonObject record = configurations.at(0).toObject();
        record.remove(QStringLiteral("script_endpoints"));
        configurations.replace(0, record);
        root.insert(QStringLiteral("configurations"), configurations);
        WriteBytes(GetRootPath(), EncodeCanonicalJson(root));
        Open();
    }

    void Open()
    {
        REQUIRE(Document.Load(Folder.filePath(QStringLiteral("graphs/Main")), ROOT_GRAPH) ==
                RenderGraphDocumentStatus::Ok);
        REQUIRE(Document.SetScriptProject(Folder.path()) == RenderGraphDocumentStatus::Ok);
    }

    [[nodiscard]] QString GetRootPath() const
    {
        return Folder.filePath(QStringLiteral("graphs/Main/main.lurender.json"));
    }
    [[nodiscard]] QString GetSidecarPath() const
    {
        return Folder.filePath(GetRenderScriptsFileName());
    }
    [[nodiscard]] RenderGraphSnapshot GetDraft() const
    {
        return Document.CaptureRecoverySnapshot(RenderGraphSource::Draft);
    }
    [[nodiscard]] QVector<RenderScriptAttachment> GetScripts() const
    {
        QVector<RenderScriptAttachment> scripts;
        QString error;
        REQUIRE(ParseRenderScripts(Document.GetScripts(), scripts, error) == true);
        return scripts;
    }
    [[nodiscard]] QJsonArray GetEndpoints() const
    {
        return GetRenderScriptEndpoints(GetDraft(), ROOT_GRAPH, CONFIGURATION);
    }
};

RenderScriptCandidate MakeExposure()
{
    RenderScriptCandidate candidate;
    candidate.Kind = QStringLiteral("Input");
    candidate.Producer = QStringLiteral("Main/map");
    candidate.Port = QStringLiteral("exposure");
    candidate.Layout = QStringLiteral("Float32");
    candidate.Cadences = {QStringLiteral("BeforeRender"), QStringLiteral("Activated")};
    candidate.IsWrite = true;
    return candidate;
}

RenderScriptAttachment MakeFade(const RenderGraphDocument& document)
{
    RenderScriptAttachment attachment;
    attachment.Id = QStringLiteral("exposure_fade");
    attachment.Source = NEW_SOURCE;
    attachment.Graph = QStringLiteral("menu");
    attachment.Root = document.GetScriptRootPath();
    attachment.Configuration = CONFIGURATION;
    attachment.Targets = {{GraphBindingTarget::World, QStringLiteral("title.world.json")}};
    attachment.Ports = {MakeRenderScriptPort(MakeExposure(), QStringLiteral("gain"), QStringLiteral("BeforeRender"))};
    return attachment;
}

void AddFade(ScriptProject& inoutProject)
{
    RenderGraphSnapshot candidate = inoutProject.GetDraft();
    QString error;
    REQUIRE(AddRenderScript(candidate, ROOT_GRAPH, MakeFade(inoutProject.Document), BODY, error) == true);
    REQUIRE(inoutProject.Document.CommitScripts(candidate, "Add Render Script") == RenderGraphDocumentStatus::Ok);
}

void Save(ScriptProject& inoutProject)
{
    QStringList saved;
    QString error;
    const RenderGraphDocumentStatus status = inoutProject.Document.Save(saved, &error);
    INFO(error.toStdString());
    REQUIRE(status == RenderGraphDocumentStatus::Ok);
}
} // namespace

TEST_CASE("A render script is one undoable step and one Save across graph, sidecar and callback",
          "[editor][render-scripts]")
{
    ScriptProject project;
    CHECK(project.GetScripts().isEmpty() == true);
    const QByteArray authored = ReadBytes(project.GetRootPath());
    AddFade(project);
    CHECK(project.GetEndpoints().size() == 1);
    CHECK(project.GetScripts().size() == 1);
    CHECK(QFileInfo::exists(project.GetSidecarPath()) == false);

    REQUIRE(project.Document.Undo() == true);
    CHECK(project.GetEndpoints().isEmpty() == true);
    CHECK(project.GetScripts().isEmpty() == true);
    CHECK(project.Document.IsDirty() == false);
    REQUIRE(project.Document.Redo() == true);
    Save(project);
    CHECK(project.Document.IsDirty() == false);
    CHECK(ReadBytes(project.Folder.filePath(NEW_SOURCE)) == BODY);

    // Reopen reads the same attachment and stable identities.
    project.Open();
    REQUIRE(project.GetScripts().size() == 1);
    CHECK(project.GetScripts().first() == MakeFade(project.Document));
    const RenderScriptIdentity identity = GetRenderScriptIdentity(project.GetScripts().first());
    CHECK(identity.Attachment == QStringLiteral("exposure_fade"));
    CHECK(identity.Endpoints == QStringList{QStringLiteral("gain")});
    CHECK(identity.Trigger == QStringLiteral("exposure_fade/BeforeRender"));

    // Removing it leaves the callback, and one Undo restores the graph and the sidecar together.
    RenderGraphSnapshot candidate = project.GetDraft();
    QString error;
    CHECK(DescribeRenderScriptRemoval(candidate, ROOT_GRAPH, project.GetScripts().first())
              .contains(QStringLiteral("endpoint gain")) == true);
    REQUIRE(RemoveRenderScript(candidate, ROOT_GRAPH, QStringLiteral("exposure_fade"), error) == true);
    REQUIRE(project.Document.CommitScripts(candidate, "Remove Render Script") == RenderGraphDocumentStatus::Ok);
    CHECK(project.GetEndpoints().isEmpty() == true);
    Save(project);
    CHECK(QFileInfo::exists(project.Folder.filePath(NEW_SOURCE)) == true);
    REQUIRE(project.Document.Undo() == true);
    CHECK(project.GetScripts().size() == 1);
    CHECK(project.GetEndpoints().size() == 1);
    CHECK(authored.isEmpty() == false);
}

TEST_CASE("Undo after saving a render script keeps an edited callback, and redo saves again",
          "[editor][render-scripts]")
{
    ScriptProject project;
    AddFade(project);
    Save(project);
    WriteBytes(project.Folder.filePath(NEW_SOURCE), "-- edited\n");
    REQUIRE(project.Document.Undo() == true);
    Save(project);
    CHECK(QFileInfo::exists(project.GetSidecarPath()) == false);
    CHECK(ReadBytes(project.Folder.filePath(NEW_SOURCE)) == "-- edited\n");
    REQUIRE(project.Document.Redo() == true);
    Save(project);
    CHECK(ReadBytes(project.Folder.filePath(NEW_SOURCE)) == "-- edited\n");
    CHECK(QFileInfo::exists(project.GetSidecarPath()) == true);
}

TEST_CASE("A changed sidecar or an existing callback stops Save before any file is written", "[editor][render-scripts]")
{
    ScriptProject project;
    const QByteArray graph = ReadBytes(project.GetRootPath());
    AddFade(project);
    const RenderGraphSnapshot accepted = project.GetDraft();
    QStringList saved;
    QString error;
    SECTION("sidecar written by another program")
    {
        WriteBytes(project.GetSidecarPath(), "{\"attachments\":[],\"version\":1}\n");
        CHECK(project.Document.Save(saved, &error) == RenderGraphDocumentStatus::Conflict);
        CHECK(error.contains(GetRenderScriptsFileName()) == true);
        CHECK(ReadBytes(project.GetSidecarPath()) == "{\"attachments\":[],\"version\":1}\n");
    }
    SECTION("callback path already used")
    {
        WriteBytes(project.Folder.filePath(NEW_SOURCE), "-- mine\n");
        CHECK(project.Document.Save(saved, &error) == RenderGraphDocumentStatus::Conflict);
        CHECK(error.contains(NEW_SOURCE) == true);
        CHECK(ReadBytes(project.Folder.filePath(NEW_SOURCE)) == "-- mine\n");
    }
    CHECK(saved.isEmpty() == true);
    CHECK(ReadBytes(project.GetRootPath()) == graph);
    CHECK((project.GetDraft() == accepted) == true);
}

TEST_CASE("An external sidecar save is adopted by a clean graph as one undoable reload", "[editor][render-scripts]")
{
    ScriptProject project;
    AddFade(project);
    Save(project);
    WriteBytes(project.GetSidecarPath(), "{\"attachments\":[],\"version\":1}\n");
    bool hasChanged = false;
    REQUIRE(project.Document.RefreshFromDisk(hasChanged) == RenderGraphDocumentStatus::Ok);
    CHECK(hasChanged == true);
    CHECK(project.GetScripts().isEmpty() == true);
    CHECK(project.Document.IsDirty() == false);
}

TEST_CASE("Renaming a producer or its configuration keeps the render script bound", "[editor][render-scripts]")
{
    ScriptProject project;
    AddFade(project);
    QString error;
    REQUIRE(
        project.Document.RenameNode(ROOT_GRAPH, CONFIGURATION, QStringLiteral("map"), QStringLiteral("grade"), error) ==
        RenderGraphDocumentStatus::Ok);
    CHECK(project.GetEndpoints().first().toObject().value(QStringLiteral("producer")) == QStringLiteral("Main/grade"));
    CHECK(project.GetScripts().first().Ports.first().toObject().value(QStringLiteral("producer")) ==
          QStringLiteral("Main/grade"));
    // Renaming another node leaves the request alone.
    REQUIRE(
        project.Document.RenameNode(ROOT_GRAPH, CONFIGURATION, QStringLiteral("depth"), QStringLiteral("map"), error) ==
        RenderGraphDocumentStatus::Ok);
    CHECK(project.GetScripts().first().Ports.first().toObject().value(QStringLiteral("producer")) ==
          QStringLiteral("Main/grade"));
    REQUIRE(project.Document.RenameConfiguration(ROOT_GRAPH, CONFIGURATION, QStringLiteral("Dawn"), error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(project.GetScripts().first().Configuration == QStringLiteral("Dawn"));
    REQUIRE(project.Document.Undo() == true);
    REQUIRE(project.Document.Undo() == true);
    REQUIRE(project.Document.Undo() == true);
    CHECK(project.GetScripts().first() == MakeFade(project.Document));
}

TEST_CASE("Rebind repairs the endpoint and every script that requests it; a rejected edit changes nothing",
          "[editor][render-scripts]")
{
    ScriptProject project;
    AddFade(project);
    RenderGraphSnapshot candidate = project.GetDraft();
    QString error;
    RenderScriptAttachment second = MakeFade(project.Document);
    second.Id = QStringLiteral("night_fade");
    second.Targets = {{GraphBindingTarget::World, QStringLiteral("slit.world.json")}};
    REQUIRE(AddRenderScript(candidate, ROOT_GRAPH, second, {}, error) == true);
    REQUIRE(project.Document.CommitScripts(candidate, "Add Render Script") == RenderGraphDocumentStatus::Ok);
    // Two attachments share one endpoint declaration.
    CHECK(project.GetEndpoints().size() == 1);

    RenderScriptCandidate moved = MakeExposure();
    moved.Producer = QStringLiteral("Main/other");
    const QJsonObject port = MakeRenderScriptPort(moved, QStringLiteral("gain"), QStringLiteral("BeforeRender"));
    candidate = project.GetDraft();
    REQUIRE(RebindRenderScriptEndpoint(candidate, ROOT_GRAPH, second, port, error) == true);
    REQUIRE(project.Document.CommitScripts(candidate, "Rebind Render Script") == RenderGraphDocumentStatus::Ok);
    for (const RenderScriptAttachment& script : project.GetScripts())
    {
        CHECK(script.Ports.first().toObject().value(QStringLiteral("producer")) == QStringLiteral("Main/other"));
    }
    // Removing one script keeps the endpoint the other still requests.
    candidate = project.GetDraft();
    REQUIRE(RemoveRenderScript(candidate, ROOT_GRAPH, second.Id, error) == true);
    CHECK(GetRenderScriptEndpoints(candidate, ROOT_GRAPH, CONFIGURATION).size() == 1);

    candidate = project.GetDraft();
    const RenderGraphSnapshot accepted = candidate;
    CHECK(AddRenderScript(candidate, ROOT_GRAPH, second, {}, error) == false);
    CHECK(error.contains(QStringLiteral("night_fade")) == true);
    RenderScriptAttachment empty = MakeFade(project.Document);
    empty.Targets.clear();
    CHECK(ReplaceRenderScript(candidate, ROOT_GRAPH, empty.Id, empty, error) == false);
    CHECK((candidate == accepted) == true);
}

TEST_CASE("Editing a trigger or target keeps version 2 variable bindings", "[editor][render-scripts]")
{
    ScriptProject project;
    AddFade(project);
    RenderGraphSnapshot candidate = project.GetDraft();
    QJsonObject sidecar = QJsonDocument::fromJson(candidate.Scripts.Metadata).object();
    QJsonArray rows = sidecar.value(QStringLiteral("attachments")).toArray();
    QJsonObject row = rows.first().toObject();
    row.insert(QStringLiteral("bindings"), QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("copy")}}});
    rows.replace(0, row);
    sidecar.insert(QStringLiteral("attachments"), rows);
    sidecar.insert(QStringLiteral("version"), 2);
    sidecar.insert(QStringLiteral("variables"), QJsonArray{});
    candidate.Scripts.Metadata = QJsonDocument(sidecar).toJson(QJsonDocument::Compact) + '\n';
    REQUIRE(project.Document.CommitScripts(candidate, "Edit Variables") == RenderGraphDocumentStatus::Ok);
    RenderScriptAttachment script = project.GetScripts().first();
    CHECK(script.HasVariableBindings == true);
    script.IsForAllTargets = true;
    script.Targets.clear();
    script.Ports = {MakeRenderScriptPort(MakeExposure(), QStringLiteral("gain"), QStringLiteral("Activated"))};
    QString error;
    candidate = project.GetDraft();
    REQUIRE(ReplaceRenderScript(candidate, ROOT_GRAPH, script.Id, script, error) == true);
    const QJsonObject after = QJsonDocument::fromJson(candidate.Scripts.Metadata).object();
    CHECK(after.contains(QStringLiteral("variables")) == true);
    CHECK(after.value(QStringLiteral("attachments"))
              .toArray()
              .first()
              .toObject()
              .value(QStringLiteral("bindings"))
              .toArray()
              .size() == 1);
    CHECK(GetRenderScriptEndpoints(candidate, ROOT_GRAPH, CONFIGURATION)
              .first()
              .toObject()
              .value(QStringLiteral("cadence")) == QStringLiteral("Activated"));
}

TEST_CASE("A recovery checkpoint carries unsaved render scripts and rejects a changed sidecar",
          "[editor][render-scripts][source-recovery]")
{
    ScriptProject project;
    const QTemporaryDir recovery;
    AddFade(project);
    const RenderGraphSnapshot draft = project.GetDraft();
    RenderGraphRecoveryStore store(recovery.path());
    QString error;
    REQUIRE(store.Write(project.Document, error) == true);
    const QString path = store.GetPath(project.Document);
    REQUIRE(project.Document.Undo() == true);
    RenderGraphRecoveryCheckpoint checkpoint;
    REQUIRE(store.Read(path, project.Document, checkpoint, error) == true);
    CHECK((checkpoint.Draft == draft) == true);
    CHECK(checkpoint.Draft.Scripts.NewSources == draft.Scripts.NewSources);
    REQUIRE(project.Document.RestoreRecoverySnapshot(checkpoint.Draft,
                                                     checkpoint.SavedHashes,
                                                     checkpoint.IsBuiltIn,
                                                     checkpoint.SavedScriptsHash) == RenderGraphDocumentStatus::Ok);
    CHECK((project.GetDraft() == draft) == true);
    REQUIRE(project.Document.Undo() == true);
    WriteBytes(project.GetSidecarPath(), "{\"attachments\":[],\"version\":1}\n");
    CHECK(project.Document.RestoreRecoverySnapshot(checkpoint.Draft,
                                                   checkpoint.SavedHashes,
                                                   checkpoint.IsBuiltIn,
                                                   checkpoint.SavedScriptsHash) == RenderGraphDocumentStatus::Conflict);
}
} // namespace ludus::editor
