// Authored World foliage without a viewport: the recipe payload, the masks and the cook. Every comparison uses the
// cooked pages, so a test that passes describes what an exported World carries.

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/preview_lighting.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_foliage.h"
#include "internal/world_foliage_cook.h"
#include "internal/world_foliage_species.h"
#include "internal/world_terrain.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/runtime/resources/scene.h>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
using content::foliage_cook::FoliageCandidateKey;
using foundation::float32;
using foundation::float64;
using foundation::uint16;
using foundation::uint32;
using foundation::uint64;

constexpr uint64 TEST_DOMAIN_ID = 0x1f2e3d4c5b6a7988U;
constexpr uint64 OTHER_DOMAIN_ID = 0x0102030405060708U;
constexpr uint16 TREES = 1;
constexpr uint16 GRASS = 2;
constexpr float64 EXTENT_METRES = 32;
constexpr int SAMPLES = 33;

/// Built-in terrain defaults: 32 m of rolling hills on 1 m samples, two foliage pages per side.
[[nodiscard]] QJsonObject MakeRecipe(float64 relief)
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    QJsonObject recipe;
    for (const QJsonValue value :
         world.Component(GetTerrainComponentId()).value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        recipe.insert(property.value(QStringLiteral("id")).toString(), property.value(QStringLiteral("default")));
    }
    recipe.insert(QStringLiteral("width"), EXTENT_METRES);
    recipe.insert(QStringLiteral("depth"), EXTENT_METRES);
    recipe.insert(QStringLiteral("samples"), SAMPLES);
    recipe.insert(QStringLiteral("minimumElevation"), 0);
    recipe.insert(QStringLiteral("maximumElevation"), relief);
    recipe.insert(QStringLiteral("rivers"), false);
    SetTerrainRecipeVersion(recipe);
    return recipe;
}

[[nodiscard]] TerrainBuild BuildGround(const QJsonObject& recipe)
{
    TerrainBuild build;
    QString error;
    const bool isBuilt = BuildTerrainGround(recipe, build, error);
    INFO(error.toStdString());
    REQUIRE(isBuilt == true);
    return build;
}

void AddLayer(uint64 speciesKey, float32 coverage, QJsonObject& inoutRecipe)
{
    WorldFoliageSettings settings;
    QString error;
    uint16 layerId = 0;
    REQUIRE(ReadWorldFoliage(inoutRecipe, settings, error) == true);
    REQUIRE(AddWorldFoliageLayer(BuildGround(inoutRecipe).Grid, speciesKey, TEST_DOMAIN_ID, settings, layerId, error) ==
            true);
    settings.Layers.last().Coverage = coverage;
    WriteWorldFoliage(settings, inoutRecipe);
}

[[nodiscard]] WorldFoliageSettings ReadSettings(const QJsonObject& recipe)
{
    WorldFoliageSettings settings;
    QString error;
    const bool isRead = ReadWorldFoliage(recipe, settings, error);
    INFO(error.toStdString());
    REQUIRE(isRead == true);
    return settings;
}

void Cook(const QJsonObject& recipe, WorldFoliageBuild& inoutBuild, float32 scale = 1)
{
    QString error;
    const bool isCooked = RefreshWorldFoliage(BuildGround(recipe), ReadSettings(recipe), scale, inoutBuild, error);
    INFO(error.toStdString());
    REQUIRE(isCooked == true);
}

void AppendStroke(uint16 layerId,
                  WorldFoliageStrokeKind kind,
                  float32 amount,
                  const QList<math::Vector2>& pointsMesh,
                  float32 radius,
                  QJsonObject& inoutRecipe,
                  bool shouldReplant = false)
{
    WorldFoliageStroke stroke;
    stroke.Shape.PointsMesh = pointsMesh;
    stroke.Shape.Radius = radius;
    stroke.Shape.Value = amount;
    stroke.Kind = kind;
    stroke.ShouldReplant = shouldReplant;
    QString error;
    const bool isAppended = AppendWorldFoliageStroke(layerId, stroke, inoutRecipe, error);
    INFO(error.toStdString());
    REQUIRE(isAppended == true);
}

