// Landform guides of World terrain (WB02): a branching range, a valley and a lake basin across a page seam, taken
// through the recipe, the Terrain panel, saving and a clean cook. The kernel's own contracts are covered by
// modules/content/terrain/tests/terrain_landforms_tests.cpp.

#include "viewport_fixture.h"

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_document.h"
#include "internal/world_map.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_cook.h"
#include "internal/world_terrain_landforms.h"
#include "internal/world_terrain_routes.h"
#include "internal/world_terrain_sampled_heights.h"
#include "internal/world_terrain_waterways.h"
#include "internal/world_workspace.h"

#include <ludus/content/terrain/terrain_landforms.h>
#include <ludus/content/terrain/terrain_waterways.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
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
using foundation::uint8;

constexpr int32 WAIT_MILLISECONDS = 15000;
/// Cells of each cooked page. The terrain holds four by two pages, so seams run through X = 0 and Z = 0.
constexpr int32 PAGE_CELLS = 12;
constexpr int32 COLUMNS = (4 * PAGE_CELLS) + 1;
constexpr int32 ROWS = (2 * PAGE_CELLS) + 1;
constexpr float32 HALF_WIDTH = 2 * PAGE_CELLS;
constexpr float32 HALF_DEPTH = PAGE_CELLS;
constexpr float32 LAKE_LEVEL = 16;
/// Guides of MakeRange, in recipe order.
constexpr qsizetype RANGE = 0;
constexpr qsizetype BRANCH = 1;
constexpr qsizetype VALLEY = 2;
constexpr qsizetype BASIN = 3;
constexpr math::Vector2 SADDLE_MESH{6, -5};
constexpr float32 SADDLE_RELIEF = 3;
constexpr float32 SADDLE_RADIUS = 1.5F;

/// An imported field that falls gently towards +X.
[[nodiscard]] QJsonObject MakeSource()
{
    QJsonArray rows;
    for (int32 z = 0; z < ROWS; ++z)
    {
        QJsonArray row;
        for (int32 x = 0; x < COLUMNS; ++x)
        {
            row.append(20 - (0.0625 * x));
        }
        rows.append(row);
    }
    return {{QStringLiteral("rows"), rows},
            {QStringLiteral("spacingMetres"), 1},
            {QStringLiteral("cellsPerPage"), PAGE_CELLS},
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
    recipe.insert(QStringLiteral("rivers"), false);
    SetSampledTerrainSource(MakeSource(), recipe);
    return recipe;
}

/// A range that crosses X = 0 with a saddle and a branch, above a valley with a lake basin that crosses it too.
[[nodiscard]] TerrainLandformSettings MakeRange()
{
    TerrainLandform range;
    range.Id = 1;
    range.PointsMesh = {{-18, -6}, {-2, -6}, SADDLE_MESH, {18, -7}};
    range.WidthMetres = 2;
    range.ReliefMetres = 6;
    range.FalloffMetres = 3;
    range.Variation = 0.25F;
    range.Seed = 5;
    range.LocksMesh = {{ .PositionMetres = SADDLE_MESH, .RadiusMetres = SADDLE_RADIUS, .ReliefMetres = SADDLE_RELIEF }};
    TerrainLandform branch;
    branch.Id = 2;
    branch.PointsMesh = {{-2, -6}, {-8, -1}};
    branch.WidthMetres = 1;
    branch.ReliefMetres = 4;
    branch.FalloffMetres = 2;
    TerrainLandform valley;
    valley.Id = 3;
    valley.Kind = terrain::TerrainLandformKind::Valley;
    valley.PointsMesh = {{-22, 6}, {22, 6}};
    valley.WidthMetres = 2;
    valley.ReliefMetres = 2;
    valley.FalloffMetres = 2;
    TerrainLandform basin;
    basin.Id = 4;
    basin.Kind = terrain::TerrainLandformKind::Basin;
    basin.PointsMesh = {{-4, 4}, {4, 4}, {4, 8}, {-4, 8}};
    basin.ReliefMetres = 5;
    basin.FalloffMetres = 1.5F;
    TerrainLandformSettings settings;
    settings.Guides = {range, branch, valley, basin};
    settings.NextId = 5;
    return settings;
}

/// The range with the sculpt stroke and lake of the acceptance scene.
[[nodiscard]] QJsonObject MakeAuthoredRecipe(const WorldDocument& world)
{
    QJsonObject recipe = MakeRecipe(world);
    WriteTerrainLandforms(MakeRange(), recipe);
    QString error;
    REQUIRE(AppendTerrainStroke(recipe,
                                QJsonArray{QJsonValue(QJsonArray{14, 1})},
                                2,
                                TerrainBrush::RaiseLower,
                                1.5F,
                                error) == true);
    TerrainWaterwaySettings water;
    water.OutletsMesh = {{HALF_WIDTH, 6}};
    water.LakesMesh = {{ .PositionMetres = {0, 6}, .LevelMetres = LAKE_LEVEL }};
    recipe.insert(QStringLiteral("rivers"), true);
    WriteTerrainWaterways(water, recipe);
    return recipe;
}

[[nodiscard]] qsizetype GetSample(math::Vector2 positionMesh)
{
    return (static_cast<qsizetype>(positionMesh.Y + HALF_DEPTH) * COLUMNS) +
           static_cast<qsizetype>(positionMesh.X + HALF_WIDTH);
}

[[nodiscard]] QJsonObject GetRecipe(const WorldDocument& world, const QString& key)
{
    return world.Entity(key).value(QStringLiteral("components")).toObject().value(GetTerrainComponentId()).toObject();
}

[[nodiscard]] TerrainBuild Build(const QJsonObject& recipe)
{
    TerrainBuild build;
    QString error;
    const bool isBuilt = BuildTerrain(recipe, build, error);
    INFO(error.toStdString());
    REQUIRE(isBuilt == true);
    return build;
}

[[nodiscard]] TerrainLandformSettings ReadGuides(const QJsonObject& recipe)
{
    TerrainLandformSettings settings;
    QString error;
    const bool isRead = ReadTerrainLandforms(recipe, settings, error);
    INFO(error.toStdString());
    REQUIRE(isRead == true);
    return settings;
}

/// Whether any guide or lock reaches a position.
[[nodiscard]] bool IsInsideFootprint(const TerrainLandformSettings& settings, math::Vector2 positionMesh)
{
    return terrain::EvaluateTerrainLandforms(TerrainLandformViews(settings).Get(), positionMesh).ProducingGuide !=
           terrain::TERRAIN_LANDFORM_NONE;
}

/// Bytes that differ between two sequences of one length.
[[nodiscard]] foundation::usize CountDifferentBytes(foundation::BorrowedView<const uint8> first,
                                                    foundation::BorrowedView<const uint8> second)
{
    REQUIRE(first.GetSize() == second.GetSize());
    foundation::usize count = 0;
    for (foundation::usize index = 0; index < first.GetSize(); ++index)
    {
        count += first[index] == second[index] ? 0 : 1;
    }
    return count;
}
} // namespace

