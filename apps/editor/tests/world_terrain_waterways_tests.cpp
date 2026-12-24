// Authored rivers and lakes of World terrain: one watershed over two cooked pages with an outlet, a lake and a dry
// hollow, taken through the recipe, the Terrain panel, saving and Play. The solver's own contracts are covered by
// modules/content/terrain/tests/terrain_waterways_tests.cpp.

#include "viewport_fixture.h"

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_object_interaction.h"
#include "internal/viewport_object_overlay.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_cook.h"
#include "internal/world_terrain_sampled_heights.h"
#include "internal/world_terrain_waterways.h"
#include "internal/world_workspace.h"

#include <ludus/content/terrain/terrain_waterways.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#if defined(LUDUS_EDITOR_GPU_PREVIEW)
#    include "terrain_trial_fixture.h"
#endif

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
/// Cells of each cooked page; the watershed spans two of them along X.
constexpr int32 TILE_CELLS = 24;
constexpr int32 COLUMNS = 2 * TILE_CELLS + 1;
constexpr int32 ROWS = TILE_CELLS + 1;
constexpr int32 VALLEY_ROW = TILE_CELLS / 2;
constexpr float32 LAKE_LEVEL = 17.5F;
constexpr float32 RIVER_SOURCE = 0.08F;
/// Grid position of the dry control, a hollow on the valley side.
constexpr math::Vector2 HOLLOW{38, 4};

[[nodiscard]] float32 GetBowlDepth(math::Vector2 position, math::Vector2 centre, float32 radius, float32 depth)
{
    const math::Vector2 offset = position - centre;
    return depth * math::Max(0.0F, 1 - (math::Dot(offset, offset) / (radius * radius)));
}

