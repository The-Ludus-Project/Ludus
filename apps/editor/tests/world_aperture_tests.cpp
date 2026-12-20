#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/level_workspace.h"
#include "internal/render_graph_job.h"
#include "internal/render_scene.h"
#include "internal/world_aperture.h"
#include "internal/world_document.h"
#include "internal/world_renderable.h"
#include "internal/world_workspace.h"

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && !defined(Q_OS_WIN)
#    include "internal/reference_capture_window.h"
#    include "internal/render_preview.h"
#    include "internal/wave_power.h"
#    include "internal/world_power_budget.h"
#    include <QComboBox>
#    include <QLabel>
#    include <QPlainTextEdit>
#    include <QPushButton>
#    include <QTabWidget>
#    include <catch2/catch_approx.hpp>
#    include <ludus/graphics/rhi/raster.h>
#endif

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
using foundation::float32;
using foundation::int32;
using foundation::usize;

/// Positions agree after a float32 Euler round trip through the transform component to within this, in metres.
constexpr float32 PLACEMENT_TOLERANCE_METRES = 1e-5F;
/// Imports and reassemblies of the small aperture scene finish well within this.
constexpr int32 SCENE_TIMEOUT_MILLISECONDS = 30000;

WorldDocument MakeDefaultWorld()
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    return world;
}

QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

QByteArray ReadSingleSlit()
{
    return ReadFile(QDir(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT))
                        .filePath(QStringLiteral("tests/scenes/diffraction/single-slit.luscene.json")));
}

/// The largest |x| of a mesh vertex lying inside the slit's length: half the opening.
float32 GetSlitHalfOpening(const PreviewMesh& mesh)
{
    float32 halfOpening = 1e9F;
    for (const math::Vector3& position : mesh.Positions)
    {
        halfOpening = math::Min(halfOpening, math::Abs(position.X));
    }
    return halfOpening;
}

/// Wait until no scene operation or placement cook runs, so the World accepts edits again.
void WaitForSettledScene(const WorldWorkspace& workspace, const LevelWorkspace& level)
{
    QElapsedTimer timer;
    timer.start();
    const auto isSettled = [&workspace, &level]() {
        return workspace.CanSave() == true && level.CanStartOperation() == true &&
               level.GetPlacementValidation() == PlacementValidation::Ready;
    };
    while (isSettled() == false && timer.elapsed() < SCENE_TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(10);
    }
    REQUIRE(isSettled() == true);
}

QJsonObject GetAperture(const WorldDocument& world, const QString& key)
{
    return world.Entity(key).value(QStringLiteral("components")).toObject().value(GetApertureComponentId()).toObject();
}

/// Import `bytes`, by default the engine's single slit, into a new World of the project at `root`.
LevelWorkspace&
ImportSingleSlitWorld(WorldWorkspace& inoutWorkspace, const QString& root, const QByteArray& bytes = ReadSingleSlit())
{
    const QString sourceDirectory = QDir(root).filePath(QStringLiteral("source"));
    REQUIRE(QDir().mkpath(sourceDirectory) == true);
    const QString source = QDir(sourceDirectory).filePath(QStringLiteral("single-slit.luscene.json"));
    QFile file(source);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();

    inoutWorkspace.SetProject(root, 1);
    REQUIRE(inoutWorkspace.Create(QDir(root).filePath(QStringLiteral("slit.world.json"))) == true);
    LevelWorkspace* levelOrNull = inoutWorkspace.findChild<LevelWorkspace*>();
    REQUIRE(levelOrNull != nullptr);
    QSignalSpy finished(levelOrNull, &LevelWorkspace::OperationFinished);
    REQUIRE(inoutWorkspace.ImportScene(source) == true);
    REQUIRE(finished.wait(SCENE_TIMEOUT_MILLISECONDS) == true);
    INFO(levelOrNull->StatusText().toStdString());
    REQUIRE(finished.last().first().toBool() == true);
    return *levelOrNull;
}
} // namespace

