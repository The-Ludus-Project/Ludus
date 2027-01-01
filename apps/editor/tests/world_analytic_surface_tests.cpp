#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/controller.h"
#include "internal/playable_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_graph_preview.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_analytic_surface.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_overlay_layer.h"
#include "internal/world_document.h"
#include "internal/world_planar_mask.h"
#include "internal/world_planar_screen.h"
#include "internal/world_strip.h"
#include "internal/world_strip_panel.h"
#include "internal/world_workspace.h"
#include "planar_screen_fixture.h"
#include "viewport_project_graph.h"
#include <QCheckBox>
#include <QComboBox>
#include <QImage>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/graphics/renderer/optical_slice.hpp>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLineEdit>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/runtime/resources/scene.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSize>
#include <QTemporaryDir>
#include <QTest>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace renderer = graphics::renderer;
using foundation::float32;
using foundation::float64;
using foundation::uint64;
using foundation::usize;

/// Hits come from float32 transforms and a float32 pixel ray.
constexpr float64 PICK_TOLERANCE = 1e-4;
constexpr foundation::uint32 VIEW_PIXELS = 256;
const QRectF FRAME_PIXEL{0, 0, 800, 600};

QByteArray ReadSchema()
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    return schema;
}

WorldDocument MakeDefaultWorld()
{
    WorldDocument world;
    QString error;
    REQUIRE(world.LoadSchema(ReadSchema(), error) == true);
    REQUIRE(world.New(error) == true);
    return world;
}

QString AddPreset(WorldDocument& inoutWorld, const QString& preset)
{
    QString key;
    QString error;
    // Each entity needs its own identity: start from the byte that the World's entity count selects.
    tests::SequentialEntropy entropy;
    const QJsonArray entities = inoutWorld.Draft().value(QStringLiteral("entities")).toArray();
    entropy.NextByte = static_cast<foundation::uint8>(entities.size() + 1);
    const bool isCreated =
        CreateWorldObject(inoutWorld, tests::MakeSequentialEntropySource(entropy), preset, key, error);
    INFO(error.toStdString());
    REQUIRE(isCreated == true);
    return key;
}

bool EditComponent(WorldDocument& inoutWorld,
                   // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): entity key, then component id
                   const QString& key,
                   const QString& component,
                   const QJsonObject& changes,
                   QString& outError)
{
    const QJsonObject entity = inoutWorld.Entity(key);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject values = components.value(component).toObject();
    for (QJsonObject::const_iterator change = changes.constBegin(); change != changes.constEnd(); ++change)
    {
        values.insert(change.key(), change.value());
    }
    components.insert(component, values);
    return inoutWorld.Edit(key, components, entity.value(QStringLiteral("name")).toString(), outError);
}

RenderScene LoadScene(const WorldDocument& world)
{
    const QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    RenderScene scene;
    QString error;
    const bool isLoaded = RenderScene::Load(root.path(), world, scene, error, false);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return scene;
}

/// A mixed World: a cube, a ball of radius 0.75 m in front of it and a floor one metre below the origin.
struct MixedWorld final
{
    WorldDocument World = MakeDefaultWorld();
    QString CubeId;
    QString SphereId;
    QString PlaneId;
};
constexpr float32 SPHERE_RADIUS = 0.75F;
constexpr float32 SPHERE_FRONT_Z = 3;
constexpr float32 PLANE_HEIGHT = -1;
/// The distance field stands between the ball and the camera.
constexpr float32 FIELD_Z = 5;

MixedWorld MakeMixedWorld()
{
    MixedWorld mixed;
    QString error;
    mixed.CubeId = AddPreset(mixed.World, QStringLiteral("Cube"));
    mixed.SphereId = AddPreset(mixed.World, QStringLiteral("Analytic Sphere"));
    mixed.PlaneId = AddPreset(mixed.World, QStringLiteral("Analytic Plane"));
    REQUIRE(EditComponent(mixed.World, mixed.CubeId, QStringLiteral("transform"), {{QStringLiteral("y"), 0}}, error) ==
            true);
    REQUIRE(EditComponent(mixed.World,
                          mixed.SphereId,
                          QStringLiteral("transform"),
                          {{QStringLiteral("y"), 0},
                           {QStringLiteral("z"), SPHERE_FRONT_Z},
                           {QStringLiteral("sx"), SPHERE_RADIUS},
                           {QStringLiteral("sy"), SPHERE_RADIUS},
                           {QStringLiteral("sz"), SPHERE_RADIUS}},
                          error) == true);
    REQUIRE(EditComponent(mixed.World,
                          mixed.PlaneId,
                          QStringLiteral("transform"),
                          {{QStringLiteral("y"), PLANE_HEIGHT}},
                          error) == true);
    return mixed;
}

/// Show the scene through a camera on +Z that looks at the origin.
constexpr float32 CAMERA_Z = 10;
void ShowScene(RenderPreview& inoutPreview, RenderScene scene)
{
    scene.Cameras.clear();
    PreviewCamera camera;
    camera.Id = QStringLiteral("analytic-camera");
    camera.Sample.Pose.Position = {0, 0, static_cast<float64>(CAMERA_Z)};
    camera.Sample.Lens.Projection = gameplay::camera::CameraProjection::PerspectiveInfinite;
    camera.Sample.Lens.NearPlane = 0.01F;
    scene.Cameras.append(camera);
    REQUIRE(inoutPreview.SetScene(scene) == true);
    inoutPreview.Navigate(0, {0, 0}, 1, false);
}

/// Replay the exported packages when recording installed qualification evidence. Keep the same
/// extraction and revision for every route so that the shared estimator sees the same seeds.
void CheckInstalledViews(const WorldDocument& world)
{
    const QString packages = qEnvironmentVariable("LUDUS_MIXED_GRAPHS");
    if (packages.isEmpty() == true)
    {
        return;
    }
    RenderPreview source;
    const RenderScene scene = LoadScene(world);
    REQUIRE(source.SetScene(scene) == true);
    REQUIRE(source.Start() == true);
    REQUIRE(source.AdmitOffscreenDevice() == true);
    tests::ViewportProjectGraph project;
    RenderGraphPreview* previewOrNull = project.GetWorkspace().GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    REQUIRE(previewOrNull->Attach(source.GetDevice(), source.GetSurface()) == true);
    constexpr foundation::int32 EXTENT = 64;
    previewOrNull->SetReferenceSize({EXTENT, EXTENT});
    renderer::ViewDescription camera;
    camera.CameraPosition = {-0.02F, 0, 0.17F};
    camera.CameraForward = {0, 0, -1};
    camera.Depth = renderer::DepthConvention::ReverseZ;
    camera.OrthographicCamera = false;
    math::Matrix4 look;
    math::Matrix4 projection;
    REQUIRE(math::TryLookAt(camera.CameraPosition, camera.CameraPosition + camera.CameraForward, {0, 1, 0}, look) ==
            math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(1.05F, 1, 0.01F, 10, projection) == math::MathStatus::Success);
    camera.WorldToClip = projection * look;
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, camera, 1, extraction, error, {}, RenderGraphMaterialSource::World) ==
            true);
    QImage control;
    for (const QString& name : {QStringLiteral("mixed_scan"),
                                QStringLiteral("mixed_ray_only"),
                                QStringLiteral("mixed_hybrid"),
                                QStringLiteral("optical_slice")})
    {
        CAPTURE(name.toStdString());
        const uint64 previous = previewOrNull->GetPresentedGeneration();
        previewOrNull->SetExtraction(extraction);
        const QString path = QDir(packages).filePath(name + QLatin1Char('/') + name + QStringLiteral(".lurgrt"));
        const RenderGraphPreviewLoad result = previewOrNull->Load(path);
        INFO(previewOrNull->GetStatus().toStdString());
        REQUIRE(result == RenderGraphPreviewLoad::Staged);
        const bool isReady = QTest::qWaitFor(
            [&] {
                previewOrNull->Tick();
                return previewOrNull->GetPresentedGeneration() > previous ||
                       previewOrNull->GetReport().Candidate == renderer::RenderGraphCandidateState::Failed;
            },
            120000);
        INFO(previewOrNull->GetStatus().toStdString());
        INFO(previewOrNull->GetDisplayStatus().toStdString());
        REQUIRE(isReady == true);
        REQUIRE(previewOrNull->GetPresentedGeneration() > previous);
        REQUIRE(previewOrNull->GetPresentedRevision() == 1);
        REQUIRE(previewOrNull->GetImage().isNull() == false);
        const QImage& image = previewOrNull->GetImage();
        if (name == QStringLiteral("mixed_scan"))
        {
            control = image;
        }
        else if (name != QStringLiteral("optical_slice"))
        {
            CHECK(image == control);
        }
        const QString destination = qEnvironmentVariable("LUDUS_MIXED_CAPTURE");
        if (destination.isEmpty() == false)
        {
            REQUIRE(previewOrNull->GetImage().save(QDir(destination).filePath(name + QStringLiteral(".png"))) == true);
        }
    }
}
} // namespace

TEST_CASE("Repair the saved mixed World's Field boundary without dropping visibility",
          "[editor][world][mixed-experiment]")
{
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString file = QDir(root).filePath(QStringLiteral("mixed.world.json"));
    REQUIRE(
        QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/diffraction_worlds/mixed.world.json"),
                    file) == true);
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    WorldWorkspace workspace(tools, nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(file) == true);
    const QString id = QStringLiteral("88522538-5a62-4587-ba4f-b81675f31c77");
    const auto getControl = [&]() {
        REQUIRE(workspace.SelectEntity(id) == true);
        QCheckBox* fieldOrNull =
            workspace.findChild<QCheckBox*>(QStringLiteral("worldField:distanceField/excludeDiffraction"));
        REQUIRE(fieldOrNull != nullptr);
        return fieldOrNull;
    };
    const auto checkBoundary = [&](bool isExcluded) {
        REQUIRE(QTest::qWaitFor([&] { return workspace.CanSave(); }) == true);
        const RenderScene scene = LoadScene(workspace.Document());
        QString error;
        RenderGraphExtraction extraction;
        REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error, {}, RenderGraphMaterialSource::World) ==
                true);
        REQUIRE(extraction.Items.size() == 1);
        REQUIRE(extraction.AnalyticSurfaces.size() == 1);
        REQUIRE(extraction.Fields.size() == 1);
        REQUIRE(extraction.Detectors.size() == 1);
        REQUIRE(extraction.Lights.size() == 1);
        const renderer::BoundedField& field = extraction.Fields.constFirst();
        REQUIRE(field.SourceId == ComputeRenderSceneSourceId(id));
        CHECK(field.IsBoundaryExcluded == isExcluded);
        renderer::RenderGraphSceneDescription description;
        description.SourceGeneration = 1;
        description.Inputs = extraction.ShaderInputs;
        description.HasMaterialInterface = true;
        description.Meshes = {extraction.Meshes.constData(), static_cast<usize>(extraction.Meshes.size())};
        description.Items = {extraction.Items.constData(), static_cast<usize>(extraction.Items.size())};
        const renderer::OpticalBoundary boundary{{extraction.AnalyticSurfaces.constFirst().SourceId, 1},
                                                 renderer::OpticalBoundaryModel::AnalyticLine};
        const renderer::OpticalBoundaryStatus result = renderer::ValidateOpticalBoundary(description, boundary);
        INFO(renderer::DescribeOpticalBoundary(result));
        CHECK(result == (isExcluded == true ? renderer::OpticalBoundaryStatus::Ready
                                            : renderer::OpticalBoundaryStatus::MissingFieldBoundary));
        const renderer::BoundedFieldRay ray{{0.25, 0, 0}, {0, 0, 1}, 0, 1};
        CHECK(renderer::TestBoundedFieldVisibility(description.Inputs.Fields, ray) ==
              renderer::BoundedFieldStatus::Hit);
    };
    const auto capture = [&](const QString& name) {
        const QString path = qEnvironmentVariable("LUDUS_MIXED_CAPTURE");
        if (path.isEmpty() == true)
        {
            return;
        }
        REQUIRE(QDir().mkpath(path) == true);
        workspace.resize(1800, 1040);
        workspace.show();
        QCoreApplication::processEvents();
        QWidget* sectionOrNull = getControl();
        while (sectionOrNull != nullptr &&
               sectionOrNull->objectName() != QStringLiteral("worldComponent:distanceField"))
        {
            sectionOrNull = sectionOrNull->parentWidget();
        }
        REQUIRE(sectionOrNull != nullptr);
        QCoreApplication::processEvents();
        REQUIRE(sectionOrNull->grab().save(QDir(path).filePath(name)) == true);
    };
    checkBoundary(true);
    REQUIRE(getControl()->isChecked() == true);
    getControl()->click();
    REQUIRE(workspace.Apply() == true);
    checkBoundary(false);
    capture(QStringLiteral("missing.png"));
    getControl()->click();
    REQUIRE(workspace.Apply() == true);
    checkBoundary(true);
    capture(QStringLiteral("repaired.png"));
    workspace.Undo();
    checkBoundary(false);
    workspace.Redo();
    checkBoundary(true);
    REQUIRE(workspace.Save() == true);
    REQUIRE(workspace.Open(file) == true);
    checkBoundary(true);
    CheckInstalledViews(workspace.Document());
}

