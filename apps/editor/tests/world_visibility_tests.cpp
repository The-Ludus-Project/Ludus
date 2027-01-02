#include "internal/builtin_world.h"
#include "internal/level_workspace.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_document_data.h"
#include "internal/world_entity_search.h"
#include "internal/world_probe_volume.h"
#include "internal/world_query.h"
#include "internal/world_renderable.h"
#include "internal/world_visibility.h"
#include "internal/world_workspace.h"

#include "scene_fixture.h"

#include <ludus/foundation/base/types.h>
#include <ludus/platform/entropy.h>

#include <QAction>
#include <QByteArray>
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;

constexpr int32 SETTLE_TIMEOUT_MILLISECONDS = 10000;

/// A level of three imported instances: a shaft with a grate parented to it, and a separate floor.
QJsonObject MakeShaftLevel()
{
    const auto makeObject = [](const QString& id, const QString& name, const QString& parent, int32 index) {
        return QJsonObject{
            {QStringLiteral("id"), id},
            {QStringLiteral("name"), name},
            {QStringLiteral("parent"), parent},
            {QStringLiteral("mesh"), QStringLiteral("mesh/00000000-0000-4000-8000-00000000000%1").arg(index)},
            {QStringLiteral("material"), QStringLiteral("material/00000000-0000-4000-8000-00000000000%1").arg(index)},
            {QStringLiteral("transform"), QJsonArray{1, 0, 0, 0, 1, 0, 0, 0, 1, index, 0, 0}},
        };
    };
    QJsonObject level = QJsonDocument::fromJson(QByteArrayLiteral(R"({
      "version":1,"id":"a8517f65-8127-4bf4-99c2-e53b1a6d9700","name":"Shaft",
      "profile":"resident-reference-v1","imports":[],"camera":{"eye":[0,0,3],"target":[0,0,0],"up":[0,1,0],"fov":1}
    })"))
                            .object();
    level.insert(QStringLiteral("objects"),
                 QJsonArray{makeObject(QStringLiteral("shaft"), QStringLiteral("Shaft walls"), QString(), 1),
                            makeObject(QStringLiteral("grate"), QStringLiteral("Grate"), QStringLiteral("shaft"), 2),
                            makeObject(QStringLiteral("floor"), QStringLiteral("Shaft floor"), QString(), 3)});
    return level;
}

void LoadShaftWorld(WorldDocument& outDocument)
{
    QString error;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(outDocument.LoadSchema(schema, error) == true);
    REQUIRE(outDocument.New(error) == true);
    INFO(error.toStdString());
    REQUIRE(outDocument.ImportScene(MakeShaftLevel(), error) == true);
}

/// Rewrite the listed imported entities in the record an earlier Editor saved: a `scene` member.
void MakeLegacySlots(WorldDocument& inoutDocument, const QSet<QString>& keys)
{
    QJsonObject candidate = inoutDocument.Draft();
    QJsonArray entities = candidate.value(QStringLiteral("entities")).toArray();
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        const QJsonObject entity = entities[index].toObject();
        if (keys.contains(entity.value(QStringLiteral("id")).toString()) == true)
        {
            entities[index] = ludus::editor::tests::MakeLegacySceneEntity(entity);
        }
    }
    candidate.insert(QStringLiteral("entities"), entities);
    QString error;
    INFO(error.toStdString());
    REQUIRE(inoutDocument.Restore(candidate, error, "Make Legacy Slots") == true);
}

QStringList GetLevelObjectIds(const WorldDocument& document)
{
    QStringList ids;
    for (const QJsonValue object : document.SceneLevel().value(QStringLiteral("objects")).toArray())
    {
        ids.append(object.toObject().value(QStringLiteral("id")).toString());
    }
    return ids;
}

WorldEntityVisibility GetVisibility(const WorldDocument& document, const QString& key)
{
    return GetWorldEntityVisibility(document, document.Entity(key), {}, GetHiddenSceneEntityKeys(document.Draft()));
}

ToolingPaths MakeSceneTools()
{
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    return tools;
}