TEST_CASE("Aperture Slit creates a parameterized screen that extraction regenerates", "[editor][world][aperture]")
{
    WorldDocument world = MakeDefaultWorld();
    REQUIRE(world.HasBuiltInAperture() == true);
    QString key;
    QString error;
    INFO(error.toStdString());
    REQUIRE(CreateWorldObject(world, tests::MakeFixedEntropySource(), QStringLiteral("Aperture Slit"), key, error) ==
            true);
    QJsonObject aperture = GetAperture(world, key);
    CHECK(aperture.value(QStringLiteral("opening")).toDouble() == 0.05);
    QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(root.path(), world, scene, error, false) == true);
    REQUIRE(scene.Objects.size() == 1);
    CHECK(scene.Objects[0].IsGeneratedAperture == true);
    // Beside, above and below the slit: four quads of two triangles.
    const PreviewMesh& mesh = scene.Meshes[scene.Objects[0].Mesh];
    CHECK(mesh.Positions.size() == 16);
    CHECK(mesh.Indices.size() == 24);
    CHECK(GetSlitHalfOpening(mesh) == 0.025F);
    for (const math::Vector3& normal : mesh.Normals)
    {
        CHECK(normal == math::Vector3{0, 0, 1});
    }
    // The default screen absorbs, like the knife-edge screen of the diffraction scene.
    CHECK(scene.Objects[0].Tint == math::Vector4{0, 0, 0, 1});

    // Changing the opening in Properties is a component edit; the next extraction regenerates the screen.
    const QJsonObject entity = world.Entity(key);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    aperture.insert(QStringLiteral("opening"), 0.2);
    components.insert(GetApertureComponentId(), aperture);
    REQUIRE(world.Edit(key, components, entity.value(QStringLiteral("name")).toString(), error) == true);
    RenderScene widened;
    REQUIRE(RenderScene::Load(root.path(), world, widened, error, false) == true);
    CHECK(GetSlitHalfOpening(widened.Meshes[widened.Objects[0].Mesh]) == 0.1F);
    CHECK(widened.AssetsIdentity != scene.AssetsIdentity);

    // A closed slit leaves the two halves of the screen.
    aperture.insert(QStringLiteral("opening"), 0);
    components.insert(GetApertureComponentId(), aperture);
    REQUIRE(world.Edit(key, components, entity.value(QStringLiteral("name")).toString(), error) == true);
    RenderScene closed;
    REQUIRE(RenderScene::Load(root.path(), world, closed, error, false) == true);
    CHECK(closed.Meshes[closed.Objects[0].Mesh].Positions.size() == 8);
}

TEST_CASE("Aperture edits that cannot form a screen are refused with the field to change", "[editor][world][aperture]")
{
    WorldDocument world = MakeDefaultWorld();
    QString key;
    QString error;
    REQUIRE(CreateWorldObject(world, tests::MakeFixedEntropySource(), QStringLiteral("Aperture Slit"), key, error) ==
            true);
    const QJsonObject applied = world.Draft();
    const QJsonObject entity = world.Entity(key);
    const QString name = entity.value(QStringLiteral("name")).toString();
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject aperture = components.value(GetApertureComponentId()).toObject();

    aperture.insert(QStringLiteral("opening"), 1);
    components.insert(GetApertureComponentId(), aperture);
    CHECK(world.Edit(key, components, name, error) == false);
    CHECK(error.contains(QStringLiteral("Opening")) == true);
    CHECK(error.contains(QStringLiteral("Screen width")) == true);
    CHECK(world.Draft() == applied);

    aperture.insert(QStringLiteral("opening"), 0.05);
    aperture.insert(QStringLiteral("slitLength"), 2);
    components.insert(GetApertureComponentId(), aperture);
    CHECK(world.Edit(key, components, name, error) == false);
    CHECK(error.contains(QStringLiteral("Slit length")) == true);
    CHECK(world.Draft() == applied);

    // The aperture draws its own screen; a Renderable on the same entity is refused with the repair.
    REQUIRE(world.Attach(key, error, QStringLiteral("renderable")) == false);
    CHECK(error.contains(QStringLiteral("Aperture Slit")) == true);
    CHECK(world.Draft() == applied);
}

