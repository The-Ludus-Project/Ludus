// Planned roads and trails of World terrain: three destinations over a ridge and a river, taken through the recipe,
// the solve's reports, the Terrain panel and saving. The solver's own contracts are covered by
// modules/content/terrain/tests/terrain_routes_tests.cpp.

#include "viewport_fixture.h"

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/editor_camera_controller.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_routes.h"
#include "internal/world_terrain_sampled_heights.h"
#include "internal/world_workspace.h"
#include "world_settlement_fixture.h"

#include <ludus/content/terrain/terrain_routes.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWindow>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace terrain = content::terrain;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

constexpr int32 WAIT_MILLISECONDS = 30000;
constexpr int32 SAMPLES = 33;
constexpr float32 SPACING = 4;
constexpr float32 HALF_EXTENT = 64;
constexpr uint32 WEST = 1;
constexpr uint32 NORTH = 2;
constexpr uint32 SOUTH = 3;

/// A ridge with a low pass runs north to south at X = -16, and a valley with a river lies east of it at X = 32. A crag
/// above the river's head closes the way around it.
[[nodiscard]] QJsonObject MakeRidgeAndRiverSource()
{
    QJsonArray rows;
    for (int32 row = 0; row < SAMPLES; ++row)
    {
        QJsonArray heights;
        for (int32 column = 0; column < SAMPLES; ++column)
        {
            const float32 x = (static_cast<float32>(column) * SPACING) - HALF_EXTENT;
            const float32 z = (static_cast<float32>(row) * SPACING) - HALF_EXTENT;
            const float32 crest = 3 + (math::Abs(z) * 0.1F);
            const float32 ridge = crest * math::Max(1 - (math::Abs(x + 16) / 32), 0.0F);
            const float32 valley = math::Min(math::Abs(x - 32), 24.0F) * 0.08F;
            const float32 crag =
                16 * math::Max(1 - (math::Abs(x - 32) / 12), 0.0F) * math::Min(math::Max((-z - 32) / 12, 0.0F), 1.0F);
            heights.append(static_cast<float64>(10 + ridge + valley + crag - (z * 0.02F)));
        }
        rows.append(heights);
    }
    return {{QStringLiteral("rows"), rows},
            {QStringLiteral("spacingMetres"), static_cast<float64>(SPACING)},
            {QStringLiteral("cellsPerPage"), SAMPLES - 1},
            {QStringLiteral("quantumMetres"), 1.0 / 1024}};
}

[[nodiscard]] WorldDocument MakeWorld()
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    return world;
}

[[nodiscard]] QJsonObject MakeRecipe(const WorldDocument& world)
{
    QJsonObject recipe;
    for (const QJsonValue value :
         world.Component(GetTerrainComponentId()).value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        recipe.insert(property.value(QStringLiteral("id")).toString(), property.value(QStringLiteral("default")));
    }
    recipe.insert(QStringLiteral("rivers"), true);
    recipe.insert(QStringLiteral("riverSource"), 0.05);
    SetSampledTerrainSource(MakeRidgeAndRiverSource(), recipe);
    return recipe;
}

[[nodiscard]] TerrainRoutePlace MakeAnchor(uint32 id, const QString& name, math::Vector2 positionMesh)
{
    TerrainRoutePlace place;
    place.NodeMesh.Id = id;
    place.NodeMesh.PositionMetres = positionMesh;
    place.Name = name;
    return place;
}

/// One destination west of the ridge and two east of the river.
[[nodiscard]] TerrainRouteSettings MakeDestinations()
{
    TerrainRouteSettings settings;
    settings.Places = {MakeAnchor(WEST, QStringLiteral("Mill"), {-56, 0}),
                       MakeAnchor(NORTH, QStringLiteral("Harbour"), {56, -40}),
                       MakeAnchor(SOUTH, {}, {56, 40})};
    settings.NextId = SOUTH + 1;
    return settings;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the route, then its ends in walking order.
[[nodiscard]] TerrainPlannedRoute MakeRoute(uint32 id, uint32 fromPlace, uint32 toPlace)
{
    TerrainPlannedRoute route;
    route.Id = id;
    route.FromPlace = fromPlace;
    route.ToPlace = toPlace;
    return route;
}

[[nodiscard]] QJsonObject WithRoutes(QJsonObject recipe, const TerrainRouteSettings& settings)
{
    WriteTerrainRoutes(settings, recipe);
    return recipe;
}

[[nodiscard]] TerrainRouteSettings Propose(const QJsonObject& recipe)
{
    TerrainRouteSettings settings;
    QString error;
    const bool isProposed = ProposeTerrainRoutes(recipe, TerrainRouteClassKind::Road, settings, error);
    INFO(error.toStdString());
    REQUIRE(isProposed == true);
    return settings;
}

[[nodiscard]] TerrainRouteBuild Solve(const QJsonObject& recipe)
{
    TerrainRouteBuild build;
    QString error;
    const bool isSolved = SolveTerrainRoutes(recipe, build, error);
    INFO(error.toStdString());
    REQUIRE(isSolved == true);
    return build;
}

[[nodiscard]] TerrainRouteReport FindReport(const TerrainRouteBuild& build, uint32 id)
{
    for (const TerrainRouteReport& report : build.Reports)
    {
        if (report.Id == id)
        {
            return report;
        }
    }
    FAIL("No report for the ID");
    return {};
}

[[nodiscard]] QJsonObject GetRecipe(const WorldDocument& world, const QString& key)
{
    return world.Entity(key).value(QStringLiteral("components")).toObject().value(GetTerrainComponentId()).toObject();
}
} // namespace

