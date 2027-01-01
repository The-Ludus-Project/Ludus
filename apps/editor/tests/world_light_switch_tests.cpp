#include "internal/builtin_world.h"
#include "internal/inspector_section.h"
#include "internal/level_workspace.h"
#include "internal/light_switches.h"
#include "internal/material_inspection.h"
#include "internal/playable_world.h"
#include "internal/preview_lighting.h"
#include "internal/render_graph_preview.h"
#include "internal/world_lights_panel.h"
#include "internal/world_materials_panel.h"
#include "internal/world_renderable.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/platform/entropy.h>
#include <ludus/runtime/resources/scene.h>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QScrollBar>
#include <QString>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QVector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace renderer = ludus::graphics::renderer;

constexpr int32 SETTLE_TIMEOUT_MILLISECONDS = 10000;

void WriteFixtureFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Two emitter groups (one specified by power) with different radiance, one point light and a floor.
void WriteSwitchSource(const QString& path)
{
    WriteFixtureFile(path,
                     QByteArrayLiteral("LookAt 0 2 5  0 0 0  0 1 0\n"
                                       "Camera \"perspective\" \"float fov\" [45]\nWorldBegin\n"
                                       "LightSource \"point\" \"rgb I\" [3 1 2] \"point3 from\" [0 2 0]\n"
                                       "AttributeBegin\n"
                                       "AreaLightSource \"diffuse\" \"rgb L\" [4 4 4]\n"
                                       "Shape \"trianglemesh\" \"point3 P\" [-1 2 -1  -1 2 0  0 2 0  0 2 -1]\n"
                                       "\"integer indices\" [0 1 2  0 2 3]\n"
                                       "AttributeEnd\n"
                                       "AttributeBegin\n"
                                       "AreaLightSource \"diffuse\" \"rgb L\" [1 2 1] \"float power\" [20]\n"
                                       "Shape \"trianglemesh\" \"point3 P\" [1 2 1  1 2 2  2 2 2  2 2 1]\n"
                                       "\"integer indices\" [0 1 2  0 2 3]\n"
                                       "AttributeEnd\n"
                                       "Material \"diffuse\" \"rgb reflectance\" [.6 .5 .4]\n"
                                       "Shape \"trianglemesh\" \"point3 P\" [-3 0 -3  3 0 -3  3 0 3  -3 0 3]\n"
                                       "\"integer indices\" [0 1 2  0 2 3]\n"));
    WriteFixtureFile(QDir(QFileInfo(path).absolutePath()).filePath(QStringLiteral("LICENSE.txt")),
                     QByteArrayLiteral("CC0 synthetic fixture\n"));
}

void WaitForWorld(WorldWorkspace& inoutWorkspace)
{
    REQUIRE(QTest::qWaitFor([&inoutWorkspace]() { return inoutWorkspace.CanSave() == true; },
                            SETTLE_TIMEOUT_MILLISECONDS) == true);
}

ToolingPaths MakeSceneTools()
{
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    return tools;
}

void CreateImportedWorld(const QString& root, const QString& path, const QString& source)
{
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(path) == true);
    REQUIRE(workspace.ImportScene(source) == true);
    WaitForWorld(workspace);
    REQUIRE(workspace.Save() == true);
    WaitForWorld(workspace);
    REQUIRE(workspace.Dirty() == false);
    workspace.StopPreview();
}

/// Row index of the first row of `origin` in the panel, or -1.
qsizetype FindRow(const WorldLightsPanel& panel, WorldLightOrigin origin, qsizetype skip = 0)
{
    const QVector<WorldLightRow>& rows = panel.GetRows();
    for (qsizetype i = 0; i < rows.size(); ++i)
    {
        if (rows[i].Origin == origin && skip-- == 0)
        {
            return i;
        }
    }
    return -1;
}

void SetRowChecked(WorldLightsPanel& inoutPanel, qsizetype row, bool isChecked)
{
    QTreeWidget* treeOrNull = inoutPanel.findChild<QTreeWidget*>(QStringLiteral("worldLights"));
    REQUIRE(treeOrNull != nullptr);
    QTreeWidgetItem* itemOrNull = treeOrNull->topLevelItem(static_cast<int32>(row));
    REQUIRE(itemOrNull != nullptr);
    itemOrNull->setCheckState(0, isChecked == true ? Qt::Checked : Qt::Unchecked);
}

/// Select only `row` in the light list, as a click does.
void SelectRow(WorldLightsPanel& inoutPanel, qsizetype row)
{
    QTreeWidget* treeOrNull = inoutPanel.findChild<QTreeWidget*>(QStringLiteral("worldLights"));
    REQUIRE(treeOrNull != nullptr);
    QTreeWidgetItem* itemOrNull = treeOrNull->topLevelItem(static_cast<int32>(row));
    REQUIRE(itemOrNull != nullptr);
    treeOrNull->setCurrentItem(itemOrNull);
}

void ClickCommand(WorldLightsPanel& inoutPanel, const QString& name, qsizetype selectedRow = -1)
{
    if (selectedRow >= 0)
    {
        QTreeWidget* treeOrNull = inoutPanel.findChild<QTreeWidget*>(QStringLiteral("worldLights"));
        REQUIRE(treeOrNull != nullptr);
        QTreeWidgetItem* itemOrNull = treeOrNull->topLevelItem(static_cast<int32>(selectedRow));
        REQUIRE(itemOrNull != nullptr);
        treeOrNull->clearSelection();
        itemOrNull->setSelected(true);
    }
    QPushButton* buttonOrNull = inoutPanel.findChild<QPushButton*>(name);
    REQUIRE(buttonOrNull != nullptr);
    REQUIRE(buttonOrNull->isEnabled() == true);
    buttonOrNull->click();
}

/// Whether every surface of the emitter group `sourceId` presents zero emission and no emission power.
bool IsEmitterSwitchedOff(const RenderScene& scene, uint64 sourceId)
{
    bool hasSurface = false;
    for (usize i = 0; i < scene.Definition->Materials.GetSize(); ++i)
    {
        if (scene.Definition->Materials[i].AreaSourceId != sourceId)
        {
            continue;
        }
        hasSurface = true;
        const PreviewSurface& surface = scene.Surfaces[static_cast<qsizetype>(i)];
        if (surface.Emission != math::Vector3{} || surface.HasEmissionPower == true)
        {
            return false;
        }
    }
    return hasSurface;
}

/// Whether the emitter group's surfaces present their cooked emission.
bool IsEmitterOn(const RenderScene& scene, uint64 sourceId)
{
    for (usize i = 0; i < scene.Definition->Materials.GetSize(); ++i)
    {
        const ludus::resources::SceneMaterial& material = scene.Definition->Materials[i];
        if (material.AreaSourceId == sourceId &&
            (scene.Surfaces[static_cast<qsizetype>(i)].Emission == material.Emission) == false)
        {
            return false;
        }
    }
    return true;
}

/// The render-graph extraction: no error material, and `sourceId` emits nothing in any resolved material.
void CheckExtraction(const RenderScene& scene, uint64 switchedOffSourceIdOrZero, usize expectedLightCount)
{
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
    CHECK(extraction.ShaderInputs.Lights.GetSize() == expectedLightCount);
    for (qsizetype i = 0; i < extraction.Scene.Objects.size(); ++i)
    {
        const PreviewObject& object = extraction.Scene.Objects[i];
        const renderer::SceneShaderMaterial& material = extraction.Materials[extraction.MaterialOverrides[i]];
        CHECK(material.HasError == false);
        if (switchedOffSourceIdOrZero != 0 && object.Surface >= 0 &&
            scene.Definition->Materials[static_cast<usize>(object.Surface)].AreaSourceId == switchedOffSourceIdOrZero)
        {
            CHECK(material.Emission == math::Vector3{});
        }
    }
}
/// Fails for every pair of shown child widgets of page that overlap, and for any that leaves the page.
void CheckNoOverlappingChildren(const QWidget& page)
{
    QVector<const QWidget*> shown;
    for (const QWidget* childOrNull : page.findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
    {
        if (childOrNull->isVisible() == true && childOrNull->isWindow() == false)
        {
            shown.append(childOrNull);
        }
    }
    REQUIRE(shown.isEmpty() == false);
    for (qsizetype first = 0; first < shown.size(); ++first)
    {
        INFO(shown[first]->objectName().toStdString()
             << " at " << shown[first]->geometry().x() << "," << shown[first]->geometry().y() << " "
             << shown[first]->geometry().width() << "x" << shown[first]->geometry().height());
        CHECK(page.rect().contains(shown[first]->geometry()) == true);
        for (qsizetype second = first + 1; second < shown.size(); ++second)
        {
            INFO("overlaps " << shown[second]->objectName().toStdString());
            CHECK(shown[first]->geometry().intersects(shown[second]->geometry()) == false);
        }
    }
}
} // namespace