TEST_CASE("Scene source apertures become World entities that keep their frame and sizes", "[editor][world][aperture]")
{
    WorldDocument world = MakeDefaultWorld();
    ImportedApertures apertures;
    QString error;
    INFO(error.toStdString());
    REQUIRE(MakeImportedApertures(ReadSingleSlit(),
                                  world,
                                  QStringLiteral("level"),
                                  QStringLiteral("single-slit.luscene.json"),
                                  apertures,
                                  error) == true);
    REQUIRE(apertures.Entities.size() == 1);
    CHECK(apertures.Warnings.isEmpty() == true);
    const QJsonObject entity = apertures.Entities[0].toObject();
    CHECK(entity.value(QStringLiteral("name")).toString() == QStringLiteral("Slit screen"));
    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    const QJsonObject aperture = components.value(GetApertureComponentId()).toObject();
    CHECK(aperture.value(QStringLiteral("opening")).toDouble() == 0.05);
    CHECK(aperture.value(QStringLiteral("slitLength")).toDouble() == 0.8);
    CHECK(aperture.value(QStringLiteral("screenWidth")).toDouble() == 3);
    CHECK(aperture.value(QStringLiteral("r")).toDouble() == 0);
    const QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
    for (const QString& member :
         {QStringLiteral("x"), QStringLiteral("rx"), QStringLiteral("ry"), QStringLiteral("rz")})
    {
        CHECK(transform.value(member).toDouble() == 0);
    }
    // The ID depends only on the level, the source file and the object, so a reimport finds the entity.
    ImportedApertures again;
    REQUIRE(MakeImportedApertures(ReadSingleSlit(),
                                  world,
                                  QStringLiteral("level"),
                                  QStringLiteral("single-slit.luscene.json"),
                                  again,
                                  error) == true);
    CHECK(again.Entities == apertures.Entities);

    // A tilted frame: facing +X, with the slit along +Z, centred at (1, 2, 3).
    const QByteArray tilted = R"({"format": "ludus.scene", "version": 1, "name": "Tilted",
        "materials": [{"name": "Grey", "model": "metallic_roughness", "base_color": [0.5, 0.5, 0.5]}],
        "objects": [{"name": "Gate", "material": "Grey",
                     "aperture": {"center": [1, 2, 3], "normal": [1, 0, 0], "up": [0, 0, 1], "screen_width": 2,
                                  "screen_height": 1, "slit_length": 0.5, "opening": 0.1}}]})";
    REQUIRE(MakeImportedApertures(tilted,
                                  world,
                                  QStringLiteral("level"),
                                  QStringLiteral("tilted.luscene.json"),
                                  apertures,
                                  error) == true);
    REQUIRE(apertures.Entities.size() == 1);
    CHECK(apertures.Warnings.size() == 1); // metallic_roughness reflects as Lambertian.
    const QJsonObject gate = apertures.Entities[0].toObject();
    QString key;
    REQUIRE(world.CreateEntity(tests::MakeFixedEntropySource(),
                               error,
                               gate.value(QStringLiteral("name")).toString(),
                               key,
                               gate.value(QStringLiteral("components")).toObject()) == true);
    QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(root.path(), world, scene, error, false) == true);
    REQUIRE(scene.Objects.size() == 1);
    const PreviewObject& object = scene.Objects[0];
    const PreviewMesh& mesh = scene.Meshes[object.Mesh];
    // The first corner of the left quad is (-1, -0.5) in the frame: across = Cross(up, normal) = +Y.
    const math::Vector3 cornerWorld = math::TransformPoint(object.Transform, mesh.Positions[0]);
    CHECK(math::Abs(cornerWorld.X - 1) < PLACEMENT_TOLERANCE_METRES);
    CHECK(math::Abs(cornerWorld.Y - 1) < PLACEMENT_TOLERANCE_METRES);
    CHECK(math::Abs(cornerWorld.Z - 2.5F) < PLACEMENT_TOLERANCE_METRES);
    // The screen's front face, the frame's +Z, looks along the source normal.
    const math::Vector3 normalWorld = object.Transform.Columns[2];
    CHECK(math::Abs(normalWorld.X - 1) < PLACEMENT_TOLERANCE_METRES);
}

