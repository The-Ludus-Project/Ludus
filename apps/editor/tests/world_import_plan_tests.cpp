// World components and stable entities from authored glTF node metadata
// (docs/development/best-effort-scene-import.md#declare-world-components-in-the-source): the preview, the import as one
// undoable edit, Explore as Player on a declared floor, reimport precedence and invalid metadata.

#include "internal/builtin_world.h"
#include "internal/level_workspace.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/world_document.h"
#include "internal/world_import_plan.h"
#include "internal/world_renderable.h"
#include "internal/world_visibility.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/rhi/rhi.h>

#include <QAction>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <functional>

using namespace ludus::editor;
using namespace ludus;

namespace
{
constexpr int TIMEOUT_MILLISECONDS = 30000;

/// Name and `extras` members of one node; each node places the same 20 m square, two metres above the last.
struct SourceNode final
{
    QString Name;
    QByteArray Extras;
};

void WriteSource(const QString& path, const QList<SourceNode>& nodes)
{
    constexpr foundation::float32 POSITIONS[] = {-10, 0, -10, -10, 0, 10, 10, 0, 10, 10, 0, -10};
    constexpr foundation::uint16 INDICES[] = {0, 1, 2, 0, 2, 3};
    QByteArray buffer(static_cast<qsizetype>(sizeof(POSITIONS) + sizeof(INDICES)), '\0');
    std::memcpy(buffer.data(), POSITIONS, sizeof(POSITIONS));
    std::memcpy(buffer.data() + sizeof(POSITIONS), INDICES, sizeof(INDICES));
    QByteArray roots;
    QByteArray text;
    for (qsizetype i = 0; i < nodes.size(); ++i)
    {
        const QByteArray separator = i == 0 ? "" : ",";
        roots += separator + QByteArray::number(i);
        text += separator + "{\"mesh\":0,\"name\":\"" + nodes[i].Name.toUtf8() + "\",\"translation\":[0," +
                QByteArray::number(i * 2) + ",0]";
        text += (nodes[i].Extras.isEmpty() == true ? QByteArray() : ",\"extras\":{" + nodes[i].Extras + "}") + "}";
    }
    REQUIRE(QDir().mkpath(QFileInfo(path).path()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    file.write(R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[)" + roots + R"(]}],"nodes":[)" + text +
               R"(],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],)"
               R"("materials":[{"name":"Stone"}],"buffers":[{"byteLength":60,)"
               R"("uri":"data:application/octet-stream;base64,)" +
               buffer.toBase64() +
               R"("}],"bufferViews":[{"buffer":0,"byteLength":48},{"buffer":0,"byteOffset":48,"byteLength":12}],)"
               R"("accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3"},)"
               R"({"bufferView":1,"componentType":5123,"count":6,"type":"SCALAR"}]})");
}

/// A World workspace with hidden Properties, driven through the World menu and preview panel.
struct ImportWorld final
{
    QTemporaryDir Directory;
    QString Root = QFileInfo(Directory.path()).canonicalFilePath();
    QString Source = QDir(Root).filePath(QStringLiteral("external/level.gltf"));
    QString Path = QDir(Root).filePath(QStringLiteral("main.world.json"));
    WorldWorkspace Workspace;
    QPushButton* CancelOrNull = nullptr;
    /// Last message the World reported.
    QString Status;