TEST_CASE("Light source names round-trip through their World spelling", "[editor][world][lighting][light-switches]")
{
    uint64 parsed = 7;
    CHECK(FormatLightSourceId(0x0123456789abcdefULL) == QStringLiteral("0123456789abcdef"));
    CHECK(TryParseLightSourceId(QStringLiteral("0123456789abcdef"), parsed) == true);
    CHECK(parsed == 0x0123456789abcdefULL);
    for (const QString& invalid : {QStringLiteral("0123456789ABCDEF"),
                                   QStringLiteral("0123456789abcde"),
                                   QStringLiteral("0123456789abcdef0"),
                                   QStringLiteral("0123456789abcdeg"),
                                   QString()})
    {
        uint64 preserved = 7;
        CHECK(TryParseLightSourceId(invalid, preserved) == false);
        CHECK(preserved == 7);
    }
    LightSwitchSet set;
    set.Disabled = {{LightSourceKind::Light, 3},
                    {LightSourceKind::Emitter, 9},
                    {LightSourceKind::Emitter, 2},
                    {LightSourceKind::Emitter, 9},
                    {LightSourceKind::Emitter, 0}};
    NormalizeLightSwitches(set);
    const QVector<LightSourceKey> expected{{LightSourceKind::Emitter, 2},
                                           {LightSourceKind::Emitter, 9},
                                           {LightSourceKind::Light, 3}};
    CHECK(set.Disabled == expected);
}

TEST_CASE("Imported emitters with a generated or missing object name read as numbered area lights",
          "[editor][world][lighting][light-switches]")
{
    CHECK(GetEmitterLabel(QStringLiteral("Imported object 3"), 2) == QStringLiteral("Area light 2"));
    CHECK(GetEmitterLabel(QString(), 1) == QStringLiteral("Area light 1"));
    CHECK(GetEmitterLabel(QStringLiteral("Ceiling panel"), 1) == QStringLiteral("Ceiling panel"));
    CHECK(GetEmitterLabel(QStringLiteral("Imported object 3 north"), 4) == QStringLiteral("Imported object 3 north"));
}

TEST_CASE("A substitute light keeps the brightness of the image part its lamp shows",
          "[editor][world][lighting][substitute-light]")
{
    // A one-metre square whose texture coordinates stay inside the red half of a red and black image.
    constexpr const char* LAMP = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
        "nodes":[{"mesh":0,"name":"Lamp"}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2,"material":0}]}],
        "materials":[{"name":"Shade","emissiveFactor":[1,1,1],"emissiveTexture":{"index":0}}],
        "textures":[{"source":0}],
        "images":[{"uri":"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAgAAAABCAIAAABsYngUAAAAD0lEQVR42mP4z8AAR8gAAE3LA/36LRsxAAAAAElFTkSuQmCC"}],
        "buffers":[{"byteLength":92,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAACAPwAAgD8AAAAAAAAAAAAAgD8AAAAAAAAAPgAAAD8AAMA+AAAAPwAAwD4AAAA/AAAAPgAAAD8AAAEAAgAAAAIAAwA="}],
        "bufferViews":[{"buffer":0,"byteLength":48},{"buffer":0,"byteOffset":48,"byteLength":32},
            {"buffer":0,"byteOffset":80,"byteLength":12}],
        "accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3"},
            {"bufferView":1,"componentType":5126,"count":4,"type":"VEC2"},
            {"bufferView":2,"componentType":5123,"count":6,"type":"SCALAR"}]})";
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = directory.filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString project = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/scene.gltf"));
    WriteFixtureFile(source, QByteArray(LAMP));
    const QString path = QDir(project).filePath(QStringLiteral("lamp.world.json"));
    CreateImportedWorld(project, path, source);

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(project, 1);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    WorldLightsPanel* lightsOrNull = workspace.findChild<WorldLightsPanel*>();
    REQUIRE(lightsOrNull != nullptr);
    const qsizetype emitterIndex = FindRow(*lightsOrNull, WorldLightOrigin::ImportedEmitter);
    REQUIRE(emitterIndex >= 0);
    constexpr double INTENSITY_TOLERANCE = 1e-4;
    const LevelWorkspace* levelOrNull = workspace.findChild<LevelWorkspace*>();
    REQUIRE(levelOrNull != nullptr);
    const RenderScene& lit = levelOrNull->PreviewScene();
    preview_lighting::Inputs raster;
    REQUIRE(preview_lighting::BuildInputs(lit, preview_lighting::MakeKey(lit), raster) == rhi::RasterStatus::Ready);
    // The Raster preview stands area lights in for the lamp. Their intensities, in nits times square metres, add up to
    // one square metre at one nit.
    double red = 0;
    double green = 0;
    for (ludus::foundation::usize i = 0; i < raster.Lights.Count; ++i)
    {
        const ludus::graphics::renderer::DirectLight& proxy = raster.Lights.Lights[i];
        red += static_cast<double>(proxy.Color.X * proxy.Intensity);
        green += static_cast<double>(proxy.Color.Y * proxy.Intensity);
    }
    CHECK(math::Abs(red - 1) < INTENSITY_TOLERANCE);
    CHECK(green == 0);

    REQUIRE(workspace.SelectEntity(lightsOrNull->GetRows()[emitterIndex].EntityKeys.value(0)) == true);
    QPushButton* addOrNull = workspace.findChild<QPushButton*>(QStringLiteral("worldAddSubstituteLight"));
    REQUIRE(addOrNull != nullptr);
    REQUIRE(addOrNull->menu() != nullptr);
    REQUIRE(addOrNull->menu()->actions().size() == 2);
    addOrNull->menu()->actions()[0]->trigger();
    WaitForWorld(workspace);
    const qsizetype lightIndex = FindRow(*lightsOrNull, WorldLightOrigin::WorldLight);
    REQUIRE(lightIndex >= 0);
    const QJsonObject light = workspace.Document()
                                  .Entity(lightsOrNull->GetRows()[lightIndex].EntityKeys.value(0))
                                  .value(QStringLiteral("components"))
                                  .toObject()
                                  .value(QStringLiteral("light"))
                                  .toObject();
    // One square metre at one nit emits pi lumens from one side, which a point light spreads over 4 pi steradians.
    // Averaging the whole image would halve it.
    constexpr double EXPECTED_CANDELA = 0.25;
    CHECK(math::Abs(light.value(QStringLiteral("intensity")).toDouble() - EXPECTED_CANDELA) < INTENSITY_TOLERANCE);
    CHECK(light.value(QStringLiteral("r")).toDouble() == 1);
    CHECK(light.value(QStringLiteral("g")).toDouble() == 0);
    CHECK(light.value(QStringLiteral("b")).toDouble() == 0);
}