TEST_CASE("Analytic presets create an exact sphere and an upward unbounded plane that extraction carries",
          "[editor][world][analytic-surface]")
{
    WorldDocument world = MakeDefaultWorld();
    const QString sphereId = AddPreset(world, QStringLiteral("Analytic Sphere"));
    const QString planeId = AddPreset(world, QStringLiteral("Analytic Plane"));
    const RenderScene scene = LoadScene(world);
    CHECK(scene.Objects.isEmpty() == true);
    CHECK(scene.ShouldUseEmptyWorldView() == false);
    REQUIRE(scene.AnalyticSurfaces.size() == 2);
    const PreviewAnalyticSurface& sphere = scene.AnalyticSurfaces[0];
    CHECK(sphere.Id == sphereId);
    CHECK(sphere.Name == QStringLiteral("Analytic Sphere"));
    CHECK(sphere.SourceId == ComputeRenderSceneSourceId(sphereId));
    CHECK(sphere.Kind == renderer::AnalyticSurfaceKind::Sphere);
    CHECK(sphere.ShapeToWorld.Translation.Y == 0.5F);
    CHECK(sphere.ShapeToWorld.Columns[0].X == 0.5F);
    const PreviewAnalyticSurface& plane = scene.AnalyticSurfaces[1];
    CHECK(plane.Kind == renderer::AnalyticSurfaceKind::Plane);
    CHECK(plane.ShapeToWorld.Columns[2].Y == Catch::Approx(1));

    // The sphere bounds the World; the plane has no extent and never does.
    math::Aabb3 bounds;
    REQUIRE(scene.TryGetBounds({}, bounds) == true);
    CHECK(bounds.Min.Y == Catch::Approx(0).margin(PICK_TOLERANCE));
    CHECK(bounds.Max.Y == Catch::Approx(1));
    CHECK(scene.TryGetBounds(planeId, bounds) == false);

    renderer::ViewDescription view;
    QString error;
    RenderGraphExtraction extraction;
    const bool isExtracted = MakeRenderGraphExtraction(scene, view, 1, extraction, error);
    INFO(error.toStdString());
    REQUIRE(isExtracted == true);
    REQUIRE(extraction.ShaderInputs.AnalyticSurfaces.GetSize() == 2);
    for (usize i = 0; i < 2; ++i)
    {
        const renderer::AnalyticSurface& surface = extraction.ShaderInputs.AnalyticSurfaces[i];
        CHECK(surface.SourceId == scene.AnalyticSurfaces[static_cast<qsizetype>(i)].SourceId);
        CHECK(renderer::IsAnalyticSurfaceValid(surface) == true);
        REQUIRE(surface.MaterialIndex < extraction.ShaderInputs.Materials.GetSize());
        CHECK(extraction.ShaderInputs.Materials[surface.MaterialIndex].BaseColor.X == Catch::Approx(0.8F));
    }

    // A World of only unbounded planes still has a finite projection for the render graph.
    RenderScene planeOnly = scene;
    planeOnly.AnalyticSurfaces.removeFirst();
    CHECK(planeOnly.TryGetBounds({}, bounds) == false);
    PreviewViewOptions options;
    options.Width = VIEW_PIXELS;
    options.Height = VIEW_PIXELS;
    options.ShouldUseFiniteFar = true;
    CHECK(planeOnly.View(options, view, error) == true);

    // The packaged Raster player has no ray query, so Play and export list each surface as left out.
    const QList<RasterPlayOmission> omissions = CollectRasterPlayOmissions(world);
    CHECK(omissions.size() == 2);
    for (const RasterPlayOmission& omission : omissions)
    {
        CHECK(omission.Component == GetAnalyticSurfaceComponentId());
        CHECK(omission.ComponentLabel == QStringLiteral("Analytic Surface"));
    }

    // A disabled surface leaves the scene and its identity changes.
    REQUIRE(
        EditComponent(world, sphereId, GetAnalyticSurfaceComponentId(), {{QStringLiteral("enabled"), false}}, error) ==
        true);
    const RenderScene disabled = LoadScene(world);
    REQUIRE(disabled.AnalyticSurfaces.size() == 1);
    CHECK(disabled.AnalyticSurfaces[0].Id == planeId);
    CHECK(disabled.Identity != scene.Identity);
}

TEST_CASE("An Analytic Surface needs an entity of its own and an authored range", "[editor][world][analytic-surface]")
{
    WorldDocument world = MakeDefaultWorld();
    const QString cubeId = AddPreset(world, QStringLiteral("Cube"));
    const QString sphereId = AddPreset(world, QStringLiteral("Analytic Sphere"));
    const QJsonObject surface = world.Entity(sphereId)
                                    .value(QStringLiteral("components"))
                                    .toObject()
                                    .value(GetAnalyticSurfaceComponentId())
                                    .toObject();
    const QByteArray applied = world.Encode();
    QString error;
    CHECK(EditComponent(world, cubeId, GetAnalyticSurfaceComponentId(), surface, error) == false);
    CHECK(error.contains(QStringLiteral("Analytic Half-Plane or Analytic Planar Mask")) == true);
    CHECK(
        EditComponent(world, sphereId, GetAnalyticSurfaceComponentId(), {{QStringLiteral("roughness"), 0.01}}, error) ==
        false);
    CHECK(EditComponent(world,
                        sphereId,
                        GetAnalyticSurfaceComponentId(),
                        {{QStringLiteral("shape"), QStringLiteral("cone")}},
                        error) == false);
    CHECK(world.Encode() == applied);
}

TEST_CASE("A planar mask keeps its openings from authoring through the cooked packet",
          "[editor][world][analytic-surface][planar-mask]")
{
    WorldDocument world = MakeDefaultWorld();
    const QString maskId = AddPreset(world, QStringLiteral("Analytic Planar Mask"));
    QString error;
    // Both sources must cook to the same four boundaries. The construction retains the preset's inactive
    // single-slit default so a lost construction cannot accidentally satisfy the checks below.
    SECTION("Direct intervals")
    {
        // Two 40 mm openings with an opaque centre, turned about the vertical and stretched along the mask's X.
        REQUIRE(EditComponent(world,
                              maskId,
                              GetAnalyticSurfaceComponentId(),
                              {{QStringLiteral("maskOpenings"), 2},
                               {QStringLiteral("opening1Begin"), -0.12},
                               {QStringLiteral("opening1End"), -0.08}},
                              error) == true);
    }
    SECTION("Rectangle opening in a finite plate")
    {
        REQUIRE(EditComponent(world,
                              maskId,
                              GetAnalyticSurfaceComponentId(),
                              {{WORLD_PLANAR_SCREEN, MakeRectangleScreen(true)}},
                              error) == true);
        REQUIRE(LoadScene(world).AnalyticSurfaces.first().Mask.SegmentCount == 8);
    }
    SECTION("Editable screen")
    {
        REQUIRE(EditComponent(world,
                              maskId,
                              GetAnalyticSurfaceComponentId(),
                              {{WORLD_PLANAR_SCREEN, tests::MakeSlitConstruction()}},
                              error) == true);
    }
    REQUIRE(EditComponent(world,
                          maskId,
                          QStringLiteral("transform"),
                          {{QStringLiteral("ry"), 180}, {QStringLiteral("sx"), 2}},
                          error) == true);
    WorldDocument reopened;
    REQUIRE(reopened.LoadSchema(ReadSchema(), error) == true);
    REQUIRE(reopened.Load(world.Encode(), error) == true);
    CHECK(reopened.Entity(maskId) == world.Entity(maskId));
    const RenderScene scene = LoadScene(reopened);
    REQUIRE(scene.AnalyticSurfaces.size() == 1);
    CHECK(scene.AnalyticSurfaces[0].Kind == renderer::AnalyticSurfaceKind::PlanarMask);
    CHECK(scene.AnalyticSurfaces[0].SourceId == ComputeRenderSceneSourceId(maskId));

    renderer::ViewDescription view;
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 1, extraction, error) == true);
    REQUIRE(extraction.ShaderInputs.AnalyticSurfaces.GetSize() == 1);
    const renderer::AnalyticSurface& surface = extraction.ShaderInputs.AnalyticSurfaces[0];
    CHECK(renderer::IsAnalyticSurfaceValid(surface) == true);
    if (surface.Mask.SegmentCount == 0)
    {
        REQUIRE(renderer::GetAnalyticEdgeCount(surface) == renderer::MAX_ANALYTIC_EDGES);
        // Half a turn and the doubled scale put the first boundary, -0.12, at +0.24 with the screen beyond it.
        const foundation::StaticArray<float64, renderer::MAX_ANALYTIC_EDGES> positions{{0.24, 0.16, -0.16, -0.24}};
        const foundation::StaticArray<float64, renderer::MAX_ANALYTIC_EDGES> sides{{1, -1, 1, -1}};
        for (foundation::uint32 index = 0; index < renderer::MAX_ANALYTIC_EDGES; ++index)
        {
            renderer::AnalyticEdge edge;
            REQUIRE(renderer::TryGetAnalyticEdge({&surface, 1}, 0, index, edge) == true);
            CAPTURE(index);
            CHECK(edge.BoundaryId == index);
            CHECK(edge.PointWorld.X == Catch::Approx(positions[index]));
            CHECK(edge.OpaqueSideWorld.X == Catch::Approx(sides[index]));
        }
    }
    const QJsonObject level{
        {QStringLiteral("version"), 1},
        {QStringLiteral("id"), QStringLiteral("a8517f65-8127-4bf4-99c2-e53b1a6d9700")},
        {QStringLiteral("name"), QStringLiteral("Bench")},
        {QStringLiteral("profile"), QStringLiteral("resident-reference-v1")},
        {QStringLiteral("imports"), QJsonArray{}},
        {QStringLiteral("camera"),
         QJsonObject{{QStringLiteral("eye"), QJsonArray{0, 0, 3}},
                     {QStringLiteral("target"), QJsonArray{0, 0, 0}},
                     {QStringLiteral("up"), QJsonArray{0, 1, 0}},
                     {QStringLiteral("fov"), 1.0}}},
        {QStringLiteral("objects"), QJsonArray{}},
    };
    // An empty scene has no material table to compose, so a cube brings one.
    AddPreset(reopened, QStringLiteral("Cube"));
    RenderScene composed;
    QByteArray encoded;
    const bool isMerged = RenderScene::Merge(LoadScene(reopened), {}, level, composed, error, {}, &encoded);
    INFO(error.toStdString());
    REQUIRE(isMerged == true);
    resources::SceneDefinition definition;
    REQUIRE(resources::SceneDefinition::Decode(reinterpret_cast<const foundation::uint8*>(encoded.constData()),
                                               static_cast<usize>(encoded.size()),
                                               definition) == resources::Status::Ok);
    REQUIRE(definition.AnalyticSurfaces.GetSize() == 1);
    CHECK(definition.AnalyticSurfaces[0].Kind == resources::SceneAnalyticSurfaceKind::PlanarMask);
    if (surface.Mask.SegmentCount != 0)
    {
        const renderer::PlanarMask& decoded = definition.AnalyticSurfaces[0].Mask;
        REQUIRE(decoded.SegmentCount == 8);
        CHECK(decoded.IsOccupiedAtInfinity == false);
        for (foundation::uint32 index = 0; index < decoded.SegmentCount; ++index)
        {
            CHECK(decoded.Segments[index].BeginU == surface.Mask.Segments[index].BeginU);
            CHECK(decoded.Segments[index].BeginV == surface.Mask.Segments[index].BeginV);
            CHECK(decoded.Segments[index].EndU == surface.Mask.Segments[index].EndU);
            CHECK(decoded.Segments[index].EndV == surface.Mask.Segments[index].EndV);
        }
        return;
    }
    CHECK(definition.AnalyticSurfaces[0].Mask.OpeningCount == 2);
    CHECK(definition.AnalyticSurfaces[0].Mask.Openings[0].BeginLocal == -0.12F);
    CHECK(definition.AnalyticSurfaces[0].Mask.Openings[1].EndLocal == 0.12F);
}