TEST_CASE("Planned routes round trip through the terrain recipe", "[editor][world][terrain][routes]")
{
    const WorldDocument world = MakeWorld();
    const QJsonObject plain = MakeRecipe(world);
    TerrainRouteSettings settings = MakeDestinations();
    TerrainPlannedRoute route = MakeRoute(4, WEST, NORTH);
    route.Class = TerrainRouteClassKind::Trail;
    route.IsLocked = true;
    route.WaypointsMesh = {{0, -8}, {40, -20}};
    settings.Routes = {route};
    settings.AreasMesh = {{ .CentreMetres = {0, 48}, .RadiusMetres = 6 }};
    settings.Classes[0].MaximumGrade = 0.15F;
    settings.NextId = 5;
    QJsonObject recipe = WithRoutes(plain, settings);
    CHECK(recipe.value(QStringLiteral("version")).toInt() == 8);
    CHECK(CountTerrainPayloadFields(recipe) == CountTerrainPayloadFields(plain) + 1);
    QString error;
    REQUIRE(ValidateTerrainRecipe(recipe, error) == true);
    TerrainRouteSettings read;
    REQUIRE(ReadTerrainRoutes(recipe, read, error) == true);
    CHECK(WithRoutes(plain, read) == recipe);
    CHECK(DescribeTerrainRoutePlace(read, NORTH) == QStringLiteral("Harbour"));
    CHECK(DescribeTerrainRoutePlace(read, SOUTH) == QStringLiteral("Anchor 3"));

    SECTION("planning leaves the terrain as it was")
    {
        TerrainBuild before;
        TerrainBuild after;
        REQUIRE(BuildTerrain(plain, before, error) == true);
        REQUIRE(BuildTerrain(recipe, after, error) == true);
        CHECK(before.Mesh.Positions == after.Mesh.Positions);
        CHECK(before.Water.Positions == after.Water.Positions);
        recipe.remove(TERRAIN_ROUTES_FIELD);
        SetTerrainRecipeVersion(recipe);
        CHECK(recipe == plain);
    }

    SECTION("malformed entries are refused with their number")
    {
        settings.Places[1].NodeMesh.PositionMetres.X = 100;
        CHECK(ValidateTerrainRecipe(WithRoutes(plain, settings), error) == false);
        CHECK(error.contains(QStringLiteral("place 2")) == true);
        settings = MakeDestinations();
        settings.Routes = {MakeRoute(WEST, NORTH, SOUTH)};
        CHECK(ValidateTerrainRecipe(WithRoutes(plain, settings), error) == false);
        CHECK(error.contains(QStringLiteral("repeat an ID")) == true);
        settings.Routes = {MakeRoute(4, WEST, 40)};
        settings.NextId = 50;
        CHECK(ValidateTerrainRecipe(WithRoutes(plain, settings), error) == false);
        settings.Routes.clear();
        settings.Classes[1].CrossingCostPerMetre = 0.5F;
        CHECK(ValidateTerrainRecipe(WithRoutes(plain, settings), error) == false);
        CHECK(error.contains(QStringLiteral("trail rules")) == true);
        QJsonObject unknown = recipe.value(TERRAIN_ROUTES_FIELD).toObject();
        unknown.insert(QStringLiteral("streets"), 1);
        recipe.insert(TERRAIN_ROUTES_FIELD, unknown);
        CHECK(ValidateTerrainRecipe(recipe, error) == false);
    }

    SECTION("a smaller footprint drops only what it leaves outside")
    {
        QJsonObject smaller = recipe;
        CHECK(RemoveClippedTerrainRoutes(recipe, smaller) == 0);
        smaller.insert(QStringLiteral("depth"), 88);
        // The protected area is outside; both destinations are inside.
        CHECK(RemoveClippedTerrainRoutes(recipe, smaller) == 1);
        smaller = recipe;
        smaller.insert(QStringLiteral("width"), 100);
        // All three places are outside, and the route goes with its ends.
        CHECK(RemoveClippedTerrainRoutes(recipe, smaller) == 4);
        REQUIRE(ReadTerrainRoutes(smaller, read, error) == true);
        CHECK(read.Places.isEmpty() == true);
        CHECK(read.AreasMesh.size() == 1);
        CHECK(read.NextId == 5);
    }
}

