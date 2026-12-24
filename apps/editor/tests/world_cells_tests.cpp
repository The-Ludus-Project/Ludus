// World cells (OW2) through the Editor: a saved World cooks into the same cells whatever the order of its entities, an
// edit across the negative seam leaves other cells alone, and a refused cook names its repair and keeps the previous
// manifest. The partition rules themselves are tested in modules/content/world_cell_cook/tests.
#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/world_cells.h"
#include "internal/world_cells_dialog.h"
#include "internal/world_document.h"
#include "internal/world_renderable.h"
#include "internal/world_workspace.h"
#include "scene_fixture.h"

#include <ludus/content/world_cells/world_cells.h>
#include <ludus/platform/entropy.h>

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
using namespace Qt::StringLiterals;
using foundation::float64;
using foundation::int32;

constexpr int32 WAIT_MILLISECONDS = 20'000;

/// A project folder with one saved built-in World.
struct CellProject final
{
    QTemporaryDir Directory;
    QString Root;
    QString RelativeWorld = QStringLiteral("cells.world.json");
    WorldDocument World;

    CellProject()
    {
        REQUIRE(Directory.isValid() == true);
        Root = QFileInfo(Directory.path()).canonicalFilePath();
        QByteArray schema;
        QString error;
        REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
        REQUIRE(World.LoadSchema(schema, error) == true);
        REQUIRE(World.New(error) == true);
    }

    [[nodiscard]] QString GetPath(const QString& name) const
    {
        return QDir(Root).filePath(name);
    }

    QString Create(const QString& preset, float64 x, float64 z)
    {
        QString id;
        QString error;
        REQUIRE(CreateWorldObject(World, platform::GetSystemEntropySource(), preset, id, error) == true);
        Move(id, x, z);
        return id;
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): X, then Z
    void Move(const QString& id, float64 x, float64 z)
    {
        EditComponent(id, "transform"_L1, {{"x"_L1, x}, {"z"_L1, z}});
    }

    void EditComponent(const QString& id, QLatin1StringView component, const QJsonObject& values)
    {
        const QJsonObject entity = World.Entity(id);
        QJsonObject components = entity.value("components"_L1).toObject();
        QJsonObject record = components.value(component).toObject();
        for (QJsonObject::const_iterator value = values.constBegin(); value != values.constEnd(); ++value)
        {
            record.insert(value.key(), value.value());
        }
        components.insert(component, record);
        QString error;
        const bool isEdited = World.Edit(id, components, entity.value("name"_L1).toString(), error);
        INFO(error.toStdString());
        REQUIRE(isEdited == true);
    }

    /// Make button switch light when the player interacts with it.
    void ConnectSwitch(const QString& button, const QString& light)
    {
        QString error;
        REQUIRE(World.Attach(button, error, QStringLiteral("onInteract")) == true);
        EditComponent(button, "onInteract"_L1, {{"light"_L1, light}});
    }

    void Save() const
    {
        const QByteArray bytes = World.Encode();
        QFile file(GetPath(RelativeWorld));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(bytes) == bytes.size());
    }

    /// Save, then cook as the headless command does.
    [[nodiscard]] int32 CookSaved(const QString& destination, const QString& report = {}) const
    {
        Save();
        QStringList arguments{Root, RelativeWorld, GetPath(destination)};
        if (report.isEmpty() == false)
        {
            arguments.append(GetPath(report));
        }
        return RunWorldCellsCook(arguments);
    }

    [[nodiscard]] QByteArray Read(const QString& name) const
    {
        QFile file(GetPath(name));
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        return file.readAll();
    }

    [[nodiscard]] WorldCellsResult Cook() const
    {
        return CookWorldCells(Root, RelativeWorld, World);
    }
};

QJsonObject FindRecord(const QJsonArray& records, QLatin1StringView member, const QJsonValue& value)
{
    for (const QJsonValue record : records)
    {
        if (record.toObject().value(member) == value)
        {
            return record.toObject();
        }
    }
    return {};
}

QJsonObject FindObject(const QJsonObject& report, const QString& id)
{
    return FindRecord(report.value("objects"_L1).toArray(), "id"_L1, id);
}

QString GetCellIdentity(const QJsonObject& report, int32 x, int32 z)
{
    return FindRecord(report.value("cells"_L1).toArray(), "address"_L1, QJsonArray{x, z})
        .value("identity"_L1)
        .toString();
}

