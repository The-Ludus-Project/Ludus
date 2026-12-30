#include "world_settlement_fixture.h"

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/world_document.h"
#include "internal/world_settlements.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_route_editor.h"
#include "internal/world_terrain_routes.h"
#include "internal/world_terrain_sampled_heights.h"

#include <ludus/content/terrain/terrain_waterways.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QJsonArray>
#include <QListWidget>
#include <QSpinBox>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using foundation::float64;
using foundation::int32;
using foundation::uint32;
constexpr uint32 MILL = 1;
constexpr uint32 PORT = 2;

WorldDocument MakeWorld()
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument document;
    REQUIRE(document.LoadSchema(schema, error) == true);
    REQUIRE(document.New(error) == true);
    return document;
}

TerrainRouteBuild Solve(const QJsonObject& recipe)
{
    TerrainRouteBuild build;
    QString error;
    const bool isSolved = SolveTerrainRoutes(recipe, build, error);
    INFO(error.toStdString());
    REQUIRE(isSolved == true);
    return build;
}

SettlementPlan GetPlan(const TerrainRouteBuild& build, uint32 id)
{
    for (const TerrainRouteReport& report : build.Reports)
    {
        if (report.Id == id)
        {
            return report.Settlement;
        }
    }
    FAIL("Missing settlement");
    return {};
}

TerrainRouteSettings Read(const QJsonObject& recipe)
{
    TerrainRouteSettings settings;
    QString error;
    REQUIRE(ReadTerrainRoutes(recipe, settings, error) == true);
    return settings;
}

template <typename Widget>
Widget* Find(WorldTerrainRouteEditor& inoutEditor, const char* name)
{
    Widget* widgetOrNull = inoutEditor.findChild<Widget*>(QString::fromUtf8(name));
    REQUIRE(widgetOrNull != nullptr);
    return widgetOrNull;
}
} // namespace

QJsonObject tests::MakeSettlementRecipe(const WorldDocument& world, int32 elevationMetres)
{
    QJsonObject recipe;
    for (const QJsonValue value :
         world.Component(GetTerrainComponentId()).value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        recipe.insert(property.value(QStringLiteral("id")).toString(), property.value(QStringLiteral("default")));
    }
    QJsonArray rows;
    for (int32 z = 0; z <= 32; ++z)
    {
        QJsonArray heights;
        for (int32 x = 0; x <= 32; ++x)
        {
            heights.append(elevationMetres);
        }
        rows.append(heights);
    }
    recipe.insert(QStringLiteral("rivers"), false);
    SetSampledTerrainSource({{QStringLiteral("rows"), rows},
                             {QStringLiteral("spacingMetres"), 4},
                             {QStringLiteral("cellsPerPage"), 32},
                             {QStringLiteral("quantumMetres"), 1.0 / 1024}},
                            recipe);
    TerrainRouteSettings settings;
    TerrainRoutePlace mill;
    mill.Name = QStringLiteral("Mill");
    mill.NodeMesh.Id = MILL;
    mill.NodeMesh.PositionMetres = {-32, 0};
    mill.Settlement.IsEnabled = true;
    mill.Settlement.CentreMesh = mill.NodeMesh.PositionMetres;
    mill.Settlement.South = ParcelUse::Farm;
    mill.Settlement.Homes = 3;
    TerrainRoutePlace port;
    port.Name = QStringLiteral("Port");
    port.NodeMesh.Id = PORT;
    port.NodeMesh.PositionMetres = {32, 0};
    port.Settlement.IsEnabled = true;
    port.Settlement.CentreMesh = port.NodeMesh.PositionMetres;
    port.Settlement.North = ParcelUse::Terrace;
    port.Settlement.South = ParcelUse::Terrace;
    settings.Places = {mill, port};
    TerrainPlannedRoute road;
    road.Id = 3;
    road.FromPlace = MILL;
    road.ToPlace = PORT;
    settings.Routes = {road};
    settings.AreasMesh = {{ .CentreMetres = {-50, 10}, .RadiusMetres = 2 }};
    settings.NextId = 4;
    WriteTerrainRoutes(settings, recipe);
    return recipe;
}