void WaitForWorld(WorldWorkspace& inoutWorkspace)
{
    REQUIRE(QTest::qWaitFor([&inoutWorkspace]() { return inoutWorkspace.CanSave() == true; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
}

void WriteFixtureFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Two separate quads with different materials, so the import makes two instances.
void WriteTwoQuadSource(const QString& path)
{
    WriteFixtureFile(path,
                     QByteArrayLiteral("LookAt 0 2 5  0 0 0  0 1 0\n"
                                       "Camera \"perspective\" \"float fov\" [45]\nWorldBegin\n"
                                       "LightSource \"point\" \"rgb I\" [3 3 3] \"point3 from\" [0 2 0]\n"
                                       "AttributeBegin\n"
                                       "Material \"diffuse\" \"rgb reflectance\" [.6 .5 .4]\n"
                                       "Shape \"trianglemesh\" \"point3 P\" [-3 0 -3  3 0 -3  3 0 3  -3 0 3]\n"
                                       "\"integer indices\" [0 1 2  0 2 3]\n"
                                       "AttributeEnd\n"
                                       "AttributeBegin\n"
                                       "Material \"diffuse\" \"rgb reflectance\" [.2 .3 .7]\n"
                                       "Shape \"trianglemesh\" \"point3 P\" [-1 1 -1  1 1 -1  1 1 1  -1 1 1]\n"
                                       "\"integer indices\" [0 1 2  0 2 3]\n"
                                       "AttributeEnd\n"));
    WriteFixtureFile(QDir(QFileInfo(path).absolutePath()).filePath(QStringLiteral("LICENSE.txt")),
                     QByteArrayLiteral("CC0 synthetic fixture\n"));
}

QTreeWidgetItem* FindRow(QTreeWidget& inoutTree, const QString& key)
{
    for (QTreeWidgetItemIterator iterator(&inoutTree); *iterator != nullptr; ++iterator)
    {
        if ((*iterator)->data(WORLD_ENTITY_NAME_COLUMN, Qt::UserRole).toString() == key)
        {
            return *iterator;
        }
    }
    return nullptr;
}

WorldEntityVisibility GetRowVisibility(const QTreeWidgetItem& item)
{
    return static_cast<WorldEntityVisibility>(item.data(WORLD_ENTITY_VISIBILITY_COLUMN, Qt::UserRole).toInt());
}

void ClickEye(QTreeWidget& inoutTree, const QString& key)
{
    QTreeWidgetItem* itemOrNull = FindRow(inoutTree, key);
    REQUIRE(itemOrNull != nullptr);
    const QRect eye = inoutTree.visualItemRect(itemOrNull);
    const int32 x = inoutTree.header()->sectionViewportPosition(WORLD_ENTITY_VISIBILITY_COLUMN) +
                    inoutTree.header()->sectionSize(WORLD_ENTITY_VISIBILITY_COLUMN) / 2;
    QTest::mouseClick(inoutTree.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(x, eye.center().y()));
}

bool PresentsObject(const RenderScene& scene, const QString& id)
{
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Id == id)
        {
            return true;
        }
    }
    return false;
}
} // namespace

TEST_CASE("Hiding an imported instance hides its scene children and keeps the World's bytes when shown",
          "[editor][world][visibility]")
{
    WorldDocument document;
    LoadShaftWorld(document);
    // An earlier Editor saved these instances in scene members; they keep that record.
    MakeLegacySlots(document, {QStringLiteral("shaft"), QStringLiteral("grate"), QStringLiteral("floor")});
    const QJsonObject original = document.Draft();
    QString error;
    CHECK(GetHiddenSceneEntityKeys(document.Draft()).isEmpty() == true);
    CHECK(GetLevelObjectIds(document) ==
          QStringList{QStringLiteral("shaft"), QStringLiteral("grate"), QStringLiteral("floor")});
    CHECK(GetVisibility(document, QStringLiteral("grate")) == WorldEntityVisibility::Visible);

    // Hiding the parent leaves it and its child out of the cooked level, as one undo step.
    REQUIRE(SetWorldEntitiesVisible(document, {QStringLiteral("shaft")}, false, {}, error) == true);
    CHECK(document.Entity(QStringLiteral("shaft")).value(WORLD_ENTITY_VISIBLE) == QJsonValue(false));
    CHECK(document.Entity(QStringLiteral("grate")).contains(WORLD_ENTITY_VISIBLE) == false);
    CHECK(GetHiddenSceneEntityKeys(document.Draft()) ==
          QSet<QString>{QStringLiteral("shaft"), QStringLiteral("grate")});
    CHECK(GetLevelObjectIds(document) == QStringList{QStringLiteral("floor")});
    CHECK(GetVisibility(document, QStringLiteral("shaft")) == WorldEntityVisibility::Hidden);
    CHECK(GetVisibility(document, QStringLiteral("grate")) == WorldEntityVisibility::HiddenByParent);
    CHECK(GetVisibility(document, QStringLiteral("floor")) == WorldEntityVisibility::Visible);
    REQUIRE(document.GetHistory().GetUndoNameOrNull() != nullptr);
    CHECK(QString::fromUtf8(document.GetHistory().GetUndoNameOrNull()) == QStringLiteral("Hide Entities"));

    // Hiding again changes nothing and adds no history.
    const usize cursor = document.GetHistory().GetCursor();
    REQUIRE(SetWorldEntitiesVisible(document, {QStringLiteral("shaft")}, false, {}, error) == true);
    CHECK(document.GetHistory().GetCursor() == cursor);

    // The setting round-trips through the saved bytes.
    WorldDocument reloaded;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(reloaded.LoadSchema(schema, error) == true);
    REQUIRE(reloaded.Load(document.Encode(), error) == true);
    CHECK(GetLevelObjectIds(reloaded) == QStringList{QStringLiteral("floor")});

    // Showing removes the member, so the World is byte for byte what it was.
    REQUIRE(SetWorldEntitiesVisible(document, {QStringLiteral("shaft")}, true, {}, error) == true);
    CHECK(document.Draft() == original);
    REQUIRE(document.Undo() == true);
    CHECK(GetLevelObjectIds(document) == QStringList{QStringLiteral("floor")});
    REQUIRE(document.Redo() == true);
    CHECK(GetLevelObjectIds(document).size() == 3);

    // Validation admits only `false`, and only on an imported instance.
    QJsonObject candidate = document.Draft();
    QJsonArray entities = candidate.value(QStringLiteral("entities")).toArray();
    QJsonObject shaft = entities[0].toObject();
    shaft.insert(WORLD_ENTITY_VISIBLE, true);
    entities[0] = shaft;
    candidate.insert(QStringLiteral("entities"), entities);
    CHECK(document.Validate(candidate, error) == false);
    CHECK(error.contains(QStringLiteral("only as false")) == true);
}