QStringList GetCellObjects(const QJsonObject& report, int32 x, int32 z)
{
    QStringList ids;
    const QJsonObject cell = FindRecord(report.value("cells"_L1).toArray(), "address"_L1, QJsonArray{x, z});
    for (const QJsonValue object : cell.value("objects"_L1).toArray())
    {
        ids.append(object.toObject().value("id"_L1).toString());
    }
    return ids;
}
} // namespace

TEST_CASE("The component limit bounds a project schema, not the components the engine adds",
          "[editor][world][world-cells]")
{
    constexpr int32 MAXIMUM_COMPONENTS = 16;
    const auto load = [](int32 count) {
        QJsonArray components;
        for (int32 i = 0; i < count; ++i)
        {
            components.append(QJsonObject{{"id"_L1, QStringLiteral("part%1").arg(i)},
                                          {"label"_L1, "Part"_L1},
                                          {"help"_L1, "A project component."_L1},
                                          {"required"_L1, false},
                                          {"properties"_L1, QJsonArray{}}});
        }
        const QJsonObject schema{{"version"_L1, 1},
                                 {"id"_L1, "project.schema"_L1},
                                 {"label"_L1, "Project"_L1},
                                 {"components"_L1, components},
                                 {"assets"_L1, QJsonArray{}}};
        WorldDocument world;
        QString error;
        const bool isLoaded = world.LoadSchema(QJsonDocument(schema).toJson(), error);
        CHECK(isLoaded == error.isEmpty());
        return isLoaded;
    };
    CHECK(load(MAXIMUM_COMPONENTS) == true);
    CHECK(load(MAXIMUM_COMPONENTS + 1) == false);
    const CellProject project;
    CHECK(project.World.Schema().value("components"_L1).toArray().size() > MAXIMUM_COMPONENTS);
    CHECK(project.World.Component(GetAlwaysLoadedComponentId()).isEmpty() == false);
}

TEST_CASE("A saved World cooks headlessly into the same cells whatever the order of its entities",
          "[editor][world][world-cells]")
{
    CellProject project;
    const QString west = project.Create(QStringLiteral("Cube"), -300, 40);
    const QString seam = project.Create(QStringLiteral("Cube"), -64, 40);
    const QString east = project.Create(QStringLiteral("Cube"), 300, 40);
    REQUIRE(project.CookSaved(QStringLiteral("cells.luwcm"), QStringLiteral("before.json")) == 0);
    const QByteArray manifest = project.Read(QStringLiteral("cells.luwcm"));
    const QJsonObject before = QJsonDocument::fromJson(project.Read(QStringLiteral("before.json"))).object();
    CHECK(GetCellObjects(before, -3, 0) == QStringList{west});
    CHECK(GetCellObjects(before, -1, 0) == QStringList{seam});
    CHECK(GetCellObjects(before, 2, 0) == QStringList{east});
    CHECK(FindObject(before, seam).value("owner"_L1) == QJsonValue(QJsonArray{-1, 0}));

    // The same World saved with its entities reversed.
    const QJsonObject draft = project.World.Draft();
    QJsonArray reversed;
    for (const QJsonValue entity : draft.value("entities"_L1).toArray())
    {
        reversed.prepend(entity);
    }
    QJsonObject reordered = draft;
    reordered.insert("entities"_L1, reversed);
    QString error;
    REQUIRE(project.World.Restore(reordered, error, "Reorder") == true);
    REQUIRE(project.CookSaved(QStringLiteral("reordered.luwcm")) == 0);
    CHECK(project.Read(QStringLiteral("reordered.luwcm")) == manifest);

    // Move the middle cube across X = 0. Its old and new cells change; the other two keep their identities, and a cook
    // over the previous manifest equals a clean one.
    project.Move(seam, 64, 40);
    REQUIRE(project.CookSaved(QStringLiteral("cells.luwcm"), QStringLiteral("after.json")) == 0);
    REQUIRE(project.CookSaved(QStringLiteral("clean.luwcm")) == 0);
    CHECK(project.Read(QStringLiteral("cells.luwcm")) == project.Read(QStringLiteral("clean.luwcm")));
    const QJsonObject after = QJsonDocument::fromJson(project.Read(QStringLiteral("after.json"))).object();
    CHECK(GetCellObjects(after, -1, 0).isEmpty() == true);
    CHECK(GetCellObjects(after, 0, 0) == QStringList{seam});
    CHECK(GetCellIdentity(before, -3, 0).isEmpty() == false);
    CHECK(GetCellIdentity(after, -3, 0) == GetCellIdentity(before, -3, 0));
    CHECK(GetCellIdentity(after, 2, 0) == GetCellIdentity(before, 2, 0));
    CHECK(after.value("alwaysLoaded"_L1) == before.value("alwaysLoaded"_L1));
}

