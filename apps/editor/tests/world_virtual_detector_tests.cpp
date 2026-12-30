#include "internal/detector_measurement.h"
#include "internal/detector_sweep.h"
#include "internal/light_switches.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_overlay_layer.h"
#include "internal/world_document.h"
#include "internal/world_planar_screen.h"
#include "internal/world_virtual_detector.h"
#include "planar_screen_fixture.h"
#include "viewport_project_graph.h"
#include "virtual_detector_world.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <QAbstractItemModel>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPixmap>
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
using tests::AddPreset;
using tests::EditComponent;
using tests::LoadScene;
using tests::MakeDefaultWorld;
using tests::Measure;
using tests::Reopen;
using tests::RequireEqualCells;
using tests::ShowScene;
using tests::TryAddPreset;

const QRectF FRAME_PIXEL{0, 0, 800, 600};
constexpr foundation::int32 WAIT_MILLISECONDS = 60000;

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
/// Height of the double slit bench's light in front of the mask, which is at z = 0; its x is zero.
constexpr float64 BENCH_LIGHT_Z = 0.5;
/// Where the line from a detector cell to that light meets the mask, in world x.
float64 FindMaskPierce(math::Vector3d cellWorld)
{
    return cellWorld.X * BENCH_LIGHT_Z / (BENCH_LIGHT_Z - cellWorld.Z);
}
bool IsInDoubleSlit(float64 x)
{
    return math::Abs(x) > 0.08 && math::Abs(x) < 0.12;
}
/// The planar mask preset as a double slit 200 mm apart in the origin's plane, a point light and one row of cells.
Bench MakeDoubleSlitBench(foundation::int32 columns)
{
    Bench bench;
    bench.EdgeId = AddPreset(bench.World, QStringLiteral("Analytic Planar Mask"));
    bench.LightId = AddPreset(bench.World, QStringLiteral("Point Light"));
    bench.DetectorId = AddPreset(bench.World, QStringLiteral("Virtual Detector"));
    QString error;
    REQUIRE(EditComponent(bench.World,
                          bench.EdgeId,
                          GetAnalyticSurfaceComponentId(),
                          {{QStringLiteral("maskOpenings"), 2},
                           {QStringLiteral("opening1Begin"), -0.12},
                           {QStringLiteral("opening1End"), -0.08}},
                          error) == true);
    REQUIRE(EditComponent(bench.World,
                          bench.LightId,
                          QStringLiteral("transform"),
                          {{QStringLiteral("x"), 0}, {QStringLiteral("y"), 0}, {QStringLiteral("z"), BENCH_LIGHT_Z}},
                          error) == true);
    const bool isEdited = EditComponent(bench.World,
                                        bench.DetectorId,
                                        GetVirtualDetectorComponentId(),
                                        {{QStringLiteral("columns"), columns}, {QStringLiteral("rows"), 1}},
                                        error);
    INFO(error.toStdString());
    REQUIRE(isEdited == true);
    return bench;
}
} // namespace

TEST_CASE("A saved double slit lights two bands of the detector and shades its centre",
          "[editor][world][virtual-detector][planar-mask]")
{
    constexpr foundation::int32 COLUMNS = 81;
    const Bench bench = MakeDoubleSlitBench(COLUMNS);
    const RenderScene scene = LoadScene(Reopen(bench.World));
    const DetectorMeasurement measurement = Measure(scene);
    REQUIRE(measurement.Cells.size() == COLUMNS);
    foundation::uint32 litCells = 0;
    for (const renderer::VirtualDetectorCell& cell : measurement.Cells)
    {
        const float64 pierce = FindMaskPierce(cell.PositionWorld);
        CAPTURE(pierce, cell.Status);
        REQUIRE(cell.Status == VirtualDetectorStatus::Measured);
        CHECK(cell.IsDirectVisible == IsInDoubleSlit(pierce));
        litCells += cell.IsDirectVisible == true ? 1 : 0;
    }
    CHECK(litCells > 0);
    CHECK(measurement.Cells[COLUMNS / 2].IsDirectVisible == false);

    // The outline draws each of the four edges, the two sides of each of the three opaque strips and the normal.
    RenderPreview preview;
    ShowScene(preview, scene, 2);
    ViewportObjectInteraction interaction(preview, nullptr);
    interaction.SetAnalyticSurfacesShown(true);
    ViewportObjectOverlay outline;
    interaction.SetWorld(bench.World, bench.EdgeId, true);
    interaction.BuildOverlay(FRAME_PIXEL, outline);
    CHECK(outline.OutlineLinesPixel.GetSize() == 11);
}

