// World Map (WB01): the plan model, the ground summary's revision and cancellation contract, walking starts, and the
// map's shared selection, areas, edits and history with the World workspace.

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/play_spawn_footing.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_map.h"
#include "internal/world_map_view.h"
#include "internal/world_terrain.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <QAction>
#include <QAtomicInt>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QSplitter>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
using namespace foundation;

/// A landmark well west and north of the origin, so plan coordinates are negative on both axes.
constexpr float64 LANDMARK_X_METRES = -120;
constexpr float64 LANDMARK_Z_METRES = -45;
/// A lamp 30 cm from the landmark: within one pick radius of it at the default map scale.
constexpr float64 LAMP_OFFSET_METRES = 0.3;
/// Pick radius in metres used by the model tests.
constexpr float64 PICK_RADIUS_METRES = 1;
/// Zoom of the marker tests, and the middle of a grid cell at that zoom (lines every 50 cm), so a marker placed there
/// has a plain background.
constexpr float64 MARKER_METRES_PER_PIXEL = 0.01;
constexpr float64 CELL_CENTRE_METRES = 0.25;
/// Deadline for a ground summary or a World to settle in the offscreen workspace.
constexpr int32 SETTLE_MILLISECONDS = 15000;
/// Map widget size used by the summary tests.
constexpr int32 MAP_WIDTH_PIXELS = 480;
constexpr int32 MAP_HEIGHT_PIXELS = 360;
/// Workspace window size in the offscreen tests.
constexpr int32 WINDOW_WIDTH_PIXELS = 1400;
constexpr int32 WINDOW_HEIGHT_PIXELS = 900;
/// Map drag in pixels: past the drag threshold.
constexpr int32 DRAG_PIXELS = 40;

QJsonObject MakeTransform(float64 x, float64 y, float64 z)
{
    return {{QStringLiteral("x"), x},
            {QStringLiteral("y"), y},
            {QStringLiteral("z"), z},
            {QStringLiteral("rx"), 0},
            {QStringLiteral("ry"), 0},
            {QStringLiteral("rz"), 0},
            {QStringLiteral("sx"), 1},
            {QStringLiteral("sy"), 1},
            {QStringLiteral("sz"), 1}};
}

/// The default values of a built-in World component, as Add Component writes them.
QJsonObject GetBuiltInDefaults(const QString& componentId)
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    QJsonObject defaults;
    for (const QJsonValue component :
         QJsonDocument::fromJson(schema).object().value(QStringLiteral("components")).toArray())
    {
        if (component.toObject().value(QStringLiteral("id")).toString() != componentId)
        {
            continue;
        }
        for (const QJsonValue value : component.toObject().value(QStringLiteral("properties")).toArray())
        {
            const QJsonObject property = value.toObject();
            defaults.insert(property.value(QStringLiteral("id")).toString(), property.value(QStringLiteral("default")));
        }
    }
    REQUIRE(defaults.isEmpty() == false);
    return defaults;
}

/// A default World with a landmark cube and a lamp beside it, both at negative plan coordinates.
QJsonObject MakeLandmarkWorld()
{
    const QJsonObject landmark{
        {QStringLiteral("id"), QStringLiteral("landmark")},
        {QStringLiteral("name"), QStringLiteral("Landmark")},
        {QStringLiteral("components"),
         QJsonObject{{QStringLiteral("transform"), MakeTransform(LANDMARK_X_METRES, 0, LANDMARK_Z_METRES)},
                     {QStringLiteral("renderable"),
                      QJsonObject{{QStringLiteral("mesh"), QStringLiteral("mesh.cube")},
                                  {QStringLiteral("texture"), QString()},
                                  {QStringLiteral("visible"), true},
                                  {QStringLiteral("r"), 1},
                                  {QStringLiteral("g"), 1},
                                  {QStringLiteral("b"), 1}}}}}};
    const QJsonObject lamp{{QStringLiteral("id"), QStringLiteral("lamp")},
                           {QStringLiteral("name"), QStringLiteral("Lamp")},
                           {QStringLiteral("components"),
                            QJsonObject{{QStringLiteral("transform"),
                                         MakeTransform(LANDMARK_X_METRES + LAMP_OFFSET_METRES, 2, LANDMARK_Z_METRES)},
                                        {QStringLiteral("light"), GetBuiltInDefaults(QStringLiteral("light"))}}}};
    return {{QStringLiteral("version"), 1},
            {QStringLiteral("schema"), QStringLiteral("ludus.world.default.v1")},
            {QStringLiteral("entities"), QJsonArray{landmark, lamp}}};
}

/// A default World with one First Person Player in the middle of a grid cell, turned by yawDegrees and looking down.
QJsonObject MakePlayerWorld(float64 yawDegrees)
{
    constexpr float64 PITCH_DEGREES = -30;
    QJsonObject transform = MakeTransform(CELL_CENTRE_METRES, 0, CELL_CENTRE_METRES);
    transform.insert(QStringLiteral("rx"), PITCH_DEGREES);
    transform.insert(QStringLiteral("ry"), yawDegrees);
    const QJsonObject components{
        {QStringLiteral("transform"), transform},
        {QStringLiteral("firstPersonPlayer"), GetBuiltInDefaults(QStringLiteral("firstPersonPlayer"))}};
    const QJsonObject player{{QStringLiteral("id"), QStringLiteral("player")},
                             {QStringLiteral("name"), QStringLiteral("Player")},
                             {QStringLiteral("components"), components}};
    return {{QStringLiteral("version"), 1},
            {QStringLiteral("schema"), QStringLiteral("ludus.world.default.v1")},
            {QStringLiteral("entities"), QJsonArray{player}}};
}