/// Exact identity and transform of every plant of a layer.
[[nodiscard]] QSet<QString> DescribePlants(const WorldFoliageBuild& build, uint16 layerId)
{
    QSet<QString> descriptions;
    for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(build, layerId))
    {
        descriptions.insert(QStringLiteral("%1/%2/%3/%4 %5 %6 %7 %8")
                                .arg(plant.Key.Layer)
                                .arg(plant.Key.CellX)
                                .arg(plant.Key.CellZ)
                                .arg(plant.Key.Slot)
                                .arg(static_cast<float64>(plant.PositionMesh.X), 0, 'g', 9)
                                .arg(static_cast<float64>(plant.PositionMesh.Y), 0, 'g', 9)
                                .arg(static_cast<float64>(plant.PositionMesh.Z), 0, 'g', 9)
                                .arg(static_cast<float64>(plant.Scale), 0, 'g', 9));
    }
    return descriptions;
}

/// Rise over run of the terrain triangle below a position, from the drawn mesh rather than the cook's sampler.
struct GroundProbe final
{
    float32 Rise = 0;
    float32 HeightMesh = 0;
};

/// Slope and height of the drawn triangle under a point.
[[nodiscard]] GroundProbe ProbeGround(const TerrainBuild& terrain, const math::Vector3& positionMesh)
{
    const PreviewMesh& mesh = terrain.Mesh;
    for (qsizetype corner = 0; corner + 2 < mesh.Indices.size(); corner += 3)
    {
        const math::Vector3 a = mesh.Positions[mesh.Indices[corner]];
        const math::Vector3 b = mesh.Positions[mesh.Indices[corner + 1]];
        const math::Vector3 c = mesh.Positions[mesh.Indices[corner + 2]];
        const float32 area = ((b.X - a.X) * (c.Z - a.Z)) - ((b.Z - a.Z) * (c.X - a.X));
        const float32 u = (((positionMesh.X - a.X) * (c.Z - a.Z)) - ((positionMesh.Z - a.Z) * (c.X - a.X))) / area;
        const float32 v = (((b.X - a.X) * (positionMesh.Z - a.Z)) - ((b.Z - a.Z) * (positionMesh.X - a.X))) / area;
        if (u >= 0 && v >= 0 && u + v <= 1)
        {
            const math::Vector3 normal = math::Cross(b - a, c - a);
            return
            {
                .Rise = math::Sqrt((normal.X * normal.X) + (normal.Z * normal.Z)) / math::Abs(normal.Y),
                .HeightMesh = a.Y + (u * (b.Y - a.Y)) + (v * (c.Y - a.Y)),
            };
        }
    }
    FAIL("the plant stands outside the terrain");
    return {};
}

[[nodiscard]] float32 MeasureGroundGap(const TerrainBuild& terrain, const math::Vector3& positionMesh)
{
    return math::Abs(positionMesh.Y - ProbeGround(terrain, positionMesh).HeightMesh);
}
} // namespace

TEST_CASE("World foliage settings survive a recipe and reject damaged ones", "[editor][world][foliage]")
{
    QJsonObject recipe = MakeRecipe(1);
    const QJsonObject plain = recipe;
    AddLayer(foliage_species::BROADLEAF, 1, recipe);
    AddLayer(foliage_species::GRASS, 0, recipe);
    AppendStroke(GRASS, WorldFoliageStrokeKind::Density, 0.5F, {{1, 2}, {3, 4}}, 2, recipe);
    AppendStroke(GRASS, WorldFoliageStrokeKind::Clear, 1, {{1, 2}}, 1, recipe);
    WorldFoliageSettings settings = ReadSettings(recipe);
    QString error;
    REQUIRE(SetWorldFoliageRemoval({ .Layer = GRASS, .Slot = 3, .CellX = -2, .CellZ = 5 }, true, settings, error) ==
            true);
    REQUIRE(SetWorldFoliageRemoval(
                {
                    .Layer = TREES,
                    .Slot = 0,
                    .CellX = 1,
                    .CellZ = 1,
                },
                true,
                settings,
                error) == true);
    REQUIRE(settings.Removals.first().Layer == TREES);
    WriteWorldFoliage(settings, recipe);
    CHECK(recipe.value(QStringLiteral("version")).toInt() == 11);
    // Through text, as the World file stores it.
    const QJsonObject reopened = QJsonDocument::fromJson(QJsonDocument(recipe).toJson(QJsonDocument::Compact)).object();
    QJsonObject rewritten = reopened;
    WriteWorldFoliage(ReadSettings(reopened), rewritten);
    CHECK(rewritten == recipe);

    const auto damage = [&](const QString& field, const QJsonValue& value) {
        QJsonObject payload = recipe.value(TERRAIN_FOLIAGE_FIELD).toObject();
        payload.insert(field, value);
        QJsonObject damaged = recipe;
        damaged.insert(TERRAIN_FOLIAGE_FIELD, payload);
        WorldFoliageSettings preserved = settings;
        QString cause;
        CHECK(ReadWorldFoliage(damaged, preserved, cause) == false);
        CHECK(cause.isEmpty() == false);
        CHECK(preserved.Layers.size() == settings.Layers.size());
        TerrainBuild build;
        CHECK(BuildTerrainGround(damaged, build, cause) == false);
    };
    damage(QStringLiteral("domain"), QStringLiteral("0"));
    damage(QStringLiteral("layers"), QJsonArray{});
    damage(QStringLiteral("spacing"), 0);
    damage(QStringLiteral("removed"), QJsonArray{QJsonArray{2, 0, 0, 0}, QJsonArray{1, 0, 0, 0}});
    damage(QStringLiteral("unknown"), 1);

    settings.Layers.clear();
    WriteWorldFoliage(settings, recipe);
    CHECK(recipe == plain);
}