TEST_CASE("Project bindings distinguish the single slit scene from its importing World",
          "[editor][world][render-graph][world-graph-bindings]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    WorldWorkspace workspace(tooling, nullptr);
    LevelWorkspace& level = ImportSingleSlitWorld(workspace, root);
    WaitForSettledScene(workspace, level);
    REQUIRE(workspace.Save() == true);
    REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.Dirty() == false; }, SCENE_TIMEOUT_MILLISECONDS) == true);
    workspace.StopPreview();

    const QDir project(root);
    const QString host = project.filePath(QStringLiteral("slit.world.json"));
    REQUIRE(QFile::copy(host, project.filePath(QStringLiteral("title.world.json"))) == true);
    REQUIRE(QFile::copy(host, project.filePath(QStringLiteral("third.world.json"))) == true);
    const QString path = QDir(tooling.ToolingRoot).filePath(QStringLiteral("tests/fixtures/world_graph_bindings.json"));
    const QJsonObject fixture = QJsonDocument::fromJson(ReadFile(path)).object();
    const QJsonObject bindings = fixture.value(QStringLiteral("bindings")).toObject();
    const QJsonObject graphs = bindings.value(QStringLiteral("graphs")).toObject();
    const QByteArray graph = QJsonDocument(fixture.value(QStringLiteral("root")).toObject()).toJson();
    for (const QJsonValue value : graphs)
    {
        QFile file(project.filePath(value.toString()));
        REQUIRE(QDir().mkpath(QFileInfo(file).absolutePath()) == true);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(graph) == graph.size());
    }

    const auto runJob = [&tooling](const RenderGraphJobRequest& request) {
        RenderGraphJobResult result;
        RenderGraphJob job;
        QObject::connect(&job, &RenderGraphJob::Finished, [&result](const RenderGraphJobResult& response) {
            result = response;
        });
        REQUIRE(job.Start(tooling, request) == true);
        REQUIRE(QTest::qWaitFor([&job]() { return job.IsActive() == false; }, SCENE_TIMEOUT_MILLISECONDS) == true);
        return result;
    };
    RenderGraphJobRequest save;
    save.Action = QStringLiteral("save-bindings");
    save.Arguments = {QStringLiteral("--project"), root};
    save.StandardInput = QJsonDocument(bindings).toJson();
    const RenderGraphJobResult saved = runJob(save);
    INFO(saved.Message.toUtf8().constData());
    REQUIRE(saved.IsSuccessful == true);
    GraphBindingQuery query = GraphBindingQuery::Choices;
    QJsonArray cases = fixture.value(QStringLiteral("cases")).toArray();
    SECTION("Graph choices without a script sidecar") {}
    SECTION("Script grants follow the outermost target and configuration")
    {
        query = GraphBindingQuery::ScriptGrants;
        cases = fixture.value(QStringLiteral("script_cases")).toArray();
        QFile source(project.filePath(QStringLiteral("meter.luau")));
        REQUIRE(source.open(QIODevice::WriteOnly) == true);
        REQUIRE(source.write("error('resolution must never run this script')") > 0);
        QFile sidecar(project.filePath(QStringLiteral("ludus.render-scripts.json")));
        REQUIRE(sidecar.open(QIODevice::WriteOnly) == true);
        const QByteArray metadata = QJsonDocument(fixture.value(QStringLiteral("scripts")).toObject()).toJson();
        REQUIRE(sidecar.write(metadata) == metadata.size());
    }
    REQUIRE(cases.isEmpty() == false);
    for (const QJsonValue value : cases)
    {
        const QJsonObject row = value.toObject();
        const bool isWorld = row.contains(QStringLiteral("world"));
        const GraphBindingTarget kind = isWorld == true ? GraphBindingTarget::World : GraphBindingTarget::Scene;
        const QString target =
            row.value(isWorld == true ? QStringLiteral("world") : QStringLiteral("scene")).toString();
        const RenderGraphJobResult result =
            runJob(MakeGraphBindingRequest(root,
                                           kind,
                                           target,
                                           row.value(QStringLiteral("request")).toString(),
                                           row.value(QStringLiteral("select")).toString(),
                                           query));
        INFO(target.toUtf8().constData());
        INFO(result.Message.toUtf8().constData());
        if (row.contains(QStringLiteral("error")) == true)
        {
            REQUIRE(result.IsSuccessful == false);
            CHECK(result.Code == QStringLiteral("RenderGraphBinding"));
            CHECK(result.Location.value(QStringLiteral("field")) == row.value(QStringLiteral("error")));
            continue;
        }
        REQUIRE(result.IsSuccessful == true);
        const QJsonObject choice = result.Payload.value(QStringLiteral("bindings")).toObject();
        if (query == GraphBindingQuery::ScriptGrants)
        {
            const QJsonObject scripts = choice.value(QStringLiteral("scripts")).toObject();
            CHECK(scripts.value(QStringLiteral("version")).toInt() == 1);
            CHECK(scripts.value(QStringLiteral("invocations")) == row.value(QStringLiteral("invocations")));
            continue;
        }
        for (const QString& field :
             {QStringLiteral("graph"), QStringLiteral("configuration"), QStringLiteral("allowed")})
        {
            CHECK(choice.value(field) == row.value(field));
        }
    }
}