bool LoadWorld(const QJsonObject& json, WorldDocument& outWorld, QString& outError)
{
    QByteArray schema;
    return ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, outError) == true &&
           outWorld.LoadSchema(schema, outError) == true &&
           outWorld.Load(QJsonDocument(json).toJson(QJsonDocument::Compact), outError) == true;
}

QJsonObject GetDefaultTerrainRecipe(const WorldDocument& world)
{
    QJsonObject recipe;
    for (const QJsonValue value :
         world.Component(GetTerrainComponentId()).value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        recipe.insert(property.value(QStringLiteral("id")).toString(), property.value(QStringLiteral("default")));
    }
    return recipe;
}

const WorldMapFeature* FindFeature(const QList<WorldMapFeature>& features, const QString& key)
{
    for (const WorldMapFeature& feature : features)
    {
        if (feature.Key == key)
        {
            return &feature;
        }
    }
    return nullptr;
}

QJsonObject GetTransform(const WorldDocument& world, const QString& key)
{
    return world.Entity(key)
        .value(QStringLiteral("components"))
        .toObject()
        .value(QStringLiteral("transform"))
        .toObject();
}

void SendMouse(QWidget& inoutWidget,
               QEvent::Type type,
               QPointF positionPixel,
               Qt::MouseButton button,
               Qt::MouseButtons buttons)
{
    QMouseEvent event(type, positionPixel, inoutWidget.mapToGlobal(positionPixel), button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(&inoutWidget, &event);
}

/// Press, move past the drag threshold and release with the left button.
void Drag(QWidget& inoutWidget, QPointF fromPixel, QPointF toPixel)
{
    SendMouse(inoutWidget, QEvent::MouseButtonPress, fromPixel, Qt::LeftButton, Qt::LeftButton);
    SendMouse(inoutWidget, QEvent::MouseMove, (fromPixel + toPixel) * 0.5, Qt::NoButton, Qt::LeftButton);
    SendMouse(inoutWidget, QEvent::MouseMove, toPixel, Qt::NoButton, Qt::LeftButton);
    SendMouse(inoutWidget, QEvent::MouseButtonRelease, toPixel, Qt::LeftButton, Qt::NoButton);
}

void Click(QWidget& inoutWidget, QPointF positionPixel)
{
    SendMouse(inoutWidget, QEvent::MouseButtonPress, positionPixel, Qt::LeftButton, Qt::LeftButton);
    SendMouse(inoutWidget, QEvent::MouseButtonRelease, positionPixel, Qt::LeftButton, Qt::NoButton);
}

/// An offscreen workspace on a World file in a temporary project.
struct MapFixture final
{
    QTemporaryDir Directory;
    QString Root;
    QString Path;
    QWidget Properties;
    WorldWorkspace Workspace;

    explicit MapFixture(const QJsonObject& world)
    {
        REQUIRE(Directory.isValid() == true);
        Root = QFileInfo(Directory.path()).canonicalFilePath();
        Path = QDir(Root).filePath(QStringLiteral("map.world.json"));
        QFile file(Path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(QJsonDocument(world).toJson()) > 0);
        file.close();
        Workspace.SetProject(Root, 1);
        // Properties lives in the shell's tool window; these journeys run with it hidden.
        REQUIRE(Workspace.TakePropertiesPanel(&Properties) != nullptr);
        Properties.hide();
        Workspace.resize(WINDOW_WIDTH_PIXELS, WINDOW_HEIGHT_PIXELS);
        Workspace.show();
        REQUIRE(QTest::qWaitForWindowExposed(&Workspace) == true);
        REQUIRE(Workspace.Open(Path) == true);
        WaitForScene();
    }

    /// Map moves edit the placement the 3D gizmo edits, which follows the viewport's Transform binding.
    void WaitForScene()
    {
        REQUIRE(QTest::qWaitFor(
                    [this]() {
                        return Workspace.CanSave() == true &&
                               Workspace.GetRenderPreview().Scene().TransformBinding.isEmpty() == false;
                    },
                    SETTLE_MILLISECONDS) == true);
    }

    WorldMapView& ShowMap()
    {
        QToolButton* toggleOrNull = Workspace.findChild<QToolButton*>(QStringLiteral("worldMapToggle"));
        REQUIRE(toggleOrNull != nullptr);
        toggleOrNull->click();
        REQUIRE(Workspace.IsMapVisible() == true);
        WorldMapView& view = Workspace.GetMapPanel().GetView();
        REQUIRE(QTest::qWaitFor([&view]() { return view.width() > 0 && view.height() > 0; }, SETTLE_MILLISECONDS));
        return view;
    }
};
} // namespace