TEST_CASE("A solved road supplies two styles, farmland, a common and a clear lane into every house",
          "[editor][world][terrain][settlements]")
{
    const WorldDocument document = MakeWorld();
    const QJsonObject recipe = tests::MakeSettlementRecipe(document);
    const TerrainRouteBuild build = Solve(recipe);
    QList<QRectF> lots;
    for (const uint32 id : {MILL, PORT})
    {
        const SettlementPlan plan = GetPlan(build, id);
        INFO(plan.Summary.toStdString());
        REQUIRE(plan.Parcels.size() == 8);
        CHECK(plan.MissingHomes == 0);
        CHECK(plan.Parcels.first().Use == ParcelUse::Green);
        int32 houses = 0;
        int32 farms = 0;
        for (const SettlementParcel& parcel : plan.Parcels)
        {
            const QRectF lot = parcel.LotMesh;
            CHECK(plan.BoundaryMesh.contains(lot) == true);
            CHECK(lot.intersects(plan.StreetMesh) == false);
            CHECK((lot.bottom() == plan.StreetMesh.top() || lot.top() == plan.StreetMesh.bottom()));
            for (const QRectF& other : lots)
            {
                CHECK(lot.intersects(other) == false);
            }
            lots.append(lot);
            if (parcel.Use == ParcelUse::Vacant)
            {
                CHECK(parcel.PathMesh.isEmpty() == true);
                continue;
            }
            REQUIRE(parcel.PathMesh.size() >= 4);
            CHECK(parcel.PathMesh.first().X == (id == MILL ? -32 : 32));
            CHECK(parcel.PathMesh.first().Z == 0);
            CHECK(static_cast<float64>(parcel.PathMesh[3].X) == lot.center().x());
            CHECK(foundation::math::Abs(parcel.PathMesh[3].Z) == 4);
            if (parcel.Use == ParcelUse::Farm)
            {
                ++farms;
            }
            if (parcel.BuildingMesh.isEmpty() == true)
            {
                continue;
            }
            ++houses;
            CHECK(parcel.Use == (id == MILL ? ParcelUse::Cottage : ParcelUse::Terrace));
            CHECK(lot.adjusted(2, 2, -2, -2).contains(parcel.BuildingMesh) == true);
            CHECK(parcel.BuildingMesh.width() == (id == MILL ? 6 : 8));
            REQUIRE(parcel.PathMesh.size() == 12);
            CHECK(parcel.BuildingMesh.contains(QPointF(static_cast<float64>(parcel.PathMesh.last().X),
                                                       static_cast<float64>(parcel.PathMesh.last().Z))) == true);
            for (qsizetype step = 4; step < parcel.PathMesh.size(); ++step)
            {
                CHECK(static_cast<float64>(parcel.PathMesh[step].X) == lot.center().x());
                CHECK(foundation::math::Abs(parcel.PathMesh[step].Z - parcel.PathMesh[step - 1].Z) <= 1);
            }
            REQUIRE(parcel.Modules.size() == 4);
            for (const content::procedural::FacadeSlot& slot : parcel.Modules)
            {
                CHECK(slot.Identity.Scope == id);
                CHECK(slot.Identity.Span == parcel.Number);
                CHECK((slot.Start.X + slot.Width <= parcel.BuildingMesh.width() / 2 - 1 ||
                       slot.Start.X >= parcel.BuildingMesh.width() / 2 + 1));
            }
        }
        CHECK(houses == (id == MILL ? 3 : 5));
        CHECK(farms == (id == MILL ? 3 : 0));
    }
    const SettlementPlan mill = GetPlan(build, MILL);
    CHECK(mill.Parcels[6].Conflict.contains(QStringLiteral("landmark")) == true);
    CHECK(mill.Parcels[6].Use == ParcelUse::Vacant);
}