/// A valley falling towards +X, with a basin across the page border and a hollow on its side.
[[nodiscard]] QJsonObject MakeWatershedSource()
{
    QJsonArray rows;
    for (int32 z = 0; z < ROWS; ++z)
    {
        QJsonArray row;
        for (int32 x = 0; x < COLUMNS; ++x)
        {
            const math::Vector2 position{static_cast<float32>(x), static_cast<float32>(z)};
            const float32 side = math::Abs(position.Y - static_cast<float32>(VALLEY_ROW));
            row.append(static_cast<float64>(
                20 - (0.05F * position.X) + (0.2F * side) -
                GetBowlDepth(position, {static_cast<float32>(TILE_CELLS), static_cast<float32>(VALLEY_ROW)}, 6, 4) -
                GetBowlDepth(position, HOLLOW, 2.5F, 1.5F)));
        }
        rows.append(row);
    }
    return {{QStringLiteral("rows"), rows},
            {QStringLiteral("spacingMetres"), 1},
            {QStringLiteral("cellsPerPage"), TILE_CELLS},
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

[[nodiscard]] QJsonObject MakeDefaultRecipe(const WorldDocument& world)
{
    QJsonObject recipe;
    for (const QJsonValue value :
         world.Component(GetTerrainComponentId()).value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        recipe.insert(property.value(QStringLiteral("id")).toString(), property.value(QStringLiteral("default")));
    }
    recipe.insert(QStringLiteral("rivers"), true);
    return recipe;
}

[[nodiscard]] QJsonObject MakeRecipe(const WorldDocument& world)
{
    QJsonObject recipe = MakeDefaultRecipe(world);
    recipe.insert(QStringLiteral("riverSource"), static_cast<float64>(RIVER_SOURCE));
    SetSampledTerrainSource(MakeWatershedSource(), recipe);
    return recipe;
}

/// Terrain-local position of a grid position.
[[nodiscard]] math::Vector2 ToMesh(math::Vector2 position)
{
    return {position.X - static_cast<float32>(TILE_CELLS), position.Y - static_cast<float32>(VALLEY_ROW)};
}

[[nodiscard]] qsizetype GetSample(math::Vector2 position)
{
    return (static_cast<qsizetype>(position.Y) * COLUMNS) + static_cast<qsizetype>(position.X);
}

[[nodiscard]] TerrainWaterwaySettings MakeSettings()
{
    TerrainWaterwaySettings settings;
    settings.OutletsMesh = {ToMesh({COLUMNS - 1, VALLEY_ROW})};
    settings.LakesMesh = {{ .PositionMetres = {}, .LevelMetres = LAKE_LEVEL }};
    settings.CrossingsMesh = {
        { .FromMetres = ToMesh({38, 8}), .ToMetres = ToMesh({38, 16}), .LandingRadiusMetres = 1.5F }};
    return settings;
}

[[nodiscard]] QJsonObject GetRecipe(const WorldDocument& world, const QString& key)
{
    return world.Entity(key).value(QStringLiteral("components")).toObject().value(GetTerrainComponentId()).toObject();
}

/// Every output of two builds that a saved World must reproduce.
void RequireEqualBuilds(const TerrainBuild& first, const TerrainBuild& second)
{
    CHECK(first.Mesh.Positions == second.Mesh.Positions);
    CHECK(first.Water.Positions == second.Water.Positions);
    CHECK(first.Water.Indices == second.Water.Indices);
    CHECK(first.Waterways.LinesMesh == second.Waterways.LinesMesh);
    CHECK(first.Waterways.Exclusions == second.Waterways.Exclusions);
}

[[nodiscard]] bool HasFlag(uint8 flags, uint8 flag)
{
    return (flags & flag) != 0;
}
} // namespace

TEST_CASE("Authored waterways round trip through the terrain recipe", "[editor][world][terrain][waterways]")
{
    const WorldDocument world = MakeWorld();
    QJsonObject recipe = MakeRecipe(world);
    QString error;
    TerrainBuild original;
    REQUIRE(BuildTerrain(recipe, original, error) == true);
    CHECK(original.Waterways.Exclusions.isEmpty() == true);
    const int32 originalVersion = recipe.value(QStringLiteral("version")).toInt();

    WriteTerrainWaterways(MakeSettings(), recipe);
    CHECK(recipe.value(QStringLiteral("version")).toInt() == 7);
    CHECK(CountTerrainPayloadFields(recipe) == 2);
    REQUIRE(ValidateTerrainRecipe(recipe, error) == true);
    TerrainWaterwaySettings read;
    REQUIRE(ReadTerrainWaterways(recipe, read, error) == true);
    QJsonObject rewritten = recipe;
    WriteTerrainWaterways(read, rewritten);
    CHECK(rewritten == recipe);

    SECTION("a disabled river setting keeps the payload without applying it")
    {
        recipe.insert(QStringLiteral("rivers"), false);
        TerrainBuild dry;
        REQUIRE(BuildTerrain(recipe, dry, error) == true);
        CHECK(dry.Water.Positions.isEmpty() == true);
        CHECK(dry.Waterways.Exclusions.isEmpty() == true);
    }

    SECTION("removing the payload restores the original carve exactly")
    {
        recipe.remove(TERRAIN_WATERWAYS_FIELD);
        SetTerrainRecipeVersion(recipe);
        CHECK(recipe.value(QStringLiteral("version")).toInt() == originalVersion);
        TerrainBuild restored;
        REQUIRE(BuildTerrain(recipe, restored, error) == true);
        CHECK(restored.Mesh.Positions == original.Mesh.Positions);
        CHECK(restored.Water.Positions == original.Water.Positions);
    }

    SECTION("malformed and outside constraints are refused with their number")
    {
        TerrainWaterwaySettings outside = MakeSettings();
        outside.LakesMesh.append({ .PositionMetres = {100, 0}, .LevelMetres = 1 });
        WriteTerrainWaterways(outside, recipe);
        CHECK(ValidateTerrainRecipe(recipe, error) == false);
        CHECK(error.contains(QStringLiteral("lake 2")) == true);

        QJsonObject unknown = recipe.value(TERRAIN_WATERWAYS_FIELD).toObject();
        unknown.insert(QStringLiteral("depth"), 1);
        recipe.insert(TERRAIN_WATERWAYS_FIELD, unknown);
        CHECK(ValidateTerrainRecipe(recipe, error) == false);

        TerrainWaterwaySettings crowded;
        for (foundation::usize index = 0; index <= terrain::MAX_TERRAIN_WATERWAY_OUTLETS; ++index)
        {
            crowded.OutletsMesh.append(math::Vector2{});
        }
        WriteTerrainWaterways(crowded, recipe);
        CHECK(ValidateTerrainRecipe(recipe, error) == false);
        CHECK(error.contains(QStringLiteral("at most 8 outlets")) == true);
    }

    SECTION("a smaller footprint drops only what it leaves outside")
    {
        const QJsonObject previous = recipe;
        CHECK(RemoveClippedTerrainWaterways(previous, recipe) == 0);
        recipe.insert(QStringLiteral("width"), 40);
        CHECK(RemoveClippedTerrainWaterways(previous, recipe) == 1);
        REQUIRE(ReadTerrainWaterways(recipe, read, error) == true);
        CHECK(read.OutletsMesh.isEmpty() == true);
        CHECK(read.LakesMesh.size() == 1);
        CHECK(read.CrossingsMesh.size() == 1);
    }
}

TEST_CASE("A two-page watershed keeps its lake and river and leaves the hollow dry",
          "[editor][world][terrain][waterways]")
{
    const WorldDocument world = MakeWorld();
    QJsonObject recipe = MakeRecipe(world);
    WriteTerrainWaterways(MakeSettings(), recipe);
    QString error;
    TerrainBuild build;
    const bool isBuilt = BuildTerrain(recipe, build, error);
    INFO(error.toStdString());
    REQUIRE(isBuilt == true);
    const QList<uint8>& exclusions = build.Waterways.Exclusions;
    REQUIRE(exclusions.size() == static_cast<qsizetype>(COLUMNS) * ROWS);

    // The lake is wet on both pages and on the column they share; the hollow stays dry and unchanged.
    for (const float32 column : {21.0F, 24.0F, 27.0F})
    {
        CHECK(HasFlag(exclusions[GetSample({column, VALLEY_ROW})], terrain::TERRAIN_EXCLUSION_WATER) == true);
    }
    CHECK(exclusions[GetSample(HOLLOW)] == 0);

    // Landings keep the ground they had before the solve, and the river passes between them.
    QJsonObject dryRecipe = recipe;
    dryRecipe.insert(QStringLiteral("rivers"), false);
    TerrainBuild dry;
    REQUIRE(BuildTerrain(dryRecipe, dry, error) == true);
    for (const float32 row : {8.0F, 16.0F})
    {
        const qsizetype landing = GetSample({38, row});
        CHECK(HasFlag(exclusions[landing], terrain::TERRAIN_EXCLUSION_CROSSING) == true);
        CHECK(build.Mesh.Positions[landing] == dry.Mesh.Positions[landing]);
    }
    bool hasRiverBetween = false;
    for (int32 row = 9; row < 16; ++row)
    {
        const qsizetype sample = GetSample({38, static_cast<float32>(row)});
        hasRiverBetween =
            hasRiverBetween == true || HasFlag(exclusions[sample], terrain::TERRAIN_EXCLUSION_WATER) == true;
    }
    CHECK(hasRiverBetween == true);

    // One closed shore stands at the authored level.
    bool hasShore = false;
    for (const QList<math::Vector3>& lineMesh : build.Waterways.LinesMesh)
    {
        REQUIRE(lineMesh.size() >= 2);
        bool isShore = lineMesh.first() == lineMesh.last();
        for (const math::Vector3& pointMesh : lineMesh)
        {
            isShore = isShore == true && pointMesh.Y == LAKE_LEVEL;
        }
        hasShore = hasShore == true || isShore == true;
    }
    CHECK(hasShore == true);

    // Water vertices stand at the level of their water or on lower ground, never above both.
    float32 highest = LAKE_LEVEL;
    for (const math::Vector3& positionMesh : build.Water.Positions)
    {
        const qsizetype sample = GetSample({math::Clamp(positionMesh.X + TILE_CELLS, 0.0F, COLUMNS - 1.0F),
                                            math::Clamp(positionMesh.Z + VALLEY_ROW, 0.0F, ROWS - 1.0F)});
        const bool isWet = HasFlag(exclusions[sample], terrain::TERRAIN_EXCLUSION_WATER);
        const float32 groundMesh = build.Mesh.Positions[sample].Y;
        CHECK((isWet == true ? positionMesh.Y > groundMesh : positionMesh.Y <= groundMesh));
        highest = math::Max(highest, positionMesh.Y);
    }
    CHECK(highest >= LAKE_LEVEL);

    SECTION("moving the outlet reroutes the river below the lake")
    {
        TerrainWaterwaySettings moved = MakeSettings();
        moved.CrossingsMesh.clear();
        moved.OutletsMesh = {ToMesh({COLUMNS - 1, VALLEY_ROW - 6})};
        WriteTerrainWaterways(moved, recipe);
        TerrainBuild rerouted;
        const bool isRerouted = BuildTerrain(recipe, rerouted, error);
        INFO(error.toStdString());
        REQUIRE(isRerouted == true);
        const qsizetype outlet = GetSample({COLUMNS - 1, VALLEY_ROW - 6});
        CHECK(HasFlag(exclusions[outlet], terrain::TERRAIN_EXCLUSION_WATER) == false);
        CHECK(HasFlag(rerouted.Waterways.Exclusions[outlet], terrain::TERRAIN_EXCLUSION_WATER) == true);
        // The river that leaves the lake now ends at the moved outlet instead of on the valley floor.
        const auto endsAt = [](const TerrainBuild& solved, math::Vector2 positionMesh) -> bool {
            bool isFound = false;
            for (const QList<math::Vector3>& lineMesh : solved.Waterways.LinesMesh)
            {
                isFound =
                    isFound == true || (lineMesh.last().X == positionMesh.X && lineMesh.last().Z == positionMesh.Y &&
                                        lineMesh.first() != lineMesh.last() && lineMesh.last().Y <= lineMesh.first().Y);
            }
            return isFound;
        };
        CHECK(endsAt(rerouted, moved.OutletsMesh.first()) == true);
        CHECK(endsAt(rerouted, MakeSettings().OutletsMesh.first()) == false);
        CHECK(endsAt(build, MakeSettings().OutletsMesh.first()) == true);
    }

    SECTION("the cooked pages carry the solved ground")
    {
        TerrainCookedInspection inspection;
        const bool isCooked = CookTerrainForInspection(recipe, inspection, error);
        INFO(error.toStdString());
        REQUIRE(isCooked == true);
        CHECK(inspection.Layout.PagesX == 2);
        CHECK(inspection.Layout.PagesZ == 1);
        REQUIRE(inspection.HeightsMetres.size() == build.Mesh.Positions.size());
        uint32 mismatches = 0;
        for (qsizetype sample = 0; sample < inspection.HeightsMetres.size(); ++sample)
        {
            const float64 difference =
                inspection.HeightsMetres[sample] - static_cast<float64>(build.Mesh.Positions[sample].Y);
            mismatches += math::Abs(difference) > 1.0 / 1024 ? 1 : 0;
        }
        CHECK(mismatches == 0);
    }
}

TEST_CASE("Default terrain solves within the default cut limit", "[editor][world][terrain][waterways]")
{
    constexpr int32 SEEDS = 32;
    const WorldDocument world = MakeWorld();
    const QString shape = GENERATE(QStringLiteral("Rolling Hills"), QStringLiteral("Ridges"));
    for (int32 seed = 0; seed < SEEDS; ++seed)
    {
        QJsonObject recipe = MakeDefaultRecipe(world);
        recipe.insert(QStringLiteral("shape"), shape);
        recipe.insert(QStringLiteral("seed"), seed);
        WriteTerrainWaterways({}, recipe);
        TerrainBuild build;
        QString error;
        const bool isBuilt = BuildTerrain(recipe, build, error);
        INFO(shape.toStdString() << " seed " << seed << ": " << error.toStdString());
        CHECK(isBuilt == true);
        CHECK(build.Waterways.Exclusions.size() == build.Mesh.Positions.size());
    }
}

TEST_CASE("Rivers preview in a World without lights", "[editor][world][terrain][waterways]")
{
    WorldDocument world = MakeWorld();
    QJsonObject recipe = MakeRecipe(world);
    if (GENERATE(false, true) == true)
    {
        WriteTerrainWaterways(MakeSettings(), recipe);
    }
    QString key;
    QString error;
    REQUIRE(EditWorldTerrain(world, tests::MakeFixedEntropySource(), {}, recipe, key, error) == true);
    QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(root.path(), world, scene, error) == true);
    REQUIRE(scene.Lit == false);
    REQUIRE(scene.Objects.size() == 2);
    CHECK(scene.Objects[0].Surface == 0);
    CHECK(scene.Objects[1].Surface == -1);
    CHECK(scene.Objects[1].Tint == TERRAIN_WATER_TINT);
    CHECK(scene.Surfaces.size() == 1);
    RenderPreview preview;
    CHECK(preview.SetScene(scene) == true);
}