TEST_CASE("Properties moves a screen assembled from opaque pieces without replacing its operands",
          "[editor][world][analytic-surface][planar-mask][planar-csg]")
{
    using namespace Qt::StringLiterals;
    const QJsonArray nodes{
        QJsonObject{{"id"_L1, 1}, {"operation"_L1, "halfPlane"_L1}, {"centreU"_L1, -0.12}, {"side"_L1, "negative"_L1}},
        QJsonObject{{"id"_L1, 2}, {"operation"_L1, "strip"_L1}, {"centreU"_L1, 0}, {"width"_L1, 0.16}},
        QJsonObject{{"id"_L1, 3}, {"operation"_L1, "halfPlane"_L1}, {"centreU"_L1, 0.12}, {"side"_L1, "positive"_L1}},
        QJsonObject{{"id"_L1, 4},
                    {"operation"_L1, "union"_L1},
                    {"first"_L1, 1},
                    {"second"_L1, 2},
                    {"enabled"_L1, true}},
        QJsonObject{{"id"_L1, 5},
                    {"operation"_L1, "union"_L1},
                    {"first"_L1, 4},
                    {"second"_L1, 3},
                    {"enabled"_L1, true}},
    };
    const QJsonObject screen{{"version"_L1, 1}, {"strictSlits"_L1, false}, {"root"_L1, 5}, {"nodes"_L1, nodes}};
    WorldDocument world = MakeDefaultWorld();
    const QString key = AddPreset(world, QStringLiteral("Analytic Planar Mask"));
    const QString component = GetAnalyticSurfaceComponentId();
    QString error;
    REQUIRE(EditComponent(world, key, component, {{WORLD_PLANAR_SCREEN, screen}}, error) == true);
    const QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    QFile file(QDir(root).filePath(QStringLiteral("screen.world.json")));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray saved = world.Encode();
    REQUIRE(file.write(saved) == saved.size());
    file.close();
    ToolingPaths tooling;
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    WorldWorkspace workspace(tooling, nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(file.fileName()) == true);
    REQUIRE(workspace.SelectEntity(key) == true);
    CHECK(workspace.findChild<QWidget*>(QStringLiteral("worldField:analyticSurface/opening1Begin")) == nullptr);
    QLineEdit* positionOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
    REQUIRE(positionOrNull != nullptr);
    positionOrNull->selectAll();
    QTest::keyClicks(positionOrNull, QStringLiteral("2"));
    REQUIRE(workspace.Apply() == true);
    REQUIRE(workspace.Save() == true);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    REQUIRE(world.Load(file.readAll(), error) == true);
    const QJsonObject components = world.Entity(key).value("components"_L1).toObject();
    CHECK(components.value(component).toObject().value(WORLD_PLANAR_SCREEN).toObject() == screen);
    CHECK(components.value("transform"_L1).toObject().value("x"_L1).toDouble() == 2);
    const RenderScene scene = LoadScene(world);
    REQUIRE(scene.AnalyticSurfaces.size() == 1);
    const renderer::PlanarMask& mask = scene.AnalyticSurfaces[0].Mask;
    REQUIRE(mask.OpeningCount == 2);
    CHECK(mask.Openings[0].BeginLocal == -0.12F);
    CHECK(mask.Openings[0].EndLocal == -0.08F);
    CHECK(mask.Openings[1].BeginLocal == 0.08F);
    CHECK(mask.Openings[1].EndLocal == 0.12F);
}

TEST_CASE("A rejected construction preserves the saved screen, its history and the local evaluation",
          "[editor][world][analytic-surface][planar-mask][planar-csg]")
{
    using namespace Qt::StringLiterals;
    WorldDocument world = MakeDefaultWorld();
    const QString key = AddPreset(world, QStringLiteral("Analytic Planar Mask"));
    QString error;
    const auto edit = [&](const QJsonValue& screen) {
        return EditComponent(world, key, GetAnalyticSurfaceComponentId(), {{WORLD_PLANAR_SCREEN, screen}}, error);
    };
    const QJsonObject original = tests::MakeSlitConstruction();
    REQUIRE(edit(original) == true);
    REQUIRE(world.GetPlanarScreens().size() == 1);
    const QByteArray saved = world.Encode();
    const auto reject = [&](const QJsonValue& screen) {
        CHECK(edit(screen) == false);
        CHECK(error.isEmpty() == false);
        CHECK(world.Encode() == saved);
        REQUIRE(world.GetPlanarScreens().size() == 1);
        REQUIRE(LoadScene(world).AnalyticSurfaces[0].Mask.OpeningCount == 2);
    };
    reject(QJsonValue(QJsonValue::Null));
    QJsonObject invalid = original;
    invalid.insert("version"_L1, 2);
    reject(invalid);
    invalid = original;
    invalid.insert("strictSlits"_L1, 1);
    reject(invalid);
    invalid = original;
    invalid.insert("root"_L1, 999);
    reject(invalid);
    const auto changeArray = [&](const QString& field, const QJsonValue& value) {
        QJsonObject changed = original;
        QJsonArray nodes = changed.value("nodes"_L1).toArray();
        QJsonObject modifier = nodes.at(2).toObject();
        modifier.insert(field, value);
        nodes.replace(2, modifier);
        changed.insert("nodes"_L1, nodes);
        return changed;
    };
    reject(changeArray("id"_L1, 10));
    reject(changeArray("first"_L1, 40));
    reject(changeArray("enabled"_L1, "false"_L1));
    reject(changeArray("rotation"_L1, 1));
    reject(changeArray("count"_L1, 1.5));
    QByteArray badFile = saved;
    badFile.replace("strictSlits", "unknownMode");
    REQUIRE(world.Load(badFile, error) == false);
    CHECK(world.Encode() == saved);
    CHECK(world.GetPlanarScreens().size() == 1);
    reject(changeArray("count"_L1, 3));
    CHECK(error.contains("limit 2"_L1) == true);
    reject(changeArray("count"_L1, 5000));
    reject(changeArray("pitch"_L1, 0.04));
    CHECK(error.contains("strictSlits"_L1) == true);
    QJsonObject touching = changeArray("pitch"_L1, 0.04);
    touching.insert("strictSlits"_L1, false);
    REQUIRE(edit(touching) == true);
    CHECK(LoadScene(world).AnalyticSurfaces[0].Mask.OpeningCount == 1);
    REQUIRE(world.Undo() == true);
    CHECK(world.Encode() == saved);
    CHECK(LoadScene(world).AnalyticSurfaces[0].Mask.OpeningCount == 2);
    REQUIRE(world.Redo() == true);
    REQUIRE(edit(changeArray("enabled"_L1, false)) == true);
    CHECK(LoadScene(world).AnalyticSurfaces[0].Mask.Openings[0].EndLocal == 0.02F);
    REQUIRE(edit(changeArray("centred"_L1, false)) == true);
    CHECK(LoadScene(world).AnalyticSurfaces[0].Mask.Openings[1].EndLocal == 0.22F);
    const QJsonObject entity = world.Entity(key);
    QJsonObject components = entity.value("components"_L1).toObject();
    const QString component = GetAnalyticSurfaceComponentId();
    QJsonObject surface = components.value(component).toObject();
    surface.remove(WORLD_PLANAR_SCREEN);
    components.insert(component, surface);
    REQUIRE(world.Edit(key, components, entity.value("name"_L1).toString(), error) == true);
    CHECK(world.GetPlanarScreens().isEmpty() == true);
    CHECK(LoadScene(world).AnalyticSurfaces[0].Mask.Openings[0].EndLocal == 0.025F);
}

TEST_CASE("Duplicating, reordering and removing a strip preserves the surviving input identities",
          "[editor][world][planar-mask][strip-tools]")
{
    using namespace Qt::StringLiterals;
    QJsonObject screen = MakeStripScreen(true);
    const QJsonObject original = screen;
    foundation::int32 id = GetScreenGuides(screen, 0).Strip;
    const foundation::int32 first = id;
    QString error;
    REQUIRE(EditScreenNodes(screen, id, StripAction::Duplicate, error) == true);
    CHECK(first != id);
    REQUIRE(GetScreenGuides(screen, id).Lines.size() == 4);
    REQUIRE(EditScreenNodes(screen, id, StripAction::Earlier, error) == true);
    CHECK(GetScreenGuides(screen, 0).Strip == id);
    CHECK(GetScreenNode(screen, first) == GetScreenNode(original, first));
    CHECK(GetScreenGuides(screen, id).Lines.size() == 4);
    REQUIRE(EditScreenNodes(screen, id, StripAction::Remove, error) == true);
    CHECK(screen == original);

    screen = MakeStripScreen(false);
    id = GetScreenGuides(screen, 0).Strip;
    const ScreenGuides opaque = GetScreenGuides(screen, id);
    REQUIRE(opaque.Lines.size() == 2);
    CHECK(opaque.Lines.first().IsPositive == true);
    CHECK(opaque.Lines.last().IsPositive == false);
    REQUIRE(EditScreenNodes(screen, id, StripAction::AddArray, error) == true);
    const foundation::int32 array = id;
    REQUIRE(EditScreenNodes(screen, id, StripAction::Duplicate, error) == true);
    CHECK(array != id);
    CHECK(GetScreenGuides(screen, id).Array == id);
    REQUIRE(GetScreenGuides(screen, id).Lines.size() == 8);
    REQUIRE(EditScreenNodes(screen, id, StripAction::Toggle, error) == true);
    REQUIRE(GetScreenGuides(screen, id).Lines.size() == 6);
    REQUIRE(EditScreenNodes(screen, id, StripAction::Remove, error) == true);
    CHECK(GetScreenGuides(screen, id).Array == 0);
    CHECK(GetScreenGuides(screen, array).Array == array);

    screen = tests::MakeSlitConstruction();
    screen.insert("strictSlits"_L1, false);
    id = 30;
    REQUIRE(EditScreenNodes(screen, id, StripAction::Later, error) == true);
    CHECK(screen.value("root"_L1).toInt() == 30);
    CHECK(GetScreenNode(screen, 30).value("first"_L1).toInt() == 40);
    CHECK(GetScreenNode(screen, 40).value("second"_L1).toInt() == 20);
    WorldScreenMasks masks;
    REQUIRE(ReadWorldPlanarScreen(screen, {}, masks, error) == true);
    CHECK(masks.isEmpty() == true);
    REQUIRE(EditScreenNodes(screen, id, StripAction::Earlier, error) == true);
    CHECK(screen.value("root"_L1).toInt() == 40);
    CHECK(GetScreenGuides(screen, id).Lines.size() == 4);
}