TEST_CASE("World creates a substitute light and keeps its pose attached to the emissive mesh",
          "[editor][world][lighting][substitute-light]")
{
    const bool isSpot = GENERATE(false, true);
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = directory.filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString project = QFileInfo(projectPath).canonicalFilePath();
    REQUIRE(project.isEmpty() == false);
    const QString source = directory.filePath(QStringLiteral("source/scene.pbrt"));
    WriteSwitchSource(source);
    const QString path = QDir(project).filePath(QStringLiteral("fixture.world.json"));
    CreateImportedWorld(project, path, source);

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(project, 1);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    LevelWorkspace* levelOrNull = workspace.findChild<LevelWorkspace*>();
    WorldLightsPanel* lightsOrNull = workspace.findChild<WorldLightsPanel*>();
    REQUIRE(levelOrNull != nullptr);
    REQUIRE(lightsOrNull != nullptr);
    const qsizetype emitterIndex = FindRow(*lightsOrNull, WorldLightOrigin::ImportedEmitter);
    REQUIRE(emitterIndex >= 0);
    const WorldLightRow emitter = lightsOrNull->GetRows()[emitterIndex];
    REQUIRE(emitter.EntityKeys.size() == 1);
    const QString fixtureId = emitter.EntityKeys.first();
    REQUIRE(workspace.SelectEntity(fixtureId) == true);
    QPushButton* addOrNull = workspace.findChild<QPushButton*>(QStringLiteral("worldAddSubstituteLight"));
    REQUIRE(addOrNull != nullptr);
    REQUIRE(addOrNull->menu() != nullptr);
    REQUIRE(addOrNull->menu()->actions().size() == 2);
    addOrNull->menu()->actions()[isSpot == true ? 1 : 0]->trigger();
    WaitForWorld(workspace);

    const qsizetype lightIndex = FindRow(*lightsOrNull, WorldLightOrigin::WorldLight);
    REQUIRE(lightIndex >= 0);
    const WorldLightRow lightRow = lightsOrNull->GetRows()[lightIndex];
    CHECK(lightRow.KindLabel == (isSpot == true ? QStringLiteral("Spot light") : QStringLiteral("Point light")));
    CHECK(FindRow(*lightsOrNull, WorldLightOrigin::ImportedEmitter, 1) < 0);
    REQUIRE(lightRow.EntityKeys.size() == 1);
    const QString lightId = lightRow.EntityKeys.first();
    const RenderScene& preview = levelOrNull->PreviewScene();
    const ludus::resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(preview, fixtureId);
    REQUIRE(materialOrNull != nullptr);
    CHECK(materialOrNull->IsEmissionDisplayOnly == true);
    CHECK(materialOrNull->Emission != math::Vector3{});
    const WorldDocument& document = workspace.Document();
    const QJsonObject light = document.Entity(lightId)
                                  .value(QStringLiteral("components"))
                                  .toObject()
                                  .value(QStringLiteral("light"))
                                  .toObject();
    CHECK(light.value(WORLD_LIGHT_FIXTURE_MESH).toString() == fixtureId);
    const QJsonObject fixture = document.Entity(fixtureId);
    CHECK(ReadWorldSceneSlot(fixture).value(QStringLiteral("emission_mode")).toString() ==
          QStringLiteral("display_only"));

    const auto findLight = [&lightId](const RenderScene& scene) -> ludus::resources::SceneLight {
        REQUIRE(scene.Definition != nullptr);
        for (const ludus::resources::SceneLight& sourceLight : scene.Definition->Lights)
        {
            if (sourceLight.SourceId == ComputeEntitySourceId(lightId))
            {
                return sourceLight;
            }
        }
        FAIL("The composed scene did not contain the substitute light.");
        return {};
    };
    const ludus::resources::SceneLight initial = findLight(preview);
    CHECK(initial.Kind ==
          (isSpot == true ? ludus::resources::SceneLightKind::Spot : ludus::resources::SceneLightKind::Point));

    const double offsetMetres = 2;
    const QJsonArray originalPosition = ReadWorldSceneSlot(fixture).value(QStringLiteral("position")).toArray();
    REQUIRE(originalPosition.isEmpty() == false);
    REQUIRE(workspace.SelectEntity(fixtureId) == true);
    QLineEdit* xOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldField:scene/position0"));
    REQUIRE(xOrNull != nullptr);
    xOrNull->selectAll();
    QTest::keyClicks(xOrNull, QString::number(originalPosition[0].toDouble() + offsetMetres));
    REQUIRE(workspace.Apply() == true);
    WaitForWorld(workspace);
    constexpr float32 POSE_TOLERANCE = .001F;
    const ludus::resources::SceneLight presented = findLight(levelOrNull->PreviewScene());
    CHECK(math::Abs(presented.PositionWorld.X - initial.PositionWorld.X - static_cast<float32>(offsetMetres)) <
          POSE_TOLERANCE);
    CHECK(presented.PositionWorld.Y == initial.PositionWorld.Y);
    CHECK(presented.PositionWorld.Z == initial.PositionWorld.Z);

    WorldDocument moved = workspace.Document();
    QString error;
    // Exercise the same import assembly and final composition used by the Player export.
    const QString output = directory.filePath(QStringLiteral("fixture.luscn"));
    const QString manifest = directory.filePath(QStringLiteral("fixture.manifest.json"));
    RenderScene exported;
    const bool hasExported = ExportCookedWorldScene(project, moved, output, manifest, error, &exported);
    INFO(error.toStdString());
    REQUIRE(hasExported == true);
    CHECK(findLight(exported).PositionWorld == presented.PositionWorld);

    if (isSpot == true)
    {
        // The fixture has an identity imported basis. Turning it about +Z turns its +Y beam toward -X.
        const double quarterTurnDegrees = 90;
        const QJsonObject rotated = moved.Entity(fixtureId);
        QJsonObject movedFixture = ReadWorldSceneSlot(rotated);
        movedFixture.insert(QStringLiteral("rotation"), QJsonArray{0, 0, quarterTurnDegrees});
        REQUIRE(moved.Edit(fixtureId,
                           rotated.value(QStringLiteral("components")).toObject(),
                           fixture.value(QStringLiteral("name")).toString(),
                           error,
                           &movedFixture) == true);
        const QString rotatedPath = directory.filePath(QStringLiteral("rotated.luscn"));
        const QString rotatedManifest = directory.filePath(QStringLiteral("rotated.manifest.json"));
        REQUIRE(ExportCookedWorldScene(project, moved, rotatedPath, rotatedManifest, error, &exported) == true);
        const math::Vector3 directionWorld = findLight(exported).DirectionWorld;
        CHECK(math::Abs(directionWorld.X + 1) < POSE_TOLERANCE);
        CHECK(math::Abs(directionWorld.Y) < POSE_TOLERANCE);
        CHECK(math::Abs(directionWorld.Z) < POSE_TOLERANCE);
    }

    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(findLight(levelOrNull->PreviewScene()).PositionWorld == initial.PositionWorld);
    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(workspace.Document().Entity(lightId).isEmpty() == true);
    CHECK(ReadWorldSceneSlot(workspace.Document().Entity(fixtureId)).contains(QStringLiteral("emission_mode")) ==
          false);
    CHECK(FindRow(*lightsOrNull, WorldLightOrigin::ImportedEmitter, 1) >= 0);
}