TEST_CASE("Each repair resolves the conflict it names", "[editor][world][terrain][waterways]")
{
    const WorldDocument world = MakeWorld();
    const QJsonObject base = MakeRecipe(world);
    TerrainWaterwaySettings settings = MakeSettings();
    terrain::TerrainWaterwayConflictKind expected = terrain::TerrainWaterwayConflictKind::None;
    QString action;
    SECTION("a lake above its spill is lowered")
    {
        settings.LakesMesh.first().LevelMetres = 40;
        expected = terrain::TerrainWaterwayConflictKind::LakeAboveSpill;
        action = QStringLiteral("Lower lake 1");
    }
    SECTION("a lake under its bed is raised")
    {
        settings.LakesMesh.first().LevelMetres = 5;
        expected = terrain::TerrainWaterwayConflictKind::LakeIsDry;
        action = QStringLiteral("Raise lake 1");
    }
    SECTION("a lake on open ground is removed")
    {
        settings.LakesMesh.append({ .PositionMetres = ToMesh({4, 2}), .LevelMetres = 25 });
        expected = terrain::TerrainWaterwayConflictKind::LakeHasNoBasin;
        action = QStringLiteral("Remove lake 2");
    }
    SECTION("a crossing over the outlet is removed")
    {
        settings.CrossingsMesh.append(
        {
            .FromMetres = ToMesh({COLUMNS - 1, VALLEY_ROW}),
            .ToMetres = ToMesh({COLUMNS - 1, VALLEY_ROW + 5}),
            .LandingRadiusMetres = 1,
        });
        expected = terrain::TerrainWaterwayConflictKind::CrossingOnOutlet;
        action = QStringLiteral("Remove crossing 2");
    }
    SECTION("a cut limit that is too small is raised")
    {
        settings.MaximumCutMetres = 0.01F;
        expected = terrain::TerrainWaterwayConflictKind::CutTooDeep;
        action = QStringLiteral("Allow cuts");
    }
    QJsonObject recipe = base;
    WriteTerrainWaterways(settings, recipe);
    TerrainBuild build;
    QString error;
    REQUIRE(BuildTerrain(recipe, build, error) == false);
    INFO(error.toStdString());
    CHECK(error.contains(QStringLiteral(". ")) == true);
    terrain::TerrainWaterwayConflict conflict;
    REQUIRE(FindTerrainWaterConflict(recipe, conflict) == true);
    CHECK(conflict.Kind == expected);
    TerrainWaterRepair repair;
    REQUIRE(ProposeTerrainWaterRepair(recipe, conflict, repair) == true);
    CHECK(repair.Action.startsWith(action) == true);
    CHECK(repair.Consequence.isEmpty() == false);
    const bool isRepaired = BuildTerrain(repair.Recipe, build, error);
    INFO(error.toStdString());
    CHECK(isRepaired == true);
    CHECK(FindTerrainWaterConflict(repair.Recipe, conflict) == false);
}

