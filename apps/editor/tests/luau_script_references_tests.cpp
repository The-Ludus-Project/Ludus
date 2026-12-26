#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_reference_assistance.h"
#include "internal/content_browser.h"
#include "internal/content_world_usages.h"
#include "internal/controller.h"
#include "internal/luau_script_references.h"
#include "internal/project_explorer.h"
#include "internal/script_code_document.h"
#include "internal/script_workspace.h"
#include "internal/world_json_references.h"

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QListWidget>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>

namespace
{
using ludus::editor::BehaviorScriptFile;
using ludus::editor::CodeAnalysisDiagnostic;
using ludus::editor::CodeDiagnosticSeverity;
using ludus::editor::CodeDocumentController;
using ludus::editor::CodeEditor;
using ludus::editor::CodeLanguage;
using ludus::editor::CodeReference;
using ludus::editor::CodeReferenceAssistance;
using ludus::editor::ContentRow;
using ludus::editor::ContentType;
using ludus::editor::ContentWorkspace;
using ludus::editor::ContentWorldUsagesWindow;
using ludus::editor::ContentWorldUse;
using ludus::editor::EditorController;
using ludus::editor::FindLuauScriptReferences;
using ludus::editor::FindLuauScriptUses;
using ludus::editor::FindSameContentWorldUseOrNull;
using ludus::editor::LuauContractSchema;
using ludus::editor::LuauReferenceHost;
using ludus::editor::LuauReferenceKind;
using ludus::editor::LuauScriptReference;
using ludus::editor::LuauScriptReferences;
using ludus::editor::ParseLuauContractSchema;
using ludus::editor::ProjectExplorer;
using ludus::editor::ScriptCodeDocument;
using ludus::editor::ScriptWorkspace;
using ludus::editor::WorldEntityLocation;
using ludus::editor::WorldReferenceService;
using ludus::foundation::int32;

/// In-memory reference host with controllable catalog rows, World entities, and previews.
class FakeLuauReferenceHost final : public LuauReferenceHost
{
public:
    QVector<ContentRow> Rows;
    QList<WorldEntityLocation> Entities;
    bool HasWorlds = true;
    QHash<QString, QImage> Previews;
    QString Revealed;
    QString OpenedEntity;
    QString UsagesAsset;
    QString UsagesEntity;

    [[nodiscard]] const QVector<ContentRow>& GetCatalogRows() const override
    {
        return Rows;
    }

    [[nodiscard]] QList<WorldEntityLocation> FindWorldEntities() const override
    {
        return Entities;
    }

    [[nodiscard]] bool HasProjectWorlds() const override
    {
        return HasWorlds;
    }

    [[nodiscard]] QImage FindPreview(const ContentRow& row) override
    {
        return Previews.value(row.Id);
    }

    [[nodiscard]] bool RevealContent(const QString& id, QString& outMessage) override
    {
        Revealed = id;
        outMessage.clear();
        return true;
    }

    [[nodiscard]] bool OpenWorldEntity(const QString& id, QString& outMessage) override
    {
        OpenedEntity = id;
        outMessage.clear();
        return true;
    }

    [[nodiscard]] bool ShowContentUsages(const QString& id, QString& outMessage) override
    {
        UsagesAsset = id;
        outMessage.clear();
        return true;
    }

    [[nodiscard]] bool ShowEntityUsages(const QString& id, QString& outMessage) override
    {
        UsagesEntity = id;
        outMessage.clear();
        return true;
    }
};

constexpr char SAMPLE_CONTRACT[] = R"({
  "version": 1,
  "namespace": "ludus::sample",
  "config": [
    {"id": 1, "name": "DefaultFinish", "type": "AssetRef", "kind": "material", "default": "material/copper"}
  ],
  "state": [],
  "event": [],
  "operations": [
    {
      "id": 202,
      "name": "RequestDoorFinish",
      "phase": 1,
      "capability": 4,
      "arguments": [
        {"id": 1, "name": "Door", "type": "WorldEntityRef"},
        {"id": 2, "name": "Finish", "type": "AssetRef", "kind": "material"}
      ]
    },
    {
      "id": 203,
      "name": "RequestAnyAsset",
      "phase": 1,
      "capability": 4,
      "arguments": [
        {"id": 1, "name": "Item", "type": "AssetRef"}
      ]
    }
  ]
})";