TEST_CASE("Importing the single slit makes its opening editable in the World", "[editor][world][aperture]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    ToolingPaths tooling;
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    // The import mints one UUID per cooked object, so it needs real entropy rather than the fixed fixture.
    WorldWorkspace workspace(tooling, nullptr);
    LevelWorkspace& level = ImportSingleSlitWorld(workspace, root);

    // The point light reaches the World as an imported analytic light, so diffraction fringes keep their contrast.
    const graphics::renderer::LightSelection& lights = level.PreviewScene().AuthoredLights;
    REQUIRE(lights.Count == 1);
    CHECK(lights.Lights[0].Kind == graphics::renderer::LightKind::Point);
    CHECK(lights.Lights[0].Position == math::Vector3{0, 0, 0.5F});
    CHECK(lights.Lights[0].Intensity == 9);
    CHECK(lights.Lights[0].Color == math::Vector3{1, 1, 1});

    // The wall and point light are cooked; the screen is an aperture entity, not cooked geometry.
    QString key;
    for (const QJsonValue value : workspace.Document().Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        if (entity.value(QStringLiteral("components")).toObject().contains(GetApertureComponentId()) == true)
        {
            key = workspace.Document().GetEntityKey(entity);
        }
    }
    REQUIRE(key.isEmpty() == false);
    CHECK(HasWorldSceneSlot(workspace.Document().Entity(key)) == false);
    const auto getHalfOpening = [&level, &key]() {
        const RenderScene& scene = level.PreviewScene();
        REQUIRE(scene.Definition != nullptr);
        for (const PreviewObject& object : scene.Objects)
        {
            if (object.Id == key)
            {
                REQUIRE(object.Surface >= 0);
                REQUIRE(object.Surface < scene.Surfaces.size());
                const PreviewSurface& surface = scene.Surfaces[object.Surface];
                CHECK(surface.Scattering.Model == content::scene_format::MaterialModel::Diffuse);
                CHECK(surface.IsAlphaMasked == false);
                CHECK(surface.FlatTint == math::Vector4{0, 0, 0, 1});
                REQUIRE(object.Mesh >= 0);
                REQUIRE(static_cast<usize>(object.Mesh) < scene.Definition->Meshes.GetSize());
                const resources::SceneMesh& mesh = scene.Definition->Meshes[static_cast<usize>(object.Mesh)];
                float32 halfOpening = 1e9F;
                for (const math::Vector3& position : mesh.Positions)
                {
                    halfOpening = math::Min(halfOpening, math::Abs(position.X));
                }
                return halfOpening;
            }
        }
        FAIL("The presented scene lacks the aperture");
        return 0.0F;
    };
    CHECK(getHalfOpening() == 0.025F);

    // Widen the opening in Properties and apply it: the composed scene presents the new screen.
    WaitForSettledScene(workspace, level);
    REQUIRE(workspace.SelectEntity(key) == true);
    QLineEdit* openingOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldField:aperture/opening"));
    REQUIRE(openingOrNull != nullptr);
    openingOrNull->setFocus();
    openingOrNull->selectAll();
    QTest::keyClicks(openingOrNull, QStringLiteral("0.1"));
    REQUIRE(workspace.Apply() == true);
    // Properties parses numbers at float32 precision, like every World number field.
    CHECK(static_cast<float32>(GetAperture(workspace.Document(), key).value(QStringLiteral("opening")).toDouble()) ==
          0.1F);
    QElapsedTimer timer;
    timer.start();
    while (getHalfOpening() != 0.05F && timer.elapsed() < SCENE_TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(10);
    }
    CHECK(getHalfOpening() == 0.05F);
    // Undo restores the applied opening and its screen.
    WaitForSettledScene(workspace, level);
    workspace.Undo();
    CHECK(GetAperture(workspace.Document(), key).value(QStringLiteral("opening")).toDouble() == 0.05);
    timer.restart();
    while (getHalfOpening() != 0.025F && timer.elapsed() < SCENE_TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(10);
    }
    CHECK(getHalfOpening() == 0.025F);
    WaitForSettledScene(workspace, level);
    workspace.StopPreview();
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && !defined(Q_OS_WIN)
TEST_CASE("Wave power measures point-lit finite screens without starting a renderer", "[editor][wave-power][aperture]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    ToolingPaths tooling;
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    WorldWorkspace workspace(tooling, nullptr);
    QByteArray source;
    int32 boundaryCount = 0;
    SECTION("Generated slit")
    {
        source = ReadSingleSlit();
        boundaryCount = 8;
    }
    SECTION("Knife edge")
    {
        source = ReadFile(QDir(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT))
                              .filePath(QStringLiteral("tests/scenes/diffraction/knife-edge.luscene.json")));
        boundaryCount = 4;
    }
    SECTION("Double slit")
    {
        source = ReadFile(QDir(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT))
                              .filePath(QStringLiteral("tests/scenes/diffraction/double-slit.luscene.json")));
        boundaryCount = 12;
    }
    LevelWorkspace& level = ImportSingleSlitWorld(workspace, QFileInfo(directory.path()).canonicalFilePath(), source);
    wave_power::Screen screen;
    const QString error = wave_power::ExtractScreen(level.PreviewScene(), screen);
    INFO(error.toStdString());
    REQUIRE(error.isEmpty() == true);
    CHECK(screen.Edges.size() == boundaryCount);
    CHECK(screen.SourceHeight == 0.5);
    CHECK(screen.WallDistance == 1);
    RenderPreview preview;
    REQUIRE(preview.SetScene(level.PreviewScene()) == true);
    ReferenceCaptureWindow window(&preview);
    QComboBox* gridOrNull = window.findChild<QComboBox*>(QStringLiteral("wavePowerGrid"));
    QPushButton* runOrNull = window.findChild<QPushButton*>(QStringLiteral("measureWavePower"));
    QPlainTextEdit* reportOrNull = window.findChild<QPlainTextEdit*>(QStringLiteral("wavePowerReport"));
    REQUIRE(gridOrNull != nullptr);
    REQUIRE(runOrNull != nullptr);
    REQUIRE(reportOrNull != nullptr);
    gridOrNull->setCurrentIndex(0);
    runOrNull->click();
    REQUIRE(QTest::qWaitFor([runOrNull]() { return runOrNull->isEnabled(); }, SCENE_TIMEOUT_MILLISECONDS) == true);
    const QString report = reportOrNull->toPlainText();
    INFO(report.toStdString());
    CHECK(report.contains(QStringLiteral("Scalar soft PEC")) == true);
    CHECK(report.contains(QStringLiteral("Grid change")) == true);
    workspace.StopPreview();
}