TEST_CASE("Detector evidence keeps the four paths through a double slit's edges",
          "[editor][world][virtual-detector][detector-sweep][planar-mask]")
{
    const Bench bench = MakeDoubleSlitBench(1);
    const DetectorMeasurement measured = Measure(LoadScene(Reopen(bench.World)));
    DetectorMeasurement reopened;
    REQUIRE(DecodeDetectorMeasurement(EncodeDetectorMeasurement(measured), reopened).isEmpty() == true);
    REQUIRE(reopened.Paths.size() == 1);
    const renderer::DetectorPaths& paths = reopened.Paths.first();
    CHECK(paths.Direct == renderer::DetectorLeg::Screen);
    REQUIRE(paths.EdgeCount == 4);
    foundation::uint32 index = 0;
    for (const float64 x : {-0.12, -0.08, 0.08, 0.12})
    {
        const renderer::DetectorEdgePath& edge = paths.Edges[index++];
        CHECK(edge.SourceId == ComputeRenderSceneSourceId(bench.EdgeId));
        CHECK(edge.PointWorld.X == Catch::Approx(x).margin(1e-6));
        CHECK(edge.Incident == renderer::DetectorLeg::Clear);
        CHECK(edge.Outgoing == renderer::DetectorLeg::Clear);
    }
}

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
    interaction.SetPresentedView(worldToClip, {});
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
    measurement.Cells[0].HasOmittedEdges = true;
    const QByteArray bytes = EncodeDetectorMeasurement(measurement);
    DetectorMeasurement reopened;
    REQUIRE(DecodeDetectorMeasurement(bytes, reopened) == QString());
    CHECK(AreDetectorsEqual(measurement.Detector, reopened.Detector) == true);
    CHECK(reopened.Source.LightId == ComputeRenderSceneSourceId(bench.LightId));
    CHECK(reopened.Source.PositionOrDirectionWorld == math::Vector3{0, 2, 2});
    CHECK(reopened.SourceName == QStringLiteral("Point Light"));
    CHECK(reopened.Name == QStringLiteral("Virtual Detector"));
    RequireEqualCells(measurement, reopened);
    CHECK(reopened.Cells[0].HasOmittedEdges == true);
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
    QJsonObject legacy = root;
    legacy.insert(QStringLiteral("version"), 1);
    legacy.insert(QStringLiteral("powerQuantity"), QStringLiteral("mean |field|^2 over the cell footprint"));
    QJsonObject window = root.value(QStringLiteral("detector")).toObject();
    window.remove(QStringLiteral("response"));
    legacy.insert(QStringLiteral("detector"), window);
    REQUIRE(DecodeDetectorMeasurement(QJsonDocument(legacy).toJson(), reopened).isEmpty() == true);
    CHECK(reopened.Detector.Response == renderer::VirtualDetectorResponse::UniformV1);
    // Damaged files and other quantities leave the output as it was.
    CHECK(DecodeDetectorMeasurement(bytes.left(bytes.size() / 2), reopened).isEmpty() == false);
    QJsonObject other = root;
    window.insert(QStringLiteral("response"), QStringLiteral("unknownV2"));
    other.insert(QStringLiteral("detector"), window);
    CHECK(DecodeDetectorMeasurement(QJsonDocument(other).toJson(), reopened).contains(QStringLiteral("response")) ==
          true);
    other = root;
    other.insert(QStringLiteral("unit"), QStringLiteral("W/m2"));
    CHECK(DecodeDetectorMeasurement(QJsonDocument(other).toJson(), reopened).contains(QStringLiteral("unit")) == true);
    other = root;
    QJsonArray cells = root.value(QStringLiteral("cells")).toArray();
    cells.removeLast();
    other.insert(QStringLiteral("cells"), cells);
    CHECK(DecodeDetectorMeasurement(QJsonDocument(other).toJson(), reopened).isEmpty() == false);
    RequireEqualCells(measurement, reopened);
}