TEST_CASE("Repeated cuts partition only the evaluated opaque region and keep copy provenance",
          "[editor][world][planar-mask][strip-tools]")
{
    using namespace Qt::StringLiterals;
    WorldDocument world = MakeDefaultWorld();
    const QString key = AddPreset(world, QStringLiteral("Analytic Planar Mask"));
    QString error;
    QJsonObject screen = tests::MakeSlitConstruction();
    screen.insert("version"_L1, SCREEN_ARRAY_VERSION);
    screen.insert("angleDegrees"_L1, 0);
    QJsonObject array = GetScreenNode(screen, 30);
    array.insert("count"_L1, 3);
    ReplaceScreenNode(screen, array);
    const auto apply = [&](const QJsonObject& candidate) {
        return EditComponent(world, key, GetAnalyticSurfaceComponentId(), {{WORLD_PLANAR_SCREEN, candidate}}, error);
    };
    REQUIRE(apply(screen) == true);
    const QByteArray saved = world.Encode();
    const ScreenGuides guides = GetScreenGuides(screen, 20);
    REQUIRE(guides.Lines.size() == 6);
    CHECK(guides.Lines.at(2).U == Catch::Approx(-0.02));
    CHECK(guides.Lines.at(2).IsPositive == false);
    CHECK(guides.Lines.at(3).IsPositive == true);
    CHECK(guides.Lines.at(3).Owners.contains("#30 copy 2"_L1) == true);
    CHECK(guides.Lines.at(3).Owners.contains("#20 upper"_L1) == true);
    WorldDocument reopened = MakeDefaultWorld();
    REQUIRE(reopened.Load(saved, error) == true);
    const RenderScene scene = LoadScene(reopened);
    REQUIRE(scene.AnalyticSurfaces.size() == 4);
    renderer::ViewDescription view;
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 1, extraction, error) == true);
    const foundation::BorrowedView<const renderer::AnalyticSurface> surfaces = extraction.ShaderInputs.AnalyticSurfaces;
    REQUIRE(surfaces.GetSize() == 4);
    const auto isBlocked = [&](float64 x) {
        renderer::AnalyticSurfaceHit hit;
        return renderer::TryTraceAnalyticSurfaces(surfaces, {x, 0, 1}, {0, 0, -1}, 0, 2, hit);
    };
    for (const float64 centre : {-0.2, 0.0, 0.2})
    {
        CHECK(isBlocked(centre) == false);
    }
    for (const float64 opaque : {-1.0, -0.1, 0.1, 1.0})
    {
        CHECK(isBlocked(opaque) == true);
    }
    qsizetype boundary = 0;
    for (foundation::uint32 part = 0; part < surfaces.GetSize(); ++part)
    {
        for (foundation::uint32 index = 0; index < renderer::GetAnalyticEdgeCount(surfaces[part]); ++index)
        {
            renderer::AnalyticEdge edge;
            REQUIRE(renderer::TryGetAnalyticEdge(surfaces, part, index, edge) == true);
            REQUIRE(boundary < guides.Lines.size());
            CHECK(edge.PointWorld.X == Catch::Approx(guides.Lines.at(boundary).U));
            CHECK((edge.OpaqueSideWorld.X > 0) == guides.Lines.at(boundary).IsPositive);
            CHECK(isBlocked(edge.PointWorld.X) == true);
            ++boundary;
        }
    }
    CHECK(boundary == 6);
    QJsonObject invalid = screen;
    array.insert("count"_L1, 256);
    ReplaceScreenNode(invalid, array);
    CHECK(apply(invalid) == false);
    CHECK(error.contains("257"_L1) == true);
    CHECK(world.Encode() == saved);
    invalid = screen;
    QJsonObject strip = GetScreenNode(screen, 20);
    strip.insert("rotation"_L1, 1);
    ReplaceScreenNode(invalid, strip);
    CHECK(apply(invalid) == false);
    CHECK(error.contains("parallel"_L1) == true);
    CHECK(world.Encode() == saved);
    screen.insert("angleDegrees"_L1, 90);
    REQUIRE(apply(screen) == true);
    CHECK(LoadScene(world).AnalyticSurfaces.first().ShapeToWorld.Columns[0].Y == Catch::Approx(1));
    foundation::int32 root = screen.value("root"_L1).toInt();
    REQUIRE(EditScreenNodes(screen, root, StripAction::Toggle, error) == true);
    REQUIRE(apply(screen) == true);
    REQUIRE(LoadScene(world).AnalyticSurfaces.size() == 1);
    CHECK(LoadScene(world).AnalyticSurfaces.first().Kind == renderer::AnalyticSurfaceKind::Plane);
    CHECK(GetScreenGuides(screen, 20).Lines.isEmpty() == true);
    REQUIRE(world.Undo() == true);
    CHECK(LoadScene(world).AnalyticSurfaces.size() == 4);
}

TEST_CASE("Strip handles use the presented camera and commit one edit on release",
          "[editor][world][planar-mask][strip-tools]")
{
    using namespace Qt::StringLiterals;
    WorldDocument world = MakeDefaultWorld();
    const QString key = AddPreset(world, QStringLiteral("Analytic Planar Mask"));
    const QJsonObject screen = tests::MakeSlitConstruction();
    QString error;
    REQUIRE(EditComponent(world, key, GetAnalyticSurfaceComponentId(), {{WORLD_PLANAR_SCREEN, screen}}, error) == true);
    RenderPreview preview;
    ShowScene(preview, LoadScene(world));
    ViewportObjectInteraction interaction(preview, nullptr);
    interaction.SetWorld(world, key, true);
    StripSelection selection;
    selection.Id = 20;
    const ScreenGuides guides = GetScreenGuides(screen, selection.Id);
    interaction.SetStrip(screen, selection, guides);
    math::Matrix4 front = math::Matrix4::Identity();
    front.Columns[0].X = 5;
    front.Columns[2].Z = 1;
    front.Columns[3].Z = 0.5F;
    interaction.SetPresentedView(front, {});
    QJsonObject committed;
    foundation::int32 edits = 0;
    QObject::connect(&interaction,
                     &ViewportObjectInteraction::StripCommitted,
                     &interaction,
                     [&](const QString& id, const QJsonObject& candidate) {
                         CHECK(id == key);
                         committed = candidate;
                         ++edits;
                     });
    ViewportObjectOverlay overlay;
    interaction.BuildOverlay(FRAME_PIXEL, overlay);
    REQUIRE(overlay.HandleFills.GetSize() == 8);
    CHECK(overlay.ReadoutText.contains("Width 40"_L1) == true);
    const auto drag = [&](usize handle, float64 distance, bool shouldCancel = false) {
        const ViewportHandleFill& fill = overlay.HandleFills[handle * 2];
        const QPointF start = (fill.CornersPixel[0] + fill.CornersPixel[2]) * 0.5;
        const foundation::int32 before = edits;
        REQUIRE(interaction.Press(start, FRAME_PIXEL) == true);
        REQUIRE(interaction.IsDragging() == true);
        REQUIRE(interaction.Move(start + QPointF(distance, 0), false) == true);
        CHECK(edits == before);
        if (shouldCancel == true)
        {
            interaction.Cancel();
            CHECK(edits == before);
            CHECK(interaction.Release() == false);
            return;
        }
        REQUIRE(interaction.Release() == true);
        REQUIRE(edits == before + 1);
    };
    drag(0, 20, true);
    drag(0, 20);
    CHECK(GetScreenNode(committed, 20).value("centreU"_L1).toDouble() == Catch::Approx(0.01));
    drag(1, -20);
    CHECK(GetScreenNode(committed, 20).value("width"_L1).toDouble() == Catch::Approx(0.06));
    CHECK(GetScreenNode(committed, 20).value("centreU"_L1).toDouble() == 0);
    selection.IsIndependent = true;
    interaction.SetStrip(screen, selection, guides);
    drag(2, 20);
    CHECK(GetScreenNode(committed, 20).value("width"_L1).toDouble() == Catch::Approx(0.05));
    CHECK(GetScreenNode(committed, 20).value("centreU"_L1).toDouble() == Catch::Approx(0.005));
    drag(3, 20);
    CHECK(GetScreenNode(committed, 30).value("pitch"_L1).toDouble() == Catch::Approx(0.22));
    REQUIRE(interaction.NudgeStrip(Qt::Key_Right) == true);
    CHECK(GetScreenNode(committed, 20).value("centreU"_L1).toDouble() == Catch::Approx(0.001));
    selection.Mode = StripMode::Draw;
    interaction.SetStrip(screen, selection, guides);
    REQUIRE(interaction.Press({420, 300}, FRAME_PIXEL) == true);
    REQUIRE(interaction.Move({320, 300}, false) == true);
    REQUIRE(interaction.Release() == true);
    CHECK(GetScreenNode(committed, 20).value("centreU"_L1).toDouble() == Catch::Approx(-0.015));
    CHECK(GetScreenNode(committed, 20).value("width"_L1).toDouble() == Catch::Approx(0.05));
    selection.Mode = StripMode::Result;
    interaction.SetStrip(screen, selection, guides);
    QString owner;
    QObject::connect(&interaction,
                     &ViewportObjectInteraction::BoundarySelected,
                     &interaction,
                     [&](const QString& pick) { owner = pick; });
    interaction.BuildOverlay(FRAME_PIXEL, overlay);
    REQUIRE(overlay.OutlineLinesPixel.GetSize() == 4);
    CHECK(overlay.HandleFills.IsEmpty() == true);
    REQUIRE(interaction.Press(overlay.OutlineLinesPixel[2].center(), FRAME_PIXEL) == true);
    CHECK(owner == guides.Lines.at(2).Owners);
    REQUIRE(interaction.Press(FRAME_PIXEL.center(), FRAME_PIXEL) == true);
    CHECK(owner == guides.Lines.at(1).Owners);
    // Look down U. All four unbounded edges project to the same line.
    math::Matrix4 edgeOn = front;
    edgeOn.Columns[0] = {0, 0, 1, 0};
    edgeOn.Columns[2] = {1, 0, 0, 0};
    interaction.SetPresentedView(edgeOn, {});
    REQUIRE(interaction.Press(FRAME_PIXEL.center(), FRAME_PIXEL) == true);
    CHECK(owner == guides.Lines.first().Owners);
    selection.BoundaryKey = owner;
    interaction.SetStrip(screen, selection, guides);
    REQUIRE(interaction.Press(FRAME_PIXEL.center(), FRAME_PIXEL) == true);
    CHECK(owner == guides.Lines.at(1).Owners);
}

TEST_CASE("Rectangle handles, nudges and picks use the presented frame", "[editor][world][planar-mask][rectangle]")
{
    using namespace Qt::StringLiterals;
    WorldDocument world = MakeDefaultWorld();
    const QString key = AddPreset(world, QStringLiteral("Analytic Planar Mask"));
    const QJsonObject screen = MakeRectangleScreen(true);
    QString error;
    REQUIRE(EditComponent(world, key, GetAnalyticSurfaceComponentId(), {{WORLD_PLANAR_SCREEN, screen}}, error) == true);
    RenderPreview preview;
    ShowScene(preview, LoadScene(world));
    ViewportObjectInteraction interaction(preview, nullptr);
    interaction.SetWorld(world, key, true);
    StripSelection selection;
    selection.Id = 2;
    const ScreenGuides guides = GetScreenGuides(screen, selection.Id);
    interaction.SetStrip(screen, selection, guides);
    math::Matrix4 front = math::Matrix4::Identity();
    front.Columns[0].X = 5;
    front.Columns[1].Y = 5;
    front.Columns[3].Z = 0.5F;
    interaction.SetPresentedView(front, {});
    QJsonObject committed;
    QObject::connect(&interaction,
                     &ViewportObjectInteraction::StripCommitted,
                     &interaction,
                     [&](const QString& id, const QJsonObject& candidate) {
                         CHECK(id == key);
                         committed = GetScreenNode(candidate, selection.Id);
                     });
    ViewportObjectOverlay overlay;
    interaction.BuildOverlay(FRAME_PIXEL, overlay);
    REQUIRE(overlay.HandleFills.GetSize() == 10);
    const auto drag = [&](usize handle, QPointF delta) {
        const ViewportHandleFill& fill = overlay.HandleFills[2 * handle];
        const QPointF start = (fill.CornersPixel[0] + fill.CornersPixel[2]) * 0.5;
        REQUIRE(interaction.Press(start, FRAME_PIXEL) == true);
        REQUIRE(interaction.Move(start + delta, false) == true);
        REQUIRE(interaction.Release() == true);
    };
    drag(0, {20, -15});
    CHECK(committed.value("centreU"_L1).toDouble() == Catch::Approx(0.01));
    CHECK(committed.value("centreV"_L1).toDouble() == Catch::Approx(0.01));
    drag(2, {20, 0});
    CHECK(committed.value("width"_L1).toDouble() == Catch::Approx(0.12));
    drag(4, {0, -15});
    CHECK(committed.value("height"_L1).toDouble() == Catch::Approx(0.08));
    REQUIRE(interaction.NudgeStrip(Qt::Key_Left) == true);
    CHECK(committed.value("centreU"_L1).toDouble() == Catch::Approx(-0.001));
    REQUIRE(interaction.NudgeStrip(Qt::Key_Up) == true);
    CHECK(committed.value("centreV"_L1).toDouble() == Catch::Approx(0.001));
    REQUIRE(interaction.NudgeStrip(Qt::Key_Left, true) == true);
    CHECK(committed.value("width"_L1).toDouble() == Catch::Approx(0.099));
    REQUIRE(interaction.NudgeStrip(Qt::Key_Up, true) == true);
    CHECK(committed.value("height"_L1).toDouble() == Catch::Approx(0.061));
    selection.Mode = StripMode::Result;
    interaction.SetStrip(screen, selection, guides);
    QString owner;
    QObject::connect(&interaction,
                     &ViewportObjectInteraction::BoundarySelected,
                     &interaction,
                     [&](const QString& pick) { owner = pick; });
    interaction.BuildOverlay(FRAME_PIXEL, overlay);
    REQUIRE(guides.Sides.size() == 8);
    REQUIRE(overlay.HandleStrokes.GetSize() == 24);
    REQUIRE(overlay.HandleFills.GetSize() == 16);
    QSet<QString> corners;
    for (usize index = 0; index < 8; ++index)
    {
        const QLineF& line = overlay.HandleStrokes[3 * index].LinePixel;
        const ContourGuide& guide = guides.Sides.at(static_cast<qsizetype>(index));
        REQUIRE(interaction.Press(line.center(), FRAME_PIXEL) == true);
        CHECK(owner == guide.Key);
        REQUIRE(interaction.Press(line.p1(), FRAME_PIXEL) == true);
        CHECK(owner == guide.CornerKey);
        corners.insert(owner);
    }
    CHECK(corners.size() == 8);
}