    ImportWorld() : Workspace(makeTools(), nullptr)
    {
        Workspace.SetProject(Root, 1);
        Workspace.resize(1100, 760);
        Workspace.show();
        REQUIRE(Workspace.Create(Path) == true);
        QWidget* propertiesOrNull = Workspace.findChild<QWidget*>(QStringLiteral("worldProperties"));
        REQUIRE(propertiesOrNull != nullptr);
        propertiesOrNull->hide();
        CancelOrNull = Workspace.findChild<QPushButton*>(QStringLiteral("worldCancelScene"));
        REQUIRE(CancelOrNull != nullptr);
        QObject::connect(&Workspace, &WorldWorkspace::StatusMessage, [this](const QString& message) {
            Status = message;
        });
    }
    [[nodiscard]] QPlainTextEdit& GetPreview() const
    {
        QPlainTextEdit* previewOrNull = Workspace.findChild<QPlainTextEdit*>(QStringLiteral("worldImportPreview"));
        REQUIRE(previewOrNull != nullptr);
        return *previewOrNull;
    }
    /// Choose Reimport for the only import, or preview the source when the World has none; returns the preview text.
    [[nodiscard]] QString Preview()
    {
        if (Workspace.Document().Draft().contains(QStringLiteral("scene")) == false)
        {
            REQUIRE(Workspace.PreviewImportScene(Source) == true);
        }
        else
        {
            QMenu* menuOrNull = Workspace.findChild<QMenu*>(QStringLiteral("worldReimportSceneMenu"));
            REQUIRE(menuOrNull != nullptr);
            Q_EMIT menuOrNull->aboutToShow();
            REQUIRE(menuOrNull->actions().size() == 1);
            menuOrNull->actions().front()->trigger();
        }
        REQUIRE(QTest::qWaitFor([this]() { return GetPreview().isHidden() == false; }, TIMEOUT_MILLISECONDS) == true);
        return GetPreview().toPlainText();
    }
    void Confirm()
    {
        REQUIRE(Workspace.ConfirmImportPreview() == true);
        Wait();
    }
    void Wait()
    {
        REQUIRE(QTest::qWaitFor([this]() { return CancelOrNull->isHidden() == true && Workspace.CanSave() == true; },
                                TIMEOUT_MILLISECONDS) == true);
    }
    /// Save the World, change the document as an author would, and open the result.
    void Edit(const std::function<void(WorldDocument&)>& change)
    {
        const bool isSaved = Workspace.Save();
        INFO(Status.toStdString());
        REQUIRE(isSaved == true);
        REQUIRE(QTest::qWaitFor([this]() { return Workspace.Dirty() == false && Workspace.CanSave() == true; },
                                TIMEOUT_MILLISECONDS) == true);
        WorldDocument document = Workspace.Document();
        change(document);
        QFile file(Path);
        REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        file.write(document.Encode());
        file.close();
        REQUIRE(Workspace.Open(Path) == true);
        Wait();
        REQUIRE(Workspace.Document().Encode() == document.Encode());
    }
    /// The only entity with this name.
    [[nodiscard]] QJsonObject Find(const QString& name) const
    {
        QJsonObject found;
        for (const QJsonValue value : Workspace.Document().Draft().value(QStringLiteral("entities")).toArray())
        {
            if (value.toObject().value(QStringLiteral("name")).toString() == name)
            {
                CHECK(found.isEmpty() == true);
                found = value.toObject();
            }
        }
        return found;
    }
    [[nodiscard]] QStringList GetComponents(const QString& name) const
    {
        QStringList components = Find(name).value(QStringLiteral("components")).toObject().keys();
        components.removeAll(QStringLiteral("transform"));
        components.removeAll(GetWorldRenderableComponentId());
        return components;
    }

private:
    [[nodiscard]] static ToolingPaths makeTools()
    {
        ToolingPaths tools;
        tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
        return tools;
    }
};

/// Import a floor that declares Static Collider and select a First Person Player that stands on it; returns its key.
QString PrepareDeclaredFloor(ImportWorld& inoutWorld)
{
    WriteSource(inoutWorld.Source, {{QStringLiteral("Floor"), R"("ludus_static_collider":true)"}});
    CHECK(inoutWorld.Preview().contains(QStringLiteral("  Floor: add Static Collider")) == true);
    inoutWorld.Confirm();
    QAction* createOrNull = inoutWorld.Workspace.findChild<QAction*>(QStringLiteral("worldCreateFirstPersonPlayer"));
    REQUIRE(createOrNull != nullptr);
    createOrNull->trigger();
    inoutWorld.Wait();
    QString player;
    inoutWorld.Edit([&player](WorldDocument& inoutDocument) {
        for (const QJsonValue value : inoutDocument.Draft().value(QStringLiteral("entities")).toArray())
        {
            const QString id = inoutDocument.GetEntityKey(value.toObject());
            player = HasWorldFirstPersonPlayer(inoutDocument, id) == true ? id : player;
        }
        const QJsonObject entity = inoutDocument.Entity(player);
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
        transform.insert(QStringLiteral("x"), 0);
        transform.insert(QStringLiteral("y"), 2);
        transform.insert(QStringLiteral("z"), 0);
        components.insert(QStringLiteral("transform"), transform);
        QString error;
        REQUIRE(inoutDocument.Edit(player, components, entity.value(QStringLiteral("name")).toString(), error) == true);
    });
    REQUIRE(inoutWorld.Workspace.SelectEntity(player) == true);
    return player;
}