TEST_CASE("Painting one foliage layer recooks only its reach and leaves the other layer alone",
          "[editor][world][foliage]")
{
    QJsonObject recipe = MakeRecipe(1);
    AddLayer(foliage_species::BROADLEAF, 1, recipe);
    AddLayer(foliage_species::GRASS, 0, recipe);
    WorldFoliageBuild build;
    Cook(recipe, build);
    const QSet<QString> trees = DescribePlants(build, TREES);
    REQUIRE(trees.isEmpty() == false);
    REQUIRE(build.LayerPlacements.value(GRASS) == 0);
    const uint32 pageCount = build.RecookedPages;

    // The lattice origin is the terrain centre, so x = 0 is a page seam.
    // Both stay beyond the trees' reach of the pages behind z = 0.
    AppendStroke(GRASS, WorldFoliageStrokeKind::Density, 1, {{-3, 13}, {3, 13}}, 2, recipe);
    Cook(recipe, build);
    CHECK(build.RecookedPages > 0);
    CHECK(build.RecookedPages < pageCount);
    CHECK(build.RecookedPages + build.ReusedPages == pageCount);
    CHECK(DescribePlants(build, TREES) == trees);
    bool isLeftPlanted = false;
    bool isRightPlanted = false;
    for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(build, GRASS))
    {
        isLeftPlanted = isLeftPlanted == true || plant.PositionMesh.X < 0;
        isRightPlanted = isRightPlanted == true || plant.PositionMesh.X > 0;
    }
    CHECK(isLeftPlanted == true);
    CHECK(isRightPlanted == true);

    WorldFoliageBuild clean;
    Cook(recipe, clean);
    CHECK(clean.Pages == build.Pages);

    // An unchanged recipe cooks nothing.
    const QByteArray pages = build.Pages;
    Cook(recipe, build);
    CHECK(build.RecookedPages == 0);
    CHECK(build.Pages == pages);
}

TEST_CASE("A foliage clearing outlasts later density strokes until it is replanted", "[editor][world][foliage]")
{
    constexpr math::Vector2 CLEARING_MESH{-6, -6};
    constexpr float32 CLEARING_RADIUS_METRES = 4;
    /// The brush falls off, so only its inner part is certainly clear.
    constexpr float32 CLEAR_RADIUS_METRES = 1;
    QJsonObject recipe = MakeRecipe(1);
    AddLayer(foliage_species::GRASS, 1, recipe);
    const auto countCleared = [&](const WorldFoliageBuild& build) -> uint32 {
        uint32 count = 0;
        for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(build, 0))
        {
            const math::Vector2 offsetMesh = math::Vector2{plant.PositionMesh.X, plant.PositionMesh.Z} - CLEARING_MESH;
            count += math::LengthSquared(offsetMesh) < CLEAR_RADIUS_METRES * CLEAR_RADIUS_METRES ? 1U : 0U;
        }
        return count;
    };
    WorldFoliageBuild build;
    Cook(recipe, build);
    const uint32 before = countCleared(build);
    REQUIRE(before > 0);
    AppendStroke(1, WorldFoliageStrokeKind::Clear, 1, {CLEARING_MESH}, CLEARING_RADIUS_METRES, recipe);
    Cook(recipe, build);
    CHECK(countCleared(build) == 0);
    AppendStroke(1, WorldFoliageStrokeKind::Density, 1, {CLEARING_MESH}, CLEARING_RADIUS_METRES * 2, recipe);
    Cook(recipe, build);
    CHECK(countCleared(build) == 0);
    AppendStroke(1, WorldFoliageStrokeKind::Density, 1, {CLEARING_MESH}, CLEARING_RADIUS_METRES * 2, recipe, true);
    Cook(recipe, build);
    CHECK(countCleared(build) > 0);
    WorldFoliageBuild clean;
    Cook(recipe, clean);
    CHECK(clean.Pages == build.Pages);
}