TEST_CASE("A touching cut preserves the previous World until the cutter is moved",
          "[editor][world][planar-mask][rectangle]")
{
    using namespace Qt::StringLiterals;
    WorldDocument world = MakeDefaultWorld();
    const QString key = AddPreset(world, QStringLiteral("Analytic Planar Mask"));
    QJsonObject screen = MakeRectangleScreen(false);
    QString error;
    const auto apply = [&]() {
        return EditComponent(world, key, GetAnalyticSurfaceComponentId(), {{WORLD_PLANAR_SCREEN, screen}}, error);
    };
    REQUIRE(apply() == true);
    REQUIRE(LoadScene(world).AnalyticSurfaces.first().Mask.SegmentCount == 4);
    const QByteArray accepted = world.Encode();
    foundation::int32 selected = 2;
    REQUIRE(EditScreenNodes(screen, selected, StripAction::Duplicate, error) == true);
    QJsonObject next = GetScreenNode(screen, selected);
    next.insert("centreU"_L1, 0.1);
    next.insert("centreV"_L1, 0.06);
    ReplaceScreenNode(screen, next);
    REQUIRE(apply() == false);
    INFO(error.toStdString());
    CHECK(error.contains("Separate touching corners"_L1) == true);
    CHECK(world.Encode() == accepted);
    next.insert("centreU"_L1, 0.05);
    next.insert("centreV"_L1, 0);
    next.insert("width"_L1, 0.04);
    next.insert("height"_L1, 0.02);
    ReplaceScreenNode(screen, next);
    REQUIRE(apply() == true);
    CHECK(LoadScene(world).AnalyticSurfaces.first().Mask.SegmentCount == 8);
    CHECK(GetScreenGuides(screen, selected).Sides.size() == 8);
}

static void CheckScreenWorkflow(bool isContour)
{
    using namespace Qt::StringLiterals;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    WorldDocument world = MakeDefaultWorld();
    const QString key = AddPreset(world, QStringLiteral("Analytic Plane"));
    QString error;
    REQUIRE(EditComponent(world, key, QStringLiteral("transform"), {{"rx"_L1, 0}}, error) == true);
    QFile file(QDir(root).filePath(QStringLiteral("screen.world.json")));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray original = world.Encode();
    REQUIRE(file.write(original) == original.size());
    file.close();
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    WorldWorkspace workspace(tools, nullptr);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(file.fileName()) == true);
    REQUIRE(workspace.SelectEntity(key) == true);
    const QString captures = qEnvironmentVariable("LUDUS_STRIP_CAPTURE");
    const auto getPanel = [&]() {
        WorldStripPanel* panel = workspace.findChild<WorldStripPanel*>();
        REQUIRE(panel != nullptr);
        return panel;
    };
    const auto click = [&](const QString& name) {
        CAPTURE(name.toStdString());
        QPushButton* button = getPanel()->findChild<QPushButton*>(name);
        REQUIRE(button != nullptr);
        REQUIRE(button->isEnabled() == true);
        button->click();
        QCoreApplication::processEvents();
        REQUIRE(QTest::qWaitFor([&]() { return workspace.CanSave(); }) == true);
    };
    const auto setField = [&](const QString& name, const QString& text) {
        QLineEdit* field = getPanel()->findChild<QLineEdit*>(name);
        REQUIRE(field != nullptr);
        REQUIRE(field->isEnabled() == true);
        field->selectAll();
        QTest::keyClicks(field, text);
    };
    const auto capture = [&](const QString& name) {
        if (captures.isEmpty() == true)
        {
            return;
        }
        workspace.resize(1520, 1000);
        workspace.show();
        RenderPanel* render = workspace.findChild<RenderPanel*>();
        REQUIRE(render != nullptr);
        RenderPreview& preview = render->Preview();
        PreviewViewport& viewport = render->GetViewport();
        REQUIRE(
            QTest::qWaitFor(
                [&]() { return viewport.isVisible() == true && preview.Scene().AnalyticSurfaces.isEmpty() == false; },
                10000) == true);
        preview.SetAxisView(EditorAxisView::Front);
        if (isContour == true)
        {
            REQUIRE(preview.FrameBounds({{-0.115F, -0.09F, 0}, {0.115F, 0.09F, 0}}) == true);
        }
        else
        {
            REQUIRE(preview.FrameBounds({{-0.28F, -0.15F, 0}, {0.28F, 0.15F, 0}}) == true);
        }
        const uint64 frames = viewport.PresentedFrames();
        REQUIRE(QTest::qWaitFor([&]() { return viewport.PresentedFrames() > frames; }, 30000) == true);
        QScrollArea* inspector = workspace.findChild<QScrollArea*>(QStringLiteral("worldInspectorScroll"));
        REQUIRE(inspector != nullptr);
        inspector->ensureWidgetVisible(getPanel());
        QTest::qWait(200);
        // Annotate the captured widget only. Anchor the labels to its projected geometry.
        ViewportObjectOverlay overlay;
        viewport.GetObjectInteraction().BuildOverlay(viewport.GetInteractionFrame(), overlay);
        // A native Metal surface is missing from QWidget::grab(). Read its presented frame and use
        // the same logical frame and handle painter as the viewport before adding the review labels.
        QImage surface;
        if (isContour == true)
        {
            const QString path = directory.filePath(QStringLiteral("plate.png"));
            const bool hasStarted = QTest::qWaitFor([&]() { return viewport.SaveScreenshot(path, error); }, 30000);
            INFO(error.toStdString());
            REQUIRE(hasStarted == true);
            REQUIRE(QTest::qWaitFor([&]() { return viewport.IsTakingScreenshot() == false; }, 30000) == true);
            INFO(viewport.GetScreenshotError().toStdString());
            REQUIRE(viewport.GetScreenshotPath() == path);
            REQUIRE(surface.load(path) == true);
        }
        QPixmap shot = workspace.grab();
        QPainter painter(&shot);
        painter.translate(viewport.mapTo(&workspace, QPoint{}));
        if (isContour == true)
        {
            painter.drawImage(overlay.FramePixel, surface);
            PaintViewportObjectOverlay(painter, overlay);
        }
        painter.setRenderHint(QPainter::Antialiasing);
        QFont font = painter.font();
        font.setPixelSize(16);
        font.setBold(true);
        painter.setFont(font);
        const auto label = [&](QPointF point, QPointF offset, const QString& text) {
            QRectF box = painter.fontMetrics().boundingRect(text).adjusted(-12, -8, 12, 8);
            box.moveCenter(point + offset);
            painter.setPen(QPen(Qt::white, 2));
            painter.drawLine(point, box.center());
            painter.setBrush(Qt::white);
            painter.drawRoundedRect(box, 6, 6);
            painter.setPen(Qt::black);
            painter.drawText(box, Qt::AlignCenter, text);
        };
        if (isContour == true)
        {
            REQUIRE(overlay.HandleFills.GetSize() == 16);
            REQUIRE(overlay.HandleStrokes.GetSize() == 24);
            usize inner = 0;
            usize outer = 0;
            for (usize side = 0; side < 8; ++side)
            {
                const ContourGuide& guide = getPanel()->GetGuides().Sides.at(static_cast<qsizetype>(side));
                const bool isInner = guide.Operand == 2;
                const QLineF line = overlay.HandleStrokes[side * 3].LinePixel;
                const QPointF offset = line.unitVector().p2() - line.p1();
                const QString text =
                    isInner == true ? QStringLiteral("I%1").arg(++inner) : QStringLiteral("O%1").arg(++outer);
                const QPointF normal(-offset.y(), offset.x());
                label(line.p1(), (normal * (isInner == true ? 1 : -1) - offset) * 26, text);
            }
            REQUIRE(inner == 4);
            REQUIRE(outer == 4);
        }
        else if (getPanel()->GetSelection().Mode == StripMode::Result)
        {
            REQUIRE(overlay.OutlineLinesPixel.GetSize() == 6);
            const auto edge = [&](usize index) { return overlay.OutlineLinesPixel[index].center(); };
            label((edge(0) + edge(1)) * 0.5 + QPointF(0, -80), {40, -84}, QStringLiteral("40 mm opening"));
            label((edge(3) + edge(4)) * 0.5 + QPointF(0, -80), {0, -84}, QStringLiteral("140 mm opaque gap"));
            label(edge(3) + QPointF(0, 90), {-100, 90}, QStringLiteral("Copy 2 · upper edge"));
        }
        else
        {
            REQUIRE(overlay.HandleFills.GetSize() == 8);
            const auto handle = [&](usize index) {
                const ViewportHandleFill& fill = overlay.HandleFills[index * 2];
                return (fill.CornersPixel[0] + fill.CornersPixel[2]) * 0.5;
            };
            label(handle(0) + QPointF(0, -12), {0, -175}, QStringLiteral("Centre"));
            label(handle(1) + QPointF(0, -12), {-54, -94}, QStringLiteral("Lower edge"));
            label(handle(2) + QPointF(0, 12), {-32, 100}, QStringLiteral("Upper edge"));
            label(handle(3) + QPointF(0, -12), {64, -94}, QStringLiteral("Centre spacing"));
        }
        painter.end();
        REQUIRE(shot.save(captures + name + QStringLiteral(".png")) == true);
    };
    if (isContour == true)
    {
        click(QStringLiteral("rectanglePlate"));
        REQUIRE(getPanel()->GetGuides().Sides.size() == 8);
        REQUIRE(getPanel()->GetGuides().Width == Catch::Approx(0.1));
        REQUIRE(getPanel()->GetGuides().Height == Catch::Approx(0.06));
        const QByteArray before = workspace.Document().Encode();
        const auto setMode = [&](foundation::int32 index) {
            QComboBox* mode = getPanel()->findChild<QComboBox*>(QStringLiteral("stripMode"));
            REQUIRE(mode != nullptr);
            mode->setCurrentIndex(index);
        };
        setMode(1);
        capture(QStringLiteral("-plate-before"));
        setMode(0);
        setField(QStringLiteral("rectangleHeight"), QStringLiteral("0"));
        click(QStringLiteral("stripApply"));
        QLabel* message = getPanel()->findChild<QLabel*>(QStringLiteral("stripMessage"));
        REQUIRE(message != nullptr);
        CHECK(message->text().contains("positive height"_L1) == true);
        CHECK(workspace.Document().Encode() == before);
        setField(QStringLiteral("stripCentre"), QStringLiteral("12"));
        setField(QStringLiteral("rectangleCentreV"), QStringLiteral("-6"));
        setField(QStringLiteral("stripWidth"), QStringLiteral("80"));
        setField(QStringLiteral("rectangleHeight"), QStringLiteral("50"));
        setField(QStringLiteral("rectangleRotation"), QStringLiteral("24"));
        setField(QStringLiteral("stripAngle"), QStringLiteral("-10"));
        click(QStringLiteral("stripApply"));
        const QByteArray after = workspace.Document().Encode();
        REQUIRE(after != before);
        workspace.Undo();
        REQUIRE(workspace.Document().Encode() == before);
        workspace.Redo();
        REQUIRE(workspace.Document().Encode() == after);
        CHECK(getPanel()->GetGuides().Centre == Catch::Approx(0.012));
        CHECK(getPanel()->GetGuides().CentreV == Catch::Approx(-0.006));
        CHECK(getPanel()->GetGuides().Width == Catch::Approx(0.08));
        CHECK(getPanel()->GetGuides().Height == Catch::Approx(0.05));
        CHECK(getPanel()->GetGuides().AngleDegrees == 24);
        CHECK(getPanel()->GetScreen().value("angleDegrees"_L1).toDouble() == -10);
        setMode(1);
        capture(QStringLiteral("-plate-after"));
        const ScreenGuides guides = getPanel()->GetGuides();
        for (const ContourGuide& guide : guides.Sides)
        {
            getPanel()->SelectBoundary(guide.Key);
            CHECK(getPanel()->GetSelection().Id == guide.Operand);
            getPanel()->SelectBoundary(guide.CornerKey);
            CHECK(getPanel()->GetSelection().Id == guide.Operand);
        }
        REQUIRE(workspace.Save() == true);
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        REQUIRE(world.Load(file.readAll(), error) == true);
        CHECK(world.Encode() == after);
        REQUIRE(LoadScene(world).AnalyticSurfaces.size() == 1);
        CHECK(LoadScene(world).AnalyticSurfaces.first().Mask.SegmentCount == 8);
        workspace.StopPreview();
        return;
    }
    click(QStringLiteral("stripSubtract"));
    REQUIRE(getPanel()->GetGuides().Lines.size() == 2);
    CHECK(getPanel()->GetGuides().Width == Catch::Approx(0.05));
    setField(QStringLiteral("stripWidth"), QStringLiteral("40"));
    click(QStringLiteral("stripApply"));
    click(QStringLiteral("stripArray"));
    REQUIRE(getPanel()->GetGuides().Lines.size() == 4);
    CHECK(getPanel()->GetGuides().Pitch == Catch::Approx(0.2));
    RenderPanel* panel = workspace.findChild<RenderPanel*>();
    REQUIRE(panel != nullptr);
    ViewportObjectInteraction& interaction = panel->GetViewport().GetObjectInteraction();
    interaction.SetActive(true);
    const auto drag = [&](usize handle, float64 pixels) {
        math::Matrix4 front = math::Matrix4::Identity();
        front.Columns[0].X = 5;
        front.Columns[3].Z = 0.5F;
        interaction.SetPresentedView(front, {});
        ViewportObjectOverlay overlay;
        interaction.BuildOverlay(FRAME_PIXEL, overlay);
        REQUIRE(overlay.HandleFills.GetSize() == 8);
        const ViewportHandleFill& fill = overlay.HandleFills[handle * 2];
        const QPointF start = (fill.CornersPixel[0] + fill.CornersPixel[2]) * 0.5;
        const usize before = workspace.Document().GetHistory().GetCursor();
        REQUIRE(interaction.Press(start, FRAME_PIXEL) == true);
        REQUIRE(interaction.Move(start + QPointF(pixels, 0), false) == true);
        REQUIRE(workspace.Document().GetHistory().GetCursor() == before);
        REQUIRE(interaction.Release() == true);
        REQUIRE(QTest::qWaitFor([&]() { return workspace.CanSave(); }) == true);
        REQUIRE(workspace.Document().GetHistory().GetCursor() == before + 1);
    };
    drag(2, 10);
    CHECK(getPanel()->GetGuides().Width == Catch::Approx(0.05));
    drag(3, -20);
    CHECK(getPanel()->GetGuides().Pitch == Catch::Approx(0.18));
    interaction.ClearPresentedView();
    capture(QStringLiteral("-handles"));
    workspace.Undo();
    REQUIRE(getPanel()->GetGuides().Pitch == Catch::Approx(0.2));
    workspace.Undo();
    REQUIRE(getPanel()->GetGuides().Width == Catch::Approx(0.04));
    const auto confirm = [&]() {
        QMessageBox* dialog = getPanel()->findChild<QMessageBox*>();
        REQUIRE(dialog != nullptr);
        CHECK(dialog->defaultButton() == dialog->button(QMessageBox::Cancel));
        QPushButton* apply = dialog->findChild<QPushButton*>(QStringLiteral("stripConfirm"));
        REQUIRE(apply != nullptr);
        apply->click();
        QCoreApplication::processEvents();
        REQUIRE(QTest::qWaitFor([&]() { return workspace.CanSave(); }) == true);
    };
    const QByteArray parallel = workspace.Document().Encode();
    QCheckBox* only = getPanel()->findChild<QCheckBox*>(QStringLiteral("stripRotateOnly"));
    REQUIRE(only != nullptr);
    only->setChecked(true);
    setField(QStringLiteral("stripAngle"), QStringLiteral("30"));
    click(QStringLiteral("stripApply"));
    REQUIRE(workspace.Document().Encode() == parallel);
    confirm();
    CHECK(getPanel()->GetScreen().value("angleDegrees"_L1).toDouble() == 30);
    workspace.Undo();
    REQUIRE(workspace.Document().Encode() == parallel);
    click(QStringLiteral("stripRemove"));
    REQUIRE(workspace.Document().Encode() == parallel);
    confirm();
    CHECK(getPanel()->GetGuides().Lines.size() == 2);
    workspace.Undo();
    REQUIRE(workspace.Document().Encode() == parallel);
    const QByteArray accepted = workspace.Document().Encode();
    const usize cursor = workspace.Document().GetHistory().GetCursor();
    setField(QStringLiteral("stripPitch"), QStringLiteral("40"));
    click(QStringLiteral("stripApply"));
    QLabel* message = getPanel()->findChild<QLabel*>(QStringLiteral("stripMessage"));
    REQUIRE(message != nullptr);
    CHECK(message->text().contains("Copies 1 and 2"_L1) == true);
    setField(QStringLiteral("stripWidth"), QStringLiteral("nan"));
    click(QStringLiteral("stripApply"));
    CHECK(message->text().contains("finite"_L1) == true);
    CHECK(workspace.Document().Encode() == accepted);
    CHECK(workspace.Document().GetHistory().GetCursor() == cursor);
    setField(QStringLiteral("stripWidth"), QStringLiteral("40"));
    setField(QStringLiteral("stripPitch"), QStringLiteral("180"));
    setField(QStringLiteral("stripCount"), QStringLiteral("3"));
    click(QStringLiteral("stripApply"));
    REQUIRE(getPanel()->GetGuides().Lines.size() == 6);
    CHECK(workspace.Document().GetHistory().GetCursor() == cursor + 1);
    workspace.Undo();
    REQUIRE(workspace.Document().Encode() == accepted);
    workspace.Redo();
    REQUIRE(getPanel()->GetGuides().Lines.size() == 6);
    QComboBox* mode = getPanel()->findChild<QComboBox*>(QStringLiteral("stripMode"));
    REQUIRE(mode != nullptr);
    mode->setCurrentIndex(1);
    getPanel()->SelectBoundary(getPanel()->GetGuides().Lines.at(3).Owners);
    capture(QStringLiteral("-result"));
    REQUIRE(workspace.Save() == true);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    REQUIRE(world.Load(file.readAll(), error) == true);
    CHECK(world.Encode() == workspace.Document().Encode());
    CHECK(LoadScene(world).AnalyticSurfaces.size() == 4);
    file.close();
    workspace.StopPreview();
}