TEST_CASE("World Map places features at negative plan coordinates and picks overlapping layers",
          "[editor][world][world-map]")
{
    WorldDocument world;
    QString error;
    INFO(error.toStdString());
    REQUIRE(LoadWorld(MakeLandmarkWorld(), world, error) == true);
    const QList<WorldMapFeature> features = CollectWorldMapFeatures(world, {}, nullptr, {});
    const WorldMapFeature* landmarkOrNull = FindFeature(features, QStringLiteral("landmark"));
    const WorldMapFeature* lampOrNull = FindFeature(features, QStringLiteral("lamp"));
    REQUIRE(landmarkOrNull != nullptr);
    REQUIRE(lampOrNull != nullptr);
    // Plan x is World X and plan y is World Z: north (-Z) is up, with no flip.
    CHECK(landmarkOrNull->PositionPlan == QPointF(LANDMARK_X_METRES, LANDMARK_Z_METRES));
    CHECK(landmarkOrNull->Layer == WorldMapLayer::Objects);
    CHECK(lampOrNull->Layer == WorldMapLayer::Lights);
    CHECK(landmarkOrNull->IsHidden == false);

    WorldMapArea area;
    area.Id = QString::fromLatin1(FIXED_UUID_TEXT);
    area.Name = QStringLiteral("Square");
    area.BoundsPlan = QRectF(QPointF(LANDMARK_X_METRES - 10, LANDMARK_Z_METRES - 10), QSizeF(20, 20));
    const QPointF pointPlan(LANDMARK_X_METRES + LAMP_OFFSET_METRES * 0.25, LANDMARK_Z_METRES);
    WorldMapLayerVisibility layers = MakeAllWorldMapLayersVisible();
    QList<WorldMapHit> hits = PickWorldMap(features, {area}, layers, pointPlan, PICK_RADIUS_METRES);
    REQUIRE(hits.size() == 3);
    // Nearest point first, then the area that contains the point.
    CHECK(hits[0].Key == QStringLiteral("landmark"));
    CHECK(hits[1].Key == QStringLiteral("lamp"));
    CHECK(hits[2].HitKind == WorldMapHit::Kind::Area);
    CHECK(hits[2].Key == area.Id);

    layers[static_cast<usize>(WorldMapLayer::Lights)] = false;
    hits = PickWorldMap(features, {area}, layers, pointPlan, PICK_RADIUS_METRES);
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].Key == QStringLiteral("landmark"));
    layers[static_cast<usize>(WorldMapLayer::Areas)] = false;
    layers[static_cast<usize>(WorldMapLayer::Objects)] = false;
    CHECK(PickWorldMap(features, {area}, layers, pointPlan, PICK_RADIUS_METRES).isEmpty() == true);
}

TEST_CASE("World Map points a player's marker the way Play starts looking", "[editor][world][world-map]")
{
    // The marker always pointed up, so on a north-up map every player start read as facing north.
    struct Facing final
    {
        float64 YawDegrees;
        /// Unit plan direction: x east, y south.
        QPointF DirectionPlan;
    };
    constexpr usize FACING_COUNT = 4;
    // Positive yaw turns left from north (-Z).
    const StaticArray<Facing, FACING_COUNT> facings{Facing{0, QPointF(0, -1)},
                                                    Facing{90, QPointF(-1, 0)},
                                                    Facing{180, QPointF(0, 1)},
                                                    Facing{-90, QPointF(1, 0)}};
    constexpr float64 DIRECTION_MARGIN = 1.0e-5;
    // Beyond the marker's sides and tail, which end at 5 pixels plus half a pen, and short of its tip at 8.
    constexpr float64 TIP_PIXELS = 7;
    // A corner of the sampled area that no marker reaches.
    constexpr float64 BACKGROUND_PIXELS = 12;
    constexpr int32 VIEW_SIDE_PIXELS = 400;
    for (const Facing& facing : facings)
    {
        INFO("Yaw " << facing.YawDegrees);
        WorldDocument world;
        QString error;
        const bool isLoaded = LoadWorld(MakePlayerWorld(facing.YawDegrees), world, error);
        INFO(error.toStdString());
        REQUIRE(isLoaded == true);
        const QList<WorldMapFeature> features = CollectWorldMapFeatures(world, {}, nullptr, {});
        REQUIRE(features.size() == 1);
        REQUIRE(features[0].Layer == WorldMapLayer::Players);
        CHECK(features[0].FacingPlan.x() == Catch::Approx(facing.DirectionPlan.x()).margin(DIRECTION_MARGIN));
        CHECK(features[0].FacingPlan.y() == Catch::Approx(facing.DirectionPlan.y()).margin(DIRECTION_MARGIN));

        WorldMapView view;
        view.resize(VIEW_SIDE_PIXELS, VIEW_SIDE_PIXELS);
        view.SetContent(features, {}, {}, 1, 1, false);
        const QPointF positionPlan(CELL_CENTRE_METRES, CELL_CENTRE_METRES);
        view.SetViewState({ .CenterPlan = positionPlan, .MetresPerPixel = MARKER_METRES_PER_PIXEL });
        const QImage image = view.grab().toImage();
        const qreal scale = image.devicePixelRatio();
        const QPointF centre = view.MapFromPlan(positionPlan);
        const QPointF corner = centre - QPointF(BACKGROUND_PIXELS, BACKGROUND_PIXELS);
        const QColor background = image.pixelColor((corner * scale).toPoint());
        for (const Facing& other : facings)
        {
            INFO("Towards " << other.DirectionPlan.x() << ", " << other.DirectionPlan.y());
            const QPointF pixel = centre + other.DirectionPlan * TIP_PIXELS;
            const bool isMarked = image.pixelColor((pixel * scale).toPoint()) != background;
            CHECK(isMarked == (other.YawDegrees == facing.YawDegrees));
        }
    }
}