TEST_CASE("Foliage painted over a slope boundary grows only on admitted ground", "[editor][world][foliage]")
{
    constexpr float32 RISE_TOLERANCE = 0.01F;
    constexpr float32 GAP_TOLERANCE_METRES = 0.005F;
    QJsonObject recipe = MakeRecipe(14);
    AddLayer(foliage_species::GRASS, 0, recipe);
    const TerrainBuild terrain = BuildGround(recipe);
    const QList<math::Vector2> pointsMesh{{-12, 0}, {12, 0}};
    AppendStroke(1, WorldFoliageStrokeKind::Density, 1, pointsMesh, 5, recipe);
    WorldFoliageBuild build;
    Cook(recipe, build);
    const WorldFoliageLayer layer = ReadSettings(recipe).Layers.first();
    const QList<WorldFoliagePlant> plants = CollectWorldFoliagePlants(build, 0);
    REQUIRE(plants.isEmpty() == false);
    float32 steepest = 0;
    for (const WorldFoliagePlant& plant : plants)
    {
        steepest = math::Max(steepest, ProbeGround(terrain, plant.PositionMesh).Rise);
    }
    CHECK(steepest <= layer.MaximumRise + RISE_TOLERANCE);

    // Roots rest on the drawn triangles, between samples as well as on them.
    float32 largestGap = 0;
    for (const WorldFoliagePlant& plant : plants)
    {
        largestGap = math::Max(largestGap, MeasureGroundGap(terrain, plant.PositionMesh));
    }
    CHECK(largestGap <= GAP_TOLERANCE_METRES);

    const WorldFoliageStrokeReport report =
        ReportWorldFoliageStroke(terrain, build, layer, layer.Strokes.first().Shape, 1);
    CHECK(report.PaintedSquareMetres > 0);
    CHECK(report.SteepSquareMetres > 0);
    CHECK(report.SteepSquareMetres < report.PaintedSquareMetres);
    CHECK(report.ClearedSquareMetres == 0);
    // The mask interpolates between samples, so a plant can stand just outside the brush that admitted it.
    uint32 plantsUnderBrush = 0;
    for (const WorldFoliagePlant& plant : plants)
    {
        const math::Vector2 positionMesh{plant.PositionMesh.X, plant.PositionMesh.Z};
        plantsUnderBrush += ComputeTerrainStrokeWeight(layer.Strokes.first().Shape, positionMesh) > 0 ? 1U : 0U;
    }
    CHECK(report.PlantCount == plantsUnderBrush);
    CHECK(static_cast<qsizetype>(plantsUnderBrush) <= plants.size());
    CHECK(report.ExcludedLinesMesh.isEmpty() == false);

    // Raising the limit admits more ground, so the boundary above came from the slope and not from the stroke.
    WorldFoliageSettings settings = ReadSettings(recipe);
    settings.Layers.first().MaximumRise = static_cast<float32>(MAX_WORLD_FOLIAGE_RISE);
    WriteWorldFoliage(settings, recipe);
    WorldFoliageBuild unrestricted;
    Cook(recipe, unrestricted);
    CHECK(unrestricted.PlacementCount > build.PlacementCount);
}

