#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/detector_measurement.h"
#include "internal/light_switches.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_overlay_layer.h"
#include "internal/world_document.h"
#include "internal/world_virtual_detector.h"
#include "viewport_project_graph.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <QAbstractItemModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopedPointer>
#include <QSize>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace renderer = graphics::renderer;
using foundation::float32;
using foundation::float64;
using renderer::VirtualDetectorStatus;

const QRectF FRAME_PIXEL{0, 0, 800, 600};
constexpr foundation::int32 WAIT_MILLISECONDS = 60000;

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
WorldDocument Reopen(const WorldDocument& world)
{
    WorldDocument reopened = MakeDefaultWorld();
    QString error;
    const bool isLoaded = reopened.Load(world.Encode(), error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return reopened;
}
bool TryAddPreset(WorldDocument& inoutWorld, const QString& preset, QString& outKey, QString& outError)
{
    tests::SequentialEntropy entropy;
    const QJsonArray entities = inoutWorld.Draft().value(QStringLiteral("entities")).toArray();
    entropy.NextByte = static_cast<foundation::uint8>(entities.size() + 1);
    return CreateWorldObject(inoutWorld, tests::MakeSequentialEntropySource(entropy), preset, outKey, outError);
}
QString AddPreset(WorldDocument& inoutWorld, const QString& preset)
{
    QString key;
    QString error;
    const bool isCreated = TryAddPreset(inoutWorld, preset, key, error);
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
RenderScene LoadScene(const WorldDocument& world, bool shouldComposeLighting = false)
{
    const QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    RenderScene scene;
    QString error;
    const bool isLoaded = RenderScene::Load(root.path(), world, scene, error, shouldComposeLighting);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return scene;
}
/// The bench that three presets make: a half-plane at the origin, a light in front and a window behind.
struct Bench final
{
    WorldDocument World = MakeDefaultWorld();
    QString EdgeId;
    QString LightId;
    QString DetectorId;
};
Bench MakeBench(const QString& light)
{
    Bench bench;
    bench.EdgeId = AddPreset(bench.World, QStringLiteral("Analytic Half-Plane"));
    bench.LightId = AddPreset(bench.World, light);
    bench.DetectorId = AddPreset(bench.World, QStringLiteral("Virtual Detector"));
    return bench;
}
DetectorMeasurement Measure(const RenderScene& scene)
{
    DetectorMeasurement measurement;
    const QString problem = MeasureWorldDetector(scene, measurement);
    INFO(problem.toStdString());
    REQUIRE(problem.isEmpty() == true);
    return measurement;
}
void RequireEqualCells(const DetectorMeasurement& first, const DetectorMeasurement& second)
{
    REQUIRE(first.Cells.size() == second.Cells.size());
    qsizetype differentCells = 0;
    for (qsizetype index = 0; index < first.Cells.size(); ++index)
    {
        const renderer::VirtualDetectorCell& left = first.Cells[index];
        const renderer::VirtualDetectorCell& right = second.Cells[index];
        const bool isEqual = left.Status == right.Status && left.PositionWorld == right.PositionWorld &&
                             left.Field.Real == right.Field.Real && left.Field.Imaginary == right.Field.Imaginary &&
                             left.DiffractedField.Real == right.DiffractedField.Real &&
                             left.DiffractedField.Imaginary == right.DiffractedField.Imaginary &&
                             left.RelativePower == right.RelativePower &&
                             left.IsDirectVisible == right.IsDirectVisible &&
                             left.HasBlockedPath == right.HasBlockedPath;
        differentCells += isEqual == true ? 0 : 1;
    }
    CHECK(differentCells == 0);
}
void ShowScene(RenderPreview& inoutPreview, RenderScene scene, float32 cameraZ)
{
    scene.Cameras.clear();
    PreviewCamera camera;
    camera.Id = QStringLiteral("detector-camera");
    camera.Sample.Pose.Position = {0, 0, static_cast<float64>(cameraZ)};
    camera.Sample.Lens.Projection = gameplay::camera::CameraProjection::PerspectiveInfinite;
    camera.Sample.Lens.NearPlane = 0.01F;
    scene.Cameras.append(camera);
    REQUIRE(inoutPreview.SetScene(scene) == true);
    inoutPreview.Navigate(0, {0, 0}, 1, false);
}
} // namespace

TEST_CASE("Three World presets make a bench with one-quarter power on the shadow boundary",
          "[editor][world][virtual-detector]")
{
    const QString light = GENERATE(QStringLiteral("Directional Light"), QStringLiteral("Point Light"));
    CAPTURE(light.toStdString());
    Bench bench = MakeBench(light);
    QString error;
    // An odd grid puts the middle column on x = 0, the shadow boundary of a light without an x offset.
    REQUIRE(EditComponent(bench.World,
                          bench.DetectorId,
                          GetVirtualDetectorComponentId(),
                          {{QStringLiteral("columns"), 21}, {QStringLiteral("rows"), 3}},
                          error) == true);
    const DetectorMeasurement measurement = Measure(LoadScene(Reopen(bench.World)));
    REQUIRE(measurement.Cells.size() == 63);
    CHECK(measurement.Source.IsPlaneWave == (light == QStringLiteral("Directional Light")));
    CHECK(measurement.Source.LightId == ComputeRenderSceneSourceId(bench.LightId));
    CHECK(measurement.SourceName == light);
    for (const qsizetype index : {10, 31, 52})
    {
        const renderer::VirtualDetectorCell& cell = measurement.Cells[index];
        REQUIRE(cell.Status == VirtualDetectorStatus::Measured);
        CHECK(math::Abs(cell.PositionWorld.X) < 1e-7);
        CHECK(cell.PositionWorld.Z == Catch::Approx(-1));
        CHECK(cell.RelativePower == Catch::Approx(0.25).margin(2e-3));
    }
    // The half-plane covers positive x, so the first column is lit and the last is in shadow.
    CHECK(measurement.Cells.first().IsDirectVisible == true);
    CHECK(measurement.Cells.first().RelativePower > 0.8);
    CHECK(measurement.Cells.last().IsDirectVisible == false);
    CHECK(measurement.Cells.last().RelativePower < 0.01);
    CHECK(DescribeDetectorMeasurement(measurement).contains(QStringLiteral("63 of 63 cells measured")) == true);
}

TEST_CASE("A virtual detector keeps its frame and sampling through save and reopen",
          "[editor][world][virtual-detector]")
{
    Bench bench = MakeBench(QStringLiteral("Point Light"));
    QString error;
    REQUIRE(EditComponent(bench.World,
                          bench.DetectorId,
                          GetVirtualDetectorComponentId(),
                          {{QStringLiteral("width"), 0.5},
                           {QStringLiteral("height"), 0.25},
                           {QStringLiteral("columns"), 10},
                           {QStringLiteral("rows"), 5},
                           {QStringLiteral("footprint"), 2},
                           {QStringLiteral("wavelength"), 0.01},
                           {QStringLiteral("geometry"), QStringLiteral("blockOnly")}},
                          error) == true);
    REQUIRE(EditComponent(bench.World,
                          bench.DetectorId,
                          QStringLiteral("transform"),
                          {{QStringLiteral("ry"), 90}, {QStringLiteral("sx"), 2}, {QStringLiteral("x"), 3}},
                          error) == true);
    const RenderScene scene = LoadScene(bench.World);
    const RenderScene reopened = LoadScene(Reopen(bench.World));
    REQUIRE(reopened.Detector.IsPresent() == true);
    const renderer::VirtualDetector& detector = reopened.Detector.Detector;
    CHECK(AreDetectorsEqual(scene.Detector.Detector, detector) == true);
    CHECK(reopened.Detector.Id == bench.DetectorId);
    CHECK(detector.SourceId == ComputeRenderSceneSourceId(bench.DetectorId));
    CHECK(detector.WidthWorld == 1);
    CHECK(detector.HeightWorld == 0.25F);
    CHECK(detector.Columns == 10);
    CHECK(detector.Rows == 5);
    CHECK(detector.FootprintSamples == 2);
    CHECK(detector.WavelengthWorld == 0.01F);
    CHECK(detector.Geometry == renderer::VirtualDetectorGeometry::BlockOnly);
    CHECK(detector.CenterWorld == math::Vector3{3, 0, -1});
    // A quarter turn about Y takes +X to -Z.
    CHECK(math::Abs(detector.AxisXWorld.X) < 1e-6F);
    CHECK(detector.AxisXWorld.Z == Catch::Approx(-1));
    CHECK(detector.AxisYWorld.Y == Catch::Approx(1));
    CHECK(reopened.ShouldUseEmptyWorldView() == false);
    math::Aabb3 bounds;
    REQUIRE(reopened.TryGetBounds(bench.DetectorId, bounds) == true);
    CHECK(bounds.Min.Z == Catch::Approx(-1.5));
    CHECK(bounds.Max.Z == Catch::Approx(-0.5));
    RequireEqualCells(Measure(scene), Measure(reopened));
    // Another frame is another scene, so a shown measurement becomes stale.
    REQUIRE(
        EditComponent(bench.World, bench.DetectorId, QStringLiteral("transform"), {{QStringLiteral("x"), 4}}, error) ==
        true);
    CHECK(LoadScene(bench.World).Identity != scene.Identity);
}

TEST_CASE("A detector's samples and values ignore the inspection camera", "[editor][world][virtual-detector]")
{
    const Bench bench = MakeBench(QStringLiteral("Point Light"));
    const RenderScene scene = LoadScene(bench.World);
    RenderPreview preview;
    ShowScene(preview, scene, 10);
    const DetectorMeasurement first = Measure(preview.MakeSequencePreviewScene());
    ShowScene(preview, scene, -4);
    preview.Navigate(0, {120, 45}, 0.5F, false);
    RequireEqualCells(first, Measure(preview.MakeSequencePreviewScene()));
}

TEST_CASE("A World refuses detectors that cannot be measured and names the repair", "[editor][world][virtual-detector]")
{
    Bench bench = MakeBench(QStringLiteral("Directional Light"));
    const QString component = GetVirtualDetectorComponentId();
    const QByteArray applied = bench.World.Encode();
    QString error;
    CHECK(EditComponent(bench.World,
                        bench.DetectorId,
                        component,
                        {{QStringLiteral("columns"), 16384}, {QStringLiteral("rows"), 2}},
                        error) == false);
    CHECK(error == QString::fromUtf8(renderer::DescribeVirtualDetectorError(renderer::VirtualDetectorError::Cells)));
    CHECK(EditComponent(
              bench.World,
              bench.DetectorId,
              component,
              {{QStringLiteral("columns"), 128}, {QStringLiteral("rows"), 128}, {QStringLiteral("footprint"), 4}},
              error) == false);
    CHECK(error == QString::fromUtf8(renderer::DescribeVirtualDetectorError(renderer::VirtualDetectorError::Samples)));
    QString second;
    CHECK(TryAddPreset(bench.World, QStringLiteral("Virtual Detector"), second, error) == false);
    CHECK(error.contains(QStringLiteral("disable or remove one")) == true);
    CHECK(bench.World.Encode() == applied);
    // A disabled detector is not measured and leaves room for another.
    REQUIRE(EditComponent(bench.World, bench.DetectorId, component, {{QStringLiteral("enabled"), false}}, error) ==
            true);
    const RenderScene scene = LoadScene(bench.World);
    CHECK(scene.Detector.IsPresent() == false);
    DetectorMeasurement measurement;
    CHECK(MeasureWorldDetector(scene, measurement).contains(QStringLiteral("Add World Preset")) == true);
    CHECK(measurement.Cells.isEmpty() == true);
    CHECK(TryAddPreset(bench.World, QStringLiteral("Virtual Detector"), second, error) == true);
}

TEST_CASE("Meshes and missing lights leave cells unresolved without values", "[editor][world][virtual-detector]")
{
    Bench bench = MakeBench(QStringLiteral("Directional Light"));
    SECTION("No light")
    {
        QString error;
        REQUIRE(bench.World.RemoveEntity(bench.LightId, error) == true);
        const DetectorMeasurement measurement = Measure(LoadScene(bench.World));
        for (const renderer::VirtualDetectorCell& cell : measurement.Cells)
        {
            REQUIRE(cell.Status == VirtualDetectorStatus::SourceCount);
            REQUIRE(cell.RelativePower == 0);
        }
        CHECK(DescribeDetectorMeasurement(measurement).contains(QStringLiteral("Unresolved: ")) == true);
    }
    SECTION("A mesh between the light and the window, which the detector does not select")
    {
        const QString cube = AddPreset(bench.World, QStringLiteral("Cube"));
        QString error;
        // The light travels down and away at 45 degrees, so this cube shades the middle of the window.
        REQUIRE(EditComponent(bench.World,
                              cube,
                              QStringLiteral("transform"),
                              {{QStringLiteral("y"), 2}, {QStringLiteral("z"), 1}},
                              error) == true);
        const QJsonObject odd{{QStringLiteral("columns"), 21}, {QStringLiteral("rows"), 1}};
        REQUIRE(EditComponent(bench.World, bench.DetectorId, GetVirtualDetectorComponentId(), odd, error) == true);
        const renderer::VirtualDetectorCell rejected = Measure(LoadScene(bench.World)).Cells[10];
        CHECK(rejected.Status == VirtualDetectorStatus::UnmodelledGeometry);
        CHECK(rejected.RelativePower == 0);
        REQUIRE(EditComponent(bench.World,
                              bench.DetectorId,
                              GetVirtualDetectorComponentId(),
                              {{QStringLiteral("geometry"), QStringLiteral("blockOnly")}},
                              error) == true);
        const renderer::VirtualDetectorCell blocked = Measure(LoadScene(bench.World)).Cells[10];
        CHECK(blocked.Status == VirtualDetectorStatus::Measured);
        CHECK(blocked.HasBlockedPath == true);
        CHECK(blocked.IsDirectVisible == false);
        CHECK(blocked.RelativePower == 0);
    }
}

TEST_CASE("A selected detector and half-plane are outlined where their Transforms place them",
          "[editor][viewport][virtual-detector]")
{
    const Bench bench = MakeBench(QStringLiteral("Point Light"));
    RenderPreview preview;
    ShowScene(preview, LoadScene(bench.World), 10);
    ViewportObjectInteraction interaction(preview, nullptr);
    interaction.SetAnalyticSurfacesShown(true);
    ViewportObjectOverlay unselected;
    interaction.SetWorld(bench.World, bench.LightId, true);
    interaction.BuildOverlay(FRAME_PIXEL, unselected);
    CHECK(unselected.OutlineLinesPixel.GetSize() == 0);
    ViewportObjectOverlay detector;
    interaction.SetWorld(bench.World, bench.DetectorId, true);
    interaction.BuildOverlay(FRAME_PIXEL, detector);
    // Four sides, column axis, normal and centre line.
    REQUIRE(detector.OutlineLinesPixel.GetSize() == 7);
    CHECK(detector.OutlineLinesPixel[4].p1().x() == Catch::Approx(FRAME_PIXEL.center().x()).margin(0.01));
    CHECK(detector.OutlineLinesPixel[4].p2().x() > detector.OutlineLinesPixel[4].p1().x());
    ViewportObjectOverlay edge;
    interaction.SetWorld(bench.World, bench.EdgeId, true);
    interaction.BuildOverlay(FRAME_PIXEL, edge);
    // The edge, three sides, front normal and occupied-side marks all stay on the covered side.
    REQUIRE(edge.OutlineLinesPixel.GetSize() == 10);
    for (const QLineF& line : edge.OutlineLinesPixel)
    {
        CHECK(line.p1().x() > FRAME_PIXEL.center().x() - 0.01);
        CHECK(line.p2().x() > FRAME_PIXEL.center().x() - 0.01);
    }
}

TEST_CASE("A hinge moves the knife, passive window and point light as one bench", "[editor][world][virtual-detector]")
{
    Bench bench = MakeBench(QStringLiteral("Point Light"));
    const QString hinge = AddPreset(bench.World, QStringLiteral("Hinge"));
    QString error;
    REQUIRE(bench.World.SetTransformParent({bench.EdgeId, bench.DetectorId, bench.LightId}, hinge, error) == true);
    REQUIRE(EditComponent(bench.World,
                          hinge,
                          QStringLiteral("transform"),
                          {{QStringLiteral("x"), 2}, {QStringLiteral("rz"), 90}},
                          error) == true);
    REQUIRE(EditComponent(bench.World,
                          bench.EdgeId,
                          GetAnalyticSurfaceComponentId(),
                          {{QStringLiteral("flipCoveredSide"), true}},
                          error) == true);
    REQUIRE(EditComponent(bench.World,
                          bench.LightId,
                          QStringLiteral("light"),
                          {{QStringLiteral("wavelength"), 0.005}},
                          error) == true);
    const RenderScene scene = LoadScene(Reopen(bench.World));
    REQUIRE(scene.AnalyticSurfaces.size() == 1);
    const PreviewAnalyticSurface& surface = scene.AnalyticSurfaces.front();
    CHECK(surface.SourceId == ComputeRenderSceneSourceId(bench.EdgeId));
    CHECK(surface.ShapeToWorld.Translation.X == 2);
    CHECK(surface.ShapeToWorld.Columns[0].Y == Catch::Approx(-1).margin(1e-5));
    CHECK(surface.ShapeToWorld.Columns[1].X == Catch::Approx(-1).margin(1e-5));
    CHECK(surface.ShapeToWorld.Columns[2].Z == Catch::Approx(1).margin(1e-5));
    CHECK(scene.Detector.Detector.CenterWorld.X == 2);
    CHECK(scene.Detector.Detector.AxisXWorld.Y == Catch::Approx(1).margin(1e-5));
    DetectorMeasurement measurement = Measure(scene);
    CHECK(measurement.Source.PositionOrDirectionWorld.X == Catch::Approx(0).margin(1e-5));
    REQUIRE(EditComponent(bench.World,
                          bench.LightId,
                          QStringLiteral("light"),
                          {{QStringLiteral("wavelength"), 0.01}},
                          error) == true);
    CHECK(MeasureWorldDetector(LoadScene(bench.World), measurement).contains(QStringLiteral("wavelength")) == true);
    CHECK(measurement.Detector.WavelengthWorld == scene.Detector.Detector.WavelengthWorld);
}

TEST_CASE("A composed World retains the source wavelength when checking the detector",
          "[editor][world][virtual-detector]")
{
    Bench bench = MakeBench(QStringLiteral("Point Light"));
    static_cast<void>(AddPreset(bench.World, QStringLiteral("Cube")));
    QString error;
    REQUIRE(EditComponent(bench.World,
                          bench.LightId,
                          QStringLiteral("light"),
                          {{QStringLiteral("wavelength"), 0.01}},
                          error) == true);
    RenderScene composed = LoadScene(Reopen(bench.World), true);
    REQUIRE(composed.Definition != nullptr);
    REQUIRE(composed.AuthoredLights.Count == 1);
    CHECK(composed.AuthoredLights.Lights[0].SourceId == ComputeEntitySourceId(bench.LightId));
    CHECK(composed.AuthoredLights.Lights[0].WavelengthWorld == 0.01F);
    DetectorMeasurement measurement;
    CHECK(MeasureWorldDetector(composed, measurement).contains(QStringLiteral("wavelength")) == true);
    CHECK(measurement.Cells.isEmpty() == true);
    LightSwitchSet switches;
    switches.Disabled.append(LightSourceKey{LightSourceKind::Light, ComputeEntitySourceId(bench.LightId)});
    LightSwitchReport report;
    REQUIRE(ApplyLightSwitches(switches, composed, report) == true);
    REQUIRE(composed.AuthoredLights.Count == 0);
    REQUIRE(ApplyLightSwitches({}, composed, report) == true);
    REQUIRE(composed.AuthoredLights.Count == 1);
    CHECK(composed.AuthoredLights.Lights[0].WavelengthWorld == 0.01F);
    CHECK(MeasureWorldDetector(composed, measurement).contains(QStringLiteral("wavelength")) == true);
    REQUIRE(EditComponent(bench.World,
                          bench.DetectorId,
                          GetVirtualDetectorComponentId(),
                          {{QStringLiteral("wavelength"), 0.01}},
                          error) == true);
    CHECK(MeasureWorldDetector(LoadScene(bench.World, true), measurement).isEmpty() == true);
    CHECK(measurement.Cells.isEmpty() == false);
}

TEST_CASE("An edge-on knife and detector remain selectable by their outlines", "[editor][viewport][virtual-detector]")
{
    Bench bench = MakeBench(QStringLiteral("Point Light"));
    QString error;
    for (const QString& id : {bench.EdgeId, bench.DetectorId})
    {
        REQUIRE(EditComponent(bench.World,
                              id,
                              QStringLiteral("transform"),
                              {{QStringLiteral("ry"), 90}, {QStringLiteral("x"), id == bench.EdgeId ? -1 : 1}},
                              error) == true);
    }
    RenderPreview preview;
    ShowScene(preview, LoadScene(bench.World), 10);
    ViewportObjectInteraction interaction(preview, nullptr);
    interaction.SetAnalyticSurfacesShown(true);
    // Orthographic, looking along Z. Parallel rays cannot pick either plane by a face intersection.
    math::Matrix4 worldToClip;
    worldToClip.Columns[0].X = 0.25F;
    worldToClip.Columns[1].Y = 0.25F;
    worldToClip.Columns[2].Z = 0.125F;
    worldToClip.Columns[3].Z = 0.5F;
    worldToClip.Columns[3].W = 1;
    interaction.SetPresentedView(worldToClip);
    for (const QString& id : {bench.EdgeId, bench.DetectorId})
    {
        interaction.SetWorld(bench.World, id, true);
        ViewportObjectOverlay overlay;
        interaction.BuildOverlay(FRAME_PIXEL, overlay);
        REQUIRE(overlay.OutlineLinesPixel.GetSize() != 0);
        const QPointF midpoint = overlay.OutlineLinesPixel[0].center();
        interaction.SetWorld(bench.World, bench.LightId, true);
        CHECK(interaction.Pick(midpoint + QPointF(2, 0), FRAME_PIXEL) == id);
        CHECK(interaction.GetAnalyticSurfacePick().Id.isEmpty() == true);
    }
}

TEST_CASE("Flip Covered Side mirrors the viewport arrow and leaves the line fixed",
          "[editor][viewport][virtual-detector]")
{
    Bench bench = MakeBench(QStringLiteral("Point Light"));
    QString error;
    const QJsonObject tilt{{QStringLiteral("ry"), -35}, {QStringLiteral("rx"), 20}};
    for (const QString& id : {bench.EdgeId, bench.DetectorId})
    {
        REQUIRE(EditComponent(bench.World, id, QStringLiteral("transform"), tilt, error) == true);
    }
    const QString path = qEnvironmentVariable("LUDUS_WORLD_OPTICS_IMAGE");
    constexpr int PANEL = 400;
    const QRectF frame{0, 0, PANEL, PANEL};
    QImage image;
    if (path.isEmpty() == false)
    {
        image = QImage(PANEL * 3, PANEL, QImage::Format_RGB32);
        image.fill(QColor(30, 34, 41));
    }
    QLineF edgePixel;
    for (int panel = 0; panel < 3; ++panel)
    {
        if (panel == 1)
        {
            REQUIRE(EditComponent(bench.World,
                                  bench.EdgeId,
                                  GetAnalyticSurfaceComponentId(),
                                  {{QStringLiteral("flipCoveredSide"), true}},
                                  error) == true);
        }
        RenderPreview preview;
        ShowScene(preview, LoadScene(bench.World), panel == 2 ? 1 : 4);
        ViewportObjectInteraction interaction(preview, nullptr);
        interaction.SetAnalyticSurfacesShown(true);
        interaction.SetTool(ViewportObjectInteraction::Tool::Select);
        interaction.SetWorld(bench.World, panel == 2 ? bench.DetectorId : bench.EdgeId, true);
        ViewportObjectOverlay overlay;
        interaction.BuildOverlay(frame, overlay);
        REQUIRE(overlay.OutlineLinesPixel.GetSize() == (panel == 2 ? 7 : 10));
        if (panel == 0)
        {
            edgePixel = overlay.OutlineLinesPixel[0];
            CHECK(overlay.OutlineLinesPixel[5].dx() > 0);
        }
        if (panel == 1)
        {
            CHECK(overlay.OutlineLinesPixel[0] == edgePixel);
            CHECK(overlay.OutlineLinesPixel[5].dx() < 0);
        }
        if (image.isNull() == false)
        {
            QPainter painter(&image);
            painter.translate(panel * PANEL, 0);
            if (panel == 1)
            {
                painter.fillRect(frame, QColor(37, 42, 51));
            }
            PaintViewportObjectOverlay(painter, overlay);
        }
    }
    if (path.isEmpty() == false)
    {
        REQUIRE(image.save(path) == true);
    }
}

TEST_CASE("A detector measurement file keeps its values, units, frame and coherence group",
          "[editor][world][virtual-detector]")
{
    const Bench bench = MakeBench(QStringLiteral("Point Light"));
    DetectorMeasurement measurement = Measure(LoadScene(bench.World));
    measurement.Cells[1] =
    {
        .Status = VirtualDetectorStatus::NearEdge,
        .PositionWorld = measurement.Cells[1].PositionWorld,
        .HasBlockedPath = true,
    };
    const QByteArray bytes = EncodeDetectorMeasurement(measurement);
    DetectorMeasurement reopened;
    REQUIRE(DecodeDetectorMeasurement(bytes, reopened) == QString());
    CHECK(AreDetectorsEqual(measurement.Detector, reopened.Detector) == true);
    CHECK(reopened.Source.LightId == ComputeRenderSceneSourceId(bench.LightId));
    CHECK(reopened.Source.PositionOrDirectionWorld == math::Vector3{0, 2, 2});
    CHECK(reopened.SourceName == QStringLiteral("Point Light"));
    CHECK(reopened.Name == QStringLiteral("Virtual Detector"));
    RequireEqualCells(measurement, reopened);
    CHECK(EncodeDetectorMeasurement(reopened) == bytes);
    const DetectorDifference difference = CompareDetectors(measurement, reopened);
    CHECK(difference.Compared == measurement.Cells.size() - 1);
    CHECK(difference.LargestField == 0);
    const QJsonObject root = QJsonDocument::fromJson(bytes).object();
    CHECK(root.value(QStringLiteral("unit")).toString() == QStringLiteral("1"));
    CHECK(root.value(QStringLiteral("phaseConvention")).toString() == QStringLiteral("exp(-i k r)"));
    CHECK(root.value(QStringLiteral("detector"))
              .toObject()
              .value(QStringLiteral("footprintAreaSquareMetres"))
              .toDouble() == Catch::Approx(1.2 / 128 * 0.3 / 32));
    // Damaged files and other quantities leave the output as it was.
    CHECK(DecodeDetectorMeasurement(bytes.left(bytes.size() / 2), reopened).isEmpty() == false);
    QJsonObject other = root;
    other.insert(QStringLiteral("unit"), QStringLiteral("W/m2"));
    CHECK(DecodeDetectorMeasurement(QJsonDocument(other).toJson(), reopened).contains(QStringLiteral("unit")) == true);
    other = root;
    QJsonArray cells = root.value(QStringLiteral("cells")).toArray();
    cells.removeLast();
    other.insert(QStringLiteral("cells"), cells);
    CHECK(DecodeDetectorMeasurement(QJsonDocument(other).toJson(), reopened).isEmpty() == false);
    RequireEqualCells(measurement, reopened);
}

TEST_CASE("The Detector tab measures the World and marks an edited one stale", "[editor][world][virtual-detector]")
{
    Bench bench = MakeBench(QStringLiteral("Directional Light"));
    RenderPreview preview;
    ShowScene(preview, LoadScene(bench.World), 10);
    const QScopedPointer<QWidget> view(CreateDetectorView(&preview, nullptr));
    QPushButton* measure = view->findChild<QPushButton*>(QStringLiteral("measureDetector"));
    QPushButton* save = view->findChild<QPushButton*>(QStringLiteral("saveDetector"));
    const QPlainTextEdit* report = view->findChild<QPlainTextEdit*>(QStringLiteral("detectorReport"));
    const QTableView* table = view->findChild<QTableView*>(QStringLiteral("detectorCells"));
    REQUIRE(measure != nullptr);
    REQUIRE(save != nullptr);
    REQUIRE(report != nullptr);
    REQUIRE(table != nullptr);
    CHECK(save->isEnabled() == false);
    measure->click();
    REQUIRE(QTest::qWaitFor([save]() { return save->isEnabled(); }, WAIT_MILLISECONDS) == true);
    CHECK(table->model()->rowCount() == 128 * 32);
    CHECK(report->toPlainText().contains(QStringLiteral("4096 of 4096 cells measured")) == true);
    CHECK(report->toPlainText().contains(QStringLiteral("Create the Virtual detector graph")) == true);
    QString error;
    REQUIRE(EditComponent(bench.World,
                          bench.DetectorId,
                          GetVirtualDetectorComponentId(),
                          {{QStringLiteral("wavelength"), 0.01}},
                          error) == true);
    REQUIRE(preview.SetScene(LoadScene(bench.World)) == true);
    REQUIRE(QTest::qWaitFor([save]() { return save->isEnabled() == false; }, WAIT_MILLISECONDS) == true);
    CHECK(report->toPlainText().contains(QStringLiteral("Measure again")) == true);
}

#ifdef LUDUS_EDITOR_VIRTUAL_DETECTOR_FIXTURE
TEST_CASE("The Virtual detector graph's cells match the CPU reference in the Detector tab",
          "[editor][render-graph][world][virtual-detector][gpu][reference-compute]")
{
    constexpr foundation::int32 TIMEOUT_MILLISECONDS = 120000;
    constexpr foundation::int32 VIEW_PIXELS = 256;
    const Bench bench = MakeBench(QStringLiteral("Point Light"));
    const RenderScene scene = LoadScene(Reopen(bench.World));
    RenderPreview preview;
    ShowScene(preview, scene, -4);
    REQUIRE(preview.Start() == true);
    if (preview.AdmitOffscreenDevice() == false)
    {
        SKIP("[capability-unavailable:compute-storage] No offscreen viewport GPU adapter");
    }
    tests::ViewportProjectGraph project;
    QString error;
    const bool hasPresented = project.Present(preview,
                                              QStringLiteral(LUDUS_EDITOR_VIRTUAL_DETECTOR_FIXTURE),
                                              false,
                                              QSize(VIEW_PIXELS, VIEW_PIXELS),
                                              TIMEOUT_MILLISECONDS,
                                              error);
    INFO(error.toStdString());
    REQUIRE(hasPresented == true);
    RenderGraphPreview& graph = *project.GetWorkspace().GetPreviewOrNull();
    const DetectorMeasurement reference = Measure(scene);
    QByteArray records;
    bool hasRecords = false;
    QObject::connect(&graph, &RenderGraphPreview::DetectorRead, &graph, [&](const QByteArray& bytes) {
        records = bytes;
        hasRecords = true;
    });
    // Another scene's request waits rather than returning this scene's cells.
    QString problem;
    CHECK(graph.RequestDetector(QByteArrayLiteral("another scene"), problem) == RenderGraphDetectorRequest::Waiting);
    const QScopedPointer<QWidget> view(CreateDetectorView(&preview, nullptr));
    SetDetectorViewGraph(*view, &graph);
    view->findChild<QPushButton*>(QStringLiteral("measureDetector"))->click();
    const bool hasRead = QTest::qWaitFor(
        [&graph, &hasRecords]() {
            graph.Tick();
            return hasRecords;
        },
        TIMEOUT_MILLISECONDS);
    REQUIRE(hasRead == true);
    DetectorMeasurement measured;
    problem = DecodeGraphDetector(records, reference, measured);
    INFO(problem.toStdString());
    REQUIRE(problem.isEmpty() == true);
    CHECK(measured.Provider == DetectorProvider::RenderGraph);
    CHECK(measured.SourceGeneration == 1);
    const DetectorDifference difference = CompareDetectors(reference, measured);
    CHECK(difference.Compared == reference.Cells.size());
    CHECK(difference.StatusChanges == 0);
    CHECK(difference.LargestField < 4e-3);
    CHECK(difference.LargestPower < 4e-3);
    CHECK(difference.LargestDistance < 1e-6);
    CHECK(view->findChild<QPlainTextEdit*>(QStringLiteral("detectorReport"))
              ->toPlainText()
              .contains(QStringLiteral("4096 cells compared")) == true);
    SetDetectorViewGraph(*view, nullptr);
}
#endif
} // namespace ludus::editor