TEST_CASE("Turning a player in Properties turns its map marker, and Undo turns it back", "[editor][world][world-map]")
{
    constexpr float64 DIRECTION_MARGIN = 1.0e-5;
    MapFixture fixture(MakePlayerWorld(0));
    WorldMapView& view = fixture.ShowMap();
    const auto getFacing = [&view]() { // ludus-style: inferred-type: closure
        const WorldMapFeature* playerOrNull = FindFeature(view.GetFeatures(), QStringLiteral("player"));
        REQUIRE(playerOrNull != nullptr);
        return playerOrNull->FacingPlan;
    };
    REQUIRE(getFacing().y() == Catch::Approx(-1).margin(DIRECTION_MARGIN));
    REQUIRE(fixture.Workspace.SelectEntity(QStringLiteral("player")) == true);
    QLineEdit* yawOrNull = fixture.Properties.findChild<QLineEdit*>(QStringLiteral("worldField:transform/ry"));
    REQUIRE(yawOrNull != nullptr);
    yawOrNull->selectAll();
    QTest::keyClicks(yawOrNull, QStringLiteral("90"));
    REQUIRE(fixture.Workspace.Apply() == true);
    CHECK(getFacing().x() == Catch::Approx(-1).margin(DIRECTION_MARGIN));
    CHECK(getFacing().y() == Catch::Approx(0).margin(DIRECTION_MARGIN));
    fixture.Workspace.Undo();
    CHECK(getFacing().x() == Catch::Approx(0).margin(DIRECTION_MARGIN));
    CHECK(getFacing().y() == Catch::Approx(-1).margin(DIRECTION_MARGIN));
}

TEST_CASE("World Map markers differ by shape, not only by colour", "[editor][world][world-map]")
{
    constexpr int32 VIEW_SIDE_PIXELS = 400;
    constexpr int32 MARKER_REACH_PIXELS = 7;
    const auto drawShape = [](WorldMapLayer layer) { // ludus-style: inferred-type: closure
        WorldMapFeature feature;
        feature.Key = QStringLiteral("marker");
        feature.Layer = layer;
        feature.PositionPlan = QPointF(CELL_CENTRE_METRES, CELL_CENTRE_METRES);
        WorldMapView view;
        view.resize(VIEW_SIDE_PIXELS, VIEW_SIDE_PIXELS);
        view.SetContent({feature}, {}, {}, 1, 1, false);
        view.SetViewState({ .CenterPlan = feature.PositionPlan, .MetresPerPixel = MARKER_METRES_PER_PIXEL });
        const QImage image = view.grab().toImage();
        const qreal scale = image.devicePixelRatio();
        const QPointF centre = view.MapFromPlan(feature.PositionPlan);
        const QColor body = image.pixelColor((centre * scale).toPoint());
        QString shape;
        for (int32 y = -MARKER_REACH_PIXELS; y <= MARKER_REACH_PIXELS; ++y)
        {
            for (int32 x = -MARKER_REACH_PIXELS; x <= MARKER_REACH_PIXELS; ++x)
            {
                const QPoint pixel = ((centre + QPointF(x, y)) * scale).toPoint();
                shape += image.pixelColor(pixel) == body ? QLatin1Char('#') : QLatin1Char('.');
            }
            shape += QLatin1Char('\n');
        }
        return shape;
    };
    QStringList shapes;
    for (const WorldMapLayer layer :
         {WorldMapLayer::Terrain, WorldMapLayer::Objects, WorldMapLayer::Lights, WorldMapLayer::Other})
    {
        const QString shape = drawShape(layer);
        INFO(GetWorldMapLayerName(layer).toStdString() << "\n" << shape.toStdString());
        CHECK(shapes.contains(shape) == false);
        shapes.append(shape);
    }
}

TEST_CASE("World Map scale bars are round lengths labelled in metric units", "[editor][world][world-map]")
{
    const WorldMapScaleBar bar = ChooseWorldMapScaleBar(0.5, 120);
    CHECK(bar.LengthMetres == Catch::Approx(50));
    CHECK(bar.LengthPixels == Catch::Approx(100));
    const WorldMapScaleBar small = ChooseWorldMapScaleBar(0.01, 100);
    CHECK(small.LengthMetres == Catch::Approx(1));
    const WorldMapScaleBar large = ChooseWorldMapScaleBar(100, 150);
    CHECK(large.LengthMetres == Catch::Approx(10000));
    CHECK(FormatWorldMapLength(0.5) == QStringLiteral("50 cm"));
    CHECK(FormatWorldMapLength(20) == QStringLiteral("20 m"));
    CHECK(FormatWorldMapLength(2000) == QStringLiteral("2 km"));
    CHECK(FormatWorldMapLength(1500) == QStringLiteral("1.5 km"));
    CHECK(FormatWorldMapLength(-120) == QStringLiteral("-120 m"));
}