TEST_CASE("Removing one plant keeps every other plant and survives a density edit", "[editor][world][foliage]")
{
    QJsonObject recipe = MakeRecipe(1);
    AddLayer(foliage_species::BROADLEAF, 1, recipe);
    WorldFoliageBuild build;
    Cook(recipe, build);
    const QList<WorldFoliagePlant> before = CollectWorldFoliagePlants(build, 0);
    REQUIRE(before.size() > 2);
    const FoliageCandidateKey key = before[before.size() / 2].Key;
    WorldFoliageSettings settings = ReadSettings(recipe);
    QString error;
    REQUIRE(SetWorldFoliageRemoval(key, true, settings, error) == true);
    WriteWorldFoliage(settings, recipe);
    Cook(recipe, build);
    CHECK(build.ActiveRemovals == 1);
    const auto hasPlant = [&](const FoliageCandidateKey& searched) -> bool {
        for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(build, 0))
        {
            if (plant.Key == searched)
            {
                return true;
            }
        }
        return false;
    };
    for (const WorldFoliagePlant& plant : before)
    {
        CHECK(hasPlant(plant.Key) == (plant.Key != key));
    }
    WorldFoliageBuild clean;
    Cook(recipe, clean);
    CHECK(clean.Pages == build.Pages);

    settings = ReadSettings(recipe);
    settings.Layers.first().Density *= 1.5F;
    WriteWorldFoliage(settings, recipe);
    Cook(recipe, build);
    CHECK(hasPlant(key) == false);
    REQUIRE(SetWorldFoliageRemoval(key, false, settings, error) == true);
    WriteWorldFoliage(settings, recipe);
    Cook(recipe, build);
    CHECK(hasPlant(key) == true);
}

TEST_CASE("Foliage follows terrain edits and names the repair when its lattice moves", "[editor][world][foliage]")
{
    QJsonObject recipe = MakeRecipe(1);
    AddLayer(foliage_species::GRASS, 1, recipe);
    AppendStroke(1, WorldFoliageStrokeKind::Clear, 1, {{4, 4}}, 2, recipe);
    WorldFoliageBuild build;
    Cook(recipe, build);
    WorldFoliageSettings settings = ReadSettings(recipe);
    QString error;
    REQUIRE(SetWorldFoliageRemoval(CollectWorldFoliagePlants(build, 0).first().Key, true, settings, error) == true);
    WriteWorldFoliage(settings, recipe);
    Cook(recipe, build);
    const uint32 pageCount = build.RecookedPages + build.ReusedPages;

    // Raising part of the ground reprojects the plants above it and keeps the rest.
    QJsonObject sculpted = recipe;
    sculpted.insert(QStringLiteral("sculptStrokes"),
                    QJsonArray{QJsonObject{{QStringLiteral("radius"), 3},
                                           {QStringLiteral("kind"), QStringLiteral("RaiseLower")},
                                           {QStringLiteral("amount"), 0.4},
                                           {QStringLiteral("points"), QJsonArray{QJsonArray{-8, -8}}}}});
    SetTerrainRecipeVersion(sculpted);
    WorldFoliageBuild moved = build;
    Cook(sculpted, moved);
    CHECK(moved.TerrainRevision != build.TerrainRevision);
    CHECK(moved.RecookedPages < pageCount);
    CHECK(moved.Pages != build.Pages);
    WorldFoliageBuild clean;
    Cook(sculpted, clean);
    CHECK(clean.Pages == moved.Pages);

    // Another sample spacing would silently move every plant.
    QJsonObject resampled = recipe;
    resampled.insert(QStringLiteral("width"), EXTENT_METRES * 2);
    resampled.insert(QStringLiteral("depth"), EXTENT_METRES * 2);
    const WorldFoliageBuild previous = build;
    CHECK(RefreshWorldFoliage(BuildGround(resampled), ReadSettings(resampled), 1, build, error) == false);
    CHECK(error.contains(QStringLiteral("replace the lattice")) == true);
    CHECK(build.Pages == previous.Pages);
    TerrainRepair repair;
    REQUIRE(ProposeWorldFoliageRepair(resampled, OTHER_DOMAIN_ID, 1, repair) == true);
    CHECK(repair.Action == QStringLiteral("Replace lattice and remove affected overrides"));
    CHECK(repair.Consequence.contains(QStringLiteral("1 removed")) == true);
    const WorldFoliageSettings repaired = ReadSettings(repair.Recipe);
    CHECK(repaired.Lattice.DomainId == OTHER_DOMAIN_ID);
    CHECK(repaired.Removals.isEmpty() == true);
    CHECK(repaired.Layers.first().Strokes.size() == 1);
    Cook(repair.Recipe, build);
    CHECK(build.PlacementCount > 0);

    // A terrain grown by whole samples on both sides keeps every identity.
    QJsonObject grown = recipe;
    grown.insert(QStringLiteral("width"), EXTENT_METRES + 2);
    grown.insert(QStringLiteral("depth"), EXTENT_METRES + 2);
    grown.insert(QStringLiteral("samples"), SAMPLES + 2);
    CHECK(IsWorldFoliageLatticeCompatible(ReadSettings(grown).Lattice, BuildGround(grown).Grid) == true);

    QJsonObject stretched = recipe;
    stretched.insert(QStringLiteral("width"), EXTENT_METRES * 2);
    CHECK(RefreshWorldFoliage(BuildGround(stretched), ReadSettings(stretched), 1, build, error) == false);
    CHECK(error.contains(QStringLiteral("square terrain cells")) == true);
    REQUIRE(ProposeWorldFoliageRepair(stretched, OTHER_DOMAIN_ID, 1, repair) == true);
    CHECK(repair.Recipe.value(QStringLiteral("width")).toDouble() == EXTENT_METRES);
    CHECK(ReadSettings(repair.Recipe).Removals.size() == 1);
}

