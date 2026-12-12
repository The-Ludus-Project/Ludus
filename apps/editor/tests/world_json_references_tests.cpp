#include "content_scene_fixture.h"
#include "internal/builtin_world.h"
#include "internal/code_document_registry.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/content_browser.h"
#include "internal/content_world_usages.h"
#include "internal/project_explorer.h"
#include "internal/world_document.h"
#include "internal/world_json_references.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPushButton>
#include <QScopedPointer>
#include <QSignalSpy>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTreeWidget>
#include <QVector>

using namespace ludus::editor;
using namespace ludus::foundation;
using namespace ludus::editor::content_scene_fixture;

namespace
{
/// The built-in World schema as WorldWorkspace loads it for a project without its own.
[[nodiscard]] QJsonObject LoadBuiltInSchema()
{
    QByteArray bytes;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), bytes, error) == true);
    WorldDocument document;
    REQUIRE(document.LoadSchema(bytes, error) == true);
    return document.Schema();
}

[[nodiscard]] ContentRow MakeRow(const QString& id, ContentType type, const QString& label = {})
{
    ContentRow row;
    row.Id = id;
    row.Type = type;
    row.Path = QStringLiteral("assets/objects/") + id;
    row.Key = id + QStringLiteral("-key");
    row.Label = label;
    return row;
}

/// A host over a fixed catalog that records what references ask of it.
class FakeWorldHost final : public WorldReferenceHost
{
public:
    [[nodiscard]] const QVector<ContentRow>& GetCatalogRows() const override
    {
        return Rows;
    }
    [[nodiscard]] const QJsonObject& GetWorldSchema() const override
    {
        return Schema;
    }
    [[nodiscard]] QImage FindPreview(const ContentRow& row) override
    {
        PreviewRequests.append(row.Id);
        return Preview;
    }
    [[nodiscard]] bool RevealContent(const QString& id, QString& outMessage) override
    {
        static_cast<void>(outMessage);
        Revealed.append(id);
        return true;
    }
    [[nodiscard]] bool OpenSchemaAsset(const QString& id, QString& outMessage) override
    {
        outMessage = QStringLiteral("built in");
        SchemaAssets.append(id);
        return false;
    }

    QVector<ContentRow> Rows;
    QJsonObject Schema;
    QImage Preview;
    QStringList PreviewRequests;
    QStringList Revealed;
    QStringList SchemaAssets;
};

/// The reference whose value is `value`; REQUIREs exactly one.
[[nodiscard]] CodeReference FindReference(const QList<CodeReference>& references, const QString& value)
{
    QList<CodeReference> found;
    for (const CodeReference& reference : references)
    {
        if (reference.Value == value)
        {
            found.append(reference);
        }
    }
    REQUIRE(found.size() == 1);
    return found.constFirst();
}

/// The reference whose value starts right after the first `prefix` in `text`; REQUIREs one.
[[nodiscard]] CodeReference
FindReferenceAfter(const QList<CodeReference>& references, const QString& text, const QString& prefix)
{
    const int32 start = static_cast<int32>(text.indexOf(prefix) + prefix.size());
    for (const CodeReference& reference : references)
    {
        if (reference.Start == start)
        {
            return reference;
        }
    }
    FAIL("No reference after " << prefix.toStdString());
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

/// Wait until the Content browser has read its catalog.
void WaitForCatalog(ContentWorkspace& inoutWorkspace)
{
    constexpr int32 ATTEMPTS = 1000;
    constexpr int32 STEP_MILLISECONDS = 10;
    for (int32 attempt = 0; inoutWorkspace.Busy() == true && attempt < ATTEMPTS; ++attempt)
    {
        QTest::qWait(STEP_MILLISECONDS);
    }
    REQUIRE(inoutWorkspace.Busy() == false);
}

/// A Used By host over fixed results that records what the window asks of it.
class FakeUsageHost final : public QObject, public ContentWorldUsageHost
{
public:
    [[nodiscard]] ContentWorldUsages FindContentWorldUsages(const QString& id) override
    {
        Queries.append(id);
        return Next;
    }
    [[nodiscard]] bool OpenContentWorldUse(const QString& id, const ContentWorldUse& use, QString& outMessage) override
    {
        Opened.append(id + QLatin1Char('@') + use.Pointer);
        outMessage = QStringLiteral("changed");
        return CanOpen;
    }
    [[nodiscard]] bool ShowContentAsset(const QString& id, QString& outMessage) override
    {
        static_cast<void>(outMessage);
        Shown.append(id);
        return true;
    }

    ContentWorldUsages Next;
    bool CanOpen = true;
    QStringList Queries;
    QStringList Opened;
    QStringList Shown;
};

/// A World with three instances, two imports, a mapping and built-in components.
[[nodiscard]] QString MakeWorldText()
{
    return QStringLiteral(R"({"schema": "ludus.world.default.v1", "version": 1, "entities": [
  {"id": "root", "name": "Root", "components": {}, "scene": {"mesh": "mesh/quad", "material": "material/brick", "parent": ""}},
  {"id": "child", "name": "Child", "components": {"interactBehavior": {"light": "gone"}}, "scene": {"mesh": "material/gold", "material": "material/brick", "parent": "root"}},
  {"id": "self", "name": "Self", "components": {"renderable": {"mesh": "mesh.cube", "texture": "mesh.plane"}}, "scene": {"mesh": "mesh/absent", "material": "", "parent": "self"}},
  {"id": "sky", "name": "Sky", "components": {"atmosphere": {"sun": "deleted-light", "moon": ""}, "renderable": {"mesh": "mesh.nope", "texture": ""}}}
], "scene": {"imports": ["scene/main", "scene/absent"], "material_mappings": {"material/gold": "material/brick"}}})");
}
} // namespace