TEST_CASE("Imported slots read and write their own record in a World that mixes both records",
          "[editor][world][visibility][shared-renderable]")
{
    WorldDocument document;
    LoadShaftWorld(document);
    QString error;
    const QString shaftKey = QStringLiteral("shaft");
    const QString grateKey = QStringLiteral("grate");
    const QString floorKey = QStringLiteral("floor");
    const QString components = QStringLiteral("components");
    const QString renderable = GetWorldRenderableComponentId();
    // A default World imports every instance as a canonical Renderable, visible, with its placement.
    for (const QString& key : {shaftKey, grateKey, floorKey})
    {
        const QJsonObject entity = document.Entity(key);
        CHECK(GetWorldSceneSlotRecord(entity) == WorldSceneSlotRecord::Renderable);
        CHECK(entity.contains(QStringLiteral("scene")) == false);
        const QJsonObject values = entity.value(components).toObject().value(renderable).toObject();
        CHECK(values.value(QStringLiteral("visible")) == QJsonValue(true));
        CHECK(values.value(QStringLiteral("basis")).toArray().size() == 9);
        CHECK(ReadWorldSceneSlot(entity).contains(QStringLiteral("visible")) == false);
    }
    const QJsonObject canonicalLevel = document.SceneLevel();

    // The shaft is a legacy parent of a canonical grate; the level and the parent chain read across records.
    MakeLegacySlots(document, {shaftKey});
    CHECK(GetWorldSceneSlotRecord(document.Entity(shaftKey)) == WorldSceneSlotRecord::SceneMember);
    CHECK(document.SceneLevel() == canonicalLevel);
    const QByteArray mixedBytes = document.Encode();
    WorldDocument reloaded;
    QByteArray schema;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(reloaded.LoadSchema(schema, error) == true);
    REQUIRE(reloaded.Load(mixedBytes, error) == true);
    CHECK(reloaded.Encode() == mixedBytes);
    CHECK(reloaded.Draft() == document.Draft());

    // Hiding the legacy parent writes its entity member and hides the canonical child with it.
    REQUIRE(SetWorldEntitiesVisible(document, {shaftKey}, false, {}, error) == true);
    CHECK(document.Entity(shaftKey).value(WORLD_ENTITY_VISIBLE) == QJsonValue(false));
    CHECK(GetVisibility(document, grateKey) == WorldEntityVisibility::HiddenByParent);
    CHECK(GetLevelObjectIds(document) == QStringList{floorKey});
    REQUIRE(document.Undo() == true);
    // Hiding a canonical slot writes its Renderable's Visible; it never gains the legacy member.
    REQUIRE(SetWorldEntitiesVisible(document, {floorKey}, false, {}, error) == true);
    const QJsonObject hiddenFloor = document.Entity(floorKey);
    CHECK(hiddenFloor.contains(WORLD_ENTITY_VISIBLE) == false);
    CHECK(hiddenFloor.value(components).toObject().value(renderable).toObject().value(QStringLiteral("visible")) ==
          QJsonValue(false));
    CHECK(GetVisibility(document, floorKey) == WorldEntityVisibility::Hidden);
    CHECK(GetLevelObjectIds(document) == QStringList{shaftKey, grateKey});
    REQUIRE(document.Undo() == true);
    CHECK(document.Encode() == mixedBytes);

    // Colliders and GI probe receivers match an entity by its key, whichever record holds its mesh.
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    for (const QString& key : {shaftKey, grateKey})
    {
        REQUIRE(document.Attach(key, error, GetStaticColliderComponentId()) == true);
        REQUIRE(document.Attach(key, error, GetGiProbeReceiverComponentId()) == true);
    }
    const QSet<QString> bothSlots{shaftKey, grateKey};
    CHECK(GetWorldStaticColliderEntityIds(document) == bothSlots);
    RenderScene shownScene;
    REQUIRE(RenderScene::Load(directory.path(), document, shownScene, error, false) == true);
    CHECK(shownScene.StaticColliderEntityIds == bothSlots);
    CHECK(shownScene.GiProbeReceiverEntityIds == bothSlots);
    // Hiding the legacy parent drops both, including the canonical child's.
    REQUIRE(SetWorldEntitiesVisible(document, {shaftKey}, false, {}, error) == true);
    CHECK(GetWorldStaticColliderEntityIds(document).isEmpty() == true);
    RenderScene hiddenScene;
    REQUIRE(RenderScene::Load(directory.path(), document, hiddenScene, error, false) == true);
    CHECK(hiddenScene.GiProbeReceiverEntityIds.isEmpty() == true);
    constexpr usize ATTACH_AND_HIDE_COMMANDS = 5;
    for (usize i = 0; i < ATTACH_AND_HIDE_COMMANDS; ++i)
    {
        REQUIRE(document.Undo() == true);
    }
    CHECK(document.Encode() == mixedBytes);

    // An edit keeps each slot in its record and the canonical slot's visibility.
    for (const QString& key : {shaftKey, grateKey})
    {
        const QJsonObject entity = document.Entity(key);
        QJsonObject slot = ReadWorldSceneSlot(entity);
        slot.insert(QStringLiteral("position"), QJsonArray{4, 5, 6});
        REQUIRE(document.Edit(key,
                              entity.value(components).toObject(),
                              entity.value(QStringLiteral("name")).toString(),
                              error,
                              &slot) == true);
        const QJsonObject edited = document.Entity(key);
        CHECK(GetWorldSceneSlotRecord(edited) == GetWorldSceneSlotRecord(entity));
        CHECK(ReadWorldSceneSlot(edited) == slot);
    }
    CHECK(document.Entity(grateKey)
              .value(components)
              .toObject()
              .value(renderable)
              .toObject()
              .value(QStringLiteral("visible")) == QJsonValue(true));
    CHECK(document.Entity(shaftKey).value(components).toObject().contains(renderable) == false);

    // Duplicating a child of the canonical grate remaps its parent within the canonical record.
    QStringList copies;
    REQUIRE(
        document.DuplicateEntities(ludus::platform::GetSystemEntropySource(), {shaftKey, grateKey}, copies, error) ==
        true);
    REQUIRE(copies.size() == 2);
    CHECK(GetWorldSceneSlotRecord(document.Entity(copies[0])) == WorldSceneSlotRecord::SceneMember);
    CHECK(GetWorldSceneSlotRecord(document.Entity(copies[1])) == WorldSceneSlotRecord::Renderable);
    CHECK(ReadWorldSceneSlot(document.Entity(copies[1])).value(QStringLiteral("parent")) == QJsonValue(copies[0]));

    // One entity holds one imported slot, and only a default World stores one in a Renderable.
    QJsonObject candidate = document.Draft();
    QJsonArray entities = candidate.value(QStringLiteral("entities")).toArray();
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities[index].toObject();
        if (entity.value(QStringLiteral("id")) == QJsonValue(grateKey))
        {
            entity.insert(QStringLiteral("scene"), ReadWorldSceneSlot(entity));
            entities[index] = entity;
        }
    }
    candidate.insert(QStringLiteral("entities"), entities);
    CHECK(document.Validate(candidate, error) == false);
    CHECK(error.contains(QStringLiteral("two imported mesh slots")) == true);
    QJsonObject hiddenWithoutValue = document.Draft();
    entities = hiddenWithoutValue.value(QStringLiteral("entities")).toArray();
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities[index].toObject();
        if (entity.value(QStringLiteral("id")) == QJsonValue(floorKey))
        {
            QJsonObject entityComponents = entity.value(components).toObject();
            QJsonObject values = entityComponents.value(renderable).toObject();
            values.remove(QStringLiteral("visible"));
            entityComponents.insert(renderable, values);
            entity.insert(components, entityComponents);
            entities[index] = entity;
        }
    }
    hiddenWithoutValue.insert(QStringLiteral("entities"), entities);
    CHECK(document.Validate(hiddenWithoutValue, error) == false);
}