TEST_CASE("World Map areas validate identity, name and extent", "[editor][world][world-map]")
{
    QList<WorldMapArea> areas;
    QString error;
    REQUIRE(ReadWorldMapAreas(QJsonValue(QJsonValue::Undefined), areas, error) == true);
    CHECK(areas.isEmpty() == true);
    CHECK(WriteWorldMapAreas({}).isUndefined() == true);
    CHECK(MakeWorldMapAreaName({}) == QStringLiteral("Area 1"));

    WorldMapArea area;
    area.Id = QString::fromLatin1(FIXED_UUID_TEXT);
    area.Name = QStringLiteral("Market");
    area.BoundsPlan = QRectF(QPointF(-30, -20), QPointF(-10, 5));
    const QJsonValue written = WriteWorldMapAreas({area});
    REQUIRE(written.isArray() == true);
    REQUIRE(ReadWorldMapAreas(written, areas, error) == true);
    REQUIRE(areas.size() == 1);
    CHECK(areas[0].Id == area.Id);
    CHECK(areas[0].Name == area.Name);
    CHECK(areas[0].BoundsPlan == area.BoundsPlan);
    CHECK(MakeWorldMapAreaName(areas) == QStringLiteral("Area 1"));
    areas[0].Name = QStringLiteral("Area 1");
    CHECK(MakeWorldMapAreaName(areas) == QStringLiteral("Area 2"));

    const QJsonObject valid = written.toArray()[0].toObject();
    const auto rejects = [](const QJsonValue& member) {
        QList<WorldMapArea> unchanged{WorldMapArea{}};
        QString reason;
        const bool isRead = ReadWorldMapAreas(member, unchanged, reason);
        CHECK(unchanged.size() == 1);
        CHECK(reason.isEmpty() == false);
        return isRead == false;
    };
    QJsonObject edited = valid;
    edited.insert(QStringLiteral("id"), QStringLiteral("not-a-uuid"));
    CHECK(rejects(QJsonArray{edited}) == true);
    CHECK(rejects(QJsonArray{valid, valid}) == true);
    edited = valid;
    edited.insert(QStringLiteral("name"), QString());
    CHECK(rejects(QJsonArray{edited}) == true);
    edited = valid;
    edited.insert(QStringLiteral("name"), QString(MAX_WORLD_MAP_AREA_NAME_BYTES + 1, QLatin1Char('a')));
    CHECK(rejects(QJsonArray{edited}) == true);
    edited = valid;
    edited.insert(QStringLiteral("unknown"), 1);
    CHECK(rejects(QJsonArray{edited}) == true);
    CHECK(rejects(QJsonObject{}) == true);
    for (const QString& member : valid.keys())
    {
        if (member == QStringLiteral("id") || member == QStringLiteral("name"))
        {
            continue;
        }
        INFO(member.toStdString());
        edited = valid;
        edited.insert(member, MAX_WORLD_MAP_COORDINATE_METRES * 2);
        CHECK(rejects(QJsonArray{edited}) == true);
        edited.insert(member, QStringLiteral("1"));
        CHECK(rejects(QJsonArray{edited}) == true);
    }
}

TEST_CASE("World Map ground summary keeps missing terrain distinct from zero height", "[editor][world][world-map]")
{
    WorldDocument world;
    QString error;
    INFO(error.toStdString());
    REQUIRE(LoadWorld(MakeLandmarkWorld(), world, error) == true);
    QJsonObject recipe = GetDefaultTerrainRecipe(world);
    // A flat terrain at height zero: its samples must read as covered zero, not as missing.
    recipe.insert(QStringLiteral("maximumElevation"), 0);
    QString key;
    REQUIRE(EditWorldTerrain(world, MakeFixedEntropySource(), {}, recipe, key, error) == true);
    const QList<WorldMapGroundSource> sources = CollectWorldMapGroundSources(world);
    REQUIRE(sources.size() == 1);
    CHECK(sources[0].FootprintPlan.width() == Catch::Approx(32));

    WorldMapSummaryRequest request;
    request.Sequence = 7;
    request.Revision = 3;
    request.DocumentGeneration = 2;
    // Half the extent lies on the terrain (x in [-16, 16]) and half west of it.
    request.BoundsPlan = QRectF(QPointF(-48, -16), QPointF(16, 16));
    request.Columns = 64;
    request.Rows = 32;
    request.Sources = sources;
    WorldMapSummary summary;
    REQUIRE(ComputeWorldMapSummary(request, nullptr, summary) == WorldMapSummaryStatus::Ready);
    CHECK(summary.Sequence == 7);
    CHECK(summary.Revision == 3);
    CHECK(summary.DocumentGeneration == 2);
    REQUIRE(summary.HeightsMetres.size() == static_cast<qsizetype>(request.Columns) * request.Rows);
    CHECK(summary.CoveredSamples > 0);
    CHECK(summary.CoveredSamples < request.Columns * request.Rows);
    const float32 west = summary.HeightsMetres[16 * request.Columns + 4];
    const float32 east = summary.HeightsMetres[16 * request.Columns + 56];
    CHECK(math::IsFinite(west) == false);
    REQUIRE(math::IsFinite(east) == true);
    CHECK(east == Catch::Approx(0).margin(1e-4));
    CHECK(summary.Failures.isEmpty() == true);

    // A raised flag returns Cancelled and leaves the output alone; so does a request out of range.
    QAtomicInt cancel(1);
    WorldMapSummary unchanged = summary;
    CHECK(ComputeWorldMapSummary(request, &cancel, unchanged) == WorldMapSummaryStatus::Cancelled);
    CHECK(unchanged.Sequence == 7);
    request.Columns = 0;
    CHECK(ComputeWorldMapSummary(request, nullptr, unchanged) == WorldMapSummaryStatus::InvalidRequest);
    request.Columns = MAX_WORLD_MAP_SUMMARY_SAMPLES + 1;
    CHECK(ComputeWorldMapSummary(request, nullptr, unchanged) == WorldMapSummaryStatus::InvalidRequest);
    CHECK(unchanged.HeightsMetres == summary.HeightsMetres);
}