TEST_CASE("A scaled terrain keeps the foliage density of World ground", "[editor][world][foliage]")
{
    QJsonObject recipe = MakeRecipe(1);
    AddLayer(foliage_species::SHRUB, 1, recipe);
    WorldFoliageBuild build;
    Cook(recipe, build);
    WorldFoliageBuild scaled;
    Cook(recipe, scaled, 1.5F);
    CHECK(scaled.SampleMetres == 1.5F * build.SampleMetres);
    CHECK(scaled.PlacementCount > build.PlacementCount);
    for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(scaled, 0))
    {
        CHECK(math::Abs(plant.PositionMesh.X) <= static_cast<float32>(EXTENT_METRES) * 0.5F);
    }

    // At a large scale the authored density no longer fits the lattice; the repair lowers it once.
    WorldFoliageBuild failed;
    QString error;
    constexpr float32 LARGE_SCALE = 4;
    REQUIRE(RefreshWorldFoliage(BuildGround(recipe), ReadSettings(recipe), LARGE_SCALE, failed, error) == false);
    TerrainRepair repair;
    REQUIRE(ProposeWorldFoliageRepair(recipe, OTHER_DOMAIN_ID, LARGE_SCALE, repair) == true);
    CHECK(repair.Action.startsWith(QStringLiteral("Lower Density")) == true);
    Cook(repair.Recipe, failed, LARGE_SCALE);
}