TEST_CASE("World references check catalog assets, entities and schema assets", "[editor][world][references]")
{
    const QString worldText = MakeWorldText();
    FakeWorldHost host;
    host.Rows = {MakeRow(QStringLiteral("mesh/quad"), ContentType::Mesh),
                 MakeRow(QStringLiteral("material/brick"), ContentType::Material, QStringLiteral("Brick wall")),
                 MakeRow(QStringLiteral("material/gold"), ContentType::Material),
                 MakeRow(QStringLiteral("texture/checker"), ContentType::Texture),
                 MakeRow(QStringLiteral("scene/main"), ContentType::Scene)};
    host.Rows[1].Dependencies = {QStringLiteral("texture/checker")};
    host.Schema = LoadBuiltInSchema();
    CodeEditor editor;
    editor.setPlainText(worldText);
    WorldJsonReferences provider(editor, host);
    const QList<CodeReference> references = provider.FindReferences(worldText);

    // Catalog references are checked by kind; the catalog row of another kind names its kind.
    CHECK(FindReference(references, QStringLiteral("mesh/quad")).Problem.isEmpty() == true);
    CHECK(WorldJsonReferences::GetKind(FindReference(references, QStringLiteral("mesh/quad"))) ==
          WorldReferenceKind::Mesh);
    CHECK(FindReference(references, QStringLiteral("material/gold")).Problem ==
          QStringLiteral("\"material/gold\" is a material, not a mesh. Choose a mesh with Ctrl+Space."));
    CHECK(FindReference(references, QStringLiteral("mesh/absent"))
              .Problem.startsWith(QStringLiteral("\"mesh/absent\" is not in the project's content catalog.")) == true);
    // An instance needs a material; an empty parent places it at the World root.
    const QString emptyMaterial = QStringLiteral("\"mesh/absent\", \"material\": \"");
    CHECK(FindReferenceAfter(references, worldText, emptyMaterial)
              .Problem.startsWith(QStringLiteral("Name a material from the content catalog.")) == true);
    CHECK(FindReferenceAfter(references, worldText, QStringLiteral("\"parent\": \"")).Problem.isEmpty() == true);
    CHECK(FindReference(references, QStringLiteral("scene/main")).Problem.isEmpty() == true);
    CHECK(FindReference(references, QStringLiteral("scene/absent")).Problem.isEmpty() == false);
    // A material mapping's value is a material reference; brick appears three times in all.
    qsizetype brickCount = 0;
    for (const CodeReference& reference : references)
    {
        brickCount += reference.Value == QStringLiteral("material/brick") ? 1 : 0;
    }
    CHECK(brickCount == 3);

    // Parents and schema `entity` fields name entities of the text; an atmosphere keeps a deleted light.
    CHECK(FindReference(references, QStringLiteral("root")).Problem.isEmpty() == true);
    CHECK(FindReference(references, QStringLiteral("self"))
              .Problem.startsWith(QStringLiteral("An entity cannot be its own parent.")) == true);
    CHECK(FindReference(references, QStringLiteral("gone")).Problem ==
          QStringLiteral("\"gone\" is not an entity in this World. Choose one with Ctrl+Space, or clear the value."));
    CHECK(FindReference(references, QStringLiteral("deleted-light")).Problem.isEmpty() == true);

    // Schema `asset` fields name declared assets of their asset_kind.
    CHECK(FindReference(references, QStringLiteral("mesh.cube")).Problem.isEmpty() == true);
    CHECK(FindReference(references, QStringLiteral("mesh.plane")).Problem ==
          QStringLiteral("\"mesh.plane\" is a mesh asset, not a texture. Choose a texture with Ctrl+Space."));
    CHECK(FindReference(references, QStringLiteral("mesh.nope"))
              .Problem.startsWith(QStringLiteral("\"mesh.nope\" is not an asset the World schema declares.")) == true);

    // Suggestions list only targets of the right kind, and never an entity as its own parent.
    CHECK(GetValues(provider.ListCandidates(FindReference(references, QStringLiteral("mesh/quad")))) ==
          QStringList{QStringLiteral("mesh/quad")});
    CHECK(GetValues(provider.ListCandidates(FindReference(references, QStringLiteral("scene/absent")))) ==
          QStringList{QStringLiteral("scene/main")});
    CHECK(GetValues(provider.ListCandidates(FindReference(references, QStringLiteral("self")))) ==
          (QStringList{QStringLiteral("root"), QStringLiteral("child"), QStringLiteral("sky")}));
    CHECK(GetValues(provider.ListCandidates(FindReference(references, QStringLiteral("mesh.cube")))) ==
          (QStringList{QStringLiteral("mesh.cube"), QStringLiteral("mesh.plane"), QStringLiteral("mesh.sphere")}));
    CHECK(provider.ListCandidates(FindReference(references, QStringLiteral("mesh.plane"))).isEmpty() == true);

    // Hover names the asset, its path and textures; a material asks the host for its thumbnail.
    const CodeReference& brick = references.at(1);
    REQUIRE(brick.Value == QStringLiteral("material/brick"));
    CHECK(provider.DescribeReference(brick) == QStringLiteral("Material \"Brick wall\"\nassets/objects/material/brick\n"
                                                              "Uses 1 texture.\nCtrl+click to show it in the Content "
                                                              "browser."));
    host.Preview = QImage(WORLD_REFERENCE_PREVIEW_SIZE, WORLD_REFERENCE_PREVIEW_SIZE, QImage::Format_ARGB32);
    CHECK(provider.GetReferencePreview(brick).isNull() == false);
    CHECK(host.PreviewRequests == QStringList{QStringLiteral("material/brick")});
    // Meshes and entities have no thumbnail.
    CHECK(provider.GetReferencePreview(FindReference(references, QStringLiteral("mesh/quad"))).isNull() == true);
    CHECK(provider.GetReferencePreview(FindReference(references, QStringLiteral("root"))).isNull() == true);
    CHECK(provider.DescribeReference(FindReference(references, QStringLiteral("root"))) ==
          QStringLiteral("Entity \"Root\"\nCtrl+click to go to it."));
    CHECK(provider.DescribeReference(FindReference(references, QStringLiteral("mesh.cube"))) ==
          QStringLiteral("Cube mesh: a mesh the World schema declares."));

    // Opening reveals a catalog asset, goes to an entity's ID, and asks for a schema asset.
    QString message;
    CHECK(provider.OpenReference(brick, message) == true);
    CHECK(host.Revealed == QStringList{QStringLiteral("material/brick")});
    CHECK(provider.OpenReference(FindReference(references, QStringLiteral("root")), message) == true);
    CHECK(editor.textCursor().position() == worldText.indexOf(QStringLiteral("\"root\"")) + 1);
    CHECK(provider.OpenReference(FindReference(references, QStringLiteral("mesh.cube")), message) == false);
    CHECK(host.SchemaAssets == QStringList{QStringLiteral("mesh.cube")});
    CHECK(message == QStringLiteral("built in"));
}