TEST_CASE("World links several existing lights in one edit and keeps their world poses",
          "[editor][world][lighting][substitute-light]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = directory.filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString project = QFileInfo(projectPath).canonicalFilePath();
    REQUIRE(project.isEmpty() == false);
    const QString source = directory.filePath(QStringLiteral("source/scene.pbrt"));
    WriteSwitchSource(source);
    const QString file = QStringLiteral("fixture.world.json");
    const QString path = QDir(project).filePath(file);
    CreateImportedWorld(project, path, source);

    WorldDocument seed;
    QString error;
    REQUIRE(LoadSavedProjectWorld(project, file, seed, error) == true);
    QString lightId;
    const QString lightName = QStringLiteral("Existing Light");
    REQUIRE(seed.CreateEntity(ludus::platform::GetSystemEntropySource(), error, lightName, lightId) == true);
    REQUIRE(seed.Attach(lightId, error, QStringLiteral("light")) == true);
    REQUIRE(seed.Attach(lightId, error, QStringLiteral("transform")) == true);
    QJsonObject components = seed.Entity(lightId).value(QStringLiteral("components")).toObject();
    QJsonObject light = components.value(QStringLiteral("light")).toObject();
    light.insert(QStringLiteral("kind"), QStringLiteral("spot"));
    components.insert(QStringLiteral("light"), light);
    QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
    transform.insert(QStringLiteral("x"), 3);
    transform.insert(QStringLiteral("rx"), 25);
    transform.insert(QStringLiteral("ry"), -40);
    transform.insert(QStringLiteral("rz"), 8);
    components.insert(QStringLiteral("transform"), transform);
    REQUIRE(seed.Edit(lightId, components, lightName, error) == true);
    QString pointId;
    // Two lights added from the same preset share a name.
    const QString& pointName = lightName;
    REQUIRE(seed.CreateEntity(ludus::platform::GetSystemEntropySource(), error, pointName, pointId) == true);
    REQUIRE(seed.Attach(pointId, error, QStringLiteral("light")) == true);
    REQUIRE(seed.Attach(pointId, error, QStringLiteral("transform")) == true);
    WriteFixtureFile(path, seed.Encode());

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(project, 1);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    LevelWorkspace* levelOrNull = workspace.findChild<LevelWorkspace*>();
    WorldLightsPanel* lightsOrNull = workspace.findChild<WorldLightsPanel*>();
    REQUIRE(levelOrNull != nullptr);
    REQUIRE(lightsOrNull != nullptr);
    const qsizetype emitterIndex = FindRow(*lightsOrNull, WorldLightOrigin::ImportedEmitter);
    REQUIRE(emitterIndex >= 0);
    const QString fixtureId = lightsOrNull->GetRows()[emitterIndex].EntityKeys.value(0);
    REQUIRE(fixtureId.isEmpty() == false);
    const auto findLight = [levelOrNull](const QString& id) -> ludus::resources::SceneLight {
        const RenderScene& scene = levelOrNull->PreviewScene();
        REQUIRE(scene.Definition != nullptr);
        for (const ludus::resources::SceneLight& sceneLight : scene.Definition->Lights)
        {
            if (sceneLight.SourceId == ComputeEntitySourceId(id))
            {
                return sceneLight;
            }
        }
        FAIL("The existing light’s source identity changed.");
        return {};
    };
    const ludus::resources::SceneLight original = findLight(lightId);
    const ludus::resources::SceneLight originalPoint = findLight(pointId);
    REQUIRE(workspace.SelectEntity(fixtureId) == true);
    QLineEdit* fixtureRotationOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldField:scene/rotation2"));
    REQUIRE(fixtureRotationOrNull != nullptr);
    fixtureRotationOrNull->selectAll();
    QTest::keyClicks(fixtureRotationOrNull, QStringLiteral("90"));
    REQUIRE(workspace.Apply() == true);
    WaitForWorld(workspace);

    QPushButton* linkOrNull = workspace.findChild<QPushButton*>(QStringLiteral("worldLinkSubstituteLight"));
    REQUIRE(linkOrNull != nullptr);
    const QJsonObject beforeLinks = workspace.Document().Draft();
    WorldDocument staged = workspace.Document();
    CHECK(LinkWorldSubstituteLights(staged,
                                    levelOrNull->PreviewScene(),
                                    fixtureId,
                                    {lightId, QStringLiteral("missing-light")},
                                    error) == false);
    CHECK(staged.Draft() == beforeLinks);

    const auto chooseLights = [linkOrNull, &lightId, &pointId](bool shouldLink) {
        linkOrNull->click();
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        REQUIRE(dialogOrNull->objectName() == QStringLiteral("worldLinkSubstituteLightsDialog"));
        QListWidget* listOrNull =
            dialogOrNull->findChild<QListWidget*>(QStringLiteral("worldAvailableSubstituteLights"));
        QPushButton* selectAllOrNull =
            dialogOrNull->findChild<QPushButton*>(QStringLiteral("worldSelectAllSubstituteLights"));
        QPushButton* applyOrNull =
            dialogOrNull->findChild<QPushButton*>(QStringLiteral("worldApplySubstituteLightLinks"));
        REQUIRE(listOrNull != nullptr);
        REQUIRE(selectAllOrNull != nullptr);
        REQUIRE(applyOrNull != nullptr);
        REQUIRE(listOrNull->count() == 2);
        CHECK(listOrNull->item(0)->text() == QStringLiteral("Existing Light (%1)").arg(lightId));
        CHECK(listOrNull->item(1)->text() == QStringLiteral("Existing Light (%1)").arg(pointId));
        CHECK(applyOrNull->isEnabled() == false);
        selectAllOrNull->click();
        CHECK(listOrNull->selectedItems().size() == 2);
        CHECK(applyOrNull->isEnabled() == true);
        if (shouldLink == true)
        {
            applyOrNull->click();
        }
        else
        {
            dialogOrNull->reject();
        }
    };
    chooseLights(false);
    REQUIRE(workspace.Document().Draft() == beforeLinks);
    chooseLights(true);
    WaitForWorld(workspace);
    CHECK(FindRow(*lightsOrNull, WorldLightOrigin::WorldLight, 1) >= 0);
    CHECK(FindRow(*lightsOrNull, WorldLightOrigin::ImportedEmitter, 1) < 0);
    const RenderScene& linkedScene = levelOrNull->PreviewScene();
    CHECK(linkedScene.LightFixtures.value(ComputeEntitySourceId(lightId)) == fixtureId);
    CHECK(linkedScene.LightFixtures.value(ComputeEntitySourceId(pointId)) == fixtureId);
    const ludus::resources::SceneLight linked = findLight(lightId);
    const ludus::resources::SceneLight linkedPoint = findLight(pointId);
    constexpr float32 POSE_TOLERANCE = .001F;
    CHECK(math::Length(linked.PositionWorld - original.PositionWorld) < POSE_TOLERANCE);
    CHECK(math::Length(linked.DirectionWorld - original.DirectionWorld) < POSE_TOLERANCE);
    CHECK(math::Length(linkedPoint.PositionWorld - originalPoint.PositionWorld) < POSE_TOLERANCE);

    REQUIRE(workspace.SelectEntity(lightId) == true);
    const QJsonObject linkedTransform = workspace.Document()
                                            .Entity(lightId)
                                            .value(QStringLiteral("components"))
                                            .toObject()
                                            .value(QStringLiteral("transform"))
                                            .toObject();
    QLineEdit* offsetOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
    REQUIRE(offsetOrNull != nullptr);
    const float32 offset = 2;
    offsetOrNull->selectAll();
    QTest::keyClicks(
        offsetOrNull,
        QString::number(linkedTransform.value(QStringLiteral("x")).toDouble() + static_cast<float64>(offset)));
    REQUIRE(workspace.Apply() == true);
    WaitForWorld(workspace);
    const ludus::resources::SceneLight adjusted = findLight(lightId);
    const math::Vector3 expectedPositionWorld = linked.PositionWorld + math::Vector3{0, offset, 0};
    CHECK(math::Length(adjusted.PositionWorld - expectedPositionWorld) < POSE_TOLERANCE);

    QComboBox* fixtureOrNull = workspace.findChild<QComboBox*>(QStringLiteral("worldField:light/fixtureMesh"));
    REQUIRE(fixtureOrNull != nullptr);
    CHECK(fixtureOrNull->currentData().toString() == fixtureId);
    const auto findGlow = [&workspace]() -> QCheckBox* {
        // Rebuilding the inspector deletes the previous entity's fields later.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCheckBox* glowOrNull = workspace.findChild<QCheckBox*>(QStringLiteral("worldField:light/fixtureGlow"));
        REQUIRE(glowOrNull != nullptr);
        return glowOrNull;
    };
    // Choose this light as the lamp's driver. The other linked light then says which one drives it.
    CHECK(findGlow()->isHidden() == false);
    CHECK(findGlow()->isEnabled() == true);
    CHECK(findGlow()->isChecked() == false);
    findGlow()->setChecked(true);
    REQUIRE(workspace.Apply() == true);
    WaitForWorld(workspace);
    CHECK(levelOrNull->PreviewScene().FixtureGlowLights.value(fixtureId) == ComputeEntitySourceId(lightId));
    // Switching the light off in the Lights list darkens its lamp in the viewport. Switching it on restores the glow.
    const auto readGlowScale = [levelOrNull, &fixtureId]() -> float32 {
        const RenderScene& scene = levelOrNull->PreviewScene();
        RenderGraphExtraction extraction;
        QString extractionError;
        REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, extractionError) == true);
        for (qsizetype index = 0; index < scene.Objects.size(); ++index)
        {
            if (scene.Objects[index].Id == fixtureId)
            {
                // The built-in Lit view resolves the same rule in its own surface records.
                preview_lighting::Inputs lit;
                REQUIRE(preview_lighting::BuildInputs(scene,
                                                      preview_lighting::MakeKey(scene),
                                                      lit,
                                                      preview_lighting::InputsTarget::Raster) ==
                        rhi::RasterStatus::Ready);
                const float32 scale = extraction.Items[index].DisplayEmissionScale;
                CHECK((lit.Surfaces[static_cast<usize>(index)].Emission == math::Vector3{}) == (scale == 0));
                return scale;
            }
        }
        FAIL("The composed scene did not contain the lamp.");
        return 0;
    };
    CHECK(readGlowScale() == 1);
    qsizetype driverRow = 0;
    while (driverRow < lightsOrNull->GetRows().size() &&
           lightsOrNull->GetRows()[driverRow].EntityKeys.contains(lightId) == false)
    {
        ++driverRow;
    }
    REQUIRE(driverRow < lightsOrNull->GetRows().size());
    SetRowChecked(*lightsOrNull, driverRow, false);
    WaitForWorld(workspace);
    CHECK(readGlowScale() == 0);
    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(readGlowScale() == 1);
    CHECK(levelOrNull->PreviewScene().FixtureGlowLights.size() == 1);
    REQUIRE(workspace.SelectEntity(pointId) == true);
    CHECK(findGlow()->isEnabled() == false);
    CHECK(findGlow()->toolTip().contains(lightName) == true);
    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(levelOrNull->PreviewScene().FixtureGlowLights.isEmpty() == true);
    REQUIRE(workspace.SelectEntity(lightId) == true);
    fixtureOrNull = workspace.findChild<QComboBox*>(QStringLiteral("worldField:light/fixtureMesh"));
    REQUIRE(fixtureOrNull != nullptr);
    fixtureOrNull->setCurrentIndex(0);
    CHECK(findGlow()->isHidden() == true);
    REQUIRE(workspace.Apply() == true);
    WaitForWorld(workspace);
    const ludus::resources::SceneLight detached = findLight(lightId);
    CHECK(math::Length(detached.PositionWorld - adjusted.PositionWorld) < POSE_TOLERANCE);
    CHECK(math::Length(detached.DirectionWorld - adjusted.DirectionWorld) < POSE_TOLERANCE);

    workspace.Undo();
    WaitForWorld(workspace);
    workspace.Undo();
    WaitForWorld(workspace);
    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(FindRow(*lightsOrNull, WorldLightOrigin::ImportedEmitter, 1) >= 0);
    CHECK(math::Length(findLight(lightId).PositionWorld - original.PositionWorld) < POSE_TOLERANCE);
    CHECK(workspace.Document().Draft() == beforeLinks);
}