TEST_CASE("The Terrain panel places and repairs a lake that reopens unchanged", "[editor][world][terrain][waterways]")
{
#if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString path = QDir(root).filePath(QStringLiteral("water.world.json"));
    WorldDocument world = MakeWorld();
    QJsonObject recipe = MakeRecipe(world);
    recipe.insert(QStringLiteral("rivers"), false);
    QString key;
    QString error;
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
    QPushButton* repairOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainRepair"));
    QPushButton* lakeOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainWaterAddLake"));
    QPushButton* crossingOrNull = panelOrNull->findChild<QPushButton*>(QStringLiteral("worldTerrainWaterAddCrossing"));
    QCheckBox* riversOrNull = panelOrNull->findChild<QCheckBox*>(QStringLiteral("worldTerrainRivers"));
    QCheckBox* authorOrNull = panelOrNull->findChild<QCheckBox*>(QStringLiteral("worldTerrainWaterAuthor"));
    QDoubleSpinBox* levelOrNull = panelOrNull->findChild<QDoubleSpinBox*>(QStringLiteral("worldTerrainWaterLevel"));
    const QListWidget* listOrNull = panelOrNull->findChild<QListWidget*>(QStringLiteral("worldTerrainWaterList"));
    const QLabel* statusOrNull = panelOrNull->findChild<QLabel*>(QStringLiteral("worldTerrainStatus"));
    REQUIRE(commitOrNull != nullptr);
    REQUIRE(repairOrNull != nullptr);
    REQUIRE(lakeOrNull != nullptr);
    REQUIRE(crossingOrNull != nullptr);
    REQUIRE(riversOrNull != nullptr);
    REQUIRE(authorOrNull != nullptr);
    REQUIRE(levelOrNull != nullptr);
    REQUIRE(listOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    PreviewViewport& viewport = renderOrNull->GetViewport();
    ViewportObjectInteraction& interaction = viewport.GetObjectInteraction();
    const auto waitForReady = [&]() -> bool {
        return QTest::qWaitFor([commitOrNull]() { return commitOrNull->isEnabled(); }, WAIT_MILLISECONDS);
    };
    viewport.GetEditTerrainAction().trigger();
    REQUIRE(panelOrNull->isVisible() == true);
    REQUIRE(waitForReady() == true);
    CHECK(authorOrNull->isVisible() == false);
    CHECK(interaction.GetTerrainWaterLineCount() == 0);
    riversOrNull->setChecked(true);
    CHECK(authorOrNull->isVisible() == true);
    authorOrNull->setChecked(true);
    {
        const bool isReady = waitForReady();
        INFO(statusOrNull->text().toStdString());
        REQUIRE(isReady == true);
    }
    CHECK(interaction.GetTerrainWaterLineCount() > 0);

    // Click the middle of the basin.
    interaction.SetActive(true);
    renderOrNull->Preview().SetAxisView(EditorAxisView::Top);
    interaction.ClearPresentedView();
    const QRectF framePixel(0, 0, 800, 600);
    lakeOrNull->click();
    CHECK(statusOrNull->text().contains(QStringLiteral("Click a hollow")) == true);
    REQUIRE(interaction.Hover(framePixel.center(), framePixel) == true);
    REQUIRE(interaction.Press(framePixel.center(), framePixel) == true);
    CHECK(lakeOrNull->isChecked() == false);
    REQUIRE(listOrNull->count() == 1);
    CHECK(listOrNull->item(0)->text().startsWith(QStringLiteral("Lake 1")) == true);
    REQUIRE(waitForReady() == true);
    CHECK(workspace.Document().Draft() == committed);

    // A level above the spill is refused: the accepted shore stays on screen and cannot be committed.
    const QByteArray accepted = renderOrNull->Preview().Scene().Identity;
    const foundation::usize acceptedLines = interaction.GetTerrainWaterLineCount();
    levelOrNull->setValue(40);
    CHECK(commitOrNull->isEnabled() == false);
    REQUIRE(QTest::qWaitFor([repairOrNull]() { return repairOrNull->isVisible(); }, WAIT_MILLISECONDS) == true);
    CHECK(statusOrNull->text().contains(QStringLiteral("Lake 1 spills")) == true);
    CHECK(commitOrNull->isEnabled() == false);
    CHECK(renderOrNull->Preview().Scene().Identity == accepted);
    CHECK(interaction.GetTerrainWaterLineCount() == acceptedLines);
    CHECK(workspace.Document().Draft() == committed);

    // The repair names its change, defaults to Cancel and only edits the draft.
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
    CHECK(repairOrNull->text().startsWith(QStringLiteral("Lower lake 1 to")) == true);
    answerRepair(false);
    CHECK(levelOrNull->value() == 40);
    CHECK(repairOrNull->isVisible() == true);
    answerRepair(true);
    CHECK(levelOrNull->value() < 20);
    CHECK(repairOrNull->isVisible() == false);
    REQUIRE(waitForReady() == true);
    CHECK(workspace.Document().Draft() == committed);

    commitOrNull->click();
    REQUIRE(panelOrNull->isHidden() == true);
    CHECK(interaction.GetTerrainWaterLineCount() == 0);
    const QJsonObject applied = workspace.Document().Draft();
    CHECK(applied != committed);
    workspace.Undo();
    CHECK(workspace.Document().Draft() == committed);
    workspace.Redo();
    CHECK(workspace.Document().Draft() == applied);
    REQUIRE(workspace.Save() == true);

    // A reopened World reproduces the water of a clean cook of the same recipe.
    TerrainBuild cooked;
    REQUIRE(BuildTerrain(GetRecipe(workspace.Document(), key), cooked, error) == true);
    REQUIRE(workspace.Open(path) == true);
    CHECK(workspace.Document().Draft() == applied);
    TerrainBuild reopened;
    REQUIRE(BuildTerrain(GetRecipe(workspace.Document(), key), reopened, error) == true);
    RequireEqualBuilds(cooked, reopened);
    RenderScene scene;
    REQUIRE(RenderScene::Load(root, workspace.Document(), scene, error, false) == true);
    REQUIRE(scene.Objects.size() == 2);
    CHECK(scene.Meshes[scene.Objects[1].Mesh].Positions == cooked.Water.Positions);
    CHECK(scene.TerrainWaterLines.value(key) == cooked.Waterways.LinesMesh);

    // Opening the panel again shows the saved recipe unchanged, so sculpting is available at once.
    REQUIRE(workspace.SelectEntity(key) == true);
    viewport.GetEditTerrainAction().trigger();
    REQUIRE(waitForReady() == true);
    CHECK(authorOrNull->isChecked() == true);
    CHECK(listOrNull->count() == 1);
    const QWidget* sculptOrNull = panelOrNull->findChild<QWidget*>(QStringLiteral("worldTerrainSculptBrush"));
    REQUIRE(sculptOrNull != nullptr);
    CHECK(sculptOrNull->isEnabled() == true);
}

TEST_CASE("Play receives the solved ground and its water", "[world][playable-world][terrain][waterways]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    WorldDocument world = MakeWorld();
    QJsonObject recipe = MakeRecipe(world);
    WriteTerrainWaterways(MakeSettings(), recipe);
    tests::SequentialEntropy sequence;
    const foundation::identity::EntropySource entropy = tests::MakeSequentialEntropySource(sequence);
    QString key;
    QString error;
    REQUIRE(EditWorldTerrain(world, entropy, {}, recipe, key, error) == true);
    REQUIRE(world.Attach(key, error, GetStaticColliderComponentId()) == true);
    QString spawn;
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), spawn, error) == true);
    // Stand on the valley side, above the river.
    QJsonObject components = world.Entity(spawn).value(QStringLiteral("components")).toObject();
    QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
    transform.insert(QStringLiteral("y"), 26);
    transform.insert(QStringLiteral("z"), -8);
    components.insert(QStringLiteral("transform"), transform);
    REQUIRE(world.Edit(spawn, components, QStringLiteral("Player"), error) == true);
    const QString relative = QStringLiteral("water.world.json");
    {
        QFile file(temporary.filePath(relative));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = world.Encode();
        REQUIRE(file.write(bytes) == bytes.size());
    }
    const QString output = temporary.filePath(QStringLiteral("water.luplay"));
    const bool isPrepared =
        PrepareSavedPlayableWorld(temporary.path(), relative, QStringLiteral("raster"), output, error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    QFile file(output);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const QByteArray encoded = file.readAll();
    first_person::PlayableSnapshot snapshot;
    REQUIRE(first_person::DecodePlayableSnapshot(
                {reinterpret_cast<const uint8*>(encoded.constData()), static_cast<foundation::usize>(encoded.size())},
                snapshot) == true);

    TerrainBuild build;
    REQUIRE(BuildTerrain(recipe, build, error) == true);
    REQUIRE(snapshot.Scene.Objects.GetSize() == 2);
    REQUIRE(snapshot.ColliderObjects.GetSize() == 1);
    // Both meshes reach the player as built. Only the ground is solid, so water never carries the player.
    const foundation::usize ground = snapshot.ColliderObjects[0];
    CHECK(snapshot.Scene.Objects[ground].SourceId == ComputeRenderSceneSourceId(key));
    const auto countMismatches = [&](foundation::usize object, const QList<math::Vector3>& expectedMesh) -> uint32 {
        const foundation::Array<math::Vector3>& actualMesh =
            snapshot.Scene.Meshes[snapshot.Scene.Objects[object].Mesh].Positions;
        REQUIRE(actualMesh.GetSize() == static_cast<foundation::usize>(expectedMesh.size()));
        uint32 mismatches = 0;
        for (foundation::usize vertex = 0; vertex < actualMesh.GetSize(); ++vertex)
        {
            mismatches += actualMesh[vertex] == expectedMesh[static_cast<qsizetype>(vertex)] ? 0 : 1;
        }
        return mismatches;
    };
    CHECK(countMismatches(ground, build.Mesh.Positions) == 0);
    CHECK(countMismatches(1 - ground, build.Water.Positions) == 0);
}