TEST_CASE("World cells keep whole-World entities loaded and hold a wide mesh in every cell it touches",
          "[editor][world][world-cells]")
{
    CellProject project;
    const QString sun = project.Create(QStringLiteral("Directional Light"), 500, 500);
    const QString player = project.Create(QStringLiteral("First Person Player"), 500, 500);
    const QString bridge = project.Create(QStringLiteral("Cube"), 0, 40);
    project.EditComponent(bridge, "transform"_L1, {{"sx"_L1, 200}});
    const QString lamp = project.Create(QStringLiteral("Point Light"), 126, 300);
    project.EditComponent(lamp, "light"_L1, {{"range"_L1, 10}});
    const QString landmark = project.Create(QStringLiteral("Cube"), 1000, 1000);
    QString error;
    REQUIRE(project.World.Attach(landmark, error, GetAlwaysLoadedComponentId()) == true);

    const WorldCellsResult result = project.Cook();
    INFO(result.Problem.toStdString());
    REQUIRE(result.Status == WorldCellsStatus::Cooked);
    const QJsonObject report = DescribeWorldCells(result.Manifest);
    CHECK(FindObject(report, sun).value("residency"_L1) == "world-wide"_L1);
    CHECK(FindObject(report, player).value("residency"_L1) == "world-wide"_L1);
    CHECK(FindObject(report, landmark).value("residency"_L1) == "pinned"_L1);
    CHECK(GetCellObjects(report, -1, 0) == QStringList{bridge});
    CHECK(GetCellObjects(report, 0, 0) == QStringList{bridge});
    CHECK(FindObject(report, bridge).value("owner"_L1) == QJsonValue(QJsonArray{0, 0}));
    // The lamp stands in cell 0 and lights cell 1.
    CHECK(GetCellObjects(report, 0, 2) == QStringList{lamp});
    CHECK(GetCellObjects(report, 1, 2) == QStringList{lamp});
    CHECK(result.Summary.AlwaysLoadedObjects == 3);
    CHECK(result.Summary.PinnedObjects == 1);
    CHECK(result.Summary.SpanningObjects == 2);
    // The cube mesh ships with the engine, so it stays a named external reference.
    const QJsonObject mesh = FindObject(report, bridge).value("references"_L1).toArray().first().toObject();
    CHECK(mesh.value("relation"_L1) == "renderable.mesh"_L1);
    CHECK(mesh.value("kind"_L1) == "external"_L1);
}

TEST_CASE("A broken World reference is refused by name and keeps the published cells", "[editor][world][world-cells]")
{
    CellProject project;
    const QString button = project.Create(QStringLiteral("Cube"), 0, 0);
    const QString lamp = project.Create(QStringLiteral("Point Light"), 4, 0);
    project.ConnectSwitch(button, lamp);
    REQUIRE(project.CookSaved(QStringLiteral("cells.luwcm")) == 0);
    const QByteArray published = project.Read(QStringLiteral("cells.luwcm"));

    QString error;
    REQUIRE(project.World.RemoveEntity(lamp, error) == true);
    CHECK(project.CookSaved(QStringLiteral("cells.luwcm"), QStringLiteral("report.json")) == 1);
    CHECK(project.Read(QStringLiteral("cells.luwcm")) == published);
    CHECK(QFile::exists(project.GetPath(QStringLiteral("report.json"))) == false);
    const WorldCellsResult result = project.Cook();
    CHECK(result.Status == WorldCellsStatus::Failed);
    CHECK(result.Problem.contains(button) == true);
    CHECK(result.Problem.contains("onInteract.light"_L1) == true);
    CHECK(result.Problem.contains(lamp) == true);

    CHECK(RunWorldCellsCook({project.Root}) == 2);
    CHECK(project.CookSaved(QStringLiteral("cells.world.json")) == 1);
    WorldDocument reopened;
    CHECK(LoadSavedProjectWorld(project.Root, project.RelativeWorld, reopened, error) == true);
}