TEST_CASE("World references read an imported mesh slot in either saved record", "[editor][world][references]")
{
    WorldReferenceKind kind = WorldReferenceKind::Asset;
    const QString mesh = QStringLiteral("mesh/00000000-0000-4000-8000-000000000001");
    const QString material = QStringLiteral("material/00000000-0000-4000-8000-000000000001");
    CHECK(FindWorldCatalogReferenceKind(u"/entities/0/scene/mesh", mesh, kind) == true);
    CHECK(kind == WorldReferenceKind::Mesh);
    kind = WorldReferenceKind::Asset;
    CHECK(FindWorldCatalogReferenceKind(u"/entities/0/components/renderable/mesh", mesh, kind) == true);
    CHECK(kind == WorldReferenceKind::Mesh);
    CHECK(FindWorldCatalogReferenceKind(u"/entities/0/components/renderable/material", material, kind) == true);
    CHECK(kind == WorldReferenceKind::Material);
    kind = WorldReferenceKind::Asset;
    CHECK(FindWorldCatalogReferenceKind(u"/entities/0/components/renderable/project_brdf/material", material, kind) ==
          true);
    CHECK(kind == WorldReferenceKind::Material);
    // A World asset in the same property is a schema asset, not a catalog mesh.
    kind = WorldReferenceKind::Asset;
    CHECK(FindWorldCatalogReferenceKind(u"/entities/0/components/renderable/mesh", u"mesh.cube", kind) == false);
    CHECK(kind == WorldReferenceKind::Asset);
}