TEST_CASE("An imported pool uses Procedural Water only while its parent is visible", "[editor][world][visibility]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    WorldDocument document;
    LoadShaftWorld(document);
    const QString pool = QStringLiteral("grate");
    const QString parent = QStringLiteral("shaft");
    const QString fluid = QStringLiteral("fluidSurface");
    QString error;
    REQUIRE(document.Attach(pool, error, fluid) == true);
    const QJsonObject entity = document.Entity(pool);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject settings = components.value(fluid).toObject();
    settings.insert(QStringLiteral("proceduralWater"), true);
    components.insert(fluid, settings);
    REQUIRE(document.Edit(pool, components, entity.value(QStringLiteral("name")).toString(), error) == true);

    RenderScene shown;
    REQUIRE(RenderScene::Load(directory.path(), document, shown, error, false) == true);
    CHECK(shown.ProceduralWaterEntityIds.contains(pool) == true);

    REQUIRE(SetWorldEntitiesVisible(document, {parent}, false, {}, error) == true);
    RenderScene hidden;
    REQUIRE(RenderScene::Load(directory.path(), document, hidden, error, false) == true);
    CHECK(hidden.ProceduralWaterEntityIds.contains(pool) == false);

    REQUIRE(SetWorldEntitiesVisible(document, {parent}, true, {}, error) == true);
    RenderScene restored;
    REQUIRE(RenderScene::Load(directory.path(), document, restored, error, false) == true);
    CHECK(restored.ProceduralWaterEntityIds.contains(pool) == true);
}