TEST_CASE("Parcel pins survive district edits, gate moves, World undo and reordered replay",
          "[editor][world][terrain][settlements]")
{
    WorldDocument document = MakeWorld();
    QJsonObject recipe = tests::MakeSettlementRecipe(document);
    const TerrainRouteBuild original = Solve(recipe);
    QString key;
    QString error;
    REQUIRE(EditWorldTerrain(document, tests::MakeFixedEntropySource(), {}, recipe, key, error) == true);
    const QJsonObject before = document.Draft();
    WorldTerrainRouteEditor editor(nullptr);
    editor.SetRecipe(recipe);
    Find<QListWidget>(editor, "worldTerrainRouteList")->setCurrentRow(1);
    editor.SetBuild(Solve(recipe));
    Find<QComboBox>(editor, "settlementParcel")->setCurrentIndex(4);
    Find<QComboBox>(editor, "settlementPin")->setCurrentIndex(static_cast<int32>(ParcelUse::Terrace));
    Find<QSpinBox>(editor, "settlementHomes")->setValue(1);
    Find<QDoubleSpinBox>(editor, "worldTerrainRouteX")->setValue(36);
    editor.WriteRecipe(recipe);
    const TerrainRouteBuild changed = Solve(recipe);
    const SettlementPlan port = GetPlan(changed, PORT);
    CHECK(GetPlan(changed, MILL) == GetPlan(original, MILL));
    REQUIRE(port.Parcels.size() == 8);
    const SettlementParcel& pin = port.Parcels[4];
    REQUIRE(pin.Use == ParcelUse::Terrace);
    CHECK(pin.Modules == GetPlan(original, PORT).Parcels[4].Modules);
    CHECK(pin.BuildingMesh == GetPlan(original, PORT).Parcels[4].BuildingMesh);
    REQUIRE(pin.PathMesh.isEmpty() == false);
    CHECK(pin.PathMesh.first().X == 36);
    CHECK(port.Parcels[1].Use == ParcelUse::Vacant);
    QString updated;
    REQUIRE(EditWorldTerrain(document, tests::MakeFixedEntropySource(), key, recipe, updated, error) == true);
    REQUIRE(document.Undo() == true);
    CHECK(document.Draft() == before);
    REQUIRE(document.Redo() == true);
    WorldDocument reopened = MakeWorld();
    REQUIRE(reopened.Load(document.Encode(), error) == true);
    QJsonObject saved =
        reopened.Entity(key).value(QStringLiteral("components")).toObject().value(GetTerrainComponentId()).toObject();
    TerrainRouteSettings settings = Read(saved);
    settings.Places.swapItemsAt(0, 1);
    WriteTerrainRoutes(settings, saved);
    const TerrainRouteBuild replay = Solve(saved);
    CHECK(GetPlan(replay, PORT) == port);
    CHECK(GetPlan(replay, MILL) == GetPlan(original, MILL));
    settings.Places[0].Settlement.Homes = MAX_SETTLEMENT_PARCELS + 1;
    WriteTerrainRoutes(settings, saved);
    CHECK(ReadTerrainRoutes(saved, settings, error) == false);
    CHECK(settings.Places.first().Settlement.Homes == MAX_SETTLEMENT_PARCELS + 1);
}

TEST_CASE("Unfilled demand, conflicting pins and lost access are visible and reversible",
          "[editor][world][terrain][settlements]")
{
    QJsonObject recipe = tests::MakeSettlementRecipe(MakeWorld());
    TerrainRouteSettings settings = Read(recipe);
    settings.Places[0].Settlement.Pins[6] = ParcelUse::Terrace;
    settings.Places[0].Settlement.Homes = 9;
    WorldTerrainRouteEditor editor(nullptr);
    const auto show = [&]() {
        WriteTerrainRoutes(settings, recipe);
        editor.SetRecipe(recipe);
        Find<QListWidget>(editor, "worldTerrainRouteList")->setCurrentRow(0);
        editor.SetBuild(Solve(recipe));
        Find<QComboBox>(editor, "settlementParcel")->setCurrentIndex(6);
        return editor.DescribeSettlement();
    };
    const QJsonObject committed = recipe;
    CHECK(DescribeRemovedSettlements(committed, committed).isEmpty() == true);
    CHECK(DescribeRemovedSettlements(committed, {}).contains(QStringLiteral("Mill (#1)")) == true);
    const QString locked = show();
    CHECK(locked.contains(QStringLiteral("pin conflict")) == true);
    CHECK(locked.contains(QStringLiteral("6 unfilled")) == true);
    settings.AreasMesh.clear();
    CHECK(show().contains(QStringLiteral("SW 2 · Terrace")) == true);
    settings.Places[1].Settlement.CentreMesh.X = 0;
    CHECK(show().contains(QStringLiteral("overlapping")) == true);
    settings.Places[1].Settlement.CentreMesh.X = 32;
    settings.Routes.clear();
    CHECK(show().contains(QStringLiteral("disconnected")) == true);
    CHECK(GetPlan(Solve(recipe), MILL).Parcels[6].PathMesh.isEmpty() == true);
}