TEST_CASE("Entities that must load together over too many cells are named with a pin repair",
          "[editor][world][world-cells]")
{
    CellProject project;
    const QString button = project.Create(QStringLiteral("Cube"), 0, 0);
    const QString lamp = project.Create(QStringLiteral("Point Light"), 5000, 0);
    project.ConnectSwitch(button, lamp);
    const WorldCellsResult refused = project.Cook();
    REQUIRE(refused.Status == WorldCellsStatus::OversizedGroups);
    REQUIRE(refused.Groups.size() == 1);
    CHECK(refused.Groups.first().HasTooManyCells == true);
    CHECK(refused.Groups.first().MemberKeys.contains(button) == true);
    CHECK(refused.Groups.first().MemberKeys.contains(lamp) == true);
    CHECK(refused.Problem.contains(button) == true);
    CHECK(refused.Problem.contains("Always Loaded"_L1) == true);
    REQUIRE(refused.SuggestedPinKeys.isEmpty() == false);

    QString error;
    REQUIRE(project.World.AttachToEntities(refused.SuggestedPinKeys, error, GetAlwaysLoadedComponentId()) == true);
    const WorldCellsResult repaired = project.Cook();
    INFO(repaired.Problem.toStdString());
    CHECK(repaired.Status == WorldCellsStatus::Cooked);
    // Play loads the whole World, so the pin is not reported as something Play leaves out.
    CHECK(CollectRasterPlayOmissions(project.World).isEmpty() == true);
}

TEST_CASE("World cells place an imported mesh with its asset dependencies", "[editor][world][world-cells]")
{
    CellProject project;
    QString error;
    const QString source = project.GetPath(QStringLiteral("source"));
    REQUIRE(CopyTree(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/content/scene_cook/tests/fixtures/gltf/maps"),
                     source) == true);
    const QString levelPath = QStringLiteral("scenes/import.lulevel");
    REQUIRE(PrepareImportedLevel(project.Root, levelPath, source, error, "scene.gltf") == true);
    const QJsonObject level = QJsonDocument::fromJson(project.Read(levelPath)).object();
    const QString prop = level.value("objects"_L1).toArray().first().toObject().value("id"_L1).toString();
    REQUIRE(project.World.ImportScene(level, error) == true);
    const QJsonObject entity = project.World.Entity(prop);
    QJsonObject placement = project.World.ScenePlacement(entity);
    placement.insert("position"_L1, QJsonArray{-200, 0, 10});
    REQUIRE(project.World.Edit(prop,
                               entity.value("components"_L1).toObject(),
                               entity.value("name"_L1).toString(),
                               error,
                               &placement) == true);

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the object, then the asset kind
    const auto findLevel = [](const QJsonObject& report, const QString& object, const QString& kind) {
        for (const QJsonValue value : FindObject(report, object).value("dependencies"_L1).toArray())
        {
            const QString id = value.toObject().value("id"_L1).toString();
            const QJsonObject asset = FindRecord(report.value("dependencies"_L1).toArray(), "id"_L1, id);
            if (asset.value("kind"_L1).toString() == kind)
            {
                return value.toObject().value("level"_L1).toString();
            }
        }
        return QString();
    };
    WorldCellsResult result = project.Cook();
    INFO(result.Problem.toStdString());
    REQUIRE(result.Status == WorldCellsStatus::Cooked);
    QJsonObject report = DescribeWorldCells(result.Manifest);
    CHECK(FindObject(report, prop).value("owner"_L1) == QJsonValue(QJsonArray{-2, 0}));
    CHECK(findLevel(report, prop, QStringLiteral("mesh")) == "optional"_L1);
    CHECK(findLevel(report, prop, QStringLiteral("material")) == "optional"_L1);
    CHECK(findLevel(report, prop, QStringLiteral("texture")) == "optional"_L1);
    const QString import = level.value("imports"_L1).toArray().first().toString();
    CHECK(FindObject(report, import).value("residency"_L1) == "world-wide"_L1);

    // The World owns this material, yet the cell that shows it has to change with it.
    const QString identity = GetCellIdentity(report, -2, 0);
    const QString material = project.World.GetMaterialResourceId(project.World.ScenePlacement(entity));
    REQUIRE(project.World.DefineSceneMaterial(material,
                                              {{"model"_L1, "diffuse"_L1}, {"base_color"_L1, QJsonArray{1, 1, 1}}},
                                              error) == true);
    result = project.Cook();
    INFO(result.Problem.toStdString());
    REQUIRE(result.Status == WorldCellsStatus::Cooked);
    report = DescribeWorldCells(result.Manifest);
    CHECK(identity.isEmpty() == false);
    CHECK(GetCellIdentity(report, -2, 0) != identity);
    CHECK(findLevel(report, prop, QStringLiteral("texture")).isEmpty() == true);

    // Collision reads the mesh, so activation has to wait for it.
    REQUIRE(project.World.Attach(prop, error, GetStaticColliderComponentId()) == true);
    result = project.Cook();
    REQUIRE(result.Status == WorldCellsStatus::Cooked);
    report = DescribeWorldCells(result.Manifest);
    CHECK(findLevel(report, prop, QStringLiteral("mesh")) == "required"_L1);

    // Interaction swings the mesh about its origin, so its bounds grow to hold every angle.
    const QJsonArray still = FindObject(report, prop).value("minimum"_L1).toArray();
    REQUIRE(project.World.Attach(prop, error, QStringLiteral("interactSequence")) == true);
    project.EditComponent(prop, "interactSequence"_L1, {{"clip"_L1, "sequences/door.luseq"_L1}});
    result = project.Cook();
    INFO(result.Problem.toStdString());
    REQUIRE(result.Status == WorldCellsStatus::Cooked);
    report = DescribeWorldCells(result.Manifest);
    CHECK(FindObject(report, prop).value("minimum"_L1).toArray()[1].toDouble() < still[1].toDouble());
}