TEST_CASE("The optical bench replays the source proposal and keeps its revision",
          "[editor][virtual-detector][optical-slice]")
{
    Bench bench = MakeBench(QStringLiteral("Point Light"));
    const RenderScene scene = LoadScene(Reopen(bench.World));
    const DetectorMeasurement measurement = Measure(scene);
    const QString text = DescribeDetectorMeasurement(measurement);
    INFO(text.toStdString());
    REQUIRE(text.contains(QString::fromLatin1(scene.Identity.toHex())) == true);
    CHECK(text.contains(QStringLiteral("X roots")) == true);
    CHECK(text.contains(QStringLiteral("Jacobian")) == true);
    CHECK(text.contains(QStringLiteral("replay")) == true);
    CHECK(text.contains(QStringLiteral("solver failure")) == true);
    CHECK(text.contains(QStringLiteral("null")) == true);
    DetectorMeasurement saved;
    REQUIRE(DecodeDetectorMeasurement(EncodeDetectorMeasurement(measurement), saved).isEmpty() == true);
    CHECK(saved.SliceReplay == measurement.SliceReplay);
    CHECK(Measure(scene).SliceReplay == measurement.SliceReplay);
    QString error;
    REQUIRE(bench.World.RemoveEntity(bench.EdgeId, error) == true);
    CHECK(Measure(LoadScene(bench.World)).SliceReplay.contains(QStringLiteral("missing geometry mapping")) == true);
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

TEST_CASE("A graph of its own reads a saved World's double slit in the Editor",
          "[editor][render-graph][world][virtual-detector][planar-mask][gpu][reference-compute]")
{
    constexpr foundation::int32 TIMEOUT_MILLISECONDS = 120000;
    constexpr foundation::int32 VIEW_PIXELS = 128;
    // planar_mask_records.luslh: 64 cells of nine float4 words and eight edges of four.
    constexpr foundation::int32 WORDS = 4;
    constexpr foundation::int32 READ_WORDS = 2 * WORDS;
    constexpr foundation::int32 CELL_BYTES = 144;
    constexpr foundation::int32 EDGE_BYTES = 64;
    constexpr foundation::int32 CELL_COUNT = 64;
    constexpr foundation::int32 EDGE_RECORDS = 8;
    constexpr foundation::int32 READ_RECORDS = 4;
    Bench bench = MakeDoubleSlitBench(CELL_COUNT);
    const bool hasConstruction = GENERATE(false, true);
    CAPTURE(hasConstruction);
    if (hasConstruction == true)
    {
        QString constructionError;
        REQUIRE(
            EditComponent(bench.World,
                          bench.EdgeId,
                          GetAnalyticSurfaceComponentId(),
                          {{WORLD_PLANAR_SCREEN, tests::MakeSlitConstruction()}, {QStringLiteral("maskOpenings"), 1}},
                          constructionError) == true);
    }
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
                                              QStringLiteral(LUDUS_EDITOR_PLANAR_MASK_FIXTURE),
                                              false,
                                              QSize(VIEW_PIXELS, VIEW_PIXELS),
                                              TIMEOUT_MILLISECONDS,
                                              error);
    INFO(error.toStdString());
    REQUIRE(hasPresented == true);
    RenderGraphPreview& graph = *project.GetWorkspace().GetPreviewOrNull();
    foundation::uint64 serial = 0;
    // The first two vectors of four records per read: the reader delivers at most 32 separate values. The first vector
    // holds unsigned words, and secondType names the second one's.
    const auto read = [&](const QString& resource,
                          foundation::int32 first,
                          foundation::int32 stride,
                          const QString& secondType) {
        QJsonArray fields;
        for (foundation::int32 word = 0; word < READ_WORDS; ++word)
        {
            fields.append(QJsonObject{{QStringLiteral("type"), word < WORDS ? QStringLiteral("UInt32") : secondType}});
        }
        const QJsonArray ports{QJsonObject{
            {QStringLiteral("kind"), QStringLiteral("Buffer")},
            {QStringLiteral("resource"), resource},
            {QStringLiteral("count"), READ_RECORDS},
            {QStringLiteral("offset"), first * stride},
            {QStringLiteral("layout"),
             QJsonObject{{QStringLiteral("stride"), stride}, {QStringLiteral("fields"), fields}}},
        }};
        RenderGraphResultValues result;
        bool isOrdered = false;
        QString problem;
        const foundation::uint64 request = ++serial;
        QObject context;
        QObject::connect(&graph, &RenderGraphPreview::ResultsReadable, &context, [&]() {
            if (isOrdered == false)
            {
                isOrdered = graph.RequestResults(request, ports, problem);
            }
        });
        QObject::connect(&graph,
                         &RenderGraphPreview::ResultsRead,
                         &context,
                         [&](const RenderGraphResultValues& values) {
                             if (values.Request == request)
                             {
                                 result = values;
                             }
                         });
        const bool hasRead = QTest::qWaitFor(
            [&]() {
                graph.Tick();
                return result.Request == request;
            },
            TIMEOUT_MILLISECONDS);
        INFO(problem.toStdString());
        REQUIRE(hasRead == true);
        INFO(result.Problem.toStdString());
        REQUIRE(result.Values.size() == qsizetype{READ_RECORDS} * READ_WORDS);
        return result.Values;
    };
    // Four edges of the only surface, in boundary order, then four empty slots.
    using Positions = foundation::StaticArray<float64, WORDS>;
    const auto checkEdges = [&](const Positions& positions) {
        for (foundation::int32 first = 0; first < EDGE_RECORDS; first += READ_RECORDS)
        {
            const QVector<float64> edges =
                read(QStringLiteral("Main/edges"), first, EDGE_BYTES, QStringLiteral("Float32"));
            for (foundation::int32 index = 0; index < READ_RECORDS; ++index)
            {
                const foundation::int32 edge = first + index;
                CAPTURE(edge);
                const qsizetype base = qsizetype{index} * READ_WORDS;
                CHECK(edges[base + 3] == (edge < WORDS ? 1 : 0));
                if (edge < WORDS)
                {
                    CHECK(edges[base + 1] == edge);
                    CHECK(edges[base + WORDS] == Catch::Approx(positions[static_cast<foundation::usize>(edge)]));
                }
            }
        }
    };
    checkEdges({{-0.12, -0.08, 0.08, 0.12}});
    // Every cell's line of sight to the light, against the openings written out by hand.
    const DetectorMeasurement reference = Measure(scene);
    foundation::uint32 openCells = 0;
    for (foundation::int32 first = 0; first < CELL_COUNT; first += READ_RECORDS)
    {
        const QVector<float64> cells = read(QStringLiteral("Main/cells"), first, CELL_BYTES, QStringLiteral("UInt32"));
        for (foundation::int32 index = 0; index < READ_RECORDS; ++index)
        {
            const float64 pierce = FindMaskPierce(reference.Cells[first + index].PositionWorld);
            const bool isOpen = IsInDoubleSlit(pierce);
            CAPTURE(first + index, pierce);
            CHECK(cells[qsizetype{index} * READ_WORDS + WORDS + 1] == (isOpen == true ? 0 : 1));
            openCells += isOpen == true ? 1 : 0;
        }
    }
    CHECK(openCells > 0);
    CHECK(openCells < CELL_COUNT);

    // Reopen and edit the active representation. A rejected array must preserve the first generation.
    WorldDocument edited = Reopen(bench.World);
    if (hasConstruction == true)
    {
        const QByteArray accepted = edited.Encode();
        REQUIRE(EditComponent(edited,
                              bench.EdgeId,
                              GetAnalyticSurfaceComponentId(),
                              {{WORLD_PLANAR_SCREEN, tests::MakeSlitConstruction(0.04)}},
                              error) == false);
        CHECK(edited.Encode() == accepted);
        CHECK(graph.GetPresentedRevision() == 1);
        checkEdges({{-0.12, -0.08, 0.08, 0.12}});
        REQUIRE(EditComponent(edited,
                              bench.EdgeId,
                              GetAnalyticSurfaceComponentId(),
                              {{WORLD_PLANAR_SCREEN, tests::MakeSlitConstruction(0.16)}},
                              error) == true);
    }
    else
    {
        REQUIRE(EditComponent(edited,
                              bench.EdgeId,
                              GetAnalyticSurfaceComponentId(),
                              {{QStringLiteral("opening1End"), -0.06},
                               {QStringLiteral("opening2Begin"), 0.06},
                               {QStringLiteral("opening2End"), 0.14}},
                              error) == true);
    }
    REQUIRE(EditComponent(edited,
                          bench.EdgeId,
                          QStringLiteral("transform"),
                          {{QStringLiteral("x"), 0.02}, {QStringLiteral("sx"), 1.25}},
                          error) == true);
    ShowScene(preview, LoadScene(Reopen(edited)), -4);
    renderer::ViewDescription view;
    RenderGraphExtraction extraction;
    REQUIRE(preview.DescribeConventionalView(VIEW_PIXELS, VIEW_PIXELS, view, error) == true);
    REQUIRE(MakeRenderGraphExtraction(preview.Scene(), view, 2, extraction, error) == true);
    graph.SetExtraction(extraction);
    REQUIRE(QTest::qWaitFor(
                [&graph]() {
                    graph.Tick();
                    return graph.GetPresentedRevision() == 2;
                },
                TIMEOUT_MILLISECONDS) == true);
    if (hasConstruction == true)
    {
        checkEdges({{-0.105, -0.055, 0.095, 0.145}});
    }
    else
    {
        checkEdges({{-0.13, -0.055, 0.095, 0.195}});
    }
}
#endif