TEST_CASE("A proposal connects the destinations and names its crossings unverified", "[editor][world][terrain][routes]")
{
    const WorldDocument world = MakeWorld();
    const QJsonObject plain = MakeRecipe(world);
    const TerrainRouteSettings proposed = Propose(WithRoutes(plain, MakeDestinations()));
    REQUIRE(proposed.Places.size() >= 3);
    REQUIRE(proposed.Routes.size() >= 2);
    CHECK(proposed.Places.first().Name == QStringLiteral("Mill"));
    const TerrainRouteBuild build = Solve(WithRoutes(plain, proposed));
    INFO(build.Summary.toStdString());
    CHECK(build.Summary.contains(QStringLiteral("only if the crossings are built")) == true);
    CHECK(build.Summary.contains(QStringLiteral("not every possible route")) == true);
    qsizetype crossings = 0;
    for (const TerrainPlannedRoute& route : proposed.Routes)
    {
        const TerrainRouteReport report = FindReport(build, route.Id);
        INFO(report.Text.toStdString());
        CHECK(report.State.endsWith(QStringLiteral(" m")) == true);
        CHECK(report.LinesMesh.isEmpty() == false);
        CHECK(report.SelectedLinesMesh.size() == 2);
        if (report.Text.contains(QStringLiteral("Proposed crossings: bridge")) == true)
        {
            ++crossings;
            CHECK(report.Text.contains(QStringLiteral("unverified")) == true);
            CHECK(report.LinesMesh.size() >= 5);
        }
    }
    CHECK(crossings >= 1);

    SECTION("a spline reroutes one branch and a new proposal keeps it")
    {
        TerrainRouteSettings rerouted = proposed;
        TerrainPlannedRoute& branch = rerouted.Routes.last();
        const math::Vector2 fromMesh = [&]() -> math::Vector2 {
            for (const TerrainRoutePlace& place : rerouted.Places)
            {
                if (place.NodeMesh.Id == branch.FromPlace)
                {
                    return place.NodeMesh.PositionMetres;
                }
            }
            return {};
        }();
        branch.WaypointsMesh = {fromMesh + math::Vector2{-8, 8}};
        for (TerrainRoutePlace& place : rerouted.Places)
        {
            place.NodeMesh.IsLocked = place.NodeMesh.Kind == terrain::TerrainRouteNodeKind::Junction;
        }
        const TerrainRouteBuild after = Solve(WithRoutes(plain, rerouted));
        for (const TerrainPlannedRoute& route : rerouted.Routes)
        {
            const bool isBranch = route.Id == branch.Id;
            CHECK((FindReport(after, route.Id).LinesMesh == FindReport(build, route.Id).LinesMesh) ==
                  (isBranch == false));
        }
        const TerrainRouteSettings again = Propose(WithRoutes(plain, rerouted));
        CHECK(WithRoutes(plain, again) == WithRoutes(plain, rerouted));
    }

    SECTION("too few places are refused with the next step")
    {
        TerrainRouteSettings single = MakeDestinations();
        single.Places.resize(1);
        TerrainRouteSettings unchanged = proposed;
        QString error;
        CHECK(ProposeTerrainRoutes(WithRoutes(plain, single), TerrainRouteClassKind::Road, unchanged, error) == false);
        CHECK(error.contains(QStringLiteral("at least two anchors")) == true);
        CHECK(unchanged.Routes.size() == proposed.Routes.size());
    }
}

TEST_CASE("Each offered rule change admits the refused route", "[editor][world][terrain][routes]")
{
    const WorldDocument world = MakeWorld();
    const QJsonObject plain = MakeRecipe(world);
    TerrainRouteSettings settings = MakeDestinations();
    settings.Routes = {MakeRoute(4, WEST, NORTH)};
    settings.NextId = 5;
    QString expected;
    SECTION("water that roads may not cross")
    {
        settings.Classes[0].Crossing = terrain::TerrainCrossingPolicy::None;
        expected = QStringLiteral("Bridge water on roads");
    }
    SECTION("a ridge steeper than the limit")
    {
        settings.Classes[0].MaximumGrade = 0.05F;
        settings.Classes[0].MaximumEarthworkMetres = 0.5F;
        expected = QStringLiteral("% grades on roads");
    }
    SECTION("a protected area across the only way")
    {
        settings.AreasMesh = {{ .CentreMetres = {-16, 0}, .RadiusMetres = 70 }};
        settings.Places[0].NodeMesh.PositionMetres = {-60, -60};
        settings.Places[1].NodeMesh.PositionMetres = {60, 60};
        settings.AreasMesh.first().RadiusMetres = 60;
        expected = QStringLiteral("Remove protected area 1");
    }
    const TerrainRouteBuild refused = Solve(WithRoutes(plain, settings));
    const TerrainRouteReport report = FindReport(refused, 4);
    INFO(report.Text.toStdString());
    CHECK(report.State == QStringLiteral("no route"));
    CHECK(report.LinesMesh.size() > 2);
    REQUIRE(report.Repairs.isEmpty() == false);
    bool hasExpected = false;
    for (const TerrainRouteRepair& repair : report.Repairs)
    {
        INFO(repair.Action.toStdString());
        CHECK(report.Text.contains(repair.Action) == true);
        CHECK(repair.Consequence.isEmpty() == false);
        const TerrainRouteReport admitted = FindReport(Solve(WithRoutes(plain, repair.Settings)), 4);
        CHECK(admitted.State.endsWith(QStringLiteral(" m")) == true);
        hasExpected = hasExpected == true || repair.Action.contains(expected) == true;
    }
    CHECK(hasExpected == true);
}