TEST_CASE("Landform guides round trip through the terrain recipe", "[editor][world][terrain][landforms]")
{
    const WorldDocument world = MakeWorld();
    const QJsonObject source = MakeRecipe(world);
    QJsonObject recipe = source;
    WriteTerrainLandforms(MakeRange(), recipe);
    QString error;
    CHECK(recipe.value(QStringLiteral("version")).toInt() == 9);
    CHECK(CountTerrainPayloadFields(recipe) == 2);
    REQUIRE(ValidateTerrainRecipe(recipe, error) == true);
    // The guides never touch the imported samples.
    CHECK(recipe.value(SAMPLED_TERRAIN_FIELD) == source.value(SAMPLED_TERRAIN_FIELD));
    const TerrainLandformSettings read = ReadGuides(recipe);
    REQUIRE(read.Guides.size() == 4);
    CHECK(read.NextId == 5);
    CHECK(GetTerrainLandformName(read.Guides[BASIN]) == QStringLiteral("Basin 4"));
    QJsonObject rewritten = recipe;
    WriteTerrainLandforms(read, rewritten);
    CHECK(rewritten == recipe);

    SECTION("removing every guide restores the source recipe and its heights")
    {
        WriteTerrainLandforms({}, recipe);
        CHECK(recipe == source);
        CHECK(Build(recipe).Mesh.Positions == Build(source).Mesh.Positions);
    }

    SECTION("planned routes and guides share a recipe")
    {
        TerrainRouteSettings routes;
        TerrainRoutePlace gate;
        gate.NodeMesh.Id = 1;
        gate.NodeMesh.PositionMetres = {-12, -6};
        routes.Places = {gate};
        routes.NextId = 2;
        WriteTerrainRoutes(routes, recipe);
        CHECK(recipe.value(QStringLiteral("version")).toInt() == 9);
        CHECK(CountTerrainPayloadFields(recipe) == 3);
        REQUIRE(ValidateTerrainRecipe(recipe, error) == true);
        // Routes are planned on the ground the guides shape.
        TerrainBuild ground;
        REQUIRE(BuildTerrainGround(recipe, ground, error) == true);
        CHECK(ground.Mesh.Positions == Build(recipe).Mesh.Positions);
        CHECK(ground.Mesh.Positions != Build(source).Mesh.Positions);
        // Without guides the recipe returns to the version that readers of planned routes accept.
        WriteTerrainLandforms({}, recipe);
        CHECK(recipe.value(QStringLiteral("version")).toInt() == 8);
        CHECK(ValidateTerrainRecipe(recipe, error) == true);
    }

    SECTION("malformed and outside guides are refused by name")
    {
        TerrainLandformSettings settings = MakeRange();
        settings.Guides[VALLEY].PointsMesh[1] = {100, 0};
        WriteTerrainLandforms(settings, recipe);
        CHECK(ValidateTerrainRecipe(recipe, error) == false);
        CHECK(error.contains(QStringLiteral("control 2 of Valley 3")) == true);

        settings = MakeRange();
        settings.Guides[BRANCH].ReliefMetres = 0;
        WriteTerrainLandforms(settings, recipe);
        CHECK(ValidateTerrainRecipe(recipe, error) == false);
        CHECK(error.contains(QStringLiteral("Ridge 2")) == true);

        settings = MakeRange();
        settings.Guides[BASIN].PointsMesh.resize(2);
        WriteTerrainLandforms(settings, recipe);
        CHECK(ValidateTerrainRecipe(recipe, error) == false);
        CHECK(error.contains(QStringLiteral("Basin 4 from 3 to 32")) == true);

        settings = MakeRange();
        settings.Guides[BRANCH].Id = 1;
        WriteTerrainLandforms(settings, recipe);
        CHECK(ValidateTerrainRecipe(recipe, error) == false);
        CHECK(error.contains(QStringLiteral("number 1 is used twice")) == true);

        WriteTerrainLandforms(MakeRange(), recipe);
        QJsonObject unknown = recipe.value(TERRAIN_LANDFORMS_FIELD).toObject();
        unknown.insert(QStringLiteral("erosion"), 1);
        recipe.insert(TERRAIN_LANDFORMS_FIELD, unknown);
        CHECK(ValidateTerrainRecipe(recipe, error) == false);
    }

    SECTION("a smaller footprint drops only the guides it cuts")
    {
        const QJsonObject previous = recipe;
        CHECK(RemoveClippedTerrainLandforms(previous, recipe) == 0);
        recipe.insert(QStringLiteral("width"), 38);
        CHECK(RemoveClippedTerrainLandforms(previous, recipe) == 1);
        const TerrainLandformSettings kept = ReadGuides(recipe);
        REQUIRE(kept.Guides.size() == 3);
        CHECK(kept.Guides[BRANCH].Id == 2);
        CHECK(kept.Guides[2].Id == 4);
        CHECK(kept.NextId == 5);
    }
}