TEST_CASE("Walking from the map starts on the highest collider below the plan point", "[editor][world][world-map]")
{
    RenderScene scene;
    PreviewMesh floor;
    // A Static Collider floor at y = 0 over x, z in [-130, -110] x [-55, -35], around the landmark.
    floor.Positions.append({{-130, 0, -55}, {-110, 0, -55}, {-130, 0, -35}, {-110, 0, -35}});
    floor.Indices.append({0, 2, 1, 1, 2, 3});
    PreviewObject object;
    object.Id = QStringLiteral("ground");
    object.Mesh = 0;
    object.Transform = math::ToAffine3(math::TransformTRS{});
    scene.Meshes.push_back(floor);
    scene.Objects.push_back(object);

    SpawnFooting start = FindWalkStart(scene, LANDMARK_X_METRES, LANDMARK_Z_METRES);
    CHECK(start.Problem == SpawnFootingProblem::NoColliders);

    scene.StaticColliderEntityIds.insert(QStringLiteral("ground"));
    start = FindWalkStart(scene, LANDMARK_X_METRES, LANDMARK_Z_METRES);
    REQUIRE(start.Problem == SpawnFootingProblem::None);
    REQUIRE(start.HasClearEye == true);
    CHECK(start.ClearEyeWorld.X == Catch::Approx(LANDMARK_X_METRES).margin(0.01));
    CHECK(start.ClearEyeWorld.Z == Catch::Approx(LANDMARK_Z_METRES).margin(0.01));
    CHECK(start.ClearEyeWorld.Y == Catch::Approx(1.6).margin(0.05));

    // Nothing walkable lies below a point off the floor.
    start = FindWalkStart(scene, 0, 0);
    CHECK(start.Problem == SpawnFootingProblem::NoFloor);
}