namespace
{
WorldDocument OpenSlit()
{
    QFile file(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT
                              "/tests/scenes/diffraction/virtual-detector/authoring/single-slit.world.json"));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    WorldDocument world = MakeDefaultWorld();
    QString error;
    const bool isLoaded = world.Load(file.readAll(), error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return world;
}
constexpr foundation::uint32 SLIT_CENTRE = 5 * 11 + 5;
} // namespace

TEST_CASE("The slit experiment replays exact detector centres and keeps point and area controls distinct",
          "[editor][world][virtual-detector][detector-sweep]")
{
    WorldDocument world = OpenSlit();
    const RenderScene full = LoadScene(world);
    // 5.5 / 121 == 0.5 / 11, on both axes. Matching indices would compare different points.
    const DetectorSweep offset = PlanDetectorSweep(full, 5 * 121 + 5, QSize(11, 11));
    REQUIRE(offset.Error.isEmpty() == true);
    CHECK(offset.Trials[1].Cell == 0);
    CHECK(PlanDetectorSweep(full, 5 * 121 + 6, QSize(11, 11)).Error.isEmpty() == false);
    // Keep the raw JSON round-trip small. The tab journey exercises the complete authored grid.
    const renderer::VirtualDetectorResponse response =
        GENERATE(renderer::VirtualDetectorResponse::UniformV1, renderer::VirtualDetectorResponse::LinearXV1);
    QString error;
    REQUIRE(EditComponent(world,
                          full.Detector.Id,
                          GetVirtualDetectorComponentId(),
                          {{QStringLiteral("columns"), 11},
                           {QStringLiteral("rows"), 11},
                           {QStringLiteral("response"), GetDetectorResponseName(response)}},
                          error) == true);
    const RenderScene scene = LoadScene(world);
    const DetectorSweep plan = PlanDetectorSweep(scene, SLIT_CENTRE, QSize(7, 7));
    INFO(plan.Error.toStdString());
    REQUIRE(plan.Error.isEmpty() == true);
    REQUIRE(plan.Trials.size() == DETECTOR_TRIAL_COUNT);
    CHECK(PlanDetectorSweep(scene, SLIT_CENTRE, QSize(6, 6)).Error.contains(QStringLiteral("exact")) == true);
    CHECK(PlanDetectorSweep(scene, SLIT_CENTRE, QSize(11, 11)).Error.isEmpty() == false);
    CHECK(PlanDetectorSweep(scene, SLIT_CENTRE, QSize(16384, 2)).Error.isEmpty() == false);

    const QByteArray recipe = EncodeDetectorSweep(plan, false);
    const RenderScene reopened = LoadScene(Reopen(world));
    const DetectorSweep loaded = DecodeDetectorSweep(recipe, reopened);
    INFO(loaded.Error.toStdString());
    REQUIRE(loaded.Error.isEmpty() == true);
    RenderScene changed = reopened;
    changed.Identity.append('x');
    CHECK(DecodeDetectorSweep(recipe, changed).Error.isEmpty() == false);
    QJsonObject camera = plan.Recipe;
    camera.insert(QStringLiteral("measurementSpace"), QStringLiteral("linear_radiance"));
    CHECK(DecodeDetectorSweep(QJsonDocument(camera).toJson(), scene).Error.contains(QStringLiteral("radiance")) ==
          true);
    const DetectorSweep results = RunDetectorSweep(reopened, loaded);
    INFO(results.Error.toStdString());
    REQUIRE(results.Error.isEmpty() == true);
    REQUIRE(results.Trials.size() == DETECTOR_TRIAL_COUNT);
    CHECK(results.Trials[0].OpeningWorld == Catch::Approx(0.025));
    CHECK(results.Trials[2].OpeningWorld == Catch::Approx(0.05));
    CHECK(results.Trials[4].OpeningWorld == Catch::Approx(0.1));
    CHECK(results.Trials[0].Measurement.Cells[SLIT_CENTRE].RelativePower !=
          results.Trials[2].Measurement.Cells[SLIT_CENTRE].RelativePower);
    CHECK(results.Trials[6].Measurement.Detector.FootprintSamples == 1);
    CHECK(results.Trials[7].Measurement.Detector.FootprintSamples == 2);
    for (qsizetype index = 0; index < DETECTOR_TRIAL_COUNT; ++index)
    {
        const DetectorTrial& trial = results.Trials[index];
        const renderer::VirtualDetectorCell& cell = trial.Measurement.Cells[trial.Cell];
        CHECK(trial.Measurement.Detector.WavelengthWorld == scene.Detector.Detector.WavelengthWorld);
        CHECK(cell.PositionWorld == math::Vector3d{0, 0, -1});
        REQUIRE(cell.Status == VirtualDetectorStatus::Measured);
        if (trial.OpeningWorld == 0)
        {
            CHECK(cell.RelativePower == 1);
            CHECK(trial.Measurement.Paths[trial.Cell].EdgeCount == 0);
        }
        else if (index % 2 == 1)
        {
            CHECK(cell.RelativePower == results.Trials[index - 1].Measurement.Cells[SLIT_CENTRE].RelativePower);
        }
    }
    RequireEqualCells(Measure(scene), results.Trials[2].Measurement);
    const QTemporaryDir folder;
    REQUIRE(folder.isValid() == true);
    QFile file(folder.filePath(QStringLiteral("slit.results.json")));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray evidence = EncodeDetectorSweep(results, true);
    REQUIRE(file.write(evidence) == evidence.size());
    file.close();
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const DetectorSweep offline = DecodeDetectorSweep(file.readAll(), {});
    INFO(offline.Error.toStdString());
    REQUIRE(offline.Error.isEmpty() == true);
    REQUIRE(offline.Trials.size() == DETECTOR_TRIAL_COUNT);
    for (qsizetype index = 0; index < offline.Trials.size(); ++index)
    {
        const DetectorTrial& trial = offline.Trials[index];
        CHECK(trial.Measurement.Detector.Response == response);
        REQUIRE(trial.Measurement.Paths.size() == trial.Measurement.Cells.size());
        CHECK(trial.Measurement.Paths[trial.Cell].EdgeCount == (trial.OpeningWorld == 0 ? 0U : 2U));
        RequireEqualCells(results.Trials[index].Measurement, trial.Measurement);
    }
    CHECK(DecodeDetectorSweep(evidence.left(evidence.size() / 2), {}).Error.isEmpty() == false);
}