TEST_CASE("World light switches turn imported emitters and lights off without a re-cook",
          "[editor][world][lighting][light-switches]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/scene.pbrt"));
    WriteSwitchSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("switches.world.json"));
    CreateImportedWorld(root, path, source);

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    LevelWorkspace* levelOrNull = workspace.findChild<LevelWorkspace*>();
    WorldLightsPanel* panelOrNull = workspace.findChild<WorldLightsPanel*>();
    REQUIRE(levelOrNull != nullptr);
    REQUIRE(panelOrNull != nullptr);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    INFO(levelOrNull->StatusText().toStdString());

    const RenderScene original = levelOrNull->PreviewScene();
    REQUIRE(original.Definition != nullptr);
    REQUIRE(original.AuthoredLights.Count == 1);
    const QByteArray originalKey = preview_lighting::MakeKey(original);
    const qsizetype ceiling = FindRow(*panelOrNull, WorldLightOrigin::ImportedEmitter, 0);
    const qsizetype powered = FindRow(*panelOrNull, WorldLightOrigin::ImportedEmitter, 1);
    const qsizetype point = FindRow(*panelOrNull, WorldLightOrigin::ImportedLight);
    REQUIRE(ceiling >= 0);
    REQUIRE(powered >= 0);
    REQUIRE(point >= 0);
    CHECK(FindRow(*panelOrNull, WorldLightOrigin::ImportedEmitter, 2) < 0);
    const LightSourceKey ceilingKey = panelOrNull->GetRows()[ceiling].Key;
    const LightSourceKey poweredKey = panelOrNull->GetRows()[powered].Key;
    const LightSourceKey pointKey = panelOrNull->GetRows()[point].Key;
    CHECK(original.UnswitchedIdentity.isEmpty() == true);
    CHECK(original.LightSwitchIdentity.isEmpty() == true);
    CheckExtraction(original, 0, 1);

    // One emitter off: presented at once from the same definition, without a cook.
    SetRowChecked(*panelOrNull, ceiling, false);
    CHECK(levelOrNull->Busy() == false);
    CHECK(levelOrNull->GetPlacementValidation() == PlacementValidation::Ready);
    const RenderScene& ceilingOff = levelOrNull->PreviewScene();
    CHECK(ceilingOff.Definition.Get() == original.Definition.Get());
    CHECK(IsEmitterSwitchedOff(ceilingOff, ceilingKey.SourceId) == true);
    CHECK(IsEmitterOn(ceilingOff, poweredKey.SourceId) == true);
    CHECK(ceilingOff.AuthoredLights.Count == 1);
    CHECK(ceilingOff.Identity != original.Identity);
    CHECK(ceilingOff.UnswitchedIdentity == original.Identity);
    CHECK(preview_lighting::MakeKey(ceilingOff) != originalKey);
    CheckExtraction(ceilingOff, ceilingKey.SourceId, 1);
    CHECK(workspace.Document().GetLightSwitches().Disabled == QVector<LightSourceKey>{ceilingKey});
    CHECK(workspace.Dirty() == true);
    CHECK(workspace.CanUndo() == true);

    // The power-specified emitter resolves no error material when its colour is switched off.
    SetRowChecked(*panelOrNull, powered, false);
    CHECK(IsEmitterSwitchedOff(levelOrNull->PreviewScene(), poweredKey.SourceId) == true);
    CheckExtraction(levelOrNull->PreviewScene(), poweredKey.SourceId, 1);

    // The analytic light leaves the presented light table but stays in the definition.
    SetRowChecked(*panelOrNull, point, false);
    CHECK(levelOrNull->PreviewScene().AuthoredLights.Count == 0);
    CHECK(levelOrNull->PreviewScene().Definition->Lights.GetSize() == 1);
    CheckExtraction(levelOrNull->PreviewScene(), poweredKey.SourceId, 0);
    preview_lighting::Inputs direct;
    const RenderScene& allOff = levelOrNull->PreviewScene();
    REQUIRE(preview_lighting::BuildInputs(allOff,
                                          preview_lighting::MakeKey(allOff),
                                          direct,
                                          preview_lighting::InputsTarget::Reference) == rhi::RasterStatus::Ready);
    CHECK(direct.Lights.Count == 0);

    // Solo keeps only the ceiling emitter on, as one undo step.
    ClickCommand(*panelOrNull, QStringLiteral("worldLightsSolo"), ceiling);
    const LightSwitchSet solo = workspace.Document().GetLightSwitches();
    CHECK(solo.Disabled == QVector<LightSourceKey>{poweredKey, pointKey});
    CHECK(IsEmitterOn(levelOrNull->PreviewScene(), ceilingKey.SourceId) == true);
    CHECK(IsEmitterSwitchedOff(levelOrNull->PreviewScene(), poweredKey.SourceId) == true);
    CHECK(levelOrNull->PreviewScene().AuthoredLights.Count == 0);
    const QByteArray soloIdentity = levelOrNull->PreviewScene().Identity;

    // Enable All restores the unswitched identity and lighting key exactly.
    ClickCommand(*panelOrNull, QStringLiteral("worldLightsEnableAll"));
    CHECK(workspace.Document().GetLightSwitches().Disabled.isEmpty() == true);
    CHECK(workspace.Document().Draft().contains(QStringLiteral("disabled_lights")) == false);
    CHECK(levelOrNull->PreviewScene().Identity == original.Identity);
    CHECK(levelOrNull->PreviewScene().UnswitchedIdentity.isEmpty() == true);
    CHECK(preview_lighting::MakeKey(levelOrNull->PreviewScene()) == originalKey);
    CHECK(levelOrNull->PreviewScene().AuthoredLights.Count == 1);

    // Undo returns to the Solo switches and their identity.
    workspace.Undo();
    CHECK(workspace.Document().GetLightSwitches() == solo);
    CHECK(levelOrNull->PreviewScene().Identity == soloIdentity);

    // Saved switches survive reopening, which assembles and decodes the scene again.
    REQUIRE(workspace.Save() == true);
    WaitForWorld(workspace);
    REQUIRE(workspace.Dirty() == false);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    CHECK(workspace.Document().GetLightSwitches() == solo);
    const RenderScene& reopened = levelOrNull->PreviewScene();
    CHECK(IsEmitterOn(reopened, ceilingKey.SourceId) == true);
    CHECK(IsEmitterSwitchedOff(reopened, poweredKey.SourceId) == true);
    CHECK(reopened.AuthoredLights.Count == 0);
    CHECK(reopened.Identity == soloIdentity);
    // Add an authored light alongside the imported sources and exercise the same list controls.
    QAction* addSunOrNull = workspace.findChild<QAction*>(QStringLiteral("worldCreateSun"));
    REQUIRE(addSunOrNull != nullptr);
    REQUIRE(addSunOrNull->isEnabled() == true);
    addSunOrNull->trigger();
    WaitForWorld(workspace);
    const qsizetype sun = FindRow(*panelOrNull, WorldLightOrigin::WorldLight);
    REQUIRE(sun >= 0);
    QTreeWidget* treeOrNull = panelOrNull->findChild<QTreeWidget*>(QStringLiteral("worldLights"));
    REQUIRE(treeOrNull != nullptr);
    REQUIRE(treeOrNull->topLevelItemCount() == panelOrNull->GetRows().size());
    CHECK(treeOrNull->headerItem()->text(1) == QStringLiteral("Kind"));
    CHECK(treeOrNull->topLevelItem(static_cast<int32>(ceiling))->text(1) == QStringLiteral("Area light"));
    CHECK(treeOrNull->topLevelItem(static_cast<int32>(point))->text(1) == QStringLiteral("Point light"));
    CHECK(treeOrNull->topLevelItem(static_cast<int32>(sun))->text(0) == QStringLiteral("Sun"));
    CHECK(treeOrNull->topLevelItem(static_cast<int32>(sun))->text(1) == QStringLiteral("Directional light"));
    for (int32 i = 0; i < treeOrNull->topLevelItemCount(); ++i)
    {
        CHECK(treeOrNull->topLevelItem(i)->childCount() == 0);
    }

    ClickCommand(*panelOrNull, QStringLiteral("worldLightsSolo"), sun);
    WaitForWorld(workspace);
    CHECK(levelOrNull->PreviewScene().AuthoredLights.Count == 1);
    CHECK(IsEmitterSwitchedOff(levelOrNull->PreviewScene(), ceilingKey.SourceId) == true);
    ClickCommand(*panelOrNull, QStringLiteral("worldLightsSolo"), ceiling);
    WaitForWorld(workspace);
    CHECK(panelOrNull->GetRows()[sun].IsEnabled == false);
    CHECK(levelOrNull->PreviewScene().AuthoredLights.Count == 0);
    CHECK(IsEmitterOn(levelOrNull->PreviewScene(), ceilingKey.SourceId) == true);
    ClickCommand(*panelOrNull, QStringLiteral("worldLightsEnableAll"));
    WaitForWorld(workspace);
    CHECK(workspace.Document().GetLightSwitches().Disabled.isEmpty() == true);
    CHECK(panelOrNull->GetRows()[sun].IsEnabled == true);
    CHECK(levelOrNull->PreviewScene().AuthoredLights.Count == 2);
    SetRowChecked(*panelOrNull, sun, false);
    WaitForWorld(workspace);
    CHECK(panelOrNull->GetRows()[sun].IsEnabled == false);
    CHECK(levelOrNull->PreviewScene().AuthoredLights.Count == 1);
    workspace.Undo();
    WaitForWorld(workspace);
    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(panelOrNull->GetRows()[sun].IsEnabled == false);
    CHECK(IsEmitterOn(levelOrNull->PreviewScene(), ceilingKey.SourceId) == true);
    workspace.Undo();
    WaitForWorld(workspace);
    CHECK(panelOrNull->GetRows()[sun].IsEnabled == true);
    CHECK(IsEmitterSwitchedOff(levelOrNull->PreviewScene(), ceilingKey.SourceId) == true);
    workspace.StopPreview();
}