TEST_CASE("The Terrain panel plans, reroutes and saves a network", "[editor][world][terrain][routes]")
{
#if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("routes.world.json"));
    WorldDocument world = MakeWorld();
    // The network starts with the outer destinations; the middle one is placed by hand.
    TerrainRouteSettings destinations = MakeDestinations();
    destinations.Classes[0].Crossing = terrain::TerrainCrossingPolicy::None;
    QString key;
    QString error;
    const bool isAdded = EditWorldTerrain(world,
                                          tests::MakeFixedEntropySource(),
                                          {},
                                          WithRoutes(MakeRecipe(world), destinations),
                                          key,
                                          error);
    INFO(error.toStdString());
    REQUIRE(isAdded == true);
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = world.Encode();
        REQUIRE(file.write(bytes) == bytes.size());
    }
    WorldWorkspace workspace;
    workspace.SetEntropySource(tests::MakeFixedEntropySource());
    workspace.SetProject(root, 1);
    REQUIRE(workspace.Open(path) == true);
    QWidget properties;
    workspace.TakePropertiesPanel(&properties)->hide();
    workspace.show();
    REQUIRE(workspace.SelectEntity(key) == true);
    const QJsonObject committed = workspace.Document().Draft();

    RenderPanel* renderOrNull = workspace.findChild<RenderPanel*>();
    QWidget* panelOrNull = workspace.findChild<QWidget*>(QStringLiteral("worldTerrainPanel"));
    REQUIRE(renderOrNull != nullptr);
    REQUIRE(panelOrNull != nullptr);
    const auto findButton = [panelOrNull](const char* name) -> QPushButton* {
        QPushButton* buttonOrNull = panelOrNull->findChild<QPushButton*>(QString::fromUtf8(name));
        REQUIRE(buttonOrNull != nullptr);
        return buttonOrNull;
    };
    QPushButton* commit = findButton("worldTerrainCommit");
    QPushButton* propose = findButton("worldTerrainRoutePropose");
    QPushButton* addAnchor = findButton("worldTerrainRouteAddAnchor");
    QPushButton* addWaypoint = findButton("worldTerrainRouteAddWaypoint");
    QPushButton* repair = findButton("worldTerrainRouteRepair");
    QPushButton* remove = findButton("worldTerrainRouteRemove");
    QCheckBox* planOrNull = panelOrNull->findChild<QCheckBox*>(QStringLiteral("worldTerrainRoutePlan"));
    QCheckBox* lockedOrNull = panelOrNull->findChild<QCheckBox*>(QStringLiteral("worldTerrainRouteLocked"));
    QLineEdit* nameOrNull = panelOrNull->findChild<QLineEdit*>(QStringLiteral("worldTerrainRouteName"));
    QDoubleSpinBox* positionOrNull = panelOrNull->findChild<QDoubleSpinBox*>(QStringLiteral("worldTerrainRouteX"));
    QListWidget* listOrNull = panelOrNull->findChild<QListWidget*>(QStringLiteral("worldTerrainRouteList"));
    const QLabel* reportOrNull = panelOrNull->findChild<QLabel*>(QStringLiteral("worldTerrainRouteReport"));
    const QLabel* statusOrNull = panelOrNull->findChild<QLabel*>(QStringLiteral("worldTerrainStatus"));
    REQUIRE(planOrNull != nullptr);
    REQUIRE(lockedOrNull != nullptr);
    REQUIRE(nameOrNull != nullptr);
    REQUIRE(positionOrNull != nullptr);
    REQUIRE(listOrNull != nullptr);
    REQUIRE(reportOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    PreviewViewport& viewport = renderOrNull->GetViewport();
    ViewportObjectInteraction& interaction = viewport.GetObjectInteraction();
    const auto waitForReady = [commit]() -> bool {
        return QTest::qWaitFor([commit]() { return commit->isEnabled(); }, WAIT_MILLISECONDS);
    };
    // A report that no longer names the preview, the solve or the proposal belongs to the current draft.
    const auto waitForRoutes = [&]() -> bool {
        return waitForReady() == true && QTest::qWaitFor(
                                             [reportOrNull]() {
                                                 const QString text = reportOrNull->text();
                                                 return text.startsWith(QStringLiteral("Routes update")) == false &&
                                                        text.startsWith(QStringLiteral("Solving")) == false &&
                                                        text.startsWith(QStringLiteral("Proposing")) == false;
                                             },
                                             WAIT_MILLISECONDS) == true;
    };
    const auto findRow = [listOrNull](const QString& text) -> int32 {
        for (int32 row = 0; row < listOrNull->count(); ++row)
        {
            if (listOrNull->item(row)->text().contains(text) == true)
            {
                return row;
            }
        }
        return -1;
    };

    viewport.GetEditTerrainAction().trigger();
    REQUIRE(panelOrNull->isVisible() == true);
    REQUIRE(waitForRoutes() == true);
    CHECK(planOrNull->isChecked() == true);
    REQUIRE(listOrNull->count() == 3);
    CHECK(reportOrNull->text().contains(QStringLiteral("no routes")) == true);
    CHECK(interaction.GetTerrainRouteLineCount() == 3);

    // Roads that avoid water cannot reach the far bank. The report names the changes that would.
    propose->click();
    REQUIRE(QTest::qWaitFor([&]() { return listOrNull->count() > 3; }, WAIT_MILLISECONDS) == true);
    REQUIRE(waitForRoutes() == true);
    INFO(reportOrNull->text().toStdString());
    CHECK(reportOrNull->text().contains(QStringLiteral("refused")) == true);
    const int32 refused = findRow(QStringLiteral("no route"));
    REQUIRE(refused >= 0);
    listOrNull->setCurrentRow(refused);
    REQUIRE(repair->isVisibleTo(panelOrNull) == true);
    // The bridge leaves a shorter road than the grade that would climb around the river.
    REQUIRE(repair->menu()->actions().size() >= 2);
    CHECK(repair->menu()->actions().first()->text().startsWith(QStringLiteral("Bridge water")) == true);
    const auto answerRepair = [&](bool shouldAccept) -> void {
        QAction* bridgeOrNull = nullptr;
        for (QAction* action : repair->menu()->actions())
        {
            bridgeOrNull = action->text().startsWith(QStringLiteral("Bridge water")) == true ? action : bridgeOrNull;
        }
        REQUIRE(bridgeOrNull != nullptr);
        bool isAnswered = false;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, &workspace, [&]() {
            const QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (boxOrNull == nullptr || isAnswered == true)
            {
                return;
            }
            isAnswered = true;
            CHECK(boxOrNull->defaultButton() == boxOrNull->button(QMessageBox::Cancel));
            CHECK(boxOrNull->text().contains(QStringLiteral("unverified")) == true);
            for (QAbstractButton* button : boxOrNull->buttons())
            {
                if ((boxOrNull->buttonRole(button) == QMessageBox::AcceptRole) == shouldAccept)
                {
                    button->click();
                    return;
                }
            }
        });
        poll.start(5);
        bridgeOrNull->trigger();
        REQUIRE(QTest::qWaitFor([&]() { return isAnswered; }, WAIT_MILLISECONDS) == true);
        QApplication::processEvents();
    };
    answerRepair(false);
    CHECK(findRow(QStringLiteral("no route")) >= 0);
    answerRepair(true);
    REQUIRE(waitForRoutes() == true);
    CHECK(findRow(QStringLiteral("no route")) == -1);

    // With bridges allowed, a new proposal connects everything and says what that depends on.
    propose->click();
    REQUIRE(waitForRoutes() == true);
    listOrNull->setCurrentRow(-1);
    CHECK(reportOrNull->text().contains(QStringLiteral("only if the crossings are built")) == true);
    CHECK(workspace.Document().Draft() == committed);

    // Nothing is left to propose. The panel says so and shows the report again.
    propose->click();
    REQUIRE(waitForRoutes() == true);
    CHECK(statusOrNull->text().contains(QStringLiteral("matches the planned network")) == true);
    CHECK(reportOrNull->text().contains(QStringLiteral("only if the crossings are built")) == true);

    // Place a fourth destination in the viewport and name it.
    interaction.SetActive(true);
    renderOrNull->Preview().SetAxisView(EditorAxisView::Top);
    interaction.ClearPresentedView();
    const QRectF framePixel(0, 0, 800, 600);
    addAnchor->click();
    CHECK(statusOrNull->text().contains(QStringLiteral("Click dry ground")) == true);
    const int32 before = listOrNull->count();
    REQUIRE(interaction.Hover(framePixel.center(), framePixel) == true);
    REQUIRE(interaction.Press(framePixel.center(), framePixel) == true);
    CHECK(addAnchor->isChecked() == false);
    REQUIRE(listOrNull->count() == before + 1);
    nameOrNull->setText(QStringLiteral("Chapel"));
    QTest::keyClick(nameOrNull, Qt::Key_Return);
    REQUIRE(findRow(QStringLiteral("Chapel")) >= 0);
    REQUIRE(waitForRoutes() == true);

    // Reroute one route through a waypoint. It is kept from now on, and the others keep their rows.
    const auto getRouteRows = [&]() -> QStringList {
        QStringList rows;
        for (int32 row = 0; row < listOrNull->count(); ++row)
        {
            if (listOrNull->item(row)->text().startsWith(QStringLiteral("Road ")) == true)
            {
                rows.append(listOrNull->item(row)->text());
            }
        }
        return rows;
    };
    const QStringList routesBefore = getRouteRows();
    REQUIRE(routesBefore.size() >= 2);
    listOrNull->setCurrentRow(findRow(routesBefore.first()));
    CHECK(lockedOrNull->isChecked() == false);
    addWaypoint->click();
    REQUIRE(interaction.Hover(framePixel.center() + QPointF(20, 10), framePixel) == true);
    REQUIRE(interaction.Press(framePixel.center() + QPointF(20, 10), framePixel) == true);
    REQUIRE(waitForRoutes() == true);
    REQUIRE(findRow(QStringLiteral("Waypoint 1")) >= 0);
    const QStringList routesAfter = getRouteRows();
    REQUIRE(routesAfter.size() == routesBefore.size());
    CHECK(routesAfter.first() != routesBefore.first());
    CHECK(routesAfter.mid(1) == routesBefore.mid(1));
    listOrNull->setCurrentRow(findRow(QStringLiteral("Waypoint 1")) - 1);
    CHECK(lockedOrNull->isChecked() == true);
    CHECK(lockedOrNull->isEnabled() == false);

    // Apply, undo, redo and reopen.
    commit->click();
    REQUIRE(panelOrNull->isHidden() == true);
    CHECK(interaction.GetTerrainRouteLineCount() == 0);
    const QJsonObject applied = workspace.Document().Draft();
    CHECK(applied != committed);
    workspace.Undo();
    CHECK(workspace.Document().Draft() == committed);
    workspace.Redo();
    CHECK(workspace.Document().Draft() == applied);
    REQUIRE(workspace.Save() == true);
    const TerrainRouteBuild saved = Solve(GetRecipe(workspace.Document(), key));
    REQUIRE(workspace.Open(path) == true);
    CHECK(workspace.Document().Draft() == applied);
    const TerrainRouteBuild reopened = Solve(GetRecipe(workspace.Document(), key));
    REQUIRE(saved.Reports.size() == reopened.Reports.size());
    for (qsizetype index = 0; index < saved.Reports.size(); ++index)
    {
        CHECK(saved.Reports[index].LinesMesh == reopened.Reports[index].LinesMesh);
        CHECK(saved.Reports[index].Text == reopened.Reports[index].Text);
    }

    // Removing a place takes its routes; turning planning off asks before it drops the saved network.
    REQUIRE(workspace.SelectEntity(key) == true);
    viewport.GetEditTerrainAction().trigger();
    REQUIRE(waitForRoutes() == true);
    CHECK(listOrNull->count() == before + 2);
    listOrNull->setCurrentRow(0);
    CHECK(remove->text().startsWith(QStringLiteral("Remove with its")) == true);
    planOrNull->setChecked(false);
    CHECK(interaction.GetTerrainRouteLineCount() == 0);
    REQUIRE(waitForReady() == true);
    QTimer::singleShot(0, &workspace, []() {
        const QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(boxOrNull != nullptr);
        CHECK(boxOrNull->text().contains(QStringLiteral("Planning of roads and trails is off")) == true);
        boxOrNull->button(QMessageBox::Cancel)->click();
    });
    commit->click();
    CHECK(panelOrNull->isVisible() == true);
    CHECK(workspace.Document().Draft() == applied);
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
namespace
{
/// Deadline for a World's first native graph frame, which prepares the project graph's pipelines cold.
constexpr int32 COLD_GRAPH_WAIT_MILLISECONDS = 120000;
/// How long the viewport must present nothing new before a frame is read back.
constexpr int32 QUIET_MILLISECONDS = 500;
/// Half-width of the pixel square searched for a line around a projected vertex.
constexpr int32 LINE_SEARCH_PIXELS = 3;
/// Smallest change of one 8-bit colour channel that counts as a drawn line.
constexpr int32 LINE_CHANNEL_CHANGE = 24;

template <typename Predicate>
[[nodiscard]] bool ServiceUntil(RendererWorkspace& inoutRenderer, Predicate predicate, int32 timeoutMilliseconds)
{
    QElapsedTimer deadline;
    deadline.start();
    while (deadline.elapsed() < timeoutMilliseconds)
    {
        inoutRenderer.ServicePreview();
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        if (predicate() == true)
        {
            return true;
        }
        QTest::qSleep(1);
    }
    return predicate();
}

/// Read the presented viewport, including its overlay, once it stops presenting new frames.
[[nodiscard]] QImage ReadSettledFrame(RendererWorkspace& inoutRenderer, const PreviewViewport& viewport)
{
    uint64 frames = viewport.PresentedFrames();
    QElapsedTimer quiet;
    quiet.start();
    const bool isQuiet = ServiceUntil(
        inoutRenderer,
        [&]() {
            if (viewport.PresentedFrames() != frames)
            {
                frames = viewport.PresentedFrames();
                quiet.start();
            }
            return quiet.elapsed() >= QUIET_MILLISECONDS;
        },
        COLD_GRAPH_WAIT_MILLISECONDS);
    REQUIRE(isQuiet == true);
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport") && window->isExposed() == true)
        {
            return static_cast<QQuickWindow*>(window)->grabWindow();
        }
    }
    return {};
}