TEST_CASE("World references wait for the catalog and follow the World's schema", "[editor][world][references]")
{
    const QString worldText = MakeWorldText();
    FakeWorldHost host;
    host.Schema = LoadBuiltInSchema();
    CodeEditor editor;
    WorldJsonReferences provider(editor, host);

    // Before the catalog lists scene assets, catalog IDs are not checked; an empty one still is.
    const QList<CodeReference> unchecked = provider.FindReferences(worldText);
    const CodeReference quad = FindReference(unchecked, QStringLiteral("mesh/quad"));
    CHECK(quad.Problem.isEmpty() == true);
    CHECK(FindReference(unchecked, QStringLiteral("mesh/absent")).Problem.isEmpty() == true);
    CHECK(FindReferenceAfter(unchecked, worldText, QStringLiteral("\"mesh/absent\", \"material\": \""))
              .Problem.isEmpty() == false);
    CHECK(provider.DescribeReference(quad).startsWith(QStringLiteral("The content catalog lists no scene assets")) ==
          true);
    QString message;
    CHECK(provider.OpenReference(quad, message) == false);
    CHECK(message.startsWith(QStringLiteral("The content catalog has no \"mesh/quad\"")) == true);
    CHECK(host.Revealed.isEmpty() == true);

    // A World that names another schema has no component references.
    QString other = worldText;
    other.replace(QStringLiteral("ludus.world.default.v1"), QStringLiteral("game.world.v3"));
    const QList<CodeReference> foreign = provider.FindReferences(other);
    for (const CodeReference& reference : foreign)
    {
        CHECK(reference.Value != QStringLiteral("mesh.cube"));
        CHECK(reference.Value != QStringLiteral("gone"));
    }
    // Scene parents remain: they belong to the World format, not the schema.
    CHECK(FindReference(foreign, QStringLiteral("self")).Problem.isEmpty() == false);
    CHECK(IsWorldReferenceDocument(QStringLiteral("levels/a.world.json")) == true);
    CHECK(IsWorldReferenceDocument(QStringLiteral("graphs/main.lurender.json")) == false);
}