TEST_CASE("A fresh World edits, repairs and reopens strips in Properties and the viewport",
          "[editor][world][planar-mask][strip-tools][strip-workflow]")
{
    CheckScreenWorkflow(false);
}

TEST_CASE("The finite plate retains the edited cutter and supporting frame",
          "[editor][world][planar-mask][rectangle-workflow]")
{
    CheckScreenWorkflow(true);
}

TEST_CASE("A refused planar mask names the opening, its numbers and the repair",
          "[editor][world][analytic-surface][planar-mask]")
{
    WorldDocument world = MakeDefaultWorld();
    const QString maskId = AddPreset(world, QStringLiteral("Analytic Planar Mask"));
    const QByteArray applied = world.Encode();
    const auto refuse = [&](const QJsonObject& changes, const QString& expected) {
        QString error;
        CHECK(EditComponent(world, maskId, GetAnalyticSurfaceComponentId(), changes, error) == false);
        INFO(error.toStdString());
        CHECK(error.startsWith(QStringLiteral("Analytic Planar Mask: ")) == true);
        CHECK(error.contains(expected) == true);
        CHECK(world.Encode() == applied);
    };
    refuse({{QStringLiteral("opening1Begin"), 0.05}}, QStringLiteral("Set Opening 1 end above 0.05"));
    refuse({{QStringLiteral("maskOpenings"), 2}, {QStringLiteral("opening2Begin"), 0.01}},
           QStringLiteral("Set Opening 2 begin above 0.025"));
    refuse({{QStringLiteral("maskOpenings"), 2}, {QStringLiteral("opening2Begin"), 0.025}},
           QStringLiteral("Openings 1 and 2 touch at 0.025"));
    refuse({{QStringLiteral("maskOpenBelow"), true}, {QStringLiteral("maskOpenAbove"), true}},
           QStringLiteral("leave no screen"));
    // A disabled mask may be edited through an invalid state, and enabling it asks for the repair.
    QString error;
    REQUIRE(EditComponent(world,
                          maskId,
                          GetAnalyticSurfaceComponentId(),
                          {{QStringLiteral("enabled"), false}, {QStringLiteral("opening1Begin"), 0.05}},
                          error) == true);
    CHECK(EditComponent(world, maskId, GetAnalyticSurfaceComponentId(), {{QStringLiteral("enabled"), true}}, error) ==
          false);
}

TEST_CASE("A World saved before planar masks opens unchanged", "[editor][world][analytic-surface][planar-mask]")
{
    WorldDocument world = MakeDefaultWorld();
    const QString edgeId = AddPreset(world, QStringLiteral("Analytic Half-Plane"));
    QString error;
    QJsonObject saved = QJsonDocument::fromJson(world.Encode()).object();
    QJsonArray entities = saved.value(QStringLiteral("entities")).toArray();
    qsizetype removed = 0;
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities[index].toObject();
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        if (components.contains(GetAnalyticSurfaceComponentId()) == false)
        {
            continue;
        }
        QJsonObject surface = components.value(GetAnalyticSurfaceComponentId()).toObject();
        for (const QString& property : GetWorldPlanarMaskProperties())
        {
            removed += surface.contains(property) == true ? 1 : 0;
            surface.remove(property);
        }
        components.insert(GetAnalyticSurfaceComponentId(), surface);
        entity.insert(QStringLiteral("components"), components);
        entities[index] = entity;
    }
    CHECK(removed == GetWorldPlanarMaskProperties().size());
    saved.insert(QStringLiteral("entities"), entities);
    WorldDocument reopened;
    REQUIRE(reopened.LoadSchema(ReadSchema(), error) == true);
    const bool isLoaded = reopened.Load(QJsonDocument(saved).toJson(), error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    const RenderScene scene = LoadScene(reopened);
    REQUIRE(scene.AnalyticSurfaces.size() == 1);
    CHECK(scene.AnalyticSurfaces[0].Kind == renderer::AnalyticSurfaceKind::HalfPlane);
    // Selecting the new shape on it uses the default slit.
    REQUIRE(EditComponent(reopened,
                          edgeId,
                          GetAnalyticSurfaceComponentId(),
                          {{QStringLiteral("shape"), QStringLiteral("planarMask")}},
                          error) == true);
    CHECK(LoadScene(reopened).AnalyticSurfaces[0].Mask.Openings[0].EndLocal == 0.025F);
}