[[nodiscard]] bool
HasLineAt(const QImage& withLines, const QImage& withoutLines, QPoint centrePixel, int32 searchPixels)
{
    for (int32 y = -searchPixels; y <= searchPixels; ++y)
    {
        for (int32 x = -searchPixels; x <= searchPixels; ++x)
        {
            const QPoint pixel = centrePixel + QPoint(x, y);
            if (withLines.rect().contains(pixel) == false)
            {
                continue;
            }
            const QColor drawn = withLines.pixelColor(pixel);
            const QColor plain = withoutLines.pixelColor(pixel);
            if (qAbs(drawn.red() - plain.red()) >= LINE_CHANNEL_CHANGE ||
                qAbs(drawn.green() - plain.green()) >= LINE_CHANNEL_CHANGE ||
                qAbs(drawn.blue() - plain.blue()) >= LINE_CHANNEL_CHANGE)
            {
                return true;
            }
        }
    }
    return false;
}

/// Compare the viewport with and without its route lines at every projected line vertex, and save the drawn frame
/// when LUDUS_TERRAIN_TRIAL names a directory.
void CheckDrawnRoutes(RendererWorkspace& inoutRenderer,
                      RenderPanel& inoutRender,
                      const TerrainRouteBuild& build,
                      const QString& name)
{
    ViewportObjectInteraction& interaction = inoutRender.GetViewport().GetObjectInteraction();
    REQUIRE(interaction.GetTerrainRouteLineCount() > 0);
    const QImage drawn = ReadSettledFrame(inoutRenderer, inoutRender.GetViewport());
    REQUIRE(drawn.isNull() == false);
    interaction.SetTerrainRouteLines({}, {});
    const QImage plain = ReadSettledFrame(inoutRenderer, inoutRender.GetViewport());
    REQUIRE(plain.size() == drawn.size());
    const QString directory = qEnvironmentVariable("LUDUS_TERRAIN_TRIAL");
    if (directory.isEmpty() == false)
    {
        REQUIRE(drawn.save(QDir(directory).filePath(name)) == true);
    }
    graphics::renderer::ViewDescription view;
    QString error;
    REQUIRE(inoutRender.Preview().DescribeView(static_cast<uint32>(drawn.width()),
                                               static_cast<uint32>(drawn.height()),
                                               view,
                                               error) == true);
    const auto projectPixel = [&](math::Vector3 pointMesh) -> QPoint {
        // The terrain has the identity transform, so its mesh space is World space.
        const math::Vector4 clip = view.WorldToClip * math::Vector4{pointMesh.X, pointMesh.Y, pointMesh.Z, 1};
        REQUIRE(clip.W > 0);
        return {static_cast<int32>((0.5F + (0.5F * clip.X / clip.W)) * static_cast<float32>(drawn.width())),
                static_cast<int32>((0.5F - (0.5F * clip.Y / clip.W)) * static_cast<float32>(drawn.height()))};
    };
    for (const TerrainRouteReport& report : build.Reports)
    {
        INFO("Entry " << report.Id << ": " << report.State.toStdString());
        uint32 vertices = 0;
        uint32 found = 0;
        for (const QList<math::Vector3>& lineMesh : report.LinesMesh)
        {
            for (const math::Vector3& pointMesh : lineMesh)
            {
                const QPoint pixel = projectPixel(pointMesh);
                CHECK(drawn.rect().contains(pixel) == true);
                ++vertices;
                found += HasLineAt(drawn, plain, pixel, LINE_SEARCH_PIXELS) == true ? 1 : 0;
            }
        }
        CHECK(vertices > 0);
        CHECK(found == vertices);
        if (report.State != QStringLiteral("no route"))
        {
            continue;
        }
        // The gaps show the ground, so a refused route does not read as an accepted one.
        REQUIRE(report.LinesMesh.size() > 2);
        for (qsizetype dash = 1; dash < report.LinesMesh.size(); ++dash)
        {
            const math::Vector3 gapMesh = (report.LinesMesh[dash - 1].last() + report.LinesMesh[dash].first()) * 0.5F;
            CHECK(HasLineAt(drawn, plain, projectPixel(gapMesh), 0) == false);
        }
    }
}
} // namespace