TEST_CASE("A World code tab checks references against the Content browser and reveals them",
          "[editor][world][references]")
{
    QTemporaryDir root;
    WriteSceneProject(root.path());
    ContentWorkspace workspace;
    workspace.SetProject(QDir(root.path()).filePath(QStringLiteral("content")), 1, root.path());
    WaitForCatalog(workspace);
    // A project schema makes its declared assets openable.
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(QDir(root.path()).mkpath(QStringLiteral("authoring")) == true);
    const QString schemaPath = QDir(root.path()).filePath(QStringLiteral("authoring/world.schema.json"));
    WriteFixtureBytes(schemaPath, schema);
    WorldReferenceService service(workspace);
    service.SetProjectRoot(root.path());
    CHECK(service.GetSchemaProblem().isEmpty() == true);

    const QString worldPath = QDir(root.path()).filePath(QStringLiteral("level.world.json"));
    const QByteArray world =
        R"({"schema": "ludus.world.default.v1", "version": 1, "entities": [)"
        R"({"id": "a", "name": "A", "components": {}, "scene": {"mesh": "mesh/quad", "material": "material/brick", )"
        R"("parent": ""}}, {"id": "b", "name": "B", "components": {}, "scene": {"mesh": "mesh/gone", )"
        R"("material": "material/gold", "parent": "a"}}]})";
    WriteFixtureBytes(worldPath, world);
    CodeEditorArea area;
    area.GetRegistry().SetProjectEpoch(1);
    QObject::connect(&area, &CodeEditorArea::FileTabOpened, &service, [&service](CodeDocumentTab* tab) {
        service.Attach(*tab);
    });
    REQUIRE(area.OpenFile(worldPath, false) == true);
    REQUIRE(area.GetActiveTabOrNull() != nullptr);
    CodeEditor& editor = area.GetActiveTabOrNull()->GetEditor();
    area.resize(800, 400);
    area.show();
    // Only the mesh missing from the catalog is underlined.
    REQUIRE(editor.GetAnalysisDiagnosticCount() == 1);
    CHECK(editor.GetAnalysisDiagnostic(0).Message.startsWith(
              QStringLiteral("\"mesh/gone\" is not in the project's content catalog.")) == true);

    // The material's hover gains its thumbnail once the cache has drawn it.
    const QString text = editor.toPlainText();
    const int32 brick = static_cast<int32>(text.indexOf(QStringLiteral("material/brick"))) + 2;
    Q_EMIT editor.ReferenceHoverRequested(brick);
    CHECK(editor.GetHoverText().startsWith(QStringLiteral("Material \"Brick wall\"")) == true);
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetHoverPreview().isNull() == false; }));
    CHECK(editor.GetHoverPreview().deviceIndependentSize().toSize() ==
          QSize(WORLD_REFERENCE_PREVIEW_SIZE, WORLD_REFERENCE_PREVIEW_SIZE));

    // Ctrl+click selects the material in the browser, clearing a search that hid it.
    QLineEdit* search = workspace.findChild<QLineEdit*>(QStringLiteral("contentSearch"));
    REQUIRE(search != nullptr);
    search->setText(QStringLiteral("glass"));
    QSignalSpy revealed(&service, &WorldReferenceService::ContentRevealed);
    Q_EMIT editor.ReferenceActivated(brick);
    CHECK(revealed.size() == 1);
    CHECK(search->text().isEmpty() == true);
    CHECK(workspace.SelectedId() == QStringLiteral("material/brick"));
    CHECK(workspace.RevealResource(QStringLiteral("material/none")) == false);

    // A declared asset opens at its line in the project schema; the built-in schema has no file.
    QSignalSpy opened(&service, &WorldReferenceService::FileOpenRequested);
    QString message;
    REQUIRE(service.OpenSchemaAsset(QStringLiteral("mesh.sphere"), message) == true);
    REQUIRE(opened.size() == 1);
    CHECK(opened.at(0).at(0).toString() == schemaPath);
    const QList<QByteArray> lines = schema.split('\n');
    const int32 line = opened.at(0).at(1).toInt();
    REQUIRE(line >= 1);
    REQUIRE(line <= lines.size());
    CHECK(lines.at(line - 1).contains("\"mesh.sphere\"") == true);
    CHECK(service.OpenSchemaAsset(QStringLiteral("mesh.none"), message) == false);
    REQUIRE(QFile::remove(schemaPath) == true);
    service.SetProjectRoot(QString());
    CHECK(service.OpenSchemaAsset(QStringLiteral("mesh.sphere"), message) == false);
    CHECK(message.contains(QStringLiteral("built-in World schema")) == true);
    workspace.Shutdown();
}