TEST_CASE("A branching range, valley and lake basin cross a page seam", "[editor][world][terrain][landforms]")
{
    const WorldDocument world = MakeWorld();
    const QJsonObject source = MakeRecipe(world);
    QJsonObject recipe = source;
    const TerrainLandformSettings settings = MakeRange();
    WriteTerrainLandforms(settings, recipe);
    const TerrainBuild base = Build(source);
    const TerrainBuild guided = Build(recipe);
    REQUIRE(guided.Mesh.Positions.size() == base.Mesh.Positions.size());
    const auto getRelief = [&](math::Vector2 positionMesh) -> float32 {
        const qsizetype sample = GetSample(positionMesh);
        return guided.Mesh.Positions[sample].Y - base.Mesh.Positions[sample].Y;
    };
    // The range, its branch, the valley and the basin all shape the ground, on both sides of the seam and on it.
    for (const float32 column : {-1.0F, 0.0F, 1.0F})
    {
        CHECK(getRelief({column, -6}) >= 4.5F);
        CHECK(getRelief({column, 6}) == -5);
    }
    CHECK(getRelief({-5, -3}) > 2);
    CHECK(getRelief({-15, 6}) == -2);
    // The saddle holds its relief exactly, and ground no guide reaches is the imported ground.
    CHECK(getRelief(SADDLE_MESH) == SADDLE_RELIEF);
    CHECK(getRelief(SADDLE_MESH + math::Vector2{1, 0}) == SADDLE_RELIEF);
    uint32 outside = 0;
    uint32 changed = 0;
    for (qsizetype sample = 0; sample < base.Mesh.Positions.size(); ++sample)
    {
        const math::Vector3& positionMesh = base.Mesh.Positions[sample];
        if (IsInsideFootprint(settings, {positionMesh.X, positionMesh.Z}) == false)
        {
            ++outside;
            changed += guided.Mesh.Positions[sample] == positionMesh ? 0 : 1;
        }
    }
    CHECK(outside > 100);
    CHECK(changed == 0);

    SECTION("the basin holds a lake over the seam")
    {
        const TerrainBuild lake = Build(MakeAuthoredRecipe(world));
        for (const float32 column : {-3.0F, 0.0F, 3.0F})
        {
            CHECK((lake.Waterways.Exclusions[GetSample({column, 6})] & terrain::TERRAIN_EXCLUSION_WATER) != 0);
        }
    }

    SECTION("a section names the guide that produces the ground")
    {
        QString error;
        TerrainLandformSection section;
        REQUIRE(InspectTerrainLandforms(recipe, {-12, 0, -6}, section, error) == true);
        CHECK(section.ProducingGuide == RANGE);
        CHECK(section.Description.contains(QStringLiteral("Ridge 1 raises the ground")) == true);
        REQUIRE(section.FinalMetres.size() == TERRAIN_SECTION_SAMPLES);
        // The section runs across the range: it starts and ends on source ground and peaks at the crest.
        CHECK(section.StartMesh.X == section.EndMesh.X);
        CHECK(section.FinalMetres.first() == section.SourceMetres.first());
        CHECK(section.PickedMetres > 0);
        float32 highest = 0;
        for (qsizetype index = 0; index < section.FinalMetres.size(); ++index)
        {
            highest = math::Max(highest, section.FinalMetres[index] - section.SourceMetres[index]);
        }
        CHECK(highest >= 4.5F);
        CHECK(highest <= 6);

        REQUIRE(InspectTerrainLandforms(recipe, {0, 0, 6}, section, error) == true);
        CHECK(section.ProducingGuide == BASIN);
        REQUIRE(InspectTerrainLandforms(recipe, {SADDLE_MESH.X, 0, SADDLE_MESH.Y}, section, error) == true);
        CHECK(section.Description.contains(QStringLiteral("Lock 1 of Ridge 1 holds 3.00 m")) == true);
        REQUIRE(InspectTerrainLandforms(recipe, {-23, 0, 11}, section, error) == true);
        CHECK(section.ProducingGuide == -1);
        CHECK(section.Description.contains(QStringLiteral("No guide reaches")) == true);
    }

    SECTION("the World Map draws the guides in World metres")
    {
        WorldDocument placed = MakeWorld();
        QString key;
        QString error;
        REQUIRE(EditWorldTerrain(placed,
                                 tests::MakeFixedEntropySource(),
                                 {},
                                 recipe,
                                 key,
                                 error,
                                 {{QStringLiteral("x"), 100}, {QStringLiteral("z"), 50}}) == true);
        const QList<WorldMapFeature> features = CollectWorldMapFeatures(placed, {}, nullptr, {});
        REQUIRE(features.size() == 1);
        REQUIRE(features.first().GuidesPlan.size() == 4);
        CHECK(features.first().GuidesPlan[RANGE].first() == QPointF(82, 44));
        // An outline closes at its first control.
        CHECK(features.first().GuidesPlan[BASIN].size() == 5);
        CHECK(features.first().GuidesPlan[BASIN].first() == features.first().GuidesPlan[BASIN].last());
    }
}