TEST_CASE("Picking a mixed World selects the nearer surface with the control's identity, normal and distance",
          "[editor][object-interaction][analytic-surface]")
{
    const MixedWorld mixed = MakeMixedWorld();
    WorldDocument reopened;
    QString error;
    REQUIRE(reopened.LoadSchema(ReadSchema(), error) == true);
    REQUIRE(reopened.Load(mixed.World.Encode(), error) == true);
    // The control is worked out by hand: the ray through the frame centre runs along -Z through the ball, then the
    // cube.
    const float64 expectedDistance = static_cast<float64>(CAMERA_Z - SPHERE_FRONT_Z - SPHERE_RADIUS);
    uint64 firstSourceId = 0;
    for (const WorldDocument* world : {&mixed.World, static_cast<const WorldDocument*>(&reopened)})
    {
        const RenderScene scene = LoadScene(*world);
        RenderPreview preview;
        ShowScene(preview, scene);
        ViewportObjectInteraction interaction(preview, nullptr);
        // Raster and built-in views do not draw the ball, so a click reaches the cube behind it.
        CHECK(interaction.Pick(FRAME_PIXEL.center(), FRAME_PIXEL) == mixed.CubeId);
        CHECK(interaction.GetAnalyticSurfacePick().Id.isEmpty() == true);

        interaction.SetAnalyticSurfacesShown(true);
        REQUIRE(interaction.Pick(FRAME_PIXEL.center(), FRAME_PIXEL) == mixed.SphereId);
        CHECK(interaction.PickMesh(FRAME_PIXEL.center(), FRAME_PIXEL) == mixed.CubeId);
        const AnalyticSurfacePick& pick = interaction.GetAnalyticSurfacePick();
        CHECK(pick.SourceId == ComputeRenderSceneSourceId(mixed.SphereId));
        CHECK(pick.DistanceWorld == Catch::Approx(expectedDistance).margin(PICK_TOLERANCE));
        CHECK(pick.NormalWorld.Z == Catch::Approx(1).margin(PICK_TOLERANCE));
        CHECK(pick.PositionWorld.Z == Catch::Approx(SPHERE_FRONT_Z + SPHERE_RADIUS).margin(PICK_TOLERANCE));
        if (firstSourceId == 0)
        {
            firstSourceId = pick.SourceId;
        }
        CHECK(pick.SourceId == firstSourceId);

        // The selected ball has its outline and readout; the readout goes once something else is selected.
        interaction.SetWorld(*world, mixed.SphereId, true);
        ViewportObjectOverlay overlay;
        interaction.BuildOverlay(FRAME_PIXEL, overlay);
        CHECK(overlay.OutlineLinesPixel.IsEmpty() == false);
        CHECK(overlay.HandleStrokes.IsEmpty() == false);
        CHECK(overlay.ReadoutText == FormatAnalyticSurfaceReadout(pick));
        CHECK(overlay.ReadoutText.startsWith(QStringLiteral("6.250 m · normal (0.000, 0.000, 1.000) · source ")) ==
              true);
        interaction.SetWorld(*world, mixed.CubeId, true);
        ViewportObjectOverlay other;
        interaction.BuildOverlay(FRAME_PIXEL, other);
        CHECK(other.ReadoutText.isEmpty() == true);

        // Below the horizon the floor is hit where the ray through that pixel reaches its height.
        const QPointF lowPixel(FRAME_PIXEL.center().x(), FRAME_PIXEL.bottom() - 1);
        REQUIRE(interaction.Pick(lowPixel, FRAME_PIXEL) == mixed.PlaneId);
        const AnalyticSurfacePick& floor = interaction.GetAnalyticSurfacePick();
        CHECK(floor.PositionWorld.Y == Catch::Approx(PLANE_HEIGHT).margin(PICK_TOLERANCE));
        CHECK(floor.NormalWorld.Y == Catch::Approx(1).margin(PICK_TOLERANCE));
        const math::Vector3d cameraWorld{0, 0, static_cast<float64>(CAMERA_Z)};
        CHECK(floor.DistanceWorld ==
              Catch::Approx(math::Distance(floor.PositionWorld, cameraWorld)).margin(PICK_TOLERANCE));

        // Above the horizon there is only sky, although the plane is unbounded.
        const QPointF highPixel(FRAME_PIXEL.center().x(), FRAME_PIXEL.top() + 1);
        CHECK(interaction.Pick(highPixel, FRAME_PIXEL).isEmpty() == true);
        CHECK(interaction.GetAnalyticSurfacePick().Id.isEmpty() == true);
    }
}

TEST_CASE("Composing an imported scene keeps authored analytic surfaces in the cooked packet",
          "[editor][world][analytic-surface]")
{
    const MixedWorld mixed = MakeMixedWorld();
    const RenderScene authored = LoadScene(mixed.World);
    QJsonObject level{
        {QStringLiteral("version"), 1},
        {QStringLiteral("id"), QStringLiteral("a8517f65-8127-4bf4-99c2-e53b1a6d9700")},
        {QStringLiteral("name"), QStringLiteral("Room")},
        {QStringLiteral("profile"), QStringLiteral("resident-reference-v1")},
        {QStringLiteral("imports"), QJsonArray{}},
        {QStringLiteral("camera"),
         QJsonObject{{QStringLiteral("eye"), QJsonArray{0, 0, 3}},
                     {QStringLiteral("target"), QJsonArray{0, 0, 0}},
                     {QStringLiteral("up"), QJsonArray{0, 1, 0}},
                     {QStringLiteral("fov"), 1.0}}},
        {QStringLiteral("objects"), QJsonArray{}},
    };
    RenderScene composed;
    QString error;
    QByteArray encoded;
    const bool isMerged = RenderScene::Merge(authored, {}, level, composed, error, {}, &encoded);
    INFO(error.toStdString());
    REQUIRE(isMerged == true);
    REQUIRE(composed.AnalyticSurfaces.size() == 2);
    CHECK(composed.AnalyticSurfaces[0].Name == QStringLiteral("Analytic Sphere"));

    resources::SceneDefinition definition;
    REQUIRE(resources::SceneDefinition::Decode(reinterpret_cast<const foundation::uint8*>(encoded.constData()),
                                               static_cast<usize>(encoded.size()),
                                               definition) == resources::Status::Ok);
    REQUIRE(definition.AnalyticSurfaces.GetSize() == 2);
    for (usize i = 0; i < 2; ++i)
    {
        const PreviewAnalyticSurface& expected = authored.AnalyticSurfaces[static_cast<qsizetype>(i)];
        const resources::SceneAnalyticSurface& surface = definition.AnalyticSurfaces[i];
        CHECK(surface.SourceId == expected.SourceId);
        CHECK(static_cast<foundation::uint32>(surface.Kind) == static_cast<foundation::uint32>(expected.Kind));
        CHECK(surface.Transform.Translation.Y == expected.ShapeToWorld.Translation.Y);
        REQUIRE(surface.Material < definition.Materials.GetSize());
        CHECK(definition.Materials[surface.Material].Reflectance.X == Catch::Approx(expected.BaseColor.X));
        CHECK(definition.Materials[surface.Material].Texture == content::scene_format::NO_TEXTURE);
    }
}

TEST_CASE("A graph without the Analytic provider is refused with the missing roles and the instance's name",
          "[editor][render-graph][analytic-surface]")
{
    renderer::SceneShaderDiagnostics diagnostics;
    diagnostics.AnalyticError = renderer::AnalyticSurfaceError::MissingProvider;
    diagnostics.ErrorSourceId = 0xabcU;
    const QString named = DescribeRenderGraphExtractionFailure(graphics::rhi::RasterStatus::Unsupported,
                                                               diagnostics,
                                                               {},
                                                               QStringLiteral("Marble ball"));
    CHECK(named.contains(QStringLiteral("closest-hit and visibility queries")) == true);
    CHECK(named.contains(QStringLiteral("'Marble ball'")) == true);
    CHECK(named.contains(QStringLiteral("scene_interface.scene_query_providers")) == true);
    CHECK(named.endsWith(QStringLiteral("The shown frame is kept.")) == true);
    const QString unnamed =
        DescribeRenderGraphExtractionFailure(graphics::rhi::RasterStatus::Unsupported, diagnostics, {});
    CHECK(unnamed.contains(QStringLiteral("source 0000000000000abc")) == true);
    diagnostics.AnalyticError = renderer::AnalyticSurfaceError::StaleProvider;
    const QString stale = DescribeRenderGraphExtractionFailure(graphics::rhi::RasterStatus::Unsupported,
                                                               diagnostics,
                                                               {},
                                                               QStringLiteral("Knife edge"));
    CHECK(stale.contains(QStringLiteral("built before half-planes")) == true);
    CHECK(stale.contains(QStringLiteral("Build the graph again")) == true);
    CHECK(stale.contains(QStringLiteral("'Knife edge'")) == true);
}

TEST_CASE("A cooked grid in the reopened mixed World exposes the nearest cell in the ray view",
          "[editor][world][voxel-query]")
{
    const QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    content::voxel::VoxelGrid grid;
    REQUIRE(content::voxel::TryParseVoxelSource(R"({"format":"ludus.voxel-source","version":1,
        "size":[1,1,2],"cellSizeMetres":1,"palette":[{"baseColor":[255,0,0]}],"cells":[[0,0,1,1]]})",
                                                grid)
                .IsSuccess() == true);
    foundation::Array<foundation::uint8> bytes;
    REQUIRE(content::voxel::TryCookVoxelGrid(grid, bytes).IsSuccess() == true);
    QFile file(root.filePath(QStringLiteral("grid.luvox")));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const foundation::int64 length = static_cast<foundation::int64>(bytes.GetSize());
    REQUIRE(file.write(reinterpret_cast<const char*>(bytes.GetData()), length) == length);
    file.close();
    MixedWorld mixed = MakeMixedWorld();
    const QString id = AddPreset(mixed.World, QStringLiteral("Voxel Grid"));
    QString error;
    REQUIRE(EditComponent(mixed.World,
                          id,
                          GetVoxelComponentId(),
                          {{QStringLiteral("asset"), QStringLiteral("grid.luvox")}},
                          error) == true);
    REQUIRE(EditComponent(mixed.World,
                          id,
                          QStringLiteral("transform"),
                          {{QStringLiteral("x"), -0.5}, {QStringLiteral("y"), -0.5}, {QStringLiteral("z"), 4}},
                          error) == true);
    WorldDocument reopened;
    REQUIRE(reopened.LoadSchema(ReadSchema(), error) == true);
    REQUIRE(reopened.Load(mixed.World.Encode(), error) == true);
    RenderScene scene;
    const bool isLoaded = RenderScene::Load(root.path(), reopened, scene, error, false);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(scene.Voxels.size() == 1);
    math::Aabb3 bounds;
    REQUIRE(scene.TryGetBounds(id, bounds) == true);
    CHECK(bounds.Max.Z == 6);
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
    REQUIRE(extraction.ShaderInputs.Voxels.GetSize() == 1);
    CHECK(extraction.ShaderInputs.Voxels[0].SourceId == ComputeRenderSceneSourceId(id));
    RenderPreview preview;
    ShowScene(preview, scene);
    ViewportObjectInteraction interaction(preview, nullptr);
    interaction.SetAnalyticSurfacesShown(true);
    CHECK(interaction.Pick(FRAME_PIXEL.center(), FRAME_PIXEL) == mixed.SphereId);
    interaction.SetVoxelsShown(true);
    REQUIRE(interaction.Pick(FRAME_PIXEL.center(), FRAME_PIXEL) == id);
    interaction.SetWorld(reopened, id, true);
    ViewportObjectOverlay overlay;
    interaction.BuildOverlay(FRAME_PIXEL, overlay);
    CHECK(overlay.ReadoutText ==
          QStringLiteral("Cell (0, 0, 1) · block (0, 0, 0) · chunk (0, 0, 0) · face +Z · material 1 · 4.000 m"));
    interaction.SetVoxelsShown(false);
    CHECK(interaction.Pick(FRAME_PIXEL.center(), FRAME_PIXEL) == mixed.SphereId);