[[nodiscard]] QVector<ContentRow> MakeSampleCatalog()
{
    ContentRow copper;
    copper.Id = QStringLiteral("material/copper");
    copper.Type = ContentType::Material;
    copper.Label = QStringLiteral("Copper fixture trim");
    copper.Path = QStringLiteral("materials/copper.json");
    ContentRow brass;
    brass.Id = QStringLiteral("material/brass");
    brass.Type = ContentType::Material;
    brass.Label = QStringLiteral("Aged brass");
    brass.Path = QStringLiteral("materials/brass.json");
    ContentRow mesh;
    mesh.Id = QStringLiteral("mesh/door");
    mesh.Type = ContentType::Mesh;
    mesh.Label = QStringLiteral("Door leaf");
    mesh.Path = QStringLiteral("meshes/door.glb");
    ContentRow tex;
    tex.Id = QStringLiteral("texture/noise");
    tex.Type = ContentType::Texture;
    tex.Label = QStringLiteral("Noise");
    tex.Path = QStringLiteral("textures/noise.png");
    return {copper, brass, mesh, tex};
}

[[nodiscard]] bool WriteFile(const QString& path, const QByteArray& bytes)
{
    if (QDir().mkpath(QFileInfo(path).absolutePath()) == false)
    {
        return false;
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true && file.write(bytes) == bytes.size();
}

void PlaceCaret(CodeEditor& inoutEditor, const QString& needle, int32 offset = 1)
{
    const qsizetype index = inoutEditor.toPlainText().indexOf(needle);
    REQUIRE(index >= 0);
    QTextCursor cursor = inoutEditor.textCursor();
    cursor.setPosition(static_cast<int32>(index) + offset);
    inoutEditor.setTextCursor(cursor);
}
} // namespace

TEST_CASE("Luau contract parser and scanner find direct, local, table, if and typed references",
          "[editor][luau][references]")
{
    const LuauContractSchema schema = ParseLuauContractSchema(QByteArray(SAMPLE_CONTRACT));
    REQUIRE(schema.IsValid == true);
    CHECK(schema.Aliases.contains(QStringLiteral("MaterialAssetRef")) == true);
    CHECK(schema.Aliases.contains(QStringLiteral("AssetRef")) == true);
    CHECK(schema.Aliases.contains(QStringLiteral("WorldEntityRef")) == true);

    const QString script = QStringLiteral(R"(--!strict
-- api.RequestDoorFinish("commented/door", "material/commented")
return function(_config: Config, _state: State, _event: Event, api: Api)
    local ignored = "material/copper"
    local warm = "material/copper"
    local cool = 'material/brass'
    local palette = { primary = "material/copper", ["alt"] = "material/brass" }
    local chosen = if true then warm else cool
    local tagged: MaterialAssetRef = "material/copper"
    local joined = "material/" .. "copper"
    api.RequestDoorFinish("door/entrance", chosen)
    api.RequestDoorFinish("door/side", palette.primary)
    api.RequestDoorFinish("door/rear", palette["alt"])
    api.RequestAnyAsset("mesh/door")
    other.RequestDoorFinish("not/a/door", "material/not-a-ref")
    return ignored, tagged, joined
end
)");
    const QList<LuauScriptReference> references = FindLuauScriptReferences(schema, script);
    QStringList values;
    for (const LuauScriptReference& reference : references)
    {
        values.append(reference.Value);
    }
    CHECK(values.contains(QStringLiteral("material/commented")) == false);
    CHECK(values.contains(QStringLiteral("material/not-a-ref")) == false);
    CHECK(values.contains(QStringLiteral("material/")) == false);
    CHECK(values.contains(QStringLiteral("material/copper")) == true);
    CHECK(values.contains(QStringLiteral("material/brass")) == true);
    CHECK(values.contains(QStringLiteral("door/entrance")) == true);
    CHECK(values.contains(QStringLiteral("door/side")) == true);
    CHECK(values.contains(QStringLiteral("door/rear")) == true);
    CHECK(values.contains(QStringLiteral("mesh/door")) == true);
    // The unrelated `local ignored = "material/copper"` must NOT be reported.
    const qsizetype ignoredOffset = script.indexOf(QStringLiteral("ignored = \"")) + 11;
    for (const LuauScriptReference& reference : references)
    {
        CHECK(reference.Start != ignoredOffset);
    }
    // Check single quote tracking on `cool`.
    bool hasSingleQuoted = false;
    bool hasEntity = false;
    for (const LuauScriptReference& reference : references)
    {
        if (reference.Value == QStringLiteral("material/brass") && reference.Quote == QLatin1Char('\''))
        {
            hasSingleQuoted = true;
        }
        if (reference.Value == QStringLiteral("door/entrance") &&
            reference.Type.Kind == LuauReferenceKind::WorldEntity &&
            reference.Field == QStringLiteral("RequestDoorFinish · Door"))
        {
            hasEntity = true;
        }
    }
    CHECK(hasSingleQuoted == true);
    CHECK(hasEntity == true);
}