/// Walk one second to the player's right and check that the floor holds the player up.
void CheckWalk(RenderPreview& inoutPreview)
{
    constexpr foundation::float32 STEP_SECONDS = 0.1F;
    constexpr foundation::float32 SPEED_METRES_PER_SECOND = 3;
    constexpr int STEPS = 10;
    const foundation::math::Vector3d startWorld = inoutPreview.GetVisibleCameraSample().Pose.Position;
    for (int i = 0; i < STEPS; ++i)
    {
        inoutPreview.AdvanceFirstPerson({1, 0, 0}, STEP_SECONDS, SPEED_METRES_PER_SECOND, false);
    }
    const foundation::math::Vector3d eyeWorld = inoutPreview.GetVisibleCameraSample().Pose.Position;
    CHECK(foundation::math::Abs(eyeWorld.X - startWorld.X) > 2);
    // Without the floor, one second of fall is metres below it.
    CHECK(eyeWorld.Y > 1);
    CHECK(eyeWorld.Y < 2);
}
} // namespace

TEST_CASE("A glTF import previews and adds authored components as one undoable edit", "[editor][import][metadata]")
{
    ImportWorld world;
    WriteSource(world.Source,
                {{QStringLiteral("Floor"), R"("ludus_static_collider":true)"},
                 {QStringLiteral("Tower"), R"("ludus_static_collider":false,"ludus_always_loaded":1)"},
                 {QStringLiteral("Trim"), {}}});
    const QByteArray before = world.Workspace.Document().Encode();
    const QString preview = world.Preview();
    INFO(preview.toStdString());
    CHECK(preview.contains(QStringLiteral("Entities: 3 added, 0 updated in place, 0 no longer in the source")) == true);
    CHECK(preview.contains(QStringLiteral("  Floor: add Static Collider\n")) == true);
    CHECK(preview.contains(QStringLiteral("  Tower: add Always Loaded\n")) == true);
    CHECK(world.Workspace.Document().Encode() == before);

    world.Confirm();
    CHECK(world.GetComponents(QStringLiteral("Floor")) == QStringList{GetStaticColliderComponentId()});
    CHECK(world.GetComponents(QStringLiteral("Tower")) == QStringList{GetAlwaysLoadedComponentId()});
    const QByteArray imported = world.Workspace.Document().Encode();

    world.Workspace.Undo();
    CHECK(world.Workspace.Document().Encode() == before);
    world.Workspace.Redo();
    CHECK(world.Workspace.Document().Encode() == imported);
}