TEST_CASE("A World keeps opening when it switches off lights its scene no longer has",
          "[editor][world][lighting][light-switches]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/scene.pbrt"));
    WriteSwitchSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("missing.world.json"));
    CreateImportedWorld(root, path, source);
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    QJsonObject world = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    world.insert(QStringLiteral("disabled_lights"),
                 QJsonArray{QJsonObject{{QStringLiteral("kind"), QStringLiteral("emitter")},
                                        {QStringLiteral("source"), QStringLiteral("00000000000000ff")}}});
    WriteFixtureFile(path, QJsonDocument(world).toJson(QJsonDocument::Compact) + '\n');

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    LevelWorkspace* levelOrNull = workspace.findChild<LevelWorkspace*>();
    WorldLightsPanel* panelOrNull = workspace.findChild<WorldLightsPanel*>();
    REQUIRE(levelOrNull != nullptr);
    REQUIRE(panelOrNull != nullptr);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    INFO(levelOrNull->StatusText().toStdString());
    REQUIRE(levelOrNull->PreviewScene().Definition != nullptr);
    // The stale switch changes nothing the scene presents.
    CHECK(levelOrNull->PreviewScene().LightSwitchIdentity.isEmpty() == true);
    const qsizetype missing = FindRow(*panelOrNull, WorldLightOrigin::Missing);
    REQUIRE(missing >= 0);
    CHECK(panelOrNull->GetRows()[missing].Key.SourceId == 0xffU);
    ClickCommand(*panelOrNull, QStringLiteral("worldLightsRemoveMissing"));
    CHECK(workspace.Document().GetLightSwitches().Disabled.isEmpty() == true);
    CHECK(FindRow(*panelOrNull, WorldLightOrigin::Missing) < 0);
    workspace.StopPreview();
}

TEST_CASE("Selecting a light shows its properties", "[editor][world][lighting][light-switches]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/scene.pbrt"));
    WriteSwitchSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("select.world.json"));
    CreateImportedWorld(root, path, source);

    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    LevelWorkspace* levelOrNull = workspace.findChild<LevelWorkspace*>();
    WorldLightsPanel* panelOrNull = workspace.findChild<WorldLightsPanel*>();
    REQUIRE(levelOrNull != nullptr);
    REQUIRE(panelOrNull != nullptr);
    // The inspector lives in the shell's Properties tool window; the light list drives it from there too.
    QWidget properties;
    REQUIRE(workspace.TakePropertiesPanel(&properties) != nullptr);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    INFO(levelOrNull->StatusText().toStdString());
    const qsizetype ceiling = FindRow(*panelOrNull, WorldLightOrigin::ImportedEmitter, 0);
    const qsizetype point = FindRow(*panelOrNull, WorldLightOrigin::ImportedLight);
    REQUIRE(ceiling >= 0);
    REQUIRE(point >= 0);
    const WorldLightRow ceilingRow = panelOrNull->GetRows()[ceiling];
    REQUIRE(ceilingRow.EntityKeys.size() == 1);
    CHECK(panelOrNull->GetRows()[point].EntityKeys.isEmpty() == true);
    const auto findName = [&properties]() {
        return properties.findChild<QLineEdit*>(QStringLiteral("worldEntityName"));
    };

    // An imported area light selects its emissive object, whose inspector shows the emitting material.
    SelectRow(*panelOrNull, ceiling);
    const QString ceilingName =
        workspace.Document().Entity(ceilingRow.EntityKeys.first()).value(QStringLiteral("name")).toString();
    REQUIRE(findName() != nullptr);
    CHECK(findName()->text() == ceilingName);
    CHECK(properties.findChild<InspectorSection*>(QStringLiteral("worldMaterial")) != nullptr);
    CHECK(panelOrNull->GetSelectedRowOrNull() != nullptr);
    CHECK(panelOrNull->GetSelectedRowOrNull()->Key == ceilingRow.Key);

    // An imported analytic light has no entity: the inspector shows its cooked values instead.
    SelectRow(*panelOrNull, point);
    CHECK(findName() == nullptr);
    CHECK(properties.findChild<InspectorSection*>(QStringLiteral("worldLight")) != nullptr);
    QLabel* intensityOrNull = properties.findChild<QLabel*>(QStringLiteral("worldLight:Intensity"));
    REQUIRE(intensityOrNull != nullptr);
    CHECK(intensityOrNull->text() == QStringLiteral("3, 1, 2 cd"));
    QLabel* positionOrNull = properties.findChild<QLabel*>(QStringLiteral("worldLight:Position"));
    REQUIRE(positionOrNull != nullptr);
    CHECK(positionOrNull->text() == QStringLiteral("0, 2, 0 m"));
    // Switching it keeps the light selected and its properties shown, with the new state.
    SetRowChecked(*panelOrNull, point, false);
    CHECK(panelOrNull->GetSelectedRowOrNull() != nullptr);
    CHECK(properties.findChild<InspectorSection*>(QStringLiteral("worldLight")) != nullptr);

    // Selecting the emitter's entity elsewhere selects its light; another entity clears the light selection.
    REQUIRE(workspace.SelectEntity(ceilingRow.EntityKeys.first()) == true);
    REQUIRE(panelOrNull->GetSelectedRowOrNull() != nullptr);
    CHECK(panelOrNull->GetSelectedRowOrNull()->Key == ceilingRow.Key);
    CHECK(properties.findChild<InspectorSection*>(QStringLiteral("worldLight")) == nullptr);
    QString floorKey;
    for (const QJsonValue value : workspace.Document().Draft().value(QStringLiteral("entities")).toArray())
    {
        const QString key = workspace.Document().GetEntityKey(value.toObject());
        bool isLight = false;
        for (const WorldLightRow& row : panelOrNull->GetRows())
        {
            isLight = isLight == true || row.EntityKeys.contains(key) == true;
        }
        if (isLight == false)
        {
            floorKey = key;
        }
    }
    REQUIRE(floorKey.isEmpty() == false);
    REQUIRE(workspace.SelectEntity(floorKey) == true);
    CHECK(panelOrNull->GetSelectedRowOrNull() == nullptr);
    REQUIRE(findName() != nullptr);
    workspace.StopPreview();
}

TEST_CASE("Opening Lighting Room lists its authored lights without an edit",
          "[editor][world][lighting][light-switches]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("lighting.world.json"));
    // QFINDTESTDATA resolves a relative path from __FILE__, which CI compiles relative to the build directory.
    REQUIRE(
        QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/lighting-room/authoring/lighting.world.json"),
                    path) == true);
    WorldWorkspace workspace;
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(path) == true);
    const WorldLightsPanel* panelOrNull = workspace.findChild<WorldLightsPanel*>();
    REQUIRE(panelOrNull != nullptr);
    REQUIRE(
        QTest::qWaitFor([&workspace]() { return workspace.GetRenderPreview().Scene().LightBinding.isEmpty() == false; },
                        SETTLE_TIMEOUT_MILLISECONDS) == true);
    const QVector<WorldLightRow>& rows = panelOrNull->GetRows();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].Label == QStringLiteral("Always On"));
    CHECK(rows[0].IsBakedAlwaysOn == true);
    CHECK(rows[1].Label == QStringLiteral("Switchable"));
    CHECK(rows[1].IsBakedAlwaysOn == false);
    CHECK(workspace.Dirty() == false);
    workspace.StopPreview();
}