TEST_CASE("Settlement proposals draw at street level on the native World viewport",
          "[editor][world][terrain][.settlement-trial]")
{
#    if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#    endif
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("Requires a native rendered World viewport.");
    }
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("settlements.world.json"));
    WorldDocument document = MakeWorld();
    tests::SequentialEntropy sequence;
    const foundation::identity::EntropySource entropy = tests::MakeSequentialEntropySource(sequence);
    QString key;
    QString sun;
    QString error;
    REQUIRE(EditWorldTerrain(document, entropy, {}, tests::MakeSettlementRecipe(document, 10), key, error) == true);
    REQUIRE(CreateWorldObject(document, entropy, QStringLiteral("Directional Light"), sun, error) == true);
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = document.Encode();
        REQUIRE(file.write(bytes) == bytes.size());
    }
    RendererWorkspace renderer({});
    WorldWorkspace world;
    world.UseProjectGraph(renderer);
    renderer.SetPreviewSource(&world.GetRenderPreview());
    renderer.EnableWorldRendering();
    renderer.SetProject(root, 1);
    world.SetProject(root, 1);
    world.resize(2100, 900);
    world.show();
    world.raise();
    REQUIRE(world.Open(path) == true);
    RenderPanel* renderOrNull = world.findChild<RenderPanel*>();
    REQUIRE(renderOrNull != nullptr);
    PreviewViewport& viewport = renderOrNull->GetViewport();
    REQUIRE(QTest::qWaitForWindowExposed(&world) == true);
    REQUIRE(world.SelectEntity(key) == true);
    viewport.GetEditTerrainAction().trigger();
    QListWidget* placesOrNull = world.findChild<QListWidget*>(QStringLiteral("worldTerrainRouteList"));
    REQUIRE(placesOrNull != nullptr);
    placesOrNull->setCurrentRow(0);
    QComboBox* parcelOrNull = world.findChild<QComboBox*>(QStringLiteral("settlementParcel"));
    REQUIRE(parcelOrNull != nullptr);
    parcelOrNull->setCurrentIndex(1);
    const QLabel* labelOrNull = viewport.findChild<QLabel*>(QStringLiteral("viewportTerrainLabel"));
    REQUIRE(labelOrNull != nullptr);
    REQUIRE(ServiceUntil(
                renderer,
                [&]() {
                    return labelOrNull->text().contains(QStringLiteral("NE 1 · Cottage")) == true &&
                           viewport.PresentedFrames() > 0;
                },
                COLD_GRAPH_WAIT_MILLISECONDS) == true);
    viewport.GetObjectInteraction().SetTool(ViewportObjectInteraction::Tool::Select);
    const auto capture = [&](math::Vector3d eyeWorld, math::Vector3d targetWorld, const QString& name) {
        EditorCameraController camera;
        REQUIRE(camera.TrySetLookAt(eyeWorld, targetWorld, {0, 1, 0}, 1) == true);
        REQUIRE(renderOrNull->Preview().TryAdoptView(camera.GetSample()) == true);
        const QImage drawn = ReadSettledFrame(renderer, viewport);
        REQUIRE(drawn.isNull() == false);
        const QString output = qEnvironmentVariable("LUDUS_TERRAIN_TRIAL");
        if (output.isEmpty() == false)
        {
            REQUIRE(drawn.save(QDir(output).filePath(name)) == true);
        }
        return drawn;
    };
    // Keep both boundaries on screen even when the Terrain dock leaves a narrow viewport.
    const QImage first = ReadSettledFrame(renderer, viewport);
    REQUIRE(first.isNull() == false);
    const float64 distance = math::Max(64.0, 112.0 * first.height() / first.width() + 12.0);
    capture({0, 10 + distance * 0.8, distance * 0.6}, {0, 10, 0}, QStringLiteral("settlements.png"));
    const QImage street = capture({-31, 11.7, 3.5}, {-26, 12.5, -6}, QStringLiteral("settlement-street.png"));
    viewport.GetObjectInteraction().SetTerrainRouteLines({}, {});
    const QImage plain = ReadSettledFrame(renderer, viewport);
    REQUIRE(plain.size() == street.size());
    // The front door of Mill NE 1 starts at X = -27, with a 2.5 m lintel over its reserved walk.
    graphics::renderer::ViewDescription view;
    REQUIRE(renderOrNull->Preview().DescribeView(static_cast<uint32>(street.width()),
                                                 static_cast<uint32>(street.height()),
                                                 view,
                                                 error) == true);
    const math::Vector4 clip = view.WorldToClip * math::Vector4{-27, 12.5F, -6, 1};
    REQUIRE(clip.W > 0);
    const QPoint lintelPixel{
        static_cast<int32>((0.5F + 0.5F * clip.X / clip.W) * static_cast<float32>(street.width())),
        static_cast<int32>((0.5F - 0.5F * clip.Y / clip.W) * static_cast<float32>(street.height()))};
    CHECK(HasLineAt(street, plain, lintelPixel, LINE_SEARCH_PIXELS) == true);
}