TEST_CASE("Hiding an authored mesh writes its Renderable Visible and refuses entities without a mesh",
          "[editor][world][visibility]")
{
    WorldDocument document;
    LoadShaftWorld(document);
    QString error;
    QString cube;
    QString light;
    REQUIRE(
        CreateWorldObject(document, ludus::platform::GetSystemEntropySource(), QStringLiteral("Cube"), cube, error) ==
        true);
    REQUIRE(CreateWorldObject(document,
                              ludus::platform::GetSystemEntropySource(),
                              QStringLiteral("Point Light"),
                              light,
                              error) == true);
    CHECK(GetVisibility(document, cube) == WorldEntityVisibility::Visible);
    CHECK(GetVisibility(document, light) == WorldEntityVisibility::NotApplicable);

    REQUIRE(SetWorldEntitiesVisible(document, {cube, QStringLiteral("floor")}, false, {}, error) == true);
    CHECK(document.Entity(cube)
              .value(QStringLiteral("components"))
              .toObject()
              .value(QStringLiteral("renderable"))
              .toObject()
              .value(QStringLiteral("visible")) == QJsonValue(false));
    CHECK(document.Entity(cube).contains(WORLD_ENTITY_VISIBLE) == false);
    CHECK(GetVisibility(document, cube) == WorldEntityVisibility::Hidden);
    CHECK(GetVisibility(document, QStringLiteral("floor")) == WorldEntityVisibility::Hidden);

    // An entity without a mesh refuses the whole edit and names itself.
    const QJsonObject before = document.Draft();
    CHECK(SetWorldEntitiesVisible(document, {QStringLiteral("shaft"), light}, false, {}, error) == false);
    CHECK(error.contains(QStringLiteral("has no mesh to hide")) == true);
    CHECK(document.Draft() == before);

    // An entity-level member on an authored entity is not valid.
    QJsonObject candidate = document.Draft();
    QJsonArray entities = candidate.value(QStringLiteral("entities")).toArray();
    for (qsizetype i = 0; i < entities.size(); ++i)
    {
        QJsonObject entity = entities[i].toObject();
        if (document.GetEntityKey(entity) == cube)
        {
            entity.insert(WORLD_ENTITY_VISIBLE, false);
            entities[i] = entity;
        }
    }
    candidate.insert(QStringLiteral("entities"), entities);
    CHECK(document.Validate(candidate, error) == false);
    CHECK(error.contains(QStringLiteral("Only a legacy imported scene instance")) == true);
}