TEST_CASE("A moving mesh removes only the intercepted slit term", "[editor][world][virtual-detector][detector-sweep]")
{
    WorldDocument world = OpenSlit();
    const QString id = LoadScene(world).Detector.Id;
    QString error;
    REQUIRE(EditComponent(world,
                          id,
                          GetVirtualDetectorComponentId(),
                          {{QStringLiteral("columns"), 1},
                           {QStringLiteral("rows"), 1},
                           {QStringLiteral("geometry"), QStringLiteral("blockOnly")}},
                          error) == true);
    const QString cube = AddPreset(world, QStringLiteral("Cube"));
    REQUIRE(EditComponent(world,
                          cube,
                          QStringLiteral("transform"),
                          {{QStringLiteral("x"), 1},
                           {QStringLiteral("y"), 0},
                           {QStringLiteral("z"), -0.5},
                           {QStringLiteral("sx"), 0.004},
                           {QStringLiteral("sy"), 0.004},
                           {QStringLiteral("sz"), 0.004}},
                          error) == true);
    const DetectorMeasurement original = Measure(LoadScene(world));
    REQUIRE(original.Paths.first().EdgeCount == 2);
    const foundation::usize left = original.Paths.first().Edges[0].PointWorld.X < 0 ? 0 : 1;
    const foundation::usize right = 1 - left;
    REQUIRE(original.Paths.first().Edges[left].Outgoing == renderer::DetectorLeg::Clear);
    REQUIRE(EditComponent(world, cube, QStringLiteral("transform"), {{QStringLiteral("x"), -0.0125}}, error) == true);
    RenderPreview preview;
    ShowScene(preview, LoadScene(Reopen(world)), 10);
    const DetectorMeasurement blocked = Measure(preview.MakeSequencePreviewScene());
    preview.Navigate(0, {120, 45}, 0.5F, false);
    RequireEqualCells(blocked, Measure(preview.MakeSequencePreviewScene()));
    const renderer::DetectorPaths& paths = blocked.Paths.first();
    REQUIRE(paths.EdgeCount == 2);
    REQUIRE(paths.Direct == renderer::DetectorLeg::Clear);
    CHECK(paths.Edges[left].Incident == renderer::DetectorLeg::Clear);
    CHECK(paths.Edges[left].Outgoing == renderer::DetectorLeg::Geometry);
    CHECK(paths.Edges[right].Outgoing == renderer::DetectorLeg::Clear);
    REQUIRE(blocked.Cells.first().Status == VirtualDetectorStatus::Measured);
    CHECK(blocked.Cells.first().DiffractedField.Real == original.Paths.first().Edges[right].Field.Real);
    CHECK(blocked.Cells.first().DiffractedField.Imaginary == original.Paths.first().Edges[right].Field.Imaginary);
    DetectorMeasurement decoded;
    REQUIRE(DecodeDetectorMeasurement(EncodeDetectorMeasurement(blocked), decoded).isEmpty() == true);
    CHECK(decoded.Paths.first().Edges[left].Outgoing == renderer::DetectorLeg::Geometry);
    REQUIRE(EditComponent(world, cube, QStringLiteral("transform"), {{QStringLiteral("z"), 0.25}}, error) == true);
    const DetectorMeasurement incident = Measure(LoadScene(world));
    CHECK(incident.Paths.first().Edges[left].Incident == renderer::DetectorLeg::Geometry);
    CHECK(incident.Paths.first().Edges[left].Outgoing == renderer::DetectorLeg::Untested);
    renderer::VirtualDetectorCell zero;
    zero.Status = VirtualDetectorStatus::Measured;
    zero.RelativePower = 1;
    CHECK(DescribeDetectorPhase(zero) == QStringLiteral("undefined"));
    zero.Status = VirtualDetectorStatus::NearEdge;
    CHECK(DescribeDetectorPhase(zero) == QStringLiteral("—"));
}