TEST_CASE("World power measures the imported single slit with both reference tracers",
          "[editor][world-power][aperture][gpu][reference-compute]")
{
    using foundation::float64;
    graphics::rhi::Shutdown();
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    ToolingPaths tooling;
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    WorldWorkspace workspace(tooling, nullptr);
    // World power takes its emission from meshes, so this slit keeps a 3 cm one-sided square light where the engine's
    // single slit has a point light.
    const QByteArray areaLitSlit = R"({"format": "ludus.scene", "version": 1, "name": "Area-lit single slit",
        "materials": [
          {"name": "White wall", "model": "diffuse", "base_color": [0.8, 0.8, 0.8]},
          {"name": "Black screen", "model": "diffuse", "base_color": [0, 0, 0]},
          {"name": "Light", "model": "diffuse", "base_color": [0, 0, 0],
           "emission": {"radiance": [10000, 10000, 10000], "two_sided": false}}],
        "objects": [
          {"name": "Wall", "material": "White wall",
           "positions": [[-1.5, -1.5, -1], [1.5, -1.5, -1], [1.5, 1.5, -1], [-1.5, 1.5, -1]],
           "polygons": [[0, 1, 2, 3]]},
          {"name": "Slit screen", "material": "Black screen",
           "aperture": {"center": [0, 0, 0], "normal": [0, 0, 1], "up": [0, 1, 0], "screen_width": 3,
                        "screen_height": 3, "slit_length": 0.8, "opening": 0.05}},
          {"name": "Light", "material": "Light",
           "positions": [[-0.015, -0.015, 0.5], [-0.015, 0.015, 0.5], [0.015, 0.015, 0.5], [0.015, -0.015, 0.5]],
           "polygons": [[0, 1, 2, 3]]}]})";
    LevelWorkspace& imported = ImportSingleSlitWorld(workspace, root, areaLitSlit);
    WorldDocument world = workspace.Document();
    QString emitterMaterial;
    const RenderScene& importedScene = imported.PreviewScene();
    for (const PreviewObject& object : importedScene.Objects)
    {
        REQUIRE(object.Surface >= 0);
        REQUIRE(object.Surface < importedScene.Surfaces.size());
        if (importedScene.Surfaces[object.Surface].Emission != math::Vector3{})
        {
            emitterMaterial = world.GetMaterialResourceId(world.ScenePlacement(world.Entity(object.Id)));
        }
    }
    REQUIRE(emitterMaterial.isEmpty() == false);
    // Reproduce a saved single-slit World whose importer-generated light slot was made Diffuse in Properties.
    QString error;
    REQUIRE(world.DefineSceneMaterial(emitterMaterial,
                                      {{QStringLiteral("model"), QStringLiteral("diffuse")},
                                       {QStringLiteral("base_color"), QJsonArray{1, 1, 1}}},
                                      error) == true);
    LevelWorkspace assembled(tooling);
    assembled.SetProject(root, 1);
    assembled.SetWorldSnapshot(world);
    QSignalSpy finished(&assembled, &LevelWorkspace::OperationFinished);
    REQUIRE(assembled.Assemble(world.SceneLevel()) == true);
    REQUIRE(finished.wait(SCENE_TIMEOUT_MILLISECONDS) == true);
    INFO(assembled.StatusText().toStdString());
    REQUIRE(finished.last().first().toBool() == true);
    const RenderScene& scene = assembled.PreviewScene();
    WorldPowerProbes probes;
    error = BuildWorldPowerProbes(scene, 1, probes);
    INFO(error.toStdString());
    REQUIRE(error.isEmpty() == true);
    // The one-sided 3 cm square emits 10,000 radiance per channel.
    CHECK(probes.Emitted.X == Catch::Approx(9 * math::kPi));
    const WorldPowerEmitterReport report = CheckWorldPowerEmitters(probes.Geometry);
    REQUIRE(report.IsAvailable == true);
    CHECK(report.StrongestAbsorber == QStringLiteral("Slit screen"));
    // Integrating the Lambertian form factor for the screen's four rectangles gives 87.995%.
    CHECK(report.StrongestAbsorbedFraction == Catch::Approx(0.87995).margin(WORLD_POWER_DIRECT_CHECK_MARGIN));

    RenderPreview preview;
    REQUIRE(preview.SetScene(scene) == true);
    preview.Resize(24, 24);
    REQUIRE(preview.Start() == true);
    if (preview.AdmitOffscreenDevice() == false)
    {
        SKIP("no offscreen viewport GPU adapter");
    }
    ReferenceCaptureWindow window(&preview);
    QTabWidget* tabsOrNull = window.findChild<QTabWidget*>(QStringLiteral("referenceWorkflows"));
    REQUIRE(tabsOrNull != nullptr);
    QWidget* tabOrNull = tabsOrNull->findChild<QWidget*>(QStringLiteral("worldPowerBudgetTab"));
    REQUIRE(tabOrNull != nullptr);
    tabsOrNull->setCurrentWidget(tabOrNull);
    QPushButton* measureOrNull = tabOrNull->findChild<QPushButton*>(QStringLiteral("measureWorldPower"));
    REQUIRE(measureOrNull != nullptr);
    REQUIRE(measureOrNull->isEnabled() == true);
    measureOrNull->click();
    constexpr foundation::int64 MILLISECONDS_PER_SECOND = 1000;
    constexpr foundation::int64 CAPTURE_TIMEOUT_MILLISECONDS =
        LUDUS_EDITOR_REFERENCE_TEST_COLD_TIMEOUT_SECONDS * MILLISECONDS_PER_SECOND;
    REQUIRE(QTest::qWaitFor([measureOrNull]() { return measureOrNull->isEnabled(); }, CAPTURE_TIMEOUT_MILLISECONDS));
    const auto readLabel = [tabOrNull](const QString& name) {
        const QLabel* labelOrNull = tabOrNull->findChild<QLabel*>(name);
        REQUIRE(labelOrNull != nullptr);
        return labelOrNull->text();
    };
    const QString cpuStatus = readLabel(QStringLiteral("cpuWorldPowerStatus"));
    const QString gpuStatus = readLabel(QStringLiteral("gpuWorldPowerStatus"));
    const QString diagnostic = readLabel(QStringLiteral("worldPowerStatus"));
    INFO(diagnostic.toStdString());
    CHECK(diagnostic.startsWith(QStringLiteral("Measurement discrepancy.")) == true);
    CHECK(diagnostic.contains(QStringLiteral("Slit screen")) == true);
    CHECK(diagnostic.contains(QStringLiteral("CPU and GPU probes undercount absorption")) == true);
    INFO(cpuStatus.toStdString());
    INFO(gpuStatus.toStdString());
    REQUIRE(cpuStatus.startsWith(QStringLiteral("Complete")) == true);
    REQUIRE(gpuStatus.startsWith(QStringLiteral("Complete")) == true);
    const auto readFlux = [&readLabel](const QString& name) {
        bool hasValue = false;
        const float64 flux = readLabel(name).section(QLatin1Char(' '), 0, 0).toDouble(&hasValue);
        CHECK(hasValue == true);
        return flux;
    };
    // Matched rays and source flux allow a numerical parity check independent of estimator variance.
    const float64 fluxTolerance = probes.Emitted.X * 0.005;
    CHECK(readFlux(QStringLiteral("gpuWorldPowerAbsorbed")) ==
          Catch::Approx(readFlux(QStringLiteral("cpuWorldPowerAbsorbed"))).margin(fluxTolerance));
    CHECK(readFlux(QStringLiteral("gpuWorldPowerEscaped")) ==
          Catch::Approx(readFlux(QStringLiteral("cpuWorldPowerEscaped"))).margin(fluxTolerance));
    preview.Stop();
    workspace.StopPreview();
}
#endif
} // namespace ludus::editor