TEST_CASE("Luau references complete, check unknowns, coexist with LSP diagnostics, hover with thumbnail and navigate",
          "[editor][luau][references]")
{
    FakeLuauReferenceHost host;
    host.Rows = MakeSampleCatalog();
    QImage thumbnail(16, 16, QImage::Format_ARGB32);
    thumbnail.fill(Qt::red);
    host.Previews.insert(QStringLiteral("material/copper"), thumbnail);
    host.Entities = {
        {
            .Id = QStringLiteral("door/entrance"),
            .Name = QStringLiteral("Entrance door"),
            .WorldPath = QStringLiteral("/project/worlds/main.world.json"),
            .WorldName = QStringLiteral("worlds/main.world.json"),
            .Line = 12,
            .Column = 18,
        },
        {
            .Id = QStringLiteral("door/entrance"),
            .Name = QStringLiteral("Entrance door"),
            .WorldPath = QStringLiteral("/project/worlds/alt.world.json"),
            .WorldName = QStringLiteral("worlds/alt.world.json"),
            .Line = 7,
            .Column = 14,
        },
        {
            .Id = QStringLiteral("door/side"),
            .Name = QStringLiteral("Side door"),
            .WorldPath = QStringLiteral("/project/worlds/main.world.json"),
            .WorldName = QStringLiteral("worlds/main.world.json"),
            .Line = 25,
            .Column = 18,
        },
    };

    const QString initial = QStringLiteral(R"(--!strict
return function(_config: Config, _state: State, _event: Event, api: Api)
    api.RequestDoorFinish("door/missing", "mesh/door")
    api.RequestDoorFinish("door/entrance", "material/copper")
    api.RequestDoorFinish("door/side", "material/missing")
end
)");
    ScriptCodeDocument documentHost;
    documentHost.SetBaseline(initial.toUtf8());
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Luau);
    editor.resize(800, 300);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.hasFocus() == true; }) == true);
    CodeDocumentController document(editor);
    document.Bind(&documentHost);
    document.Synchronize(true);

    LuauScriptReferences provider(host);
    provider.SetContract(QByteArray(SAMPLE_CONTRACT));
    CodeReferenceAssistance assistance(editor, document, provider);

    // Unknown entity, wrong asset kind (mesh for material), and unknown material are underlined.
    REQUIRE(editor.GetAnalysisDiagnosticCount() == 3);
    CHECK(editor.GetAnalysisDiagnostic(0).Message.contains(QStringLiteral("not an entity")) == true);
    CHECK(editor.GetAnalysisDiagnostic(1).Message.contains(QStringLiteral("is a mesh, not a material")) == true);
    CHECK(editor.GetAnalysisDiagnostic(2).Message.contains(QStringLiteral("not in the project's content catalog")) ==
          true);

    // Diagnostics from luau-lsp coexist with reference diagnostics without overwriting each other.
    editor.SetAnalysisDiagnostics({
    {
        .Start = 0,
        .End = 4,
        .Severity = CodeDiagnosticSeverity::Warning,
        .Message = QStringLiteral("LSP warning"),
    }},
                                  QStringLiteral("luau-lsp"));
    CHECK(editor.GetAnalysisDiagnosticCount() == 4);
    editor.SetAnalysisDiagnostics({}, QStringLiteral("luau-lsp"));
    CHECK(editor.GetAnalysisDiagnosticCount() == 3);

    // Hover on valid material shows description and material thumbnail.
    const qsizetype copperPos = editor.toPlainText().indexOf(QStringLiteral("material/copper"));
    REQUIRE(copperPos >= 0);
    assistance.RequestHover(static_cast<int32>(copperPos) + 2);
    CHECK(editor.GetHoverText().contains(QStringLiteral("Copper fixture trim")) == true);
    CHECK(editor.GetHoverText().contains(QStringLiteral("material/copper")) == true);

    // Hover on valid entity shows entity name, ID and World files (deduplicated count).
    const qsizetype doorPos = editor.toPlainText().indexOf(QStringLiteral("door/entrance"));
    REQUIRE(doorPos >= 0);
    assistance.RequestHover(static_cast<int32>(doorPos) + 2);
    CHECK(editor.GetHoverText().contains(QStringLiteral("Entrance door")) == true);
    CHECK(editor.GetHoverText().contains(QStringLiteral("worlds/main.world.json")) == true);
    CHECK(editor.GetHoverText().contains(QStringLiteral("worlds/alt.world.json")) == true);

    // Ctrl+click (Activate) on asset reveals it in Content browser; on entity opens its World.
    CHECK(assistance.Activate(static_cast<int32>(copperPos) + 2) == true);
    CHECK(host.Revealed == QStringLiteral("material/copper"));
    CHECK(assistance.Activate(static_cast<int32>(doorPos) + 2) == true);
    CHECK(host.OpenedEntity == QStringLiteral("door/entrance"));
    // Unknown reference refuses navigation with its repair.
    const qsizetype missingPos = editor.toPlainText().indexOf(QStringLiteral("door/missing"));
    QString status;
    QObject::connect(&assistance, &CodeReferenceAssistance::StatusChanged, &editor, [&status](const QString& message) {
        status = message;
    });
    CHECK(assistance.Activate(static_cast<int32>(missingPos) + 2) == false);
    CHECK(status.contains(QStringLiteral("not an entity")) == true);

    // Completion inside material reference lists only materials.
    PlaceCaret(editor, QStringLiteral("\"mesh/door\""), 1);
    QAction* complete = editor.findChild<QAction*>(QStringLiteral("codeEditorComplete"));
    REQUIRE(complete != nullptr);
    complete->trigger();
    QListWidget* list = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(list != nullptr);
    REQUIRE(list->isVisible() == true);
    REQUIRE(list->count() == 2);
    QStringList items;
    for (int32 row = 0; row < list->count(); ++row)
    {
        items.append(list->item(row)->text());
    }
    CHECK(items.contains(QStringLiteral("material/copper")) == true);
    CHECK(items.contains(QStringLiteral("material/brass")) == true);
    QTest::keyClick(&editor, Qt::Key_Return);
    CHECK(editor.toPlainText().contains(QStringLiteral("\"door/missing\", \"material/copper\"")) == true);

    // Completion inside entity reference deduplicates entities across Worlds.
    PlaceCaret(editor, QStringLiteral("\"door/missing\""), 1);
    complete->trigger();
    REQUIRE(list->isVisible() == true);
    REQUIRE(list->count() == 2);
    CHECK(list->item(0)->text() == QStringLiteral("door/entrance"));
    CHECK(list->item(0)->data(Qt::UserRole).toString().contains(QStringLiteral("2 Worlds")) == true);
    QTest::keyClick(&editor, Qt::Key_Return);
    CHECK(editor.toPlainText().contains(QStringLiteral("api.RequestDoorFinish(\"door/entrance\"")) == true);

    // No false errors while catalog or Worlds are absent.
    host.Rows.clear();
    host.HasWorlds = false;
    assistance.Refresh();
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);
}