#ifdef LUDUS_EDITOR_MIXED_GEOMETRY_FIXTURE
    SECTION("The shipped Mixed geometry template presents this saved World")
    {
        REQUIRE(preview.Start() == true);
        if (preview.AdmitOffscreenDevice() == false)
        {
            SKIP("[capability-unavailable:compute-storage] No offscreen viewport GPU adapter");
        }
        tests::ViewportProjectGraph project;
        constexpr foundation::int32 TIMEOUT_MILLISECONDS = 120000;
        const bool hasPresented = project.Present(preview,
                                                  QStringLiteral(LUDUS_EDITOR_MIXED_GEOMETRY_FIXTURE),
                                                  false,
                                                  QSize(VIEW_PIXELS, VIEW_PIXELS),
                                                  TIMEOUT_MILLISECONDS,
                                                  error);
        INFO(error.toStdString());
        REQUIRE(hasPresented == true);
        renderer::WorldFeatureSupport support;
        REQUIRE(project.GetWorkspace().GetPreviewOrNull()->GetWorldFeatureSupport(renderer::WorldFeature::VoxelGrids,
                                                                                  support) == true);
        CHECK(support == renderer::WorldFeatureSupport::Approximated);
    }
#endif
    SECTION("A path outside the project is refused without replacing the accepted snapshot")
    {
        REQUIRE(EditComponent(reopened,
                              id,
                              GetVoxelComponentId(),
                              {{QStringLiteral("asset"), QStringLiteral("../grid.luvox")}},
                              error) == true);
        CHECK(RenderScene::Load(root.path(), reopened, scene, error, false) == false);
        CHECK(scene.Voxels.size() == 1);
    }
}

TEST_CASE("A distance field keeps its identity while its normal, failed march and missing edges are inspected",
          "[editor][world][bounded-field]")
{
    MixedWorld mixed = MakeMixedWorld();
    const QString id = AddPreset(mixed.World, QStringLiteral("Distance Field"));
    const QString component = GetDistanceFieldComponentId();
    const QString transform = QStringLiteral("transform");
    QString error;
    // A rounded box in front of the ball, stretched upward and turned so the centre pixel meets its rounded edge.
    REQUIRE(EditComponent(mixed.World,
                          id,
                          transform,
                          {{QStringLiteral("y"), 0},
                           {QStringLiteral("z"), FIELD_Z},
                           {QStringLiteral("ry"), 45},
                           {QStringLiteral("sy"), 2}},
                          error) == true);
    WorldDocument reopened;
    REQUIRE(reopened.LoadSchema(ReadSchema(), error) == true);
    REQUIRE(reopened.Load(mixed.World.Encode(), error) == true);
    RenderScene scene = LoadScene(reopened);
    REQUIRE(scene.DistanceFields.size() == 1);
    const PreviewField saved = scene.DistanceFields.constFirst();
    CHECK(saved.Id == id);
    CHECK(saved.Instance.SourceId == ComputeRenderSceneSourceId(id));
    CHECK(saved.Instance.MaximumSteps == renderer::DEFAULT_BOUNDED_FIELD_STEPS);
    CHECK(saved.Instance.IsBoundaryExcluded == true);
    math::Aabb3 bounds;
    REQUIRE(scene.TryGetBounds(id, bounds) == true);
    // Local bounds reach 0.6 on each axis; the turn puts their corner on the X and Z axes.
    CHECK(bounds.Max.X == Catch::Approx(0.6 * math::Sqrt(float64{2})));
    CHECK(bounds.Max.Y == Catch::Approx(1.2));
    CHECK(bounds.Max.Z == Catch::Approx(static_cast<float64>(FIELD_Z) + 0.6 * math::Sqrt(float64{2})));

    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, 1, extraction, error) == true);
    REQUIRE(extraction.ShaderInputs.Fields.GetSize() == 1);
    const renderer::BoundedField& submitted = extraction.ShaderInputs.Fields[0];
    CHECK(submitted.SourceId == saved.Instance.SourceId);
    CHECK(submitted.IsBoundaryExcluded == true);
    REQUIRE(submitted.MaterialIndex < extraction.ShaderInputs.Materials.GetSize());
    CHECK(extraction.ShaderInputs.Materials[submitted.MaterialIndex].BaseColor == saved.BaseColor);

    RenderPreview preview;
    ShowScene(preview, scene);
    ViewportObjectInteraction interaction(preview, nullptr);
    interaction.SetAnalyticSurfacesShown(true);
    // A graph that omits fields shows the ball behind this one, so a click selects the ball.
    CHECK(interaction.Pick(FRAME_PIXEL.center(), FRAME_PIXEL) == mixed.SphereId);
    interaction.SetFieldsShown(true);
    const auto inspect = [&](QPointF positionPixel) {
        REQUIRE(interaction.Pick(positionPixel, FRAME_PIXEL) == id);
        interaction.SetWorld(reopened, id, true);
        ViewportObjectOverlay overlay;
        interaction.BuildOverlay(FRAME_PIXEL, overlay);
        CHECK(overlay.OutlineLinesPixel.GetSize() > 0);
        INFO(overlay.ReadoutText.toStdString());
        CHECK(overlay.ReadoutText.contains(
                  QStringLiteral("%1").arg(saved.Instance.SourceId, 16, 16, QLatin1Char('0'))) == true);
        return overlay.ReadoutText;
    };
    const QString normal = inspect(FRAME_PIXEL.center());
    CHECK(normal.contains(QStringLiteral(", 1.000)")) == true);
    CHECK(normal.contains(QStringLiteral("steps")) == true);

    // The same field and pixel with a budget of one step: the click names the unfinished march and its repair.
    REQUIRE(EditComponent(reopened,
                          id,
                          component,
                          {{QStringLiteral("maximumSteps"), 1}, {QStringLiteral("excludeDiffraction"), false}},
                          error) == true);
    ShowScene(preview, LoadScene(reopened));
    const QString failed = inspect(FRAME_PIXEL.center());
    CHECK(failed.contains(QStringLiteral("March unfinished after 1 steps")) == true);
    CHECK(failed.contains(QStringLiteral("raise Maximum steps")) == true);

    // A transform edit keeps the selected source, and removing the boundary statement keeps the field in the scene.
    REQUIRE(EditComponent(reopened, id, transform, {{QStringLiteral("y"), 0.25}}, error) == true);
    REQUIRE(EditComponent(reopened, id, component, {{QStringLiteral("maximumSteps"), 64}}, error) == true);
    scene = LoadScene(reopened);
    REQUIRE(scene.DistanceFields.size() == 1);
    CHECK(scene.DistanceFields.constFirst().Instance.SourceId == saved.Instance.SourceId);
    CHECK(scene.DistanceFields.constFirst().Instance.IsBoundaryExcluded == false);
    ShowScene(preview, scene);
    CHECK(inspect(FRAME_PIXEL.center()).contains(QStringLiteral(", 1.000)")) == true);
#ifdef LUDUS_EDITOR_MIXED_GEOMETRY_FIXTURE
    struct GraphCase final
    {
        const char* Package;
        // Without a declaration, no record establishes what the shadow ray of a graph meets.
        renderer::SceneParticipation Blocker;
    };
    for (const GraphCase& graph :
         {GraphCase{LUDUS_EDITOR_MIXED_GEOMETRY_FIXTURE, renderer::SceneParticipation::Unknown},
          GraphCase{LUDUS_EDITOR_MIXED_GEOMETRY_DECLARED_FIXTURE, renderer::SceneParticipation::Covered}})
    {
        DYNAMIC_SECTION("The Mixed geometry template marches it and names the missing edge model: " << graph.Package)
        {
            REQUIRE(preview.Start() == true);
            if (preview.AdmitOffscreenDevice() == false)
            {
                SKIP("[capability-unavailable:compute-storage] No offscreen viewport GPU adapter");
            }
            tests::ViewportProjectGraph project;
            constexpr foundation::int32 TIMEOUT_MILLISECONDS = 120000;
            const bool hasPresented = project.Present(preview,
                                                      QString::fromUtf8(graph.Package),
                                                      false,
                                                      QSize(VIEW_PIXELS, VIEW_PIXELS),
                                                      TIMEOUT_MILLISECONDS,
                                                      error);
            INFO(error.toStdString());
            REQUIRE(hasPresented == true);
            const RenderGraphPreview* graphOrNull = project.GetWorkspace().GetPreviewOrNull();
            REQUIRE(graphOrNull != nullptr);
            renderer::WorldFeatureSupport support = renderer::WorldFeatureSupport::NotRendered;
            REQUIRE(graphOrNull->GetWorldFeatureSupport(renderer::WorldFeature::DistanceFields, support) == true);
            CHECK(support == renderer::WorldFeatureSupport::Approximated);
            QVector<RenderGraphParticipationRow> rows;
            REQUIRE(graphOrNull->GetObjectParticipation(renderer::SceneExtraction::Drawing, id, rows) == true);
            REQUIRE(rows.size() == static_cast<qsizetype>(content::render_graph_format::SCENE_ROLE_COUNT));
            for (const RenderGraphParticipationRow& row : rows)
            {
                CAPTURE(static_cast<foundation::uint32>(row.Record.Role));
                const bool isBoundary = row.Record.Role == content::render_graph_format::SceneRole::Boundary;
                CHECK((row.Record.Status == renderer::SceneParticipation::Unsupported) == isBoundary);
                const bool isBlocker = row.Record.Role == content::render_graph_format::SceneRole::Blocker;
                CHECK((isBlocker == false || row.Record.Status == graph.Blocker));
            }
        }
    }
#endif
    SECTION("A shape without extent is refused with the entity's name")
    {
        REQUIRE(EditComponent(reopened,
                              id,
                              component,
                              {{QStringLiteral("halfX"), 0},
                               {QStringLiteral("halfY"), 0},
                               {QStringLiteral("halfZ"), 0},
                               {QStringLiteral("radius"), 0}},
                              error) == true);
        const QTemporaryDir root;
        CHECK(RenderScene::Load(root.path(), reopened, scene, error, false) == false);
        CHECK(error.contains(QStringLiteral("Distance Field: give the Distance Field a half size")) == true);
        CHECK(scene.DistanceFields.size() == 1);
    }
    SECTION("A graph without the provider is refused with the entity's name and the repair")
    {
        renderer::SceneShaderDiagnostics diagnostics;
        diagnostics.FieldError = renderer::BoundedFieldError::MissingProvider;
        const QString refused = DescribeRenderGraphExtractionFailure(graphics::rhi::RasterStatus::Unsupported,
                                                                     diagnostics,
                                                                     {},
                                                                     QStringLiteral("Pebble"));
        CHECK(refused.contains(QStringLiteral("'Pebble'")) == true);
        CHECK(refused.contains(QStringLiteral("add \"Field\"")) == true);
    }
}

#ifdef LUDUS_EDITOR_COMPUTE_BVH_GRAPH_FIXTURE
TEST_CASE("A viewport ray graph without the Analytic provider names the surface of the saved World it refuses",
          "[editor][render-graph][world][analytic-surface][gpu]")
{
    constexpr foundation::int32 TIMEOUT_MILLISECONDS = 120000;
    const MixedWorld mixed = MakeMixedWorld();
    WorldDocument reopened;
    QString error;
    REQUIRE(reopened.LoadSchema(ReadSchema(), error) == true);
    REQUIRE(reopened.Load(mixed.World.Encode(), error) == true);
    RenderPreview preview;
    ShowScene(preview, LoadScene(reopened));
    REQUIRE(preview.Start() == true);
    if (preview.AdmitOffscreenDevice() == false)
    {
        SKIP("No offscreen viewport GPU adapter");
    }
    tests::ViewportProjectGraph project;
    const bool isStaged = project.TryStage(preview,
                                           QStringLiteral(LUDUS_EDITOR_COMPUTE_BVH_GRAPH_FIXTURE),
                                           false,
                                           QSize(VIEW_PIXELS, VIEW_PIXELS),
                                           error);
    INFO(error.toStdString());
    REQUIRE(isStaged == true);
    RenderGraphPreview& graph = *project.GetWorkspace().GetPreviewOrNull();
    const bool isRefused = QTest::qWaitFor(
        [&graph]() {
            graph.Tick();
            return graph.GetDisplayStatus().contains(QStringLiteral("'Analytic Sphere'"));
        },
        TIMEOUT_MILLISECONDS);
    const QString status = graph.GetDisplayStatus();
    INFO(status.toStdString());
    REQUIRE(isRefused == true);
    CHECK(status.contains(QStringLiteral("closest-hit and visibility queries")) == true);
    CHECK(status.contains(QStringLiteral("scene_interface.scene_query_providers")) == true);
    CHECK(graph.GetPresentedRevision() == 0);
}
#endif
} // namespace ludus::editor