TEST_CASE("Used By finds the Worlds, entities and fields that name a catalog asset", "[editor][world][used-by]")
{
    const QString worldText = MakeWorldText();
    const QString worldPath = QStringLiteral("/project/levels/a.world.json");
    const QString worldName = QStringLiteral("levels/a.world.json");
    const ContentWorldFile world{ .Path = worldPath, .Name = worldName };
    const QList<ContentWorldUse> brick = FindContentWorldUses(QStringLiteral("material/brick"), world, worldText);
    REQUIRE(brick.size() == 3);
    CHECK(brick.at(0).EntityId == QStringLiteral("root"));
    CHECK(brick.at(0).EntityName == QStringLiteral("Root"));
    CHECK(brick.at(0).Field == QStringLiteral("scene/material"));
    CHECK(brick.at(0).Pointer == QStringLiteral("/entities/0/scene/material"));
    CHECK(brick.at(0).World == worldPath);
    CHECK(brick.at(0).WorldName == worldName);
    CHECK(brick.at(1).EntityId == QStringLiteral("child"));
    // A World-level mapping has no entity; its key's escaped slash reads as written.
    CHECK(brick.at(2).EntityId.isEmpty() == true);
    CHECK(brick.at(2).Field == QStringLiteral("scene/material_mappings/material/gold"));
    // Line and column locate the value's first character.
    for (const ContentWorldUse& use : brick)
    {
        const QStringList lines = worldText.split(QLatin1Char('\n'));
        REQUIRE(use.Line >= 1);
        REQUIRE(use.Line <= lines.size());
        CHECK(lines.at(use.Line - 1).mid(use.Column - 1).startsWith(QStringLiteral("material/brick\"")) == true);
        CHECK(worldText.mid(use.Offset).startsWith(QStringLiteral("material/brick\"")) == true);
    }
    // A material named where a mesh belongs is still a use; scene imports are uses; component
    // asset fields name schema assets, not catalog assets, and entity IDs are not uses.
    const QList<ContentWorldUse> gold = FindContentWorldUses(QStringLiteral("material/gold"), world, worldText);
    REQUIRE(gold.size() == 1);
    CHECK(gold.at(0).Field == QStringLiteral("scene/mesh"));
    CHECK(FindContentWorldUses(QStringLiteral("scene/main"), world, worldText).size() == 1);
    CHECK(FindContentWorldUses(QStringLiteral("mesh.cube"), world, worldText).isEmpty() == true);
    CHECK(FindContentWorldUses(QStringLiteral("root"), world, worldText).isEmpty() == true);
    CHECK(FindContentWorldUses(QString(), world, worldText).isEmpty() == true);

    // An entity's use follows the entity when the entities are reordered.
    QString reordered = worldText;
    reordered.replace(QStringLiteral("{\"id\": \"root\""),
                      QStringLiteral("{\"id\": \"zero\", \"name\": \"Zero\"}, {\"id\": \"root\""));
    const QList<ContentWorldUse> moved = FindContentWorldUses(QStringLiteral("material/brick"), world, reordered);
    const ContentWorldUse* rootOrNull = FindSameContentWorldUseOrNull(moved, brick.at(0));
    REQUIRE(rootOrNull != nullptr);
    CHECK(rootOrNull->Pointer == QStringLiteral("/entities/1/scene/material"));
    CHECK(FindSameContentWorldUseOrNull(moved, brick.at(2)) != nullptr);
    // A use whose field now names another asset is gone; so is a use in another World.
    QString changed = worldText;
    changed.replace(QStringLiteral("\"material\": \"material/brick\", \"parent\": \"root\""),
                    QStringLiteral("\"material\": \"material/gold\", \"parent\": \"root\""));
    const QList<ContentWorldUse> remaining = FindContentWorldUses(QStringLiteral("material/brick"), world, changed);
    CHECK(remaining.size() == 2);
    CHECK(FindSameContentWorldUseOrNull(remaining, brick.at(1)) == nullptr);
    ContentWorldUse elsewhere = brick.at(0);
    elsewhere.World = QStringLiteral("/project/b.world.json");
    CHECK(FindSameContentWorldUseOrNull(brick, elsewhere) == nullptr);
}

TEST_CASE("The Used By window groups World uses and reports what cannot open", "[editor][world][used-by]")
{
    ContentWorldUsagesWindow window;
    CHECK(window.FindAgain() == false);
    CHECK(window.GetStatus().startsWith(QStringLiteral("The project of this result has closed.")) == true);
    const QString worldText = MakeWorldText();
    ContentWorldUsages usages;
    usages.Id = QStringLiteral("material/brick");
    usages.Description = QStringLiteral("material \"Brick wall\"");
    usages.Uses =
        FindContentWorldUses(usages.Id,
                             { .Path = QStringLiteral("/p/a.world.json"), .Name = QStringLiteral("a.world.json") },
                             worldText);
    usages.Uses.append(
        FindContentWorldUses(usages.Id,
                             { .Path = QStringLiteral("/p/b.world.json"), .Name = QStringLiteral("b.world.json") },
                             worldText)
            .constFirst());
    usages.WorldCount = 3;
    usages.Problems = {QStringLiteral("c.world.json cannot be read.")};
    QScopedPointer<FakeUsageHost> hostOrNull(new FakeUsageHost);
    QSignalSpy shown(&window, &ContentWorldUsagesWindow::ResultsShown);
    window.Show(*hostOrNull, *hostOrNull, usages);
    CHECK(shown.size() == 1);
    CHECK(window.GetResultCount() == 4);
    CHECK(window.GetSummary() == QStringLiteral("4 uses of material \"Brick wall\" in 2 Worlds of 3 project Worlds"));
    CHECK(window.GetStatus() == QStringLiteral("c.world.json cannot be read."));
    QTreeWidget* results = window.findChild<QTreeWidget*>(QStringLiteral("contentUsagesResults"));
    REQUIRE(results != nullptr);
    REQUIRE(results->topLevelItemCount() == 2);
    CHECK(results->topLevelItem(0)->text(0) == QStringLiteral("a.world.json"));
    CHECK(results->topLevelItem(0)->childCount() == 3);
    CHECK(results->topLevelItem(0)->child(0)->text(0).startsWith(
              QStringLiteral("Root (root) · scene/material · line ")) == true);
    CHECK(results->topLevelItem(0)->child(2)->text(0).startsWith(
              QStringLiteral("scene/material_mappings/material/gold · line ")) == true);

    // Rows open through the host; a refusal stays in the window with the host's reason.
    CHECK(window.ActivateResult(0) == true);
    CHECK(hostOrNull->Opened == QStringList{QStringLiteral("material/brick@/entities/0/scene/material")});
    hostOrNull->CanOpen = false;
    CHECK(window.ActivateResult(1) == false);
    CHECK(window.GetStatus() == QStringLiteral("changed"));
    CHECK(window.ActivateResult(4) == false);
    CHECK(window.ShowAsset() == true);
    CHECK(hostOrNull->Shown == QStringList{QStringLiteral("material/brick")});
    CHECK(window.GetStatus().isEmpty() == true);

    // Find Again repeats the query; an empty result says how many Worlds were searched.
    hostOrNull->Next.Id = usages.Id;
    hostOrNull->Next.Description = usages.Description;
    hostOrNull->Next.WorldCount = 1;
    CHECK(window.FindAgain() == true);
    CHECK(hostOrNull->Queries == QStringList{QStringLiteral("material/brick")});
    CHECK(window.GetSummary() == QStringLiteral("No World uses material \"Brick wall\" (1 project World searched)."));
    hostOrNull->Next.IsTruncated = true;
    CHECK(window.FindAgain() == true);
    CHECK(window.GetStatus().startsWith(QStringLiteral("Only the first 2048 uses are listed.")) == true);

    // Once the host is gone, the window says so instead of following a dangling host.
    hostOrNull.reset();
    CHECK(window.FindAgain() == false);
    CHECK(window.ShowAsset() == false);
    CHECK(window.GetStatus().startsWith(QStringLiteral("The project of this result has closed.")) == true);
}