TEST_CASE("World Map shares selection, areas, edits and history with the World workspace", "[editor][world][world-map]")
{
    MapFixture fixture(MakeLandmarkWorld());
    WorldWorkspace& workspace = fixture.Workspace;
    WorldMapView& view = fixture.ShowMap();
    REQUIRE(FindFeature(view.GetFeatures(), QStringLiteral("landmark")) != nullptr);

    // Zoom in so the landmark and lamp are apart on screen, then select the landmark by clicking it.
    view.SetViewState({ .CenterPlan = QPointF(LANDMARK_X_METRES, LANDMARK_Z_METRES), .MetresPerPixel = 0.01 });
    QPointF landmarkPixel = view.MapFromPlan(QPointF(LANDMARK_X_METRES, LANDMARK_Z_METRES));
    Click(view, landmarkPixel);
    CHECK(workspace.GetSelectedEntity() == QStringLiteral("landmark"));
    CHECK(view.GetSelectedEntity() == QStringLiteral("landmark"));

    // At a coarse scale both markers lie under the pointer: a menu lists them and picking one selects it.
    view.SetViewState({ .CenterPlan = QPointF(LANDMARK_X_METRES, LANDMARK_Z_METRES), .MetresPerPixel = 1 });
    landmarkPixel = view.MapFromPlan(QPointF(LANDMARK_X_METRES, LANDMARK_Z_METRES));
    REQUIRE(view.PickAt(landmarkPixel).size() == 2);
    Click(view, landmarkPixel);
    QMenu* menuOrNull = view.findChild<QMenu*>(QStringLiteral("worldMapPickMenu"));
    REQUIRE(menuOrNull != nullptr);
    QAction* lampOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("worldMapPick:lamp"));
    REQUIRE(lampOrNull != nullptr);
    lampOrNull->trigger();
    CHECK(workspace.GetSelectedEntity() == QStringLiteral("lamp"));
    menuOrNull->close();

    // Outline an area with the map tool; the edit is one undoable World change, selected on both surfaces.
    view.SetViewState({ .CenterPlan = QPointF(LANDMARK_X_METRES, LANDMARK_Z_METRES), .MetresPerPixel = 0.1 });
    view.SetTool(WorldMapView::Tool::OutlineArea);
    const QPointF centerPixel(view.width() * 0.5, view.height() * 0.5);
    Drag(view, centerPixel - QPointF(DRAG_PIXELS, DRAG_PIXELS), centerPixel + QPointF(DRAG_PIXELS, DRAG_PIXELS));
    view.SetTool(WorldMapView::Tool::Select);
    QList<WorldMapArea> areas;
    QString error;
    INFO(fixture.Workspace.GetMapPanel().GetStatus().toStdString());
    REQUIRE(ReadWorldMapAreas(workspace.Document().Draft().value(WORLD_MAP_AREAS), areas, error) == true);
    REQUIRE(areas.size() == 1);
    CHECK(areas[0].Name == QStringLiteral("Area 1"));
    CHECK(areas[0].BoundsPlan.center().x() == Catch::Approx(LANDMARK_X_METRES).margin(0.2));
    CHECK(areas[0].BoundsPlan.width() == Catch::Approx(2 * DRAG_PIXELS * 0.1).margin(0.2));
    CHECK(workspace.GetSelectedMapArea() == areas[0].Id);
    CHECK(view.GetSelectedArea() == areas[0].Id);

    // Select the landmark, drag it across the plan, and undo the move from the workspace's shared history.
    REQUIRE(workspace.SelectEntity(QStringLiteral("landmark")) == true);
    CHECK(view.GetSelectedEntity() == QStringLiteral("landmark"));
    view.SetViewState({ .CenterPlan = QPointF(LANDMARK_X_METRES, LANDMARK_Z_METRES), .MetresPerPixel = 0.01 });
    landmarkPixel = view.MapFromPlan(QPointF(LANDMARK_X_METRES, LANDMARK_Z_METRES));
    Drag(view, landmarkPixel, landmarkPixel + QPointF(DRAG_PIXELS, 0));
    const std::string moveStatus = workspace.GetMapPanel().GetStatus().toStdString();
    INFO(moveStatus);
    QJsonObject transform = GetTransform(workspace.Document(), QStringLiteral("landmark"));
    CHECK(transform.value(QStringLiteral("x")).toDouble() ==
          Catch::Approx(LANDMARK_X_METRES + DRAG_PIXELS * 0.01).margin(1e-6));
    CHECK(transform.value(QStringLiteral("z")).toDouble() == Catch::Approx(LANDMARK_Z_METRES).margin(1e-6));
    CHECK(transform.value(QStringLiteral("y")).toDouble() == Catch::Approx(0).margin(1e-6));
    const WorldMapFeature* movedOrNull = FindFeature(view.GetFeatures(), QStringLiteral("landmark"));
    REQUIRE(movedOrNull != nullptr);
    CHECK(movedOrNull->PositionPlan.x() == Catch::Approx(LANDMARK_X_METRES + DRAG_PIXELS * 0.01).margin(1e-6));
    REQUIRE(workspace.CanUndo() == true);
    workspace.Undo();
    transform = GetTransform(workspace.Document(), QStringLiteral("landmark"));
    CHECK(transform.value(QStringLiteral("x")).toDouble() == Catch::Approx(LANDMARK_X_METRES));
    movedOrNull = FindFeature(view.GetFeatures(), QStringLiteral("landmark"));
    REQUIRE(movedOrNull != nullptr);
    CHECK(movedOrNull->PositionPlan.x() == Catch::Approx(LANDMARK_X_METRES));
    workspace.Redo();

    // Save, reopen, and find the move and the area.
    REQUIRE(workspace.Save() == true);
    REQUIRE(workspace.Open(fixture.Path) == true);
    fixture.WaitForScene();
    transform = GetTransform(workspace.Document(), QStringLiteral("landmark"));
    CHECK(transform.value(QStringLiteral("x")).toDouble() ==
          Catch::Approx(LANDMARK_X_METRES + DRAG_PIXELS * 0.01).margin(1e-6));
    REQUIRE(ReadWorldMapAreas(workspace.Document().Draft().value(WORLD_MAP_AREAS), areas, error) == true);
    CHECK(areas.size() == 1);
    CHECK(view.GetAreas().size() == 1);

    // Rename and delete are undoable World edits too.
    REQUIRE(workspace.RenameMapArea(areas[0].Id, QStringLiteral("Market")) == true);
    CHECK(view.GetAreas()[0].Name == QStringLiteral("Market"));
    CHECK(workspace.RenameMapArea(areas[0].Id, QString()) == false);
    CHECK(view.GetAreas()[0].Name == QStringLiteral("Market"));
    REQUIRE(workspace.DeleteMapArea(areas[0].Id) == true);
    CHECK(view.GetAreas().isEmpty() == true);
    workspace.Undo();
    CHECK(view.GetAreas().size() == 1);
}