TEST_CASE("A hidden mesh takes its collider and attached fixture light with it", "[editor][world][visibility]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    WorldDocument document;
    LoadShaftWorld(document);
    QString error;
    REQUIRE(document.Attach(QStringLiteral("floor"), error, GetStaticColliderComponentId()) == true);
    REQUIRE(document.Attach(QStringLiteral("grate"), error, GetStaticColliderComponentId()) == true);
    CHECK(GetWorldStaticColliderEntityIds(document) == QSet<QString>{QStringLiteral("floor"), QStringLiteral("grate")});

    // A Display-only shaft carries a point light in its fixture-local frame.
    const QJsonObject shaft = document.Entity(QStringLiteral("shaft"));
    QJsonObject placement = ReadWorldSceneSlot(shaft);
    placement.insert(QStringLiteral("emission_mode"), QStringLiteral("display_only"));
    REQUIRE(document.Edit(QStringLiteral("shaft"),
                          shaft.value(QStringLiteral("components")).toObject(),
                          shaft.value(QStringLiteral("name")).toString(),
                          error,
                          &placement) == true);
    QString light;
    REQUIRE(CreateWorldObject(document,
                              ludus::platform::GetSystemEntropySource(),
                              QStringLiteral("Point Light"),
                              light,
                              error) == true);
    QJsonObject lightComponents = document.Entity(light).value(QStringLiteral("components")).toObject();
    QJsonObject lightValues = lightComponents.value(QStringLiteral("light")).toObject();
    lightValues.insert(WORLD_LIGHT_FIXTURE_MESH, QStringLiteral("shaft"));
    lightComponents.insert(QStringLiteral("light"), lightValues);
    INFO(error.toStdString());
    REQUIRE(
        document.Edit(light, lightComponents, document.Entity(light).value(QStringLiteral("name")).toString(), error) ==
        true);
    RenderScene shown;
    REQUIRE(RenderScene::Load(directory.path(), document, shown, error, false) == true);
    CHECK(shown.AuthoredLights.Count == 1);
    CHECK(shown.LightFixtures.isEmpty() == false);
    // World Data composes the light's pose with its fixture, as the scene does.
    const WorldDocumentData data(document);
    ludus::foundation::math::Affine3 lightToFixture;
    CHECK(data.GetParent(document.Entity(light)) == QStringLiteral("shaft"));
    CHECK(data.ReadPlacement(document.Entity(light), lightToFixture) == WorldDataPlacement::InParent);

    REQUIRE(SetWorldEntitiesVisible(document, {QStringLiteral("shaft")}, false, {}, error) == true);
    CHECK(GetWorldStaticColliderEntityIds(document) == QSet<QString>{QStringLiteral("floor")});
    RenderScene hidden;
    REQUIRE(RenderScene::Load(directory.path(), document, hidden, error, false) == true);
    CHECK(hidden.AuthoredLights.Count == 0);
    CHECK(hidden.LightFixtures.isEmpty() == true);
}