TEST_CASE("Find World users and a World tab's Used By list the project Worlds that use an asset",
          "[editor][world][used-by]")
{
    QTemporaryDir root;
    WriteSceneProject(root.path());
    ContentWorkspace workspace;
    workspace.SetProject(QDir(root.path()).filePath(QStringLiteral("content")), 1, root.path());
    WaitForCatalog(workspace);
    const QDir project(root.path());
    REQUIRE(project.mkpath(QStringLiteral("levels")) == true);
    const QString first = project.filePath(QStringLiteral("first.world.json"));
    const QString second = project.filePath(QStringLiteral("levels/second.world.json"));
    const QString unused = project.filePath(QStringLiteral("levels/unused.world.json"));
    WriteFixtureBytes(first,
                      R"({"schema": "ludus.world.default.v1", "version": 1, "entities": [)"
                      "\n"
                      R"({"id": "a", "name": "A", "components": {}, "scene": {"mesh": "mesh/quad", )"
                      R"("material": "material/brick", "parent": ""}}]})");
    WriteFixtureBytes(second,
                      R"({"schema": "ludus.world.default.v1", "version": 1, "entities": [)"
                      "\n"
                      R"({"id": "b", "name": "B", "components": {}, "scene": {"mesh": "mesh/quad", )"
                      R"("material": "material/brick", "parent": ""}},)"
                      "\n"
                      R"({"id": "c", "name": "C", "components": {}, "scene": {"mesh": "mesh/quad", )"
                      R"("material": "material/gold", "parent": ""}}]})");
    WriteFixtureBytes(unused, R"({"schema": "ludus.world.default.v1", "version": 1, "entities": []})");
    ProjectExplorer explorer;
    explorer.SetProject(root.path(), QStringLiteral("Scene"));
    WorldReferenceService service(workspace);
    service.SetProjectRoot(root.path());
    ContentWorldUsagesWindow window;

    // Without a window, Used By says what it needs.
    QString message;
    CHECK(service.ShowContentUsages(QStringLiteral("material/brick"), message) == false);
    service.SetUsagesWindow(&window);
    service.SetProjectExplorer(explorer);

    // Find World users is offered for a selected mesh, material or scene, not a texture.
    QPushButton* findWorldUsers = workspace.findChild<QPushButton*>(QStringLiteral("contentFindWorldUsers"));
    REQUIRE(findWorldUsers != nullptr);
    REQUIRE(workspace.RevealResource(QStringLiteral("texture/checker")) == true);
    CHECK(findWorldUsers->isEnabled() == false);
    REQUIRE(workspace.RevealResource(QStringLiteral("material/brick")) == true);
    REQUIRE(findWorldUsers->isEnabled() == true);
    QObject::connect(&workspace, &ContentWorkspace::WorldUsersRequested, &service, [&service](const QString& id) {
        QString ignored;
        static_cast<void>(service.ShowContentUsages(id, ignored));
    });
    QSignalSpy shown(&window, &ContentWorldUsagesWindow::ResultsShown);
    findWorldUsers->click();
    REQUIRE(shown.size() == 1);
    REQUIRE(window.GetResultCount() == 2);
    CHECK(window.GetUsages().WorldCount == 3);
    CHECK(window.GetUsages().Description == QStringLiteral("material \"Brick wall\""));
    CHECK(window.GetUsages().Uses.at(0).WorldName == QStringLiteral("first.world.json"));
    CHECK(window.GetUsages().Uses.at(1).WorldName == QStringLiteral("levels/second.world.json"));
    CHECK(window.GetUsages().Uses.at(1).EntityId == QStringLiteral("b"));

    // Activating a row opens the World as text at the value.
    QSignalSpy opened(&service, &WorldReferenceService::FileOpenRequested);
    REQUIRE(window.ActivateResult(1) == true);
    REQUIRE(opened.size() == 1);
    CHECK(QFileInfo(opened.at(0).at(0).toString()).canonicalFilePath() == QFileInfo(second).canonicalFilePath());
    CHECK(opened.at(0).at(1).toInt() == 2);
    const int32 column = opened.at(0).at(2).toInt();
    CHECK(QStringLiteral(R"({"id": "b", "name": "B", "components": {}, "scene": {"mesh": "mesh/quad", )"
                         R"("material": "material/brick", "parent": ""}},)")
              .mid(column - 1)
              .startsWith(QStringLiteral("material/brick")) == true);

    // An open World tab's unsaved text is what Used By reads: its edit moves B to gold.
    CodeEditorArea area;
    area.GetRegistry().SetProjectEpoch(1);
    QObject::connect(&area, &CodeEditorArea::FileTabOpened, &service, [&service](CodeDocumentTab* tab) {
        service.Attach(*tab);
    });
    REQUIRE(area.OpenFile(second, false) == true);
    CodeDocumentTab* tabOrNull = area.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    CodeEditor& editor = tabOrNull->GetEditor();
    const QString text = editor.toPlainText();
    const int32 brickOfB = static_cast<int32>(text.indexOf(QStringLiteral("material/brick")));
    QTextCursor cursor(editor.document());
    cursor.setPosition(brickOfB + static_cast<int32>(QStringLiteral("material/").size()));
    cursor.setPosition(brickOfB + static_cast<int32>(QStringLiteral("material/brick").size()), QTextCursor::KeepAnchor);
    cursor.insertText(QStringLiteral("gold"));
    REQUIRE(window.ActivateResult(1) == false);
    CHECK(window.GetStatus().startsWith(QStringLiteral("This use changed after Used By ran: scene/material in "
                                                       "levels/second.world.json no longer names")) == true);
    CHECK(window.FindAgain() == true);
    CHECK(window.GetResultCount() == 1);

    // Used By in the World tab runs from the catalog reference at the caret.
    QAction* usedBy = editor.findChild<QAction*>(QStringLiteral("codeEditor.worldUsedBy"));
    REQUIRE(usedBy != nullptr);
    const int32 goldOfC = static_cast<int32>(editor.toPlainText().lastIndexOf(QStringLiteral("material/gold")));
    cursor.setPosition(goldOfC + 2);
    editor.setTextCursor(cursor);
    usedBy->trigger();
    REQUIRE(shown.size() == 2);
    CHECK(window.GetUsages().Id == QStringLiteral("material/gold"));
    CHECK(window.GetResultCount() == 2);
    // Elsewhere it explains where to place the caret.
    cursor.setPosition(1);
    editor.setTextCursor(cursor);
    usedBy->trigger();
    CHECK(shown.size() == 2);
    const QLabel* banner = tabOrNull->findChild<QLabel*>(QStringLiteral("codeConflictMessage"));
    REQUIRE(banner != nullptr);
    CHECK(banner->text().startsWith(QStringLiteral("Used By lists the Worlds that use a catalog asset.")) == true);

    // Show Asset selects the asset in the Content browser.
    QSignalSpy revealed(&service, &WorldReferenceService::ContentRevealed);
    CHECK(window.ShowAsset() == true);
    CHECK(revealed.size() == 1);
    CHECK(workspace.SelectedId() == QStringLiteral("material/gold"));

    // A World that cannot be read is named with its repair; the others are still searched.
    REQUIRE(QFile::remove(first) == true);
    CHECK(window.FindAgain() == true);
    CHECK(window.GetStatus().startsWith(QStringLiteral("first.world.json cannot be read")) == true);
    CHECK(window.GetResultCount() == 2);
    workspace.Shutdown();
}