TEST_CASE("World Map session restores its extent, layers and selected area", "[editor][world][world-map]")
{
    QJsonObject session;
    QString areaId;
    {
        MapFixture fixture(MakeLandmarkWorld());
        WorldMapView& view = fixture.ShowMap();
        REQUIRE(fixture.Workspace.AddMapArea(QRectF(QPointF(-130, -55), QPointF(-110, -35)), areaId) == true);
        view.SetViewState({ .CenterPlan = QPointF(LANDMARK_X_METRES, LANDMARK_Z_METRES), .MetresPerPixel = 0.25 });
        view.SetLayerVisible(WorldMapLayer::Lights, false);
        session = fixture.Workspace.Session();
    }
    MapFixture fixture(MakeLandmarkWorld());
    // The area is not in this copy of the World: only the extent and layers come back.
    fixture.Workspace.RestoreSession(session);
    CHECK(fixture.Workspace.IsMapVisible() == true);
    WorldMapView& view = fixture.Workspace.GetMapPanel().GetView();
    CHECK(view.GetViewState().CenterPlan == QPointF(LANDMARK_X_METRES, LANDMARK_Z_METRES));
    CHECK(view.GetViewState().MetresPerPixel == Catch::Approx(0.25));
    CHECK(view.GetLayers()[static_cast<usize>(WorldMapLayer::Lights)] == false);
    CHECK(view.GetLayers()[static_cast<usize>(WorldMapLayer::Objects)] == true);
    CHECK(fixture.Workspace.GetSelectedMapArea().isEmpty() == true);
    QToolButton* toggleOrNull = fixture.Workspace.findChild<QToolButton*>(QStringLiteral("worldMapToggle"));
    REQUIRE(toggleOrNull != nullptr);
    CHECK(toggleOrNull->isChecked() == true);
}

TEST_CASE("World Map keeps the last ground summary while a newer one replaces or cancels it",
          "[editor][world][world-map]")
{
    WorldDocument world;
    QString error;
    REQUIRE(LoadWorld(MakeLandmarkWorld(), world, error) == true);
    QString key;
    REQUIRE(EditWorldTerrain(world, MakeFixedEntropySource(), {}, GetDefaultTerrainRecipe(world), key, error) == true);
    WorldMapView view;
    view.resize(MAP_WIDTH_PIXELS, MAP_HEIGHT_PIXELS);
    view.show();
    REQUIRE(QTest::qWaitForWindowExposed(&view) == true);
    view.SetContent(CollectWorldMapFeatures(world, {}, nullptr, {}),
                    {},
                    CollectWorldMapGroundSources(world),
                    1,
                    1,
                    true);
    view.FrameAll();
    view.RequestSummaryNow();
    REQUIRE(QTest::qWaitFor([&view]() { return view.IsSummaryPending() == false; }, SETTLE_MILLISECONDS) == true);
    REQUIRE(view.GetSummary().IsEmpty() == false);
    CHECK(view.GetSummary().Columns <= MAX_WORLD_MAP_SUMMARY_SAMPLES);
    CHECK(view.GetSummary().Columns <= MAP_WIDTH_PIXELS / WORLD_MAP_SUMMARY_PIXELS_PER_SAMPLE + 1);
    CHECK(view.GetSummary().CoveredSamples > 0);
    CHECK(view.IsSummaryStale() == false);
    const WorldMapSummary first = view.GetSummary();

    // A new revision marks the drawn summary stale until its replacement is ready.
    view.SetContent(view.GetFeatures(), {}, CollectWorldMapGroundSources(world), 2, 1, true);
    CHECK(view.IsSummaryStale() == true);
    CHECK(view.GetSummary().Revision == first.Revision);

    // Resizing while a summary runs supersedes it: the stale one is cancelled or rejected, and the last summary stays
    // drawn until the replacement arrives.
    view.RequestSummaryNow();
    const uint64 cancellations = view.GetSummaryCancellationCount();
    const uint64 rejections = view.GetRejectedSummaryCount();
    view.resize(MAP_WIDTH_PIXELS / 2, MAP_HEIGHT_PIXELS);
    view.RequestSummaryNow();
    CHECK(view.GetSummary().IsEmpty() == false);
    CHECK(view.GetSummary().Sequence == first.Sequence);
    REQUIRE(QTest::qWaitFor([&view]() { return view.IsSummaryPending() == false; }, SETTLE_MILLISECONDS) == true);
    CHECK(view.GetSummaryCancellationCount() + view.GetRejectedSummaryCount() > cancellations + rejections);
    CHECK(view.IsSummaryStale() == false);
    CHECK(view.GetSummary().Revision == 2);
    CHECK(view.GetSummary().Columns <= MAP_WIDTH_PIXELS / 2 / WORLD_MAP_SUMMARY_PIXELS_PER_SAMPLE + 1);

    // Cancelling a pending summary keeps the drawn one.
    const WorldMapSummary second = view.GetSummary();
    view.SetContent(view.GetFeatures(), {}, CollectWorldMapGroundSources(world), 3, 1, true);
    view.RequestSummaryNow();
    view.CancelSummary();
    CHECK(view.IsSummaryPending() == false);
    CHECK(view.GetSummary().Sequence == second.Sequence);
    CHECK(view.DescribeSummary().isEmpty() == false);
}
} // namespace ludus::editor::tests