TEST_CASE("One light drives a lamp's glow, and a hidden, disabled or copied light keeps the link valid",
          "[editor][world][lighting][fixture-glow]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    WorldDocument document;
    LoadShaftWorld(document);
    QString error;
    const QString lamp = QStringLiteral("shaft");
    const QJsonObject shaft = document.Entity(lamp);
    QJsonObject placement = ReadWorldSceneSlot(shaft);
    placement.insert(QStringLiteral("emission_mode"), QStringLiteral("display_only"));
    REQUIRE(document.Edit(lamp,
                          shaft.value(QStringLiteral("components")).toObject(),
                          shaft.value(QStringLiteral("name")).toString(),
                          error,
                          &placement) == true);
    const ludus::foundation::identity::EntropySource entropy = ludus::platform::GetSystemEntropySource();
    const auto editLight = [&document, &error](const QString& key, const QJsonObject& values) {
        const QJsonObject entity = document.Entity(key);
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        QJsonObject light = components.value(QStringLiteral("light")).toObject();
        for (QJsonObject::const_iterator value = values.constBegin(); value != values.constEnd(); ++value)
        {
            light.insert(value.key(), value.value());
        }
        components.insert(QStringLiteral("light"), light);
        return document.Edit(key, components, entity.value(QStringLiteral("name")).toString(), error);
    };
    const auto readLight = [&document](const QString& key) {
        return document.Entity(key)
            .value(QStringLiteral("components"))
            .toObject()
            .value(QStringLiteral("light"))
            .toObject();
    };
    QString driver;
    QString other;
    REQUIRE(CreateWorldObject(document, entropy, QStringLiteral("Point Light"), driver, error) == true);
    REQUIRE(CreateWorldObject(document, entropy, QStringLiteral("Spot Light"), other, error) == true);
    REQUIRE(editLight(driver, {{WORLD_LIGHT_FIXTURE_MESH, lamp}}) == true);
    REQUIRE(editLight(other, {{WORLD_LIGHT_FIXTURE_MESH, lamp}}) == true);
    const auto findGlowLight = [&directory, &document, &error, &lamp]() {
        RenderScene scene;
        REQUIRE(RenderScene::Load(directory.path(), document, scene, error, false) == true);
        return scene.FixtureGlowLights.value(lamp);
    };
    // The glow is constant by default. A disabled light still drives its lamp, which is then dark.
    CHECK(findGlowLight() == 0);
    REQUIRE(editLight(driver, {{WORLD_LIGHT_FIXTURE_GLOW, true}}) == true);
    CHECK(findGlowLight() == ComputeEntitySourceId(driver));
    REQUIRE(editLight(driver, {{QStringLiteral("enabled"), false}}) == true);
    CHECK(findGlowLight() == ComputeEntitySourceId(driver));
    REQUIRE(editLight(driver, {{QStringLiteral("enabled"), true}}) == true);

    // A second driver is refused. The message names both lights, the lamp and the repair.
    const QJsonObject accepted = document.Draft();
    CHECK(editLight(other, {{WORLD_LIGHT_FIXTURE_GLOW, true}}) == false);
    for (const QString& name : {document.Entity(driver).value(QStringLiteral("name")).toString(),
                                document.Entity(other).value(QStringLiteral("name")).toString(),
                                shaft.value(QStringLiteral("name")).toString(),
                                QStringLiteral("Clear Glow follows light")})
    {
        CAPTURE(name.toStdString(), error.toStdString());
        CHECK(error.contains(name) == true);
    }
    CHECK(document.Draft() == accepted);

    // A copied light stays on the original lamp without taking over its glow.
    QString copy;
    REQUIRE(document.DuplicateEntity(entropy, error, driver, copy) == true);
    CHECK(readLight(copy).value(WORLD_LIGHT_FIXTURE_MESH).toString() == lamp);
    CHECK(readLight(copy).value(WORLD_LIGHT_FIXTURE_GLOW).toBool() == false);
    CHECK(readLight(driver).value(WORLD_LIGHT_FIXTURE_GLOW).toBool() == true);
    // A lamp copied with its light keeps its own link.
    QStringList copies;
    const bool hasCopied = document.DuplicateEntities(entropy, {driver, lamp}, copies, error);
    INFO(error.toStdString());
    REQUIRE(hasCopied == true);
    REQUIRE(copies.size() == 2);
    CHECK(readLight(copies[0]).value(WORLD_LIGHT_FIXTURE_MESH).toString() == copies[1]);
    CHECK(readLight(copies[0]).value(WORLD_LIGHT_FIXTURE_GLOW).toBool() == true);
}