TEST_CASE("Built-in plants stay inside the bounds they cook with", "[editor][world][foliage]")
{
    const WorldFoliageAssets& assets = GetWorldFoliageAssets();
    QSet<uint64> drawn;
    for (const WorldFoliagePart& part : assets.Parts)
    {
        const WorldFoliageSpecies* speciesOrNull = FindWorldFoliageSpeciesOrNull(part.SpeciesKey);
        REQUIRE(speciesOrNull != nullptr);
        drawn.insert(part.SpeciesKey);
        REQUIRE(part.Material < assets.Materials.size());
        for (const PreviewMesh* mesh : {&part.Mesh, &part.LodMesh})
        {
            CHECK(mesh->Indices.isEmpty() == false);
            REQUIRE(mesh->Normals.size() == mesh->Positions.size());
            REQUIRE(mesh->Uvs.size() == mesh->Positions.size());
            float32 farthest = 0;
            for (const math::Vector3& positionMesh : mesh->Positions)
            {
                farthest = math::Max(farthest, math::Length(positionMesh));
            }
            CHECK(farthest <= speciesOrNull->BoundsRadiusMetres);
        }
        CHECK(part.LodMesh.Indices.size() < part.Mesh.Indices.size());
    }
    CHECK(drawn.size() == GetWorldFoliageSpecies().size());
    // The transparent texels carry the covered colour, so filtered edges do not darken.
    for (const WorldFoliageMaterial& material : assets.Materials)
    {
        CHECK(material.BaseColor.format() == QImage::Format_RGBA8888);
        CHECK((qAlpha(material.BaseColor.pixel(0, 0)) == 0) == material.IsAlphaMasked);
    }
}
TEST_CASE("A cooked World carries exactly the plants the authored viewport shows", "[editor][world][foliage]")
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    tests::SequentialEntropy state;
    const foundation::identity::EntropySource entropy = tests::MakeSequentialEntropySource(state);
    QJsonObject recipe = MakeRecipe(2);
    AddLayer(foliage_species::CONIFER, 1, recipe);
    AddLayer(foliage_species::GRASS, 1, recipe);
    QString ground;
    QString sun;
    REQUIRE(EditWorldTerrain(world, entropy, {}, recipe, ground, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), sun, error) == true);
    const QTemporaryDir root;
    RenderScene authored;
    const bool isLoaded = RenderScene::Load(root.path(), world, authored, error, false);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(authored.Objects.size() == 1);
    REQUIRE(authored.FoliageSets.size() == 1);
    REQUIRE(authored.FoliageParts.isEmpty() == false);
    const WorldFoliageBuild& build = authored.Foliage[ground];
    REQUIRE(build.PlacementCount > 0);

    // An unchanged World reuses the whole cook.
    RenderScene again;
    REQUIRE(RenderScene::Load(root.path(), world, again, error, false, {}, authored.Foliage) == true);
    CHECK(again.Foliage[ground].RecookedPages == 0);
    CHECK(again.FoliageSets.first().Pages == authored.FoliageSets.first().Pages);

    const QJsonObject level{{QStringLiteral("id"), world.Draft().value(QStringLiteral("document"))},
                            {QStringLiteral("camera"),
                             MakeStartViewJson(
                             {
                                 .EyeWorld = {0, 20, 40},
                                 .TargetWorld = {0, 0, 0},
                                 .VerticalFov = 1,
                             })}};
    RenderScene scene;
    QByteArray bundle;
    const bool isMerged = RenderScene::Merge(authored, {}, level, scene, error, {}, &bundle);
    INFO(error.toStdString());
    REQUIRE(isMerged == true);
    REQUIRE(scene.Definition.Get() != nullptr);
    REQUIRE(scene.Definition->FoliageSets.GetSize() == 1);
    REQUIRE(scene.FoliageSets.size() == 1);
    CHECK(scene.FoliageSets.first().Pages == build.Pages);
    REQUIRE(scene.FoliageParts.size() == authored.FoliageParts.size());
    uint32 drawnPlants = 0;
    for (qsizetype i = 0; i < scene.FoliageParts.size(); ++i)
    {
        const PreviewFoliagePart& part = scene.FoliageParts.at(i);
        const PreviewFoliagePart& source = authored.FoliageParts.at(i);
        CHECK(part.SpeciesKey == source.SpeciesKey);
        CHECK(part.PlantCount == source.PlantCount);
        CHECK(part.Draw.FoliageLodPixels == source.Draw.FoliageLodPixels);
        REQUIRE(part.Draw.FoliageOrNull.Get() != nullptr);
        drawnPlants += part.PlantCount;
    }
    CHECK(drawnPlants >= build.PlacementCount);

    // The render graph draws the plants after the World's objects, and a graph that cannot keeps the same items.
    RenderGraphExtraction extraction;
    const bool isExtracted = MakeRenderGraphExtraction(scene, {}, 1, extraction, error);
    INFO(error.toStdString());
    REQUIRE(isExtracted == true);
    REQUIRE(extraction.Items.size() == scene.Objects.size() + scene.FoliageParts.size());
    CHECK(extraction.Items.last().FoliageOrNull != nullptr);
    CHECK(ExcludeFoliageItems(extraction.Items) == true);
    CHECK(extraction.Items.size() == scene.Objects.size() + scene.FoliageParts.size());
    CHECK(extraction.Items.last().IsIntentionallyExcluded == true);
    CHECK(extraction.Items.first().IsIntentionallyExcluded == false);
    CHECK(ExcludeFoliageItems(extraction.Items) == false);

    // Prepared lighting follows the plants, so a repaint cannot keep an older snapshot.
    RenderScene bare = scene;
    bare.FoliageSets.clear();
    CHECK(preview_lighting::MakeKey(bare) != preview_lighting::MakeKey(scene));

    // The export manifest names the plants a player must mount.
    const QJsonObject camera = level.value(QStringLiteral("camera")).toObject();
    QByteArray exported;
    QJsonObject manifest;
    const bool isExported =
        ComposeCookedWorldScene(root.path(), world, &camera, nullptr, exported, manifest, error, nullptr);
    INFO(error.toStdString());
    REQUIRE(isExported == true);
    const QJsonArray sets = manifest.value(QStringLiteral("foliage")).toArray();
    REQUIRE(sets.size() == 1);
    CHECK(sets.first().toObject().value(QStringLiteral("placements")).toInt() ==
          static_cast<foundation::int32>(build.PlacementCount));
    CHECK(sets.first().toObject().value(QStringLiteral("placementsSha256")).toString() ==
          ComputeWorldFoliageDigest(build.Pages));
}