TEST_CASE("Moving a control keeps the saddle, the sculpting and the ground around it",
          "[editor][world][terrain][landforms]")
{
    const WorldDocument world = MakeWorld();
    const QJsonObject recipe = MakeAuthoredRecipe(world);
    const TerrainLandformSettings before = MakeRange();
    TerrainLandformSettings after = before;
    MoveTerrainLandformControl(after, { .Guide = RANGE, .Point = 0 }, {-18, -9});
    QJsonObject moved = recipe;
    WriteTerrainLandforms(after, moved);

    // Without water, only samples of the old and new footprints move.
    QJsonObject dryRecipe = recipe;
    QJsonObject dryMoved = moved;
    dryRecipe.insert(QStringLiteral("rivers"), false);
    dryMoved.insert(QStringLiteral("rivers"), false);
    const TerrainBuild dryBuild = Build(dryRecipe);
    const TerrainBuild dryMovedBuild = Build(dryMoved);
    uint32 escaped = 0;
    for (qsizetype sample = 0; sample < dryBuild.Mesh.Positions.size(); ++sample)
    {
        const math::Vector3& positionMesh = dryBuild.Mesh.Positions[sample];
        const math::Vector2 pointMesh{positionMesh.X, positionMesh.Z};
        escaped += dryMovedBuild.Mesh.Positions[sample] != positionMesh &&
                           IsInsideFootprint(before, pointMesh) == false && IsInsideFootprint(after, pointMesh) == false
                       ? 1
                       : 0;
    }
    CHECK(escaped == 0);
    TerrainChange change;
    REQUIRE(MeasureTerrainChange(dryBuild.Mesh.Positions, dryMovedBuild.Mesh.Positions, change) == true);
    CHECK(change.Samples > 0);
    // The moved segment ends at the second control, so nothing east of its footprint changes.
    CHECK(change.MaximumMesh.X <= 2);
    CHECK(change.MaximumMesh.Y <= 0);
    CHECK(dryMovedBuild.Mesh.Positions[GetSample(SADDLE_MESH)] == dryBuild.Mesh.Positions[GetSample(SADDLE_MESH)]);
    const QJsonValue strokes = recipe.value(QStringLiteral("sculptStrokes"));
    CHECK(strokes.isArray() == true);
    CHECK(moved.value(QStringLiteral("sculptStrokes")) == strokes);
    const qsizetype sculpted = GetSample({14, 1});
    CHECK(dryMovedBuild.Mesh.Positions[sculpted].Y == 20 - (0.0625F * (14 + HALF_WIDTH)) + 1.5F);

    SECTION("a guide in the watershed moves the drainage")
    {
        // The valley's upper end swings north, so its river does too, while the lake keeps its level.
        TerrainLandformSettings drained = before;
        MoveTerrainLandformControl(drained, { .Guide = VALLEY, .Point = 0 }, {-22, 10});
        QJsonObject drainedRecipe = recipe;
        WriteTerrainLandforms(drained, drainedRecipe);
        const TerrainBuild wet = Build(recipe);
        const TerrainBuild rerouted = Build(drainedRecipe);
        CHECK(wet.Waterways.LinesMesh != rerouted.Waterways.LinesMesh);
        CHECK(wet.Waterways.Exclusions != rerouted.Waterways.Exclusions);
        CHECK((rerouted.Waterways.Exclusions[GetSample({0, 6})] & terrain::TERRAIN_EXCLUSION_WATER) != 0);
    }

    SECTION("the incremental recook matches a clean headless cook")
    {
        QString error;
        TerrainCookedInspection incremental;
        REQUIRE(CookTerrainForInspection(dryRecipe, incremental, error) == true);
        CHECK(incremental.Layout.PagesX == 4);
        CHECK(incremental.Layout.PagesZ == 2);
        REQUIRE(RefreshTerrainCookedInspection(dryMoved, incremental, error) == true);
        // The moved segment lies in the north-west quarter; the pages east of it keep their bytes.
        CHECK(incremental.Summary.ReusedPages > 0);
        CHECK(incremental.Summary.RecookedPages > 0);
        TerrainCookedInspection clean;
        REQUIRE(CookTerrainForInspection(dryMoved, clean, error) == true);
        // Each recooked page records revision 2 where the clean cook records 1; every other byte is the same.
        CHECK(incremental.Layout.Revision == clean.Layout.Revision + 1);
        CHECK(CountDifferentBytes(incremental.Revision.GetPagePackBytes(), clean.Revision.GetPagePackBytes()) ==
              incremental.Summary.RecookedPages);
        CHECK(incremental.HeightsMetres == clean.HeightsMetres);
        CHECK(incremental.BorderLinesMesh == clean.BorderLinesMesh);
        CHECK(Build(dryMoved).Mesh.Normals == dryMovedBuild.Mesh.Normals);
    }
}