TEST_CASE("Inspect a slit row and select a diffraction leg from the Detector tab",
          "[editor][world][virtual-detector][detector-sweep]")
{
    RenderPreview preview;
    ShowScene(preview, LoadScene(OpenSlit()), 10);
    const QScopedPointer<QWidget> view(CreateDetectorView(&preview, nullptr));
    view->findChild<QPushButton*>(QStringLiteral("measureDetector"))->click();
    QPushButton* inspect = view->findChild<QPushButton*>(QStringLiteral("inspectDetector"));
    REQUIRE(inspect != nullptr);
    REQUIRE(QTest::qWaitFor([inspect]() { return inspect->isEnabled(); }, WAIT_MILLISECONDS) == true);
    inspect->click();
    QDialog* inspector = view->findChild<QDialog*>(QStringLiteral("detectorInspector"));
    REQUIRE(inspector != nullptr);
    QComboBox* path = inspector->findChild<QComboBox*>(QStringLiteral("detectorPath"));
    REQUIRE(path != nullptr);
    REQUIRE(path->count() == 5);
    QTest::keyClick(path, Qt::Key_Down);
    CHECK(path->currentText().contains(QStringLiteral("Source → edge")) == true);
    QPushButton* run = inspector->findChild<QPushButton*>(QStringLiteral("runDetectorSweep"));
    REQUIRE(run != nullptr);
    REQUIRE(run->isEnabled() == true);
    run->click();
    QComboBox* trial = inspector->findChild<QComboBox*>(QStringLiteral("detectorTrial"));
    REQUIRE(trial != nullptr);
    REQUIRE(QTest::qWaitFor([trial]() { return trial->count() == DETECTOR_TRIAL_COUNT + 1; }, WAIT_MILLISECONDS) ==
            true);
    trial->setCurrentIndex(3);
    CHECK(trial->currentText().contains(QStringLiteral("Power")) == true);
    const QString capture = qEnvironmentVariable("LUDUS_DETECTOR_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(inspector->grab().save(capture) == true);
    }
}
} // namespace ludus::editor