/// The World behind tests/sdk_consumer/cooked_foliage: painted conifers and grass around one clearing.
TEST_CASE("The SDK foliage scene is the current cook", "[editor][world][foliage][sdk-scene]")
{
    constexpr float64 RELIEF_METRES = 2;
    constexpr float32 STROKE_REACH_METRES = 11;
    constexpr float32 STROKE_RADIUS_METRES = 4;
    constexpr float32 STROKE_DEPTH_METRES = 5;
    constexpr float32 CLEARING_RADIUS_METRES = 3;
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    tests::SequentialEntropy state;
    QJsonObject recipe = MakeRecipe(RELIEF_METRES);
    AddLayer(foliage_species::CONIFER, 0, recipe);
    AddLayer(foliage_species::GRASS, 0, recipe);
    const QList<math::Vector2> trees{{-STROKE_REACH_METRES, -STROKE_DEPTH_METRES},
                                     {STROKE_REACH_METRES, -STROKE_DEPTH_METRES}};
    const QList<math::Vector2> grass{{-STROKE_REACH_METRES, STROKE_DEPTH_METRES},
                                     {STROKE_REACH_METRES, STROKE_DEPTH_METRES}};
    AppendStroke(TREES, WorldFoliageStrokeKind::Density, 1, trees, STROKE_RADIUS_METRES, recipe);
    AppendStroke(GRASS, WorldFoliageStrokeKind::Density, 1, grass, STROKE_RADIUS_METRES, recipe);
    AppendStroke(GRASS,
                 WorldFoliageStrokeKind::Clear,
                 1,
                 {{0, STROKE_DEPTH_METRES}, {0, STROKE_DEPTH_METRES}},
                 CLEARING_RADIUS_METRES,
                 recipe);
    QString ground;
    REQUIRE(EditWorldTerrain(world, tests::MakeSequentialEntropySource(state), {}, recipe, ground, error) == true);
    const QTemporaryDir root;
    const QJsonObject camera = MakeStartViewJson(
    {
        .EyeWorld = {0, 20, 40},
        .TargetWorld = {0, 0, 0},
        .VerticalFov = 1,
    });
    QByteArray scene;
    QJsonObject exported;
    const bool isExported =
        ComposeCookedWorldScene(root.path(), world, &camera, nullptr, scene, exported, error, nullptr);
    INFO(error.toStdString());
    REQUIRE(isExported == true);
    const QJsonObject manifest{{QStringLiteral("foliage"), exported.value(QStringLiteral("foliage"))}};

    const QDir folder(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/cooked_foliage"));
    QFile sceneFile(folder.filePath(QStringLiteral("foliage.luscn")));
    QFile manifestFile(folder.filePath(QStringLiteral("foliage.json")));
    if (qEnvironmentVariableIsSet("LUDUS_UPDATE_COOKED_FOLIAGE") == true)
    {
        const QByteArray text = QJsonDocument(manifest).toJson();
        REQUIRE(sceneFile.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        REQUIRE(sceneFile.write(scene) == scene.size());
        sceneFile.close();
        REQUIRE(manifestFile.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        REQUIRE(manifestFile.write(text) == text.size());
        manifestFile.close();
    }
    INFO("Regenerate the scene with: cmake --build <build> --target ludus_generate_cooked_foliage");
    REQUIRE(manifestFile.open(QIODevice::ReadOnly) == true);
    CHECK(QJsonDocument::fromJson(manifestFile.readAll()).object() == manifest);
    // Leaf textures pass through the installed Qt and maths library, so the scene compares by its mounted plants.
    REQUIRE(sceneFile.open(QIODevice::ReadOnly) == true);
    const QByteArray stored = sceneFile.readAll();
    resources::SceneDefinition mounted;
    REQUIRE(resources::SceneDefinition::Decode(reinterpret_cast<const foundation::uint8*>(stored.constData()),
                                               static_cast<foundation::usize>(stored.size()),
                                               mounted) == resources::Status::Ok);
    REQUIRE(mounted.FoliageSets.GetSize() == 1);
    const foundation::Array<foundation::uint8>& pages = mounted.FoliageSets[0].Pages;
    const QByteArray pageBytes(reinterpret_cast<const char*>(pages.GetData()), static_cast<qsizetype>(pages.GetSize()));
    CHECK(ComputeWorldFoliageDigest(pageBytes) == manifest.value(QStringLiteral("foliage"))
                                                      .toArray()
                                                      .first()
                                                      .toObject()
                                                      .value(QStringLiteral("placementsSha256"))
                                                      .toString());
}

} // namespace ludus::editor