TEST_CASE("A wet corner, a bank exclusion or a steep triangle vetoes the lot before assembly",
          "[editor][world][terrain][settlements]")
{
    namespace terrain = content::terrain;
    const QJsonObject recipe = tests::MakeSettlementRecipe(MakeWorld());
    const TerrainRouteSettings settings = Read(recipe);
    TerrainBuild ground;
    QString error;
    REQUIRE(BuildTerrainGround(recipe, ground, error) == true);
    // The accepted route runs on Z = 0. Points use metres relative to the (-64, -64) sample.
    terrain::TerrainRoutes routes;
    terrain::TerrainRoute road;
    road.Edge = settings.Routes.first().Id;
    road.Status = terrain::TerrainRouteEdgeStatus::Routed;
    road.PointCount = 2;
    REQUIRE(routes.Routes.TryAdd(road) == true);
    REQUIRE(routes.PointsMetres.TryAdd(foundation::math::Vector3{32, 0, 64}) == true);
    REQUIRE(routes.PointsMetres.TryAdd(foundation::math::Vector3{96, 0, 64}) == true);
    const auto inspect = [&]() {
        TerrainRouteBuild build;
        TerrainRouteReport report;
        report.Id = MILL;
        build.Reports.append(report);
        PlanSettlements(settings, ground, routes, build);
        const SettlementPlan plan = GetPlan(build, MILL);
        REQUIRE(plan.Parcels.size() == 8);
        return plan.Parcels[1];
    };
    REQUIRE(inspect().Use == ParcelUse::Cottage);
    // NE 1 occupies [-32,-20] x [-16,-4]. Test the interior and the first wet cell beyond the rear.
    const qsizetype inside = 13 * 33 + 10;
    SECTION("a needle between corners")
    {
        ground.Mesh.Positions[inside].Y = 2;
        CHECK(inspect().Conflict.contains(QStringLiteral("steep")) == true);
    }
    SECTION("authored water clearance")
    {
        ground.Waterways.Exclusions.fill(0, ground.Mesh.Positions.size());
        ground.Waterways.Exclusions[inside] = terrain::TERRAIN_EXCLUSION_BANK;
        CHECK(inspect().Conflict.contains(QStringLiteral("bank")) == true);
    }
    SECTION("wet ground beyond the rear")
    {
        const qsizetype shore = 11 * 33 + 10;
        ground.WaterLevels.IsWet.fill(0, ground.Mesh.Positions.size());
        ground.WaterLevels.LevelMesh.fill(0, ground.Mesh.Positions.size());
        ground.WaterLevels.IsWet[shore] = 1;
        ground.WaterLevels.LevelMesh[shore] = 1;
        CHECK(inspect().Conflict.contains(QStringLiteral("water setback")) == true);
        ground.WaterLevels.LevelMesh[shore] = 0;
        CHECK(inspect().Use == ParcelUse::Cottage);
        ground.WaterLevels.LevelMesh[shore] = 1;
    }
    const SettlementParcel refused = inspect();
    CHECK(refused.Modules.isEmpty() == true);
    CHECK(refused.PathMesh.isEmpty() == true);
    CHECK(refused.Use == ParcelUse::Vacant);
}
} // namespace ludus::editor