TEST_CASE("Each landform repair resolves the contradiction it names", "[editor][world][terrain][landforms]")
{
    const WorldDocument world = MakeWorld();
    TerrainLandformSettings settings = MakeRange();
    terrain::TerrainLandformConflictKind expected = terrain::TerrainLandformConflictKind::None;
    QString action;
    SECTION("an outline that crosses itself is untangled")
    {
        settings.Guides[BASIN].PointsMesh.swapItemsAt(1, 2);
        expected = terrain::TerrainLandformConflictKind::OutlineCrossesItself;
        action = QStringLiteral("Untangle Basin 4");
    }
    SECTION("a ridge through a valley gets a pass")
    {
        settings.Guides[BRANCH].PointsMesh = {{-12, -1}, {-12, 11}};
        expected = terrain::TerrainLandformConflictKind::RidgeCrossesValley;
        action = QStringLiteral("Lock a pass in Ridge 2");
    }
    SECTION("a guide that left its lock is led back")
    {
        settings.Guides[RANGE].PointsMesh[2] = {6, -9};
        expected = terrain::TerrainLandformConflictKind::LockOffGuide;
        action = QStringLiteral("Lead Ridge 1 through lock 1");
    }
    SECTION("overlapping locks agree")
    {
        settings.Guides[RANGE].LocksMesh.append(
            { .PositionMetres = SADDLE_MESH + math::Vector2{1, 0}, .RadiusMetres = 2, .ReliefMetres = 5 });
        expected = terrain::TerrainLandformConflictKind::LocksDisagree;
        action = QStringLiteral("Hold lock");
    }
    QJsonObject recipe = MakeRecipe(world);
    WriteTerrainLandforms(settings, recipe);
    TerrainBuild build;
    QString error;
    REQUIRE(BuildTerrain(recipe, build, error) == false);
    INFO(error.toStdString());
    CHECK(error.contains(QStringLiteral(". ")) == true);
    CHECK(build.Mesh.Positions.isEmpty() == true);
    terrain::TerrainLandformConflict conflict;
    REQUIRE(FindTerrainLandformConflict(recipe, conflict) == true);
    CHECK(conflict.Kind == expected);
    TerrainRepair repair;
    REQUIRE(ProposeTerrainLandformRepair(recipe, conflict, repair) == true);
    INFO(repair.Action.toStdString() << ": " << repair.Consequence.toStdString());
    CHECK(repair.Action.startsWith(action) == true);
    CHECK(repair.Consequence.isEmpty() == false);
    const bool isRepaired = BuildTerrain(repair.Recipe, build, error);
    CHECK(isRepaired == true);
    CHECK(FindTerrainLandformConflict(repair.Recipe, conflict) == false);
}

TEST_CASE("Controls insert, extend and move with the branches joined to them", "[editor][world][terrain][landforms]")
{
    TerrainLandformSettings settings = MakeRange();
    TerrainLandform& range = settings.Guides[RANGE];
    CHECK(InsertTerrainLandformControl(range, {-10, -5}) == 1);
    CHECK(InsertTerrainLandformControl(range, {22, -7}) == 5);
    CHECK(InsertTerrainLandformControl(range, {-22, -6}) == 0);
    CHECK(range.PointsMesh.size() == 7);
    // Outlines have no ends: a control beside the closing segment joins it.
    CHECK(InsertTerrainLandformControl(settings.Guides[BASIN], {-5, 6}) == 4);

    // The branch starts on the range's control, so both move.
    const TerrainLandformControl shared = FindTerrainLandformControl(settings, 1, {-2.2F, -6}, BRANCH);
    CHECK(shared.Guide == BRANCH);
    CHECK(shared.Point == 0);
    MoveTerrainLandformControl(settings, shared, {-3, -8});
    CHECK(settings.Guides[BRANCH].PointsMesh[0] == math::Vector2{-3, -8});
    CHECK(settings.Guides[RANGE].PointsMesh[3] == math::Vector2{-3, -8});
    CHECK(FindTerrainLandformControl(settings, 1, {-20, 0}, RANGE).IsValid() == false);
}