TEST_CASE("Planned routes draw over the terrain on the native World viewport",
          "[editor][world][terrain][routes][.terrain-route-trial]")
{
#    if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#    endif
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("Requires a native rendered World viewport.");
    }
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("routes.world.json"));
    WorldDocument document = MakeWorld();
    tests::SequentialEntropy sequence;
    const foundation::identity::EntropySource entropy = tests::MakeSequentialEntropySource(sequence);
    TerrainRouteSettings destinations = MakeDestinations();
    destinations.Classes[0].Crossing = terrain::TerrainCrossingPolicy::None;
    QString key;
    QString sun;
    QString error;
    // Keep the terrain below the snow, so the ground shows its slopes.
    QJsonObject plain = MakeRecipe(document);
    plain.insert(QStringLiteral("snowLine"), 60);
    REQUIRE(EditWorldTerrain(document, entropy, {}, WithRoutes(plain, destinations), key, error) == true);
    REQUIRE(CreateWorldObject(document, entropy, QStringLiteral("Directional Light"), sun, error) == true);
    QJsonObject components = document.Entity(sun).value(QStringLiteral("components")).toObject();
    QJsonObject light = components.value(QStringLiteral("light")).toObject();
    light.insert(QStringLiteral("intensity"), 4);
    components.insert(QStringLiteral("light"), light);
    REQUIRE(document.Edit(sun, components, QStringLiteral("Sun"), error) == true);
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = document.Encode();
        REQUIRE(file.write(bytes) == bytes.size());
    }

    RendererWorkspace renderer({});
    WorldWorkspace world;
    world.UseProjectGraph(renderer);
    renderer.SetPreviewSource(&world.GetRenderPreview());
    renderer.EnableWorldRendering();
    renderer.SetProject(root, 1);
    world.SetProject(root, 1);
    world.resize(1600, 1000);
    world.show();
    world.raise();
    REQUIRE(world.Open(path) == true);
    RenderPanel* renderOrNull = world.findChild<RenderPanel*>();
    REQUIRE(renderOrNull != nullptr);
    PreviewViewport& viewport = renderOrNull->GetViewport();
    // The native viewport paints only an exposed window.
    INFO("The World window must stay on screen and uncovered.");
    REQUIRE(QTest::qWaitForWindowExposed(&world) == true);
    REQUIRE(world.SelectEntity(key) == true);
    viewport.GetEditTerrainAction().trigger();
    QPushButton* commitOrNull = world.findChild<QPushButton*>(QStringLiteral("worldTerrainCommit"));
    QPushButton* frameOrNull = world.findChild<QPushButton*>(QStringLiteral("worldTerrainFrame"));
    QPushButton* proposeOrNull = world.findChild<QPushButton*>(QStringLiteral("worldTerrainRoutePropose"));
    QComboBox* crossingOrNull = world.findChild<QComboBox*>(QStringLiteral("worldTerrainRouteCrossing"));
    QListWidget* listOrNull = world.findChild<QListWidget*>(QStringLiteral("worldTerrainRouteList"));
    const QLabel* reportOrNull = world.findChild<QLabel*>(QStringLiteral("worldTerrainRouteReport"));
    REQUIRE(commitOrNull != nullptr);
    REQUIRE(frameOrNull != nullptr);
    REQUIRE(proposeOrNull != nullptr);
    REQUIRE(crossingOrNull != nullptr);
    REQUIRE(listOrNull != nullptr);
    REQUIRE(reportOrNull != nullptr);
    const auto proposeNetwork = [&]() -> void {
        const auto hasReport = [&]() -> bool {
            return commitOrNull->isEnabled() == true &&
                   (reportOrNull->text().startsWith(QStringLiteral("Places:")) == true ||
                    reportOrNull->text().startsWith(QStringLiteral("There are no routes")) == true);
        };
        REQUIRE(ServiceUntil(renderer, hasReport, COLD_GRAPH_WAIT_MILLISECONDS) == true);
        proposeOrNull->click();
        REQUIRE(ServiceUntil(renderer, hasReport, COLD_GRAPH_WAIT_MILLISECONDS) == true);
        listOrNull->setCurrentRow(-1);
    };
    REQUIRE(ServiceUntil(
                renderer,
                [&]() { return commitOrNull->isEnabled() == true && viewport.PresentedFrames() > 0; },
                COLD_GRAPH_WAIT_MILLISECONDS) == true);
    frameOrNull->click();
    // The Move handles draw over the lines.
    viewport.GetObjectInteraction().SetTool(ViewportObjectInteraction::Tool::Select);

    // One route is refused while roads may not cross water, and draws dashed.
    proposeNetwork();
    CheckDrawnRoutes(renderer,
                     *renderOrNull,
                     Solve(WithRoutes(plain, Propose(WithRoutes(plain, destinations)))),
                     QStringLiteral("routes-refused.png"));

    // Bridges connect every place, and draw as two rails.
    destinations = Propose(WithRoutes(plain, destinations));
    destinations.Classes[0].Crossing = terrain::TerrainCrossingPolicy::Bridge;
    crossingOrNull->setCurrentIndex(static_cast<int32>(terrain::TerrainCrossingPolicy::Bridge));
    proposeNetwork();
    CheckDrawnRoutes(renderer,
                     *renderOrNull,
                     Solve(WithRoutes(plain, Propose(WithRoutes(plain, destinations)))),
                     QStringLiteral("routes-bridged.png"));
}
#endif
} // namespace ludus::editor