TEST_CASE("Luau completion closes an unterminated single-quoted reference", "[editor][luau][references]")
{
    FakeLuauReferenceHost host;
    host.Rows = MakeSampleCatalog();
    const QString initial = QStringLiteral("return function(_c: Config, _s: State, _e: Event, api: Api)\n"
                                           "    api.RequestDoorFinish('door/entrance', 'material/br\n"
                                           "end\n");
    ScriptCodeDocument documentHost;
    documentHost.SetBaseline(initial.toUtf8());
    CodeEditor editor;
    editor.SetLanguage(CodeLanguage::Luau);
    editor.resize(800, 300);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.hasFocus() == true; }) == true);
    CodeDocumentController document(editor);
    document.Bind(&documentHost);
    document.Synchronize(true);

    LuauScriptReferences provider(host);
    provider.SetContract(QByteArray(SAMPLE_CONTRACT));
    CodeReferenceAssistance assistance(editor, document, provider);
    PlaceCaret(editor, QStringLiteral("'material/br"), 12);
    assistance.RequestCompletion();
    QListWidget* list = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(list != nullptr);
    REQUIRE(list->isVisible() == true);
    REQUIRE(list->count() == 1);
    CHECK(list->item(0)->text() == QStringLiteral("material/brass"));
    QTest::keyClick(&editor, Qt::Key_Return);
    CHECK(editor.toPlainText().contains(QStringLiteral("'material/brass'")) == true);
}