TEST_CASE("The entity list eye and context menu hide an imported mesh from the World viewport",
          "[editor][world][visibility]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/scene.pbrt"));
    WriteTwoQuadSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("visibility.world.json"));

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(path) == true);
    REQUIRE(workspace.ImportScene(source) == true);
    WaitForWorld(workspace);
    LevelWorkspace* levelOrNull = workspace.findChild<LevelWorkspace*>();
    QTreeWidget* treeOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    QAction* toggleOrNull = workspace.findChild<QAction*>(QStringLiteral("worldToggleVisibility"));
    REQUIRE(levelOrNull != nullptr);
    REQUIRE(treeOrNull != nullptr);
    REQUIRE(toggleOrNull != nullptr);
    INFO(levelOrNull->StatusText().toStdString());

    QStringList meshes;
    for (const PreviewObject& object : levelOrNull->PreviewScene().Objects)
    {
        meshes.append(object.Id);
    }
    REQUIRE(meshes.size() == 2);
    const QString hiddenMesh = meshes[0];
    const QString keptMesh = meshes[1];
    treeOrNull->resize(320, 240);
    QTreeWidgetItem* rowOrNull = FindRow(*treeOrNull, hiddenMesh);
    REQUIRE(rowOrNull != nullptr);
    CHECK(GetRowVisibility(*rowOrNull) == WorldEntityVisibility::Visible);
    CHECK(rowOrNull->icon(WORLD_ENTITY_VISIBILITY_COLUMN).isNull() == false);

    // The eye hides the mesh without selecting the row, and the viewport assembles without it.
    REQUIRE(workspace.SelectEntity(keptMesh) == true);
    ClickEye(*treeOrNull, hiddenMesh);
    WaitForWorld(workspace);
    // A new import is canonical: its Renderable's Visible records the setting.
    CHECK(GetWorldSceneSlotRecord(workspace.Document().Entity(hiddenMesh)) == WorldSceneSlotRecord::Renderable);
    CHECK(IsWorldSceneSlotMarkedHidden(workspace.Document().Entity(hiddenMesh)) == true);
    CHECK(workspace.Document().Entity(hiddenMesh).contains(WORLD_ENTITY_VISIBLE) == false);
    CHECK(PresentsObject(levelOrNull->PreviewScene(), hiddenMesh) == false);
    CHECK(PresentsObject(levelOrNull->PreviewScene(), keptMesh) == true);
    rowOrNull = FindRow(*treeOrNull, hiddenMesh);
    REQUIRE(rowOrNull != nullptr);
    CHECK(GetRowVisibility(*rowOrNull) == WorldEntityVisibility::Hidden);
    CHECK(rowOrNull->isSelected() == false);
    CHECK(workspace.Dirty() == true);

    // The inspector of a hidden mesh shows Visible unchecked; checking it shows the mesh again.
    REQUIRE(workspace.SelectEntity(hiddenMesh) == true);
    QCheckBox* visibleOrNull = workspace.findChild<QCheckBox*>(QStringLiteral("worldEntityVisible"));
    REQUIRE(visibleOrNull != nullptr);
    CHECK(visibleOrNull->isChecked() == false);
    visibleOrNull->setChecked(true);
    REQUIRE(QTest::qWaitFor([&workspace, &hiddenMesh]() {
                return IsWorldSceneSlotMarkedHidden(workspace.Document().Entity(hiddenMesh)) == false;
            }) == true);
    WaitForWorld(workspace);
    CHECK(PresentsObject(levelOrNull->PreviewScene(), hiddenMesh) == true);

    // The context menu offers Hide for a visible selection, then Show once it is hidden; Undo restores it.
    CHECK(toggleOrNull->text() == QStringLiteral("Hide"));
    CHECK(toggleOrNull->isEnabled() == true);
    toggleOrNull->trigger();
    WaitForWorld(workspace);
    CHECK(PresentsObject(levelOrNull->PreviewScene(), hiddenMesh) == false);
    CHECK(toggleOrNull->text() == QStringLiteral("Show"));
    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(PresentsObject(levelOrNull->PreviewScene(), hiddenMesh) == true);

    // Hiding every imported mesh leaves an empty level that still assembles, and the World can be saved.
    ClickEye(*treeOrNull, hiddenMesh);
    WaitForWorld(workspace);
    ClickEye(*treeOrNull, keptMesh);
    WaitForWorld(workspace);
    CHECK(workspace.Document().SceneLevel().value(QStringLiteral("objects")).toArray().isEmpty() == true);
    CHECK(PresentsObject(levelOrNull->PreviewScene(), hiddenMesh) == false);
    CHECK(PresentsObject(levelOrNull->PreviewScene(), keptMesh) == false);
    CHECK(workspace.Save() == true);
    workspace.StopPreview();
}

TEST_CASE("Parent motion revises only the tagged child fields across both placement records", "[editor][world-query]")
{
    for (const bool isLegacy : {false, true})
    {
        WorldDocument document;
        LoadShaftWorld(document);
        const QString parent = QStringLiteral("shaft");
        const QString child = QStringLiteral("grate");
        if (isLegacy == true)
        {
            MakeLegacySlots(document, {parent, child});
        }
        QString error;
        const QString tag = QStringLiteral("Stage.Marker");
        REQUIRE(document.AddProjectTag(tag, error) == true);
        REQUIRE(document.Attach(child, error, tag) == true);
        ludus::content::identity_records::WorldQuery query;
        REQUIRE(query.Component.Set("Stage.Marker") == true);
        ludus::content::identity_records::WorldQueryResult result;
        REQUIRE(ResolveEditorWorldQuery(document, query, result, error) == true);
        REQUIRE(result.Members.GetSize() == 1);
        const ludus::content::Digest fields = result.Members[0].FieldRevision;
        const ludus::content::Digest membership = result.MembershipRevision;
        const QJsonObject entity = document.Entity(parent);
        QJsonObject placement = ReadWorldSceneSlot(entity);
        placement.insert(QStringLiteral("position"), QJsonArray{2, 1, 0});
        REQUIRE(document.Edit(parent,
                              entity.value(QStringLiteral("components")).toObject(),
                              entity.value(QStringLiteral("name")).toString(),
                              error,
                              &placement) == true);
        REQUIRE(ResolveEditorWorldQuery(document, query, result, error) == true);
        REQUIRE(result.MembershipRevision == membership);
        CHECK(result.Members[0].FieldRevision != fields);
        REQUIRE(document.Undo() == true);
        REQUIRE(ResolveEditorWorldQuery(document, query, result, error) == true);
        REQUIRE(result.MembershipRevision == membership);
        CHECK(result.Members[0].FieldRevision == fields);
        CHECK(ReadWorldSceneSlot(document.Entity(child)).value(QStringLiteral("parent")).toString() == parent);
    }
}