TEST_CASE("Cook World Cells keeps distant entities loaded in one undoable edit", "[editor][world][world-cells]")
{
    CellProject project;
    const QString button = project.Create(QStringLiteral("Cube"), 0, 0);
    const QString lamp = project.Create(QStringLiteral("Point Light"), 5000, 0);
    project.ConnectSwitch(button, lamp);
    project.Save();
    WorldWorkspace workspace;
    workspace.SetProject(project.Root, 1);
    REQUIRE(workspace.Open(project.GetPath(project.RelativeWorld)) == true);
    REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.CanSave() == true; }, WAIT_MILLISECONDS) == true);
    const QJsonObject before = workspace.Document().Draft();
    QAction* cookOrNull = workspace.findChild<QAction*>(QStringLiteral("worldCookCells"));
    REQUIRE(cookOrNull != nullptr);

    // The dialog runs its own event loop, so a timer plays the user: confirm the listed repair, then close.
    QStringList statuses;
    QString listed;
    bool hasConfirmed = false;
    QTimer user;
    QObject::connect(&user, &QTimer::timeout, &workspace, [&]() {
        WorldCellsDialog* dialogOrNull = workspace.findChild<WorldCellsDialog*>(QStringLiteral("worldCellsDialog"));
        if (dialogOrNull == nullptr || dialogOrNull->IsCooking() == true)
        {
            return;
        }
        statuses.append(dialogOrNull->findChild<QLabel*>(QStringLiteral("worldCellsStatus"))->text());
        QPushButton* keepOrNull = dialogOrNull->findChild<QPushButton*>(QStringLiteral("worldCellsKeepLoaded"));
        if (hasConfirmed == false && keepOrNull->isVisible() == true)
        {
            hasConfirmed = true;
            CHECK(keepOrNull->isDefault() == false);
            listed = dialogOrNull->findChild<QListWidget*>(QStringLiteral("worldCellsPins"))->item(0)->text();
            keepOrNull->click();
            return;
        }
        user.stop();
        dialogOrNull->reject();
    });
    constexpr int32 POLL_MILLISECONDS = 20;
    user.start(POLL_MILLISECONDS);
    cookOrNull->trigger();
    REQUIRE(hasConfirmed == true);
    REQUIRE(statuses.size() == 2);
    CHECK(statuses.first().contains("must load together"_L1) == true);
    CHECK(statuses.last().contains("Cells: "_L1) == true);
    CHECK(statuses.last().contains("not saved"_L1) == true);
    CHECK(listed.isEmpty() == false);
    CHECK(QFile::exists(GetWorldCellsPath(project.Root, project.RelativeWorld)) == true);
    CHECK(workspace.Document().Draft() != before);
    REQUIRE(workspace.CanUndo() == true);
    workspace.Undo();
    CHECK(workspace.Document().Draft() == before);
    workspace.StopPreview();
}
} // namespace ludus::editor::tests