TEST_CASE("A player walks on a floor whose glTF node declares Static Collider",
          "[editor][import][metadata][first-person]")
{
    ImportWorld world;
    const QString player = PrepareDeclaredFloor(world);
    gameplay::camera::CameraSample spawn;
    foundation::float32 speed = 0;
    QString error;
    REQUIRE(ReadWorldFirstPersonPlayer(world.Workspace.Document(), player, spawn, speed, error) == true);
    RenderPreview& preview = world.Workspace.GetRenderPreview();
    const bool isStarted = preview.BeginFirstPerson(spawn, error);
    INFO(error.toStdString());
    REQUIRE(isStarted == true);
    CheckWalk(preview);
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
TEST_CASE("Explore as Player starts on a floor whose glTF node declares Static Collider",
          "[editor][import][metadata][first-person][viewport][offscreen][gpu]")
{
    const QByteArray previous = qgetenv("LUDUS_EDITOR_VIEWPORT");
    qputenv("LUDUS_EDITOR_VIEWPORT", QByteArrayLiteral("offscreen"));
    graphics::rhi::Shutdown();
    struct Guard final
    {
        QByteArray Previous;
        ~Guard()
        {
            graphics::rhi::Shutdown();
            if (Previous.isEmpty() == true)
            {
                qunsetenv("LUDUS_EDITOR_VIEWPORT");
            }
            else
            {
                qputenv("LUDUS_EDITOR_VIEWPORT", Previous);
            }
        }
    } guard{previous};
    ImportWorld world;
    REQUIRE(PrepareDeclaredFloor(world).isEmpty() == false);
    RenderPreview& preview = world.Workspace.GetRenderPreview();
    if (preview.HasDevice() == false)
    {
        SKIP("[capability-unavailable:portable-raster] No GPU adapter on this host");
    }
    QPushButton* exploreOrNull = world.Workspace.findChild<QPushButton*>(QStringLiteral("worldExploreFirstPerson"));
    REQUIRE(exploreOrNull != nullptr);
    REQUIRE(exploreOrNull->isEnabled() == true);
    exploreOrNull->click();
    INFO(world.Status.toStdString());
    REQUIRE(preview.IsExploringFirstPerson() == true);
    CheckWalk(preview);
    world.Workspace.StopPreview();
}
#endif

TEST_CASE("A glTF reimport keeps World edits and entity IDs, and previews what it changes",
          "[editor][import][metadata][reimport]")
{
    ImportWorld world;
    WriteSource(world.Source,
                {{QStringLiteral("Floor"), R"("ludus_static_collider":true)"},
                 {QStringLiteral("Wall"), R"("ludus_static_collider":true)"},
                 {QStringLiteral("Lamp"), R"("ludus_always_loaded":true)"},
                 {QStringLiteral("Attic"), R"("ludus_static_collider":false)"}});
    CHECK(world.Preview().contains(QStringLiteral("4 added")) == true);
    world.Confirm();
    const QString floor = world.Find(QStringLiteral("Floor")).value(QStringLiteral("id")).toString();
    const QString attic = world.Find(QStringLiteral("Attic")).value(QStringLiteral("id")).toString();
    // The author renames and moves the floor, removes the wall's collider and hides the attic.
    world.Edit([&](WorldDocument& inoutDocument) {
        QString error;
        QJsonObject components = inoutDocument.Entity(floor).value(QStringLiteral("components")).toObject();
        QJsonObject slot = inoutDocument.ScenePlacement(inoutDocument.Entity(floor));
        slot.insert(QStringLiteral("position"), QJsonArray{3, 0, 0});
        const bool isEdited = inoutDocument.Edit(floor, components, QStringLiteral("Dance floor"), error, &slot);
        INFO(error.toStdString());
        REQUIRE(isEdited == true);
        const QJsonObject wall = world.Find(QStringLiteral("Wall"));
        components = wall.value(QStringLiteral("components")).toObject();
        components.remove(GetStaticColliderComponentId());
        REQUIRE(inoutDocument.Edit(inoutDocument.GetEntityKey(wall), components, QStringLiteral("Wall"), error) ==
                true);
        REQUIRE(SetWorldEntitiesVisible(inoutDocument, {attic}, false, {}, error) == true);
    });
    const QJsonObject lamp = world.Find(QStringLiteral("Lamp"));
    const QJsonObject dance = world.Find(QStringLiteral("Dance floor"));

    // The next revision drops the lamp, adds a door, gives the attic a collider and no longer declares the floor's.
    WriteSource(world.Source,
                {{QStringLiteral("Floor"), R"("ludus_static_collider":false)"},
                 {QStringLiteral("Wall"), R"("ludus_static_collider":true)"},
                 {QStringLiteral("Attic"), R"("ludus_static_collider":true)"},
                 {QStringLiteral("Door"), R"("ludus_static_collider":true)"}});
    const QByteArray before = world.Workspace.Document().Encode();
    const QString preview = world.Preview();
    INFO(preview.toStdString());
    CHECK(preview.contains(QStringLiteral("Entities: 1 added, 3 updated in place, 1 no longer in the source")) == true);
    CHECK(preview.contains(QStringLiteral("No longer in the source, kept unchanged: Lamp.")) == true);
    CHECK(preview.contains(QStringLiteral("  Dance floor: keep Static Collider, which the source no longer")) == true);
    CHECK(preview.contains(QStringLiteral("  Wall: leave Static Collider off, because it was removed in the World")) ==
          true);
    CHECK(preview.contains(QStringLiteral("  Attic: add Static Collider")) == true);
    CHECK(preview.contains(QStringLiteral("  Door: add Static Collider")) == true);
    // Optional review evidence: the World with this preview open.
    const QString image = qEnvironmentVariable("LUDUS_IMPORT_PREVIEW_IMAGE");
    if (image.isEmpty() == false)
    {
        CHECK(world.Workspace.grab().save(image) == true);
    }
    CHECK(world.Workspace.Document().Encode() == before);
    world.Confirm();

    const QJsonObject kept = world.Find(QStringLiteral("Dance floor"));
    CHECK(kept.value(QStringLiteral("id")).toString() == floor);
    const WorldDocument& document = world.Workspace.Document();
    CHECK(document.ScenePlacement(kept).value(QStringLiteral("position")) == QJsonArray{3, 0, 0});
    for (const QString& member :
         {QStringLiteral("basis"), QStringLiteral("rotation"), QStringLiteral("scale"), QStringLiteral("material")})
    {
        CHECK(document.ScenePlacement(kept).value(member) == document.ScenePlacement(dance).value(member));
    }
    CHECK(world.GetComponents(QStringLiteral("Dance floor")) == QStringList{GetStaticColliderComponentId()});
    CHECK(world.GetComponents(QStringLiteral("Wall")).isEmpty() == true);
    CHECK(world.Find(QStringLiteral("Lamp")) == lamp);
    CHECK(world.Find(QStringLiteral("Attic")).value(QStringLiteral("id")).toString() == attic);
    CHECK(world.GetComponents(QStringLiteral("Attic")) == QStringList{GetStaticColliderComponentId()});
    CHECK(world.GetComponents(QStringLiteral("Door")) == QStringList{GetStaticColliderComponentId()});
    const QByteArray reimported = world.Workspace.Document().Encode();
    world.Workspace.Undo();
    world.Wait();
    CHECK((world.Workspace.Document().Encode() == before) == true);
    world.Workspace.Redo();
    world.Wait();
    CHECK((world.Workspace.Document().Encode() == reimported) == true);
    // The result is a valid World file.
    world.Edit([](WorldDocument&) {});
}

TEST_CASE("Invalid glTF metadata names the node and its repair, and leaves the World unchanged",
          "[editor][import][metadata]")
{
    ImportWorld world;
    WriteSource(world.Source,
                {{QStringLiteral("Floor"), R"("ludus_static_collider":"yes")"},
                 {QStringLiteral("Trim"), R"("ludus_colider":true)"}});
    const QByteArray before = world.Workspace.Document().Encode();
    const QString preview = world.Preview();
    INFO(preview.toStdString());
    CHECK(preview.contains(QStringLiteral("METADATA_INVALID")) == true);
    CHECK(preview.contains(QStringLiteral("METADATA_IGNORED")) == true);
    CHECK(preview.contains(QStringLiteral("Floor")) == true);
    CHECK(preview.contains(QStringLiteral("Trim")) == true);
    CHECK(preview.contains(QStringLiteral("ludus_colider")) == true);
    CHECK(preview.contains(QStringLiteral("add Static Collider")) == false);
    CHECK(world.Workspace.Document().Encode() == before);
    QPushButton* discardOrNull = world.Workspace.findChild<QPushButton*>(QStringLiteral("worldImportDiscard"));
    REQUIRE(discardOrNull != nullptr);
    discardOrNull->click();
    CHECK(world.Workspace.Document().Encode() == before);
}

TEST_CASE("Import component decisions let World edits win over source metadata", "[editor][import][metadata]")
{
    WorldDocument world;
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const QString collider = GetStaticColliderComponentId();
    const QJsonArray name{QStringLiteral("static_collider")};
    const QJsonObject present{{collider, QJsonObject{}}};
    struct Case final
    {
        QJsonArray Previous;
        QJsonArray Declared;
        QJsonArray Unread;
        QJsonObject Components;
        ImportComponentAction Expected;
    };
    const QList<Case> cases{
        {{}, name, {}, {}, ImportComponentAction::Add},
        {{}, name, {}, present, ImportComponentAction::Keep},
        {name, name, {}, present, ImportComponentAction::Keep},
        {name, name, {}, {}, ImportComponentAction::LeaveOff},
        {name, {}, {}, present, ImportComponentAction::KeepUndeclared},
        {name, name, name, present, ImportComponentAction::Unread},
        {{}, name, {}, {{QStringLiteral("fluidSurface"), QJsonObject{}}}, ImportComponentAction::LeaveOffWater},
    };
    for (const Case& item : cases)
    {
        const QJsonObject entry{{QStringLiteral("previous"), item.Previous},
                                {QStringLiteral("declared"), item.Declared},
                                {QStringLiteral("unread"), item.Unread}};
        const QList<ImportComponentDecision> decisions = ResolveImportComponents(world, entry, item.Components);
        REQUIRE(decisions.size() == 1);
        CHECK(decisions[0].Component == collider);
        CHECK(decisions[0].Action == item.Expected);
    }
    // Neither declared nor known from the source: a collider the author added needs no mention.
    CHECK(ResolveImportComponents(world, {}, present).isEmpty() == true);
    // A schema without the component leaves it out and says so.
    CHECK(ResolveImportComponents(WorldDocument(), {{QStringLiteral("declared"), name}}, {}).at(0).Action ==
          ImportComponentAction::Unavailable);

    QJsonArray entities;
    const QJsonObject plan{{QStringLiteral("entities"),
                            QJsonArray{QJsonObject{{QStringLiteral("action"), QStringLiteral("update")},
                                                   {QStringLiteral("id"), QStringLiteral("gone")},
                                                   {QStringLiteral("name"), QStringLiteral("Floor")}}}}};
    CHECK(ApplyImportPlan(world, plan, entities, error) == false);
    CHECK(error.contains(QStringLiteral("Preview the import again")) == true);
    CHECK(entities.isEmpty() == true);
}