TEST_CASE("Applying an entity rename updates the selected light's name", "[editor][world][lighting][light-switches]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    WorldWorkspace workspace;
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Create(QDir(root).filePath(QStringLiteral("celestial.world.json"))) == true);

    QAction* addSunOrNull = workspace.findChild<QAction*>(QStringLiteral("worldCreateSun"));
    REQUIRE(addSunOrNull != nullptr);
    addSunOrNull->trigger();
    REQUIRE(
        QTest::qWaitFor([&workspace]() { return workspace.GetRenderPreview().Scene().LightBinding.isEmpty() == false; },
                        SETTLE_TIMEOUT_MILLISECONDS) == true);
    addSunOrNull->trigger();

    WorldLightsPanel* panelOrNull = workspace.findChild<WorldLightsPanel*>();
    REQUIRE(panelOrNull != nullptr);
    QTreeWidget* treeOrNull = panelOrNull->findChild<QTreeWidget*>(QStringLiteral("worldLights"));
    REQUIRE(treeOrNull != nullptr);
    REQUIRE(treeOrNull->topLevelItemCount() == 2);
    REQUIRE(treeOrNull->currentItem() == treeOrNull->topLevelItem(1));
    REQUIRE(treeOrNull->currentItem()->text(0) == QStringLiteral("Sun"));

    QLineEdit* nameOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldEntityName"));
    REQUIRE(nameOrNull != nullptr);
    nameOrNull->selectAll();
    QTest::keyClicks(nameOrNull, QStringLiteral("Moon"));
    REQUIRE(workspace.Apply() == true);

    REQUIRE(treeOrNull->currentItem() == treeOrNull->topLevelItem(1));
    CHECK(treeOrNull->currentItem()->text(0) == QStringLiteral("Moon"));
    CHECK(treeOrNull->topLevelItem(0)->text(0) == QStringLiteral("Sun"));
    workspace.StopPreview();
}

TEST_CASE("World light switch lists are validated before they are admitted",
          "[editor][world][lighting][light-switches]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/scene.pbrt"));
    WriteSwitchSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("validation.world.json"));
    CreateImportedWorld(root, path, source);
    WorldWorkspace workspace(MakeSceneTools(), nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    WorldDocument document = workspace.Document();
    const QJsonObject saved = document.Draft();

    const auto makeEntry = [](const QJsonValue& kind, const QJsonValue& sourceId) {
        return QJsonObject{{QStringLiteral("kind"), kind}, {QStringLiteral("source"), sourceId}};
    };
    const auto load = [&document, &saved](const QJsonValue& list, bool shouldKeepScene) {
        QJsonObject candidate = saved;
        candidate.insert(QStringLiteral("disabled_lights"), list);
        if (shouldKeepScene == false)
        {
            candidate.remove(QStringLiteral("scene"));
            QJsonArray entities;
            candidate.insert(QStringLiteral("entities"), entities);
        }
        QString error;
        return document.Load(QJsonDocument(candidate).toJson(QJsonDocument::Compact), error);
    };
    const QJsonObject valid = makeEntry(QStringLiteral("emitter"), QStringLiteral("00000000000000ff"));
    CHECK(load(QJsonArray{valid, makeEntry(QStringLiteral("light"), QStringLiteral("00000000000000ff"))}, true) ==
          true);
    CHECK(document.GetLightSwitches().Disabled.size() == 2);
    CHECK(load(QJsonArray{valid}, false) == false);
    CHECK(load(QJsonArray{valid, valid}, true) == false);
    CHECK(load(QJsonArray{makeEntry(QStringLiteral("emitter"), QStringLiteral("0000000000000000"))}, true) == false);
    CHECK(load(QJsonArray{makeEntry(QStringLiteral("emitter"), QStringLiteral("00000000000000FF"))}, true) == false);
    CHECK(load(QJsonArray{makeEntry(QStringLiteral("sun"), QStringLiteral("00000000000000ff"))}, true) == false);
    CHECK(load(QJsonArray{makeEntry(QStringLiteral("emitter"), 255)}, true) == false);
    QJsonObject extra = valid;
    extra.insert(QStringLiteral("enabled"), false);
    CHECK(load(QJsonArray{extra}, true) == false);
    CHECK(load(QJsonObject{}, true) == false);
    QJsonArray tooMany;
    for (usize i = 0; i <= GetMaxDisabledLightSources(); ++i)
    {
        tooMany.append(makeEntry(QStringLiteral("emitter"), FormatLightSourceId(i + 1)));
    }
    CHECK(load(tooMany, true) == false);

    // An empty set removes the list, an unchanged one adds no history, and a scene-less World refuses switches.
    REQUIRE(load(QJsonArray{valid}, true) == true);
    QString error;
    REQUIRE(document.SetLightSwitches({}, {}, {}, error) == true);
    CHECK(document.Draft() == saved);
    CHECK(document.CanUndo() == true);
    document.AcknowledgeSave();
    REQUIRE(document.Undo() == true);
    CHECK(document.Draft().contains(QStringLiteral("disabled_lights")) == true);
    LightSwitchSet same = document.GetLightSwitches();
    REQUIRE(document.Redo() == true);
    REQUIRE(document.Undo() == true);
    const bool canRedoBeforeEdit = document.CanRedo();
    REQUIRE(document.SetLightSwitches(same, {}, {}, error) == true);
    CHECK(document.CanRedo() == canRedoBeforeEdit);
    WorldDocument sceneless = workspace.Document();
    REQUIRE(sceneless.New(error) == true);
    CHECK(sceneless.SetLightSwitches(same, {}, {}, error) == false);
    CHECK(sceneless.Draft().contains(QStringLiteral("disabled_lights")) == false);
    workspace.StopPreview();
}

TEST_CASE("Switching a light keeps the light list's scroll position and selection",
          "[editor][world][lighting][light-switches]")
{
    constexpr qsizetype ROW_COUNT = 40;
    constexpr int32 LIST_WIDTH = 240;
    constexpr int32 LIST_HEIGHT = 200;
    QVector<WorldLightRow> rows;
    for (qsizetype i = 0; i < ROW_COUNT; ++i)
    {
        WorldLightRow row;
        row.Origin = WorldLightOrigin::ImportedEmitter;
        row.Key = {LightSourceKind::Emitter, static_cast<uint64>(i + 1)};
        row.Label = QStringLiteral("Imported object %1").arg(i);
        rows.append(row);
    }
    // The panel is shown on its own, in a window sized like the World sidebar.
    QWidget window;
    QVBoxLayout* layout = new QVBoxLayout(&window);
    WorldLightsPanel* panelOrNull = new WorldLightsPanel(&window);
    layout->addWidget(panelOrNull);
    WorldLightsPanel& panel = *panelOrNull;
    window.resize(LIST_WIDTH, LIST_HEIGHT);
    panel.SetRows(rows, {});
    window.show();
    QTreeWidget* treeOrNull = panel.findChild<QTreeWidget*>(QStringLiteral("worldLights"));
    REQUIRE(treeOrNull != nullptr);
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);
    QScrollBar* scrollOrNull = treeOrNull->verticalScrollBar();
    REQUIRE(scrollOrNull->maximum() > 0);
    const qsizetype selectedRow = ROW_COUNT / 2;
    QTreeWidgetItem* selectedOrNull = treeOrNull->topLevelItem(static_cast<int32>(selectedRow));
    REQUIRE(selectedOrNull != nullptr);
    treeOrNull->scrollToItem(selectedOrNull, QAbstractItemView::PositionAtTop);
    selectedOrNull->setSelected(true);
    const int32 scrolled = scrollOrNull->value();
    REQUIRE(scrolled > 0);

    // The workspace answers a switch by presenting the same lights with one state changed.
    rows[selectedRow].IsEnabled = false;
    panel.SetRows(rows, {{{LightSourceKind::Emitter, rows[selectedRow].Key.SourceId}}});
    CHECK(scrollOrNull->value() == scrolled);
    CHECK(treeOrNull->topLevelItem(static_cast<int32>(selectedRow)) == selectedOrNull);
    CHECK(selectedOrNull->isSelected() == true);
    CHECK(selectedOrNull->checkState(0) == Qt::Unchecked);

    // A changed list is recreated with the same light at the top, even across an empty list.
    panel.SetRows({}, {});
    WorldLightRow added;
    added.Origin = WorldLightOrigin::ImportedEmitter;
    added.Key = {LightSourceKind::Emitter, static_cast<uint64>(ROW_COUNT + 1)};
    added.Label = QStringLiteral("Added object");
    rows.prepend(added);
    panel.SetRows(rows, {});
    QTreeWidgetItem* topOrNull = treeOrNull->itemAt(0, 0);
    REQUIRE(topOrNull != nullptr);
    CHECK(topOrNull->text(0) == QStringLiteral("Imported object %1").arg(selectedRow));
}