TEST_CASE("The Terrain panel lays, repairs and moves guides that reopen unchanged",
          "[editor][world][terrain][landforms]")
{
#if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("range.world.json"));
    WorldDocument world = MakeWorld();
    QJsonObject recipe = MakeRecipe(world);
    QString key;
    QString error;
    REQUIRE(AppendTerrainStroke(recipe,
                                QJsonArray{QJsonValue(QJsonArray{14, 8})},
                                2,
                                TerrainBrush::RaiseLower,
                                1.5F,
                                error) == true);
    REQUIRE(EditWorldTerrain(world, tests::MakeFixedEntropySource(), {}, recipe, key, error) == true);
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
    QPushButton* commitOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainCommit"));
    QPushButton* cancelOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainCancel"));
    QPushButton* repairOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainRepair"));
    QPushButton* finishOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainLandformFinish"));
    QComboBox* toolOrNull = panelOrNull->findChild<QComboBox*>(QStringLiteral("worldTerrainLandformTool"));
    QListWidget* guidesOrNull = panelOrNull->findChild<QListWidget*>(QStringLiteral("worldTerrainLandformGuides"));
    const QListWidget* entriesOrNull =
        panelOrNull->findChild<QListWidget*>(QStringLiteral("worldTerrainLandformEntries"));
    QDoubleSpinBox* reliefOrNull =
        panelOrNull->findChild<QDoubleSpinBox*>(QStringLiteral("worldTerrainLandformRelief"));
    QDoubleSpinBox* variationOrNull =
        panelOrNull->findChild<QDoubleSpinBox*>(QStringLiteral("worldTerrainLandformVariation"));
    const QLabel* sectionOrNull = panelOrNull->findChild<QLabel*>(QStringLiteral("worldTerrainLandformSectionInfo"));
    const QLabel* changeOrNull = panelOrNull->findChild<QLabel*>(QStringLiteral("worldTerrainChangeInfo"));
    const QLabel* statusOrNull = panelOrNull->findChild<QLabel*>(QStringLiteral("worldTerrainStatus"));
    REQUIRE(commitOrNull != nullptr);
    REQUIRE(cancelOrNull != nullptr);
    REQUIRE(repairOrNull != nullptr);
    REQUIRE(finishOrNull != nullptr);
    REQUIRE(toolOrNull != nullptr);
    REQUIRE(guidesOrNull != nullptr);
    REQUIRE(entriesOrNull != nullptr);
    REQUIRE(reliefOrNull != nullptr);
    REQUIRE(variationOrNull != nullptr);
    REQUIRE(sectionOrNull != nullptr);
    REQUIRE(changeOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    PreviewViewport& viewport = renderOrNull->GetViewport();
    ViewportObjectInteraction& interaction = viewport.GetObjectInteraction();
    const auto waitForReady = [&]() -> bool {
        return QTest::qWaitFor([commitOrNull]() { return commitOrNull->isEnabled(); }, WAIT_MILLISECONDS);
    };
    const auto chooseTool = [toolOrNull](const QString& name) -> void {
        const int32 index = toolOrNull->findText(name);
        REQUIRE(index >= 0);
        toolOrNull->setCurrentIndex(index);
    };
    viewport.GetEditTerrainAction().trigger();
    REQUIRE(panelOrNull->isVisible() == true);
    REQUIRE(waitForReady() == true);
    CHECK(toolOrNull->isVisible() == true);
    CHECK(guidesOrNull->isVisible() == false);
    CHECK(interaction.GetTerrainLandformLineCount() == 0);

    interaction.SetActive(true);
    renderOrNull->Preview().SetAxisView(EditorAxisView::Top);
    interaction.ClearPresentedView();
    const QRectF framePixel(0, 0, 800, 600);
    // Clicks are offsets from the terrain's centre in pixels; every one must land on the terrain.
    const auto click = [&](QPointF offsetPixel) -> void {
        const QPointF positionPixel = framePixel.center() + offsetPixel;
        REQUIRE(interaction.Hover(positionPixel, framePixel) == true);
        REQUIRE(interaction.Press(positionPixel, framePixel) == true);
    };

    // A ridge over the middle of the terrain, drawn on the canvas.
    chooseTool(QStringLiteral("Draw ridge"));
    CHECK(statusOrNull->text().startsWith(QStringLiteral("Click the terrain to place")) == true);
    click({-120, 0});
    CHECK(finishOrNull->isEnabled() == false);
    // Applying cannot drop a guide that is still being drawn.
    commitOrNull->click();
    CHECK(panelOrNull->isVisible() == true);
    CHECK(statusOrNull->text().startsWith(QStringLiteral("Finish or discard")) == true);
    click({0, 0});
    click({120, 0});
    CHECK(finishOrNull->isEnabled() == true);
    CHECK(interaction.GetTerrainLandformLineCount() == 4);
    CHECK(guidesOrNull->count() == 0);
    finishOrNull->click();
    REQUIRE(guidesOrNull->count() == 1);
    CHECK(guidesOrNull->item(0)->text().startsWith(QStringLiteral("Ridge 1")) == true);
    CHECK(entriesOrNull->count() == 3);
    REQUIRE(waitForReady() == true);
    CHECK(changeOrNull->isVisible() == true);
    CHECK(changeOrNull->text().startsWith(QStringLiteral("Changed ")) == true);
    CHECK(workspace.Document().Draft() == committed);

    // Lock the middle as a saddle, lower than the crest.
    chooseTool(QStringLiteral("Lock height"));
    click({0, 0});
    CHECK(entriesOrNull->count() == 4);
    REQUIRE(waitForReady() == true);
    QDoubleSpinBox* lockedOrNull =
        panelOrNull->findChild<QDoubleSpinBox*>(QStringLiteral("worldTerrainLandformLockRelief"));
    REQUIRE(lockedOrNull != nullptr);
    CHECK(lockedOrNull->isVisible() == true);
    lockedOrNull->setValue(0.5);
    REQUIRE(waitForReady() == true);

    // A section at the saddle names the guide and its lock.
    chooseTool(QStringLiteral("Inspect section"));
    click({0, 0});
    INFO(sectionOrNull->text().toStdString());
    CHECK(sectionOrNull->isVisible() == true);
    CHECK(sectionOrNull->text().contains(QStringLiteral("Lock 1 of Ridge 1 holds 0.50 m")) == true);

    // Drag the ridge's first control. The saddle and the stroke stay; the draft is still not the World.
    const auto getHeights = [&]() -> QList<math::Vector3> {
        const RenderScene& scene = renderOrNull->Preview().Scene();
        REQUIRE(scene.Objects.isEmpty() == false);
        return scene.Meshes[scene.Objects.first().Mesh].Positions;
    };
    const QList<math::Vector3> before = getHeights();
    chooseTool(QStringLiteral("Drag controls"));
    const QPointF pressPixel = framePixel.center() + QPointF(-120, 0);
    REQUIRE(interaction.Hover(pressPixel, framePixel) == true);
    REQUIRE(interaction.Press(pressPixel, framePixel) == true);
    CHECK(interaction.IsDragging() == true);
    for (const float64 offset : {-20.0, -40.0, -60.0})
    {
        CHECK(interaction.Move(pressPixel + QPointF(0, offset), false) == true);
    }
    CHECK(getHeights() == before);
    CHECK(interaction.Release() == true);
    CHECK(commitOrNull->isEnabled() == false);
    REQUIRE(waitForReady() == true);
    INFO(changeOrNull->text().toStdString());
    CHECK(changeOrNull->text().startsWith(QStringLiteral("Changed ")) == true);
    const QList<math::Vector3> after = getHeights();
    CHECK(after != before);
    CHECK(after[GetSample({0, 0})] == before[GetSample({0, 0})]);
    CHECK(after[GetSample({14, 8})] == before[GetSample({14, 8})]);
    CHECK(workspace.Document().Draft() == committed);

    // A cancelled drag leaves the draft as it was, and a press off every control explains itself.
    REQUIRE(interaction.Press(framePixel.center(), framePixel) == true);
    CHECK(interaction.Move(framePixel.center() + QPointF(0, 40), false) == true);
    interaction.Cancel();
    CHECK(commitOrNull->isEnabled() == true);
    REQUIRE(interaction.Press(framePixel.center() + QPointF(60, 60), framePixel) == true);
    CHECK(statusOrNull->text().startsWith(QStringLiteral("No control is there")) == true);
    interaction.Cancel();

    // A valley across the ridge contradicts it. The accepted ground stays, and the repair locks a pass.
    chooseTool(QStringLiteral("Draw valley"));
    click({60, -60});
    click({60, 60});
    finishOrNull->click();
    REQUIRE(QTest::qWaitFor([repairOrNull]() { return repairOrNull->isVisible(); }, WAIT_MILLISECONDS) == true);
    INFO(statusOrNull->text().toStdString());
    CHECK(statusOrNull->text().contains(QStringLiteral("Ridge 1 and Valley 2 cross at")) == true);
    CHECK(repairOrNull->text().startsWith(QStringLiteral("Lock a pass in Ridge 1")) == true);
    CHECK(guidesOrNull->currentRow() == 0);
    CHECK(commitOrNull->isEnabled() == false);
    CHECK(getHeights() == after);
    const auto answerRepair = [&](bool shouldAccept) -> void {
        QTimer::singleShot(0, &workspace, [shouldAccept]() {
            const QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            REQUIRE(boxOrNull != nullptr);
            CHECK(boxOrNull->defaultButton() == boxOrNull->button(QMessageBox::Cancel));
            for (QAbstractButton* button : boxOrNull->buttons())
            {
                if ((boxOrNull->buttonRole(button) == QMessageBox::AcceptRole) == shouldAccept)
                {
                    button->click();
                    return;
                }
            }
        });
        repairOrNull->click();
    };
    answerRepair(false);
    CHECK(entriesOrNull->count() == 4);
    CHECK(repairOrNull->isVisible() == true);
    answerRepair(true);
    CHECK(entriesOrNull->count() == 5);
    REQUIRE(waitForReady() == true);
    CHECK(repairOrNull->isVisible() == false);
    CHECK(workspace.Document().Draft() == committed);

    // Cancel drops the draft; the same guides are then laid again through their fields and applied.
    cancelOrNull->click();
    CHECK(panelOrNull->isHidden() == true);
    CHECK(interaction.GetTerrainLandformLineCount() == 0);
    CHECK(workspace.Document().Draft() == committed);
    viewport.GetEditTerrainAction().trigger();
    REQUIRE(waitForReady() == true);
    CHECK(guidesOrNull->count() == 0);
    chooseTool(QStringLiteral("Draw basin"));
    click({-60, -40});
    click({60, -40});
    click({60, 40});
    click({-60, 40});
    // The first control closes the outline.
    click({-60, -40});
    REQUIRE(guidesOrNull->count() == 1);
    CHECK(guidesOrNull->item(0)->text().startsWith(QStringLiteral("Basin 1")) == true);
    CHECK(entriesOrNull->count() == 4);
    reliefOrNull->setValue(3);
    variationOrNull->setValue(0);
    REQUIRE(waitForReady() == true);
    commitOrNull->click();
    REQUIRE(panelOrNull->isHidden() == true);
    const QJsonObject applied = workspace.Document().Draft();
    CHECK(applied != committed);
    workspace.Undo();
    CHECK(workspace.Document().Draft() == committed);
    workspace.Redo();
    CHECK(workspace.Document().Draft() == applied);
    REQUIRE(workspace.Save() == true);

    // The reopened World reproduces a clean headless cook of the same recipe: heights, normals and page bytes.
    const QJsonObject appliedRecipe = GetRecipe(workspace.Document(), key);
    TerrainCookedInspection cooked;
    REQUIRE(CookTerrainForInspection(appliedRecipe, cooked, error) == true);
    const TerrainBuild build = Build(appliedRecipe);
    CHECK(build.Mesh.Positions[GetSample({0, 0})].Y == 20 - (0.0625F * HALF_WIDTH) - 3);
    REQUIRE(workspace.Open(path) == true);
    CHECK(workspace.Document().Draft() == applied);
    TerrainCookedInspection reopened;
    REQUIRE(CookTerrainForInspection(GetRecipe(workspace.Document(), key), reopened, error) == true);
    CHECK(CountDifferentBytes(cooked.Revision.GetManifestBytes(), reopened.Revision.GetManifestBytes()) == 0);
    CHECK(CountDifferentBytes(cooked.Revision.GetPagePackBytes(), reopened.Revision.GetPagePackBytes()) == 0);
    RenderScene scene;
    REQUIRE(RenderScene::Load(root, workspace.Document(), scene, error, false) == true);
    REQUIRE(scene.Objects.size() == 1);
    CHECK(scene.Meshes[scene.Objects.first().Mesh].Positions == build.Mesh.Positions);
    CHECK(scene.Meshes[scene.Objects.first().Mesh].Normals == build.Mesh.Normals);

    // Opening the panel again shows the saved guide unchanged, so sculpting is available at once.
    REQUIRE(workspace.SelectEntity(key) == true);
    viewport.GetEditTerrainAction().trigger();
    REQUIRE(waitForReady() == true);
    CHECK(guidesOrNull->count() == 1);
    const QWidget* sculptOrNull = panelOrNull->findChild<QWidget*>(QStringLiteral("worldTerrainSculptBrush"));
    REQUIRE(sculptOrNull != nullptr);
    CHECK(sculptOrNull->isEnabled() == true);

    // One tool owns the click: placing a route's anchor and drawing a guide switch each other off.
    QCheckBox* planOrNull = panelOrNull->findChild<QCheckBox*>(QStringLiteral("worldTerrainRoutePlan"));
    QPushButton* anchorOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainRouteAddAnchor"));
    REQUIRE(planOrNull != nullptr);
    REQUIRE(anchorOrNull != nullptr);
    planOrNull->setChecked(true);
    REQUIRE(waitForReady() == true);
    chooseTool(QStringLiteral("Draw ridge"));
    anchorOrNull->click();
    CHECK(anchorOrNull->isChecked() == true);
    CHECK(toolOrNull->currentIndex() == 0);
    chooseTool(QStringLiteral("Draw ridge"));
    CHECK(anchorOrNull->isChecked() == false);
    CHECK(toolOrNull->currentText() == QStringLiteral("Draw ridge"));
}
} // namespace ludus::editor