#if defined(LUDUS_EDITOR_GPU_PREVIEW)
// Draws the reopened watershed in the Editor and prepares it for ludus_terrain_player_trial. The commands are in
// docs/modules/content/terrain.md.
TEST_CASE("The reopened watershed draws in the Editor and prepares for the player", "[.terrain-water-trial]")
{
    const QDir directory(qEnvironmentVariable("LUDUS_TERRAIN_TRIAL"));
    REQUIRE(directory.isAbsolute() == true);
    WorldDocument world = MakeWorld();
    tests::SequentialEntropy sequence;
    const foundation::identity::EntropySource entropy = tests::MakeSequentialEntropySource(sequence);
    QJsonObject recipe = MakeRecipe(world);
    // Keep the valley below the snow, so the ground shows its slopes.
    recipe.insert(QStringLiteral("snowLine"), 60);
    WriteTerrainWaterways(MakeSettings(), recipe);
    QString key;
    QString sun;
    QString player;
    QString error;
    REQUIRE(EditWorldTerrain(world, entropy, {}, recipe, key, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), sun, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), player, error) == true);
    QJsonObject lit = world.Entity(sun).value(QStringLiteral("components")).toObject();
    QJsonObject light = lit.value(QStringLiteral("light")).toObject();
    light.insert(QStringLiteral("intensity"), 4);
    lit.insert(QStringLiteral("light"), light);
    REQUIRE(world.Edit(sun, lit, QStringLiteral("Sun"), error) == true);
    // Look down the valley from above the inflow, over the lake towards the outlet.
    QJsonObject components = world.Entity(player).value(QStringLiteral("components")).toObject();
    QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
    transform.insert(QStringLiteral("x"), -16);
    transform.insert(QStringLiteral("y"), 26);
    transform.insert(QStringLiteral("z"), 8);
    transform.insert(QStringLiteral("rx"), -24);
    transform.insert(QStringLiteral("ry"), -65);
    components.insert(QStringLiteral("transform"), transform);
    REQUIRE(world.Edit(player, components, QStringLiteral("Player"), error) == true);
    const QString relative = QStringLiteral("water.world.json");
    tests::WriteFile(directory.filePath(relative), world.Encode());

    WorldDocument saved;
    REQUIRE(LoadSavedProjectWorld(directory.absolutePath(), relative, saved, error) == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(directory.absolutePath(), saved, scene, error) == true);
    REQUIRE(scene.Lit == true);
    graphics::rhi::Shutdown();
    graphics::rhi::DeviceHandle device;
    graphics::rhi::SurfaceHandle surface;
    tests::CreateTrialDevice(device, surface);
    tests::CaptureTerrain(scene,
                          { .EyeWorld = {-22, 34, 24}, .TargetWorld = {2, 17, 0}, .VerticalFov = 1 },
                          directory.filePath(QStringLiteral("editor.png")),
                          device,
                          surface);
    graphics::rhi::Shutdown();
    const bool isPrepared = PrepareSavedPlayableWorld(directory.absolutePath(),
                                                      relative,
                                                      QStringLiteral("raster"),
                                                      directory.filePath(QStringLiteral("world.luplay")),
                                                      error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
}
#endif
} // namespace ludus::editor