TEST_CASE("The World Lights and Materials tabs each show only their own list and commands",
          "[editor][world][lighting][light-switches][layout]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString projectPath = QDir(directory.path()).filePath(QStringLiteral("project"));
    REQUIRE(QDir().mkpath(projectPath) == true);
    const QString root = QFileInfo(projectPath).canonicalFilePath();
    const QString source = directory.filePath(QStringLiteral("source/scene.pbrt"));
    WriteSwitchSource(source);
    const QString path = QDir(root).filePath(QStringLiteral("tabs.world.json"));
    CreateImportedWorld(root, path, source);

    // The host keeps the workspace at the requested size even where the runner's screen is smaller.
    QWidget host;
    QVBoxLayout* hostLayout = new QVBoxLayout(&host);
    hostLayout->setContentsMargins(0, 0, 0, 0);
    WorldWorkspace* workspaceOrNull = new WorldWorkspace(MakeSceneTools(), &host);
    hostLayout->addWidget(workspaceOrNull);
    WorldWorkspace& workspace = *workspaceOrNull;
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(path) == true);
    WaitForWorld(workspace);
    QTabWidget* listsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("worldSidebarLists"));
    WorldLightsPanel* lightsOrNull = workspace.findChild<WorldLightsPanel*>();
    WorldMaterialsPanel* materialsOrNull = workspace.findChild<WorldMaterialsPanel*>();
    REQUIRE(listsOrNull != nullptr);
    REQUIRE(lightsOrNull != nullptr);
    REQUIRE(materialsOrNull != nullptr);
    QTreeWidget* materialTreeOrNull = materialsOrNull->findChild<QTreeWidget*>(QStringLiteral("worldMaterials"));
    REQUIRE(materialTreeOrNull != nullptr);
    REQUIRE(materialTreeOrNull->topLevelItemCount() > 0);
    const QString renderable = materialTreeOrNull->topLevelItem(0)->child(0)->data(0, Qt::UserRole).toString();

    struct WindowSize final
    {
        const char* Name;
        int32 Width;
        int32 Height;
    };
    // A narrow window, and a 13-inch MacBook Air's maximized window at its default scale.
    constexpr int32 NARROW_WIDTH = 900;
    constexpr int32 NARROW_HEIGHT = 740;
    constexpr int32 MACBOOK_AIR_WIDTH = 1470;
    constexpr int32 MACBOOK_AIR_HEIGHT = 920;
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    for (const WindowSize size : {WindowSize{"narrow", NARROW_WIDTH, NARROW_HEIGHT},
                                  WindowSize{"macbook-air", MACBOOK_AIR_WIDTH, MACBOOK_AIR_HEIGHT}})
    {
        INFO(size.Name);
        host.resize(size.Width, size.Height);
        host.show();
        REQUIRE(QTest::qWaitForWindowExposed(&host) == true);

        // Materials first: refreshing the World (here by selecting a renderable) refreshes the light list too,
        // which must not bring the Lights page, its commands or its hints up over the Materials tab.
        listsOrNull->setCurrentWidget(materialsOrNull);
        REQUIRE(workspace.SelectEntity(renderable) == true);
        materialTreeOrNull->topLevelItem(0)->setExpanded(true);
        materialTreeOrNull->setCurrentItem(materialTreeOrNull->topLevelItem(0)->child(0));
        QApplication::processEvents();
        CHECK(lightsOrNull->isVisible() == false);
        CHECK(materialsOrNull->isVisible() == true);
        CheckNoOverlappingChildren(*materialsOrNull);
        // The Used by count keeps its whole header, never a clipped "ht".
        const QHeaderView& header = *materialTreeOrNull->header();
        CHECK(header.sectionSize(1) >= header.fontMetrics().horizontalAdvance(QStringLiteral("Used by")));
        if (captures.isEmpty() == false)
        {
            REQUIRE(listsOrNull->grab().save(captures + QStringLiteral("-materials-") + QString::fromLatin1(size.Name) +
                                             QStringLiteral(".png")) == true);
        }

        listsOrNull->setCurrentWidget(lightsOrNull);
        QApplication::processEvents();
        CHECK(lightsOrNull->isVisible() == true);
        CHECK(materialsOrNull->isVisible() == false);
        CheckNoOverlappingChildren(*lightsOrNull);
        if (captures.isEmpty() == false)
        {
            REQUIRE(listsOrNull->grab().save(captures + QStringLiteral("-lights-") + QString::fromLatin1(size.Name) +
                                             QStringLiteral(".png")) == true);
        }
    }

    // With no lights the Lights tab stays a page with an empty list and a one-line hint, never a blank tab.
    lightsOrNull->SetRows({}, {});
    QApplication::processEvents();
    CHECK(lightsOrNull->isVisible() == true);
    const QLabel* hintOrNull = lightsOrNull->findChild<QLabel*>(QStringLiteral("worldLightsStatus"));
    REQUIRE(hintOrNull != nullptr);
    CHECK(hintOrNull->isVisible() == true);
    // The hint wraps at the sidebar's width instead of ending in an ellipsis, and nothing of it is cut off.
    CHECK(hintOrNull->wordWrap() == true);
    CHECK(hintOrNull->height() >= hintOrNull->heightForWidth(hintOrNull->width()));
    CHECK(hintOrNull->text() == DescribeWorldLightsStatus({}));
    CheckNoOverlappingChildren(*lightsOrNull);
    workspace.StopPreview();
}

TEST_CASE("Materials that share a name read as different rows", "[editor][world][scene-materials][layout]")
{
    QWidget window;
    QVBoxLayout* layout = new QVBoxLayout(&window);
    WorldMaterialsPanel* panelOrNull = new WorldMaterialsPanel(&window);
    layout->addWidget(panelOrNull);
    panelOrNull->SetRows({{QStringLiteral("material/aaaa1111"),
                           QStringLiteral("metal_door"),
                           {{QStringLiteral("entity-1"), QStringLiteral("metal_door")}}},
                          {QStringLiteral("material/bbbb2222"),
                           QStringLiteral("metal_door"),
                           {{QStringLiteral("entity-2"), QStringLiteral("metal_door")}}},
                          {QStringLiteral("material/cccc3333"),
                           QStringLiteral("glass"),
                           {{QStringLiteral("entity-3"), QStringLiteral("glass")}}}});
    QTreeWidget* treeOrNull = panelOrNull->findChild<QTreeWidget*>(QStringLiteral("worldMaterials"));
    REQUIRE(treeOrNull != nullptr);
    REQUIRE(treeOrNull->topLevelItemCount() == 3);
    QStringList shown;
    for (int32 index = 0; index < treeOrNull->topLevelItemCount(); ++index)
    {
        const QTreeWidgetItem& item = *treeOrNull->topLevelItem(index);
        CHECK(shown.contains(item.text(0)) == false);
        shown.append(item.text(0));
        // A material and the renderables that use it are told apart at a glance, even when they share a name.
        CHECK(item.icon(0).isNull() == false);
        REQUIRE(item.childCount() == 1);
        CHECK(item.child(0)->icon(0).isNull() == false);
        CHECK(item.child(0)->icon(0).cacheKey() != item.icon(0).cacheKey());
        CHECK(item.child(0)->flags().testFlag(Qt::ItemIsEditable) == false);
    }
    // A unique name stays as it is; shared names keep the name first and add the resource it comes from.
    CHECK(shown.contains(QStringLiteral("glass")) == true);
    CHECK(shown.filter(QStringLiteral("metal_door")).size() == 2);
    for (const QString& text : shown.filter(QStringLiteral("metal_door")))
    {
        CHECK(text.startsWith(QStringLiteral("metal_door")) == true);
        CHECK(text != QStringLiteral("metal_door"));
    }
    // The focused row is marked across the whole row, not as a box around the name that reads as a text field.
    CHECK(treeOrNull->allColumnsShowFocus() == true);
}

TEST_CASE("The Lights tab says when missing or switched-off lights can explain a dark frame",
          "[editor][world][lighting][light-switches]")
{
    // No lights at all: the text says what that can mean without claiming the frame is dark.
    const QString empty = DescribeWorldLightsStatus({});
    CHECK(empty.contains(QStringLiteral("No lights")) == true);
    CHECK(empty.contains(QStringLiteral("dark")) == true);
    CHECK(empty.contains(QStringLiteral("sky")) == true);

    WorldLightRow on;
    on.Origin = WorldLightOrigin::ImportedEmitter;
    on.Label = QStringLiteral("Area light 1");
    on.IsEnabled = true;
    WorldLightRow off = on;
    off.Label = QStringLiteral("Area light 2");
    off.IsEnabled = false;
    WorldLightRow missing = off;
    missing.Origin = WorldLightOrigin::Missing;
    WorldLightRow baked = off;
    baked.IsBakedAlwaysOn = true;

    // A list with a light on needs no explanation, however many are off.
    CHECK(DescribeWorldLightsStatus({on}).isEmpty() == true);
    CHECK(DescribeWorldLightsStatus({on, off}).isEmpty() == true);
    // Every light off is known from the rows, so it is said.
    const QString allOff = DescribeWorldLightsStatus({off, off});
    CHECK(allOff.contains(QStringLiteral("Every light is switched off")) == true);
    CHECK(allOff.contains(QStringLiteral("Enable All")) == true);
    // A stale switch for a light the scene no longer has is not a light, and a baked light stays on.
    CHECK(DescribeWorldLightsStatus({missing}) == empty);
    CHECK(DescribeWorldLightsStatus({off, missing}).contains(QStringLiteral("Every light is switched off")) == true);
    CHECK(DescribeWorldLightsStatus({off, baked}).isEmpty() == true);
}