TEST_CASE("Used By lists Worlds and Luau scripts for catalog assets and scripts for entities",
          "[editor][luau][used-by]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    REQUIRE(
        WriteFile(
            project.filePath(QStringLiteral("ludus.scripts.json")),
            R"({"version":1,"name":"demo","contract":"behaviors/contract.json","package":"behaviors/package.json"})") ==
        true);
    REQUIRE(WriteFile(project.filePath(QStringLiteral("behaviors/contract.json")), SAMPLE_CONTRACT) == true);
    REQUIRE(
        WriteFile(
            project.filePath(QStringLiteral("behaviors/package.json")),
            R"({"version":1,"programs":[{"asset":"0000000000000102","revision":1,"source":"finish.luau","entrypoint":true,"imports":[]}]})") ==
        true);
    const QString scriptPath = project.filePath(QStringLiteral("behaviors/finish.luau"));
    REQUIRE(WriteFile(scriptPath,
                      "--!strict\nreturn function(_c: Config, _s: State, _e: Event, api: Api)\n"
                      "    api.RequestDoorFinish(\"door/entrance\", \"material/copper\")\nend\n") == true);
    const QString worldPath = project.filePath(QStringLiteral("worlds/main.world.json"));
    REQUIRE(
        WriteFile(
            worldPath,
            R"({"version":1,"entities":[{"id":"door/entrance","name":"Entrance door","components":{},"scene":{"mesh":"mesh/door","material":"material/copper","parent":""}}]})") ==
        true);
    REQUIRE(
        WriteFile(
            project.filePath(QStringLiteral("assets/catalog.json")),
            R"({"version":1,"resources":{"material/copper":{"kind":"material","path":"materials/copper.json","bytes":1,"key":"k","sha256":"s"}}})") ==
        true);

    // Pure scanner sanity check including identity across line shifts.
    const LuauContractSchema schema = ParseLuauContractSchema(QByteArray(SAMPLE_CONTRACT));
    const BehaviorScriptFile scriptFile
    {
        .Asset = QStringLiteral("0000000000000102"),
        .Path = scriptPath,
        .Name = QStringLiteral("behaviors/finish.luau"),
    };
    const QList<ContentWorldUse> uses =
        FindLuauScriptUses(QStringLiteral("material/copper"),
                           schema,
                           scriptFile,
                           QStringLiteral("--!strict\nreturn function(_c: Config, _s: State, _e: Event, api: Api)\n"
                                          "    api.RequestDoorFinish(\"door/entrance\", \"material/copper\")\nend\n"));
    REQUIRE(uses.size() == 1);
    CHECK(uses.at(0).IsScript == true);
    CHECK(uses.at(0).Line == 3);
    CHECK(uses.at(0).Field == QStringLiteral("RequestDoorFinish · Finish"));
    const QList<ContentWorldUse> shifted = FindLuauScriptUses(
        QStringLiteral("material/copper"),
        schema,
        scriptFile,
        QStringLiteral("--!strict\n-- extra\nreturn function(_c: Config, _s: State, _e: Event, api: Api)\n"
                       "    api.RequestDoorFinish(\"door/entrance\", \"material/copper\")\nend\n"));
    const ContentWorldUse* matchOrNull = FindSameContentWorldUseOrNull(shifted, uses.at(0));
    REQUIRE(matchOrNull != nullptr);
    CHECK(matchOrNull->Line == 4);

    // End-to-end WorldReferenceService + ProjectExplorer + ScriptWorkspace + Used By window.
    ContentWorkspace content;
    ProjectExplorer explorer;
    explorer.SetProject(project.path(), QStringLiteral("Demo"));
    EditorController controller({ .PythonPath = {}, .AdapterPath = {}, .ToolingRoot = {} });
    ScriptWorkspace scripts(&controller);
    WorldReferenceService service(content);
    ContentWorldUsagesWindow usagesWindow;
    service.SetProjectExplorer(explorer);
    service.SetScriptWorkspace(&scripts);
    service.SetUsagesWindow(&usagesWindow);
    service.SetProjectRoot(project.path());
    scripts.SetReferenceHost(&service);
    scripts.SetProject(project.path(), project.path(), QStringLiteral("macos-clang-development"));

    // Used By for a catalog asset lists BOTH the World and the Luau script.
    QString message;
    REQUIRE(service.ShowContentUsages(QStringLiteral("material/copper"), message) == true);
    REQUIRE(usagesWindow.GetResultCount() == 2);
    CHECK(usagesWindow.GetUsages().WorldCount == 1);
    CHECK(usagesWindow.GetUsages().ScriptCount == 1);
    CHECK(usagesWindow.GetSummary().contains(QStringLiteral("1 World and 1 script")) == true);
    QSignalSpy scriptOpened(&service, &WorldReferenceService::ScriptOpenRequested);
    REQUIRE(usagesWindow.ActivateResult(1) == true);
    REQUIRE(scriptOpened.size() == 1);
    CHECK(scriptOpened.at(0).at(0).toString() == QStringLiteral("0000000000000102"));
    CHECK(scriptOpened.at(0).at(1).toInt() == 3);

    // Used By from the script caret on an entity reference lists scripts naming that entity.
    CodeEditor* scriptEditor = scripts.findChild<CodeEditor*>(QStringLiteral("scriptText"));
    REQUIRE(scriptEditor != nullptr);
    PlaceCaret(*scriptEditor, QStringLiteral("door/entrance"), 2);
    QAction* scriptUsedBy = scriptEditor->findChild<QAction*>(QStringLiteral("codeEditor.scriptUsedBy"));
    REQUIRE(scriptUsedBy != nullptr);
    scriptUsedBy->trigger();
    REQUIRE(usagesWindow.GetUsages().IsEntity == true);
    REQUIRE(usagesWindow.GetResultCount() == 1);
    CHECK(usagesWindow.GetSummary().contains(QStringLiteral("1 script of 1 project script")) == true);
    QPushButton* showEntity = usagesWindow.findChild<QPushButton*>(QStringLiteral("contentUsagesShowAsset"));
    REQUIRE(showEntity != nullptr);
    CHECK(showEntity->text() == QStringLiteral("Show Entity"));
    QSignalSpy fileOpened(&service, &WorldReferenceService::FileOpenRequested);
    REQUIRE(usagesWindow.ShowAsset() == true);
    REQUIRE(fileOpened.size() == 1);
    CHECK(fileOpened.at(0).at(0).toString().endsWith(QStringLiteral("main.world.json")) == true);

    // Unsaved edit in ScriptWorkspace makes the stale Used By row refuse to open.
    const QString edited =
        scriptEditor->toPlainText().replace(QStringLiteral("door/entrance"), QStringLiteral("door/other"));
    scriptEditor->selectAll();
    QTextCursor cursor = scriptEditor->textCursor();
    cursor.insertText(edited);
    REQUIRE(usagesWindow.ActivateResult(0) == false);
    CHECK(usagesWindow.GetStatus().contains(QStringLiteral("This use changed after Used By ran")) == true);
}
