#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/render_panel.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_layers.h"
#include "internal/world_terrain_materials.h"
#include "internal/world_terrain_stroke.h"
#include "internal/world_terrain_surface.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/terrain_layers.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/runtime/resources/scene.h>

#include <QByteArray>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace format = content::scene_format;

/// A generated terrain with named rules and the built-in layers.
QJsonObject MakeLayeredRecipe(const WorldDocument& world)
{
    QJsonObject recipe;
    for (const QJsonValue value : world.Component(GetTerrainComponentId()).value("properties"_L1).toArray())
    {
        const QJsonObject property = value.toObject();
        recipe.insert(property.value("id"_L1).toString(), property.value("default"_L1));
    }
    recipe.insert("surface"_L1, "Generated"_L1);
    recipe.insert(TERRAIN_RULES_FIELD,
                  QJsonDocument::fromJson(R"({"seed":42,"rules":[
        {"name":"Meadow","material":1,"weight":1,"slope":[0,0.45,0.3]},
        {"name":"Outcrop","material":3,"weight":2,"slope":[0.3,100,0.3],"variation":0.15}]})")
                      .object());
    recipe.insert(TERRAIN_LAYERS_FIELD, MakeDefaultTerrainLayers());
    SetTerrainRecipeVersion(recipe);
    return recipe;
}

void LoadWorld(WorldDocument& outWorld)
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(outWorld.LoadSchema(schema, error) == true);
    REQUIRE(outWorld.New(error) == true);
}

/// Replace one material's binding fields.
QJsonObject EditLayer(QJsonObject recipe, int32 material, const QJsonObject& fields)
{
    QJsonObject layers = recipe.value(TERRAIN_LAYERS_FIELD).toObject();
    QJsonArray entries = layers.value("layers"_L1).toArray();
    QJsonObject entry = entries.at(material - 1).toObject();
    for (QJsonObject::const_iterator field = fields.constBegin(); field != fields.constEnd(); ++field)
    {
        entry.insert(field.key(), field.value());
    }
    entries.replace(material - 1, entry);
    layers.insert("layers"_L1, entries);
    recipe.insert(TERRAIN_LAYERS_FIELD, layers);
    return recipe;
}

const uint8* GetPixel(const QImage& image, int32 column, int32 row)
{
    return image.constScanLine(row) + static_cast<qsizetype>(column) * 4;
}
} // namespace

TEST_CASE("Layered terrain needs named rules, names bad fields and keeps older recipes unchanged",
          "[editor][world][terrain][terrain-layers]")
{
    WorldDocument world;
    LoadWorld(world);
    QString error;
    const QJsonObject recipe = MakeLayeredRecipe(world);
    CHECK(recipe.value("version"_L1).toInt() == 10);
    REQUIRE(ValidateTerrainRecipe(recipe, error) == true);

    QJsonObject older = recipe;
    older.remove(TERRAIN_LAYERS_FIELD);
    SetTerrainRecipeVersion(older);
    CHECK(older.value("version"_L1).toInt() < 10);
    TerrainBuild layered;
    TerrainBuild baked;
    REQUIRE(BuildTerrain(recipe, layered, error) == true);
    REQUIRE(BuildTerrain(older, baked, error) == true);
    CHECK(baked.Layers.IsEnabled == false);
    CHECK(layered.Layers.IsEnabled == true);
    // Layers are visual only: heights, weights and physical IDs do not depend on them.
    CHECK(layered.Mesh.Positions == baked.Mesh.Positions);
    CHECK(layered.Materials.PhysicalIds == baked.Materials.PhysicalIds);
    CHECK(layered.Tint.size() == layered.BaseColor.size());

    QJsonObject withoutRules = recipe;
    withoutRules.remove(TERRAIN_RULES_FIELD);
    SetTerrainRecipeVersion(withoutRules);
    CHECK(ValidateTerrainRecipe(withoutRules, error) == false);
    CHECK(error.contains("material rules"_L1) == true);
    CHECK(ValidateTerrainRecipe(EditLayer(recipe, 3, {{"repeatMetres"_L1, 0}}), error) == false);
    CHECK(error.contains("Rock"_L1) == true);
    CHECK(ValidateTerrainRecipe(EditLayer(recipe, 3, {{"projection"_L1, "Spherical"_L1}}), error) == false);
    CHECK(error.contains("Planar or Cliff"_L1) == true);
    CHECK(ValidateTerrainRecipe(EditLayer(recipe, 1, {{"albedo"_L1, "x"_L1}}), error) == false);
    CHECK(error.contains("albedo"_L1) == true);
    CHECK(ValidateTerrainRecipe(EditLayer(recipe, 1, {{"material"_L1, 2}}), error) == false);
    CHECK(error.contains("own material ID"_L1) == true);
}

TEST_CASE("Composed terrain layers keep accepted weights, tile means and shared seam samples",
          "[editor][world][terrain][terrain-layers]")
{
    WorldDocument world;
    LoadWorld(world);
    QString error;
    QJsonObject recipe = MakeLayeredRecipe(world);
    // Paint across a patch seam, so the neighbours hold the same materials in different channels.
    QJsonArray points;
    points.append(QJsonArray{0, 0});
    REQUIRE(AppendTerrainStroke(recipe, points, 3, TerrainBrush::Paint, 1, error, terrain_palette::SNOW) == true);
    TerrainBuild build;
    REQUIRE(BuildTerrain(recipe, build, error) == true);
    TerrainLayerImages images;
    const bool isComposed = ComposeTerrainLayers(build.Layers, build.Materials, build.Tint, {}, images, error);
    INFO(error.toStdString());
    REQUIRE(isComposed == true);

    format::TerrainLayerDimensions dimensions;
    REQUIRE(
        format::TryReadTerrainControl({images.Control.constBits(), static_cast<usize>(images.Control.sizeInBytes())},
                                      static_cast<uint32>(images.Control.width()),
                                      static_cast<uint32>(images.Control.height()),
                                      dimensions) == true);
    CHECK(dimensions.CellsX + 1 == build.Materials.Grid.Columns);
    CHECK(dimensions.LayerCount == TERRAIN_LAYER_MATERIAL_COUNT);
    CHECK(images.ColorAtlas.size() == images.SurfaceAtlas.size());

    // Expand each control texel to weight per material and compare the two copies of every shared column.
    const int32 edge = static_cast<int32>(dimensions.CellsPerPatch) + 1;
    const int32 patchesX = static_cast<int32>(dimensions.CellsX / dimensions.CellsPerPatch);
    const int32 patchesZ = static_cast<int32>(dimensions.CellsZ / dimensions.CellsPerPatch);
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): patch, then sample, both X before Z.
    const auto getWeight = [&](int32 patchX, int32 patchZ, int32 column, int32 row, uint8 material) {
        const uint8* palette = GetPixel(images.Control, patchZ * patchesX + patchX, LUDUS_TERRAIN_CONTROL_PALETTE_ROW);
        const uint8* weights =
            GetPixel(images.Control, patchX * edge + column, LUDUS_TERRAIN_CONTROL_WEIGHT_ROW + patchZ * edge + row);
        for (int32 channel = 0; channel < LUDUS_TERRAIN_LAYER_CHANNELS; ++channel)
        {
            if (palette[channel] == material)
            {
                return static_cast<int32>(weights[channel]);
            }
        }
        return 0;
    };
    int32 paintedSeamSamples = 0;
    for (int32 patchZ = 0; patchZ < patchesZ; ++patchZ)
    {
        for (int32 patchX = 0; patchX + 1 < patchesX; ++patchX)
        {
            for (int32 row = 0; row < edge; ++row)
            {
                for (uint8 material = terrain_palette::GRASS; material <= terrain_palette::SNOW; ++material)
                {
                    const int32 left = getWeight(patchX, patchZ, edge - 1, row, material);
                    REQUIRE(left == getWeight(patchX + 1, patchZ, 0, row, material));
                    paintedSeamSamples += material == terrain_palette::SNOW && left > 0 ? 1 : 0;
                }
            }
        }
    }
    CHECK(paintedSeamSamples > 0);

    // The recorded tile mean is the palette colour, so distance fades to the baked surface's colour.
    constexpr float64 COLOR_TOLERANCE = 0.02;
    for (int32 layer = 0; layer < static_cast<int32>(TERRAIN_LAYER_MATERIAL_COUNT); ++layer)
    {
        const uint8* mean =
            GetPixel(images.Control, layer * LUDUS_TERRAIN_CONTROL_LAYER_TEXELS + 1, LUDUS_TERRAIN_CONTROL_LAYER_ROW);
        const math::Vector3 palette = GetTerrainPaletteColor(static_cast<uint16>(layer + 1));
        CHECK(math::DecodeSrgb(mean[0] / 255.0F) == Catch::Approx(palette.X).margin(COLOR_TOLERANCE));
        CHECK(math::DecodeSrgb(mean[1] / 255.0F) == Catch::Approx(palette.Y).margin(COLOR_TOLERANCE));
        CHECK(math::DecodeSrgb(mean[2] / 255.0F) == Catch::Approx(palette.Z).margin(COLOR_TOLERANCE));
    }
    TerrainLayerImages repeated;
    REQUIRE(ComposeTerrainLayers(build.Layers, build.Materials, build.Tint, {}, repeated, error) == true);
    CHECK(repeated.ColorAtlas == images.ColorAtlas);
    CHECK(repeated.SurfaceAtlas == images.SurfaceAtlas);
    CHECK(repeated.Control == images.Control);
}

TEST_CASE("A missing terrain texture names its material and patches and keeps the accepted images",
          "[editor][world][terrain][terrain-layers]")
{
    WorldDocument world;
    LoadWorld(world);
    QString error;
    const QJsonObject recipe = MakeLayeredRecipe(world);
    TerrainBuild build;
    REQUIRE(BuildTerrain(recipe, build, error) == true);
    TerrainLayerImages images;
    REQUIRE(ComposeTerrainLayers(build.Layers, build.Materials, build.Tint, {}, images, error) == true);
    const QImage accepted = images.ColorAtlas;

    const QJsonObject bound = EditLayer(recipe, terrain_palette::ROCK, {{"baseColor"_L1, "rock-color"_L1}});
    TerrainBuild changed;
    REQUIRE(BuildTerrain(bound, changed, error) == true);
    CHECK(ComposeTerrainLayers(changed.Layers, changed.Materials, changed.Tint, {}, images, error) == false);
    INFO(error.toStdString());
    CHECK(error.contains("Rock (material 3, patch"_L1) == true);
    CHECK(error.contains(u"base colour texture “rock-color”"_s) == true);
    CHECK(error.contains("square PNG"_L1) == true);
    CHECK(images.ColorAtlas == accepted);

    QImage rock(64, 32, QImage::Format_RGBA8888);
    rock.fill(QColor(200, 40, 20));
    CHECK(ComposeTerrainLayers(changed.Layers,
                               changed.Materials,
                               changed.Tint,
                               {{"rock-color"_L1, rock}},
                               images,
                               error) == false);
    CHECK(error.contains(u"64 × 32"_s) == true);
    CHECK(images.ColorAtlas == accepted);

    // The corrected binding is accepted, and V grows towards the top of the authored image.
    QImage square(64, 64, QImage::Format_RGBA8888);
    square.fill(QColor(200, 40, 20));
    for (int32 row = 0; row < 32; ++row)
    {
        for (int32 column = 0; column < 64; ++column)
        {
            square.setPixelColor(column, row, QColor(20, 40, 200));
        }
    }
    REQUIRE(ComposeTerrainLayers(changed.Layers,
                                 changed.Materials,
                                 changed.Tint,
                                 {{"rock-color"_L1, square}},
                                 images,
                                 error) == true);
    constexpr int32 ROCK_LAYER = terrain_palette::ROCK - 1;
    const int32 column = (ROCK_LAYER % LUDUS_TERRAIN_LAYER_ATLAS_COLUMNS) * LUDUS_TERRAIN_LAYER_SLOT_TEXELS +
                         LUDUS_TERRAIN_LAYER_GUTTER_TEXELS;
    const int32 row = (ROCK_LAYER / LUDUS_TERRAIN_LAYER_ATLAS_COLUMNS) * LUDUS_TERRAIN_LAYER_SLOT_TEXELS +
                      LUDUS_TERRAIN_LAYER_GUTTER_TEXELS;
    CHECK(GetPixel(images.ColorAtlas, column + 8, row + 8)[0] == 200);
    CHECK(GetPixel(images.ColorAtlas, column + 8, row + LUDUS_TERRAIN_LAYER_TILE_TEXELS - 8)[2] == 200);
}

TEST_CASE("A layered terrain World keeps its layer images through save, reopen and the cooked scene",
          "[editor][world][terrain][terrain-layers]")
{
    WorldDocument world;
    LoadWorld(world);
    QString error;
    tests::SequentialEntropy state;
    const identity::EntropySource entropy = tests::MakeSequentialEntropySource(state);
    QString ground;
    QString sun;
    REQUIRE(EditWorldTerrain(world, entropy, {}, MakeLayeredRecipe(world), ground, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), sun, error) == true);
    WorldDocument reopened;
    LoadWorld(reopened);
    REQUIRE(reopened.Load(world.Encode(), error) == true);
    const QTemporaryDir root;
    RenderScene authored;
    const bool isLoaded = RenderScene::Load(root.path(), reopened, authored, error, false);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(HasTerrainLayers(authored) == true);

    const QJsonObject level{
        {"id"_L1, reopened.Draft().value("document"_L1)},
        {"camera"_L1, MakeStartViewJson({ .EyeWorld = {0, 20, 40}, .TargetWorld = {0, 0, 0}, .VerticalFov = 1 })}};
    RenderScene scene;
    QByteArray bundle;
    const bool isMerged = RenderScene::Merge(authored, {}, level, scene, error, {}, &bundle);
    INFO(error.toStdString());
    REQUIRE(isMerged == true);
    REQUIRE(HasTerrainLayers(scene) == true);
    REQUIRE(scene.Definition.Get() != nullptr);
    const resources::SceneMaterial* layeredOrNull = nullptr;
    for (const resources::SceneMaterial& material : scene.Definition->Materials)
    {
        if (material.TerrainControl != format::NO_TEXTURE)
        {
            layeredOrNull = &material;
        }
    }
    REQUIRE(layeredOrNull != nullptr);
    CHECK(layeredOrNull->Texture != format::NO_TEXTURE);
    const PreviewSurface& source = authored.Surfaces[authored.Objects.first().Surface];
    const QImage& control = authored.Textures[source.TerrainControl].Pixels;
    const resources::SceneTexture& cooked = scene.Definition->Textures[layeredOrNull->TerrainControl];
    REQUIRE(cooked.Pixels.GetSize() == static_cast<usize>(control.sizeInBytes()));
    CHECK(QByteArray(reinterpret_cast<const char*>(cooked.Pixels.GetData()), control.sizeInBytes()) ==
          QByteArray(reinterpret_cast<const char*>(control.constBits()), control.sizeInBytes()));
}

TEST_CASE("Incomplete terrain layer replacements keep the accepted World view until they are complete",
          "[editor][world][terrain][terrain-layers]")
{
    // Thanks to Stephane Etienne, "Large Scale Terrain Rendering in Call of Duty", SIGGRAPH 2023, for the seam between
    // patches that store a material in different local channels. Every Ludus layer is resident, so the whole
    // replacement publishes at once instead of per patch.
    const QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    REQUIRE(QDir(root).mkpath(QStringLiteral("assets")) == true);
    const QString rockPath = QDir(root).filePath(QStringLiteral("assets/rock-color.png"));
    QImage rock(64, 64, QImage::Format_RGBA8888);
    rock.fill(QColor(150, 60, 40));
    REQUIRE(rock.save(rockPath) == true);
    QString error;
    WorldDocument world;
    LoadWorld(world);
    tests::SequentialEntropy state;
    const identity::EntropySource entropy = tests::MakeSequentialEntropySource(state);

    // The outcrop rule writes a physical ID, so paint can be checked against it.
    QJsonObject unpainted =
        EditLayer(MakeLayeredRecipe(world), terrain_palette::ROCK, {{"baseColor"_L1, "assets/rock-color.png"_L1}});
    QJsonObject rules = unpainted.value(TERRAIN_RULES_FIELD).toObject();
    QJsonArray ruleEntries = rules.value("rules"_L1).toArray();
    QJsonObject outcrop = ruleEntries.at(1).toObject();
    outcrop.insert("physicalId"_L1, 7);
    ruleEntries.replace(1, outcrop);
    rules.insert("rules"_L1, ruleEntries);
    unpainted.insert(TERRAIN_RULES_FIELD, rules);
    // Dirt sits between grass and rock in a patch palette, so painted patches move rock to another channel.
    const auto paint = [&](QJsonObject recipe, float32 radius) {
        QJsonArray points;
        points.append(QJsonArray{0, 0});
        REQUIRE(AppendTerrainStroke(recipe, points, radius, TerrainBrush::Paint, 1, error, terrain_palette::DIRT) ==
                true);
        return recipe;
    };
    const QJsonObject painted = paint(unpainted, 3);
    const QJsonObject repainted = paint(unpainted, 7);
    QString ground;
    const auto edit = [&](const QJsonObject& recipe) {
        const bool isEdited = EditWorldTerrain(world, entropy, ground, recipe, ground, error);
        INFO(error.toStdString());
        REQUIRE(isEdited == true);
    };
    const auto cook = [&](const WorldDocument& document) {
        RenderScene scene;
        const bool isLoaded = RenderScene::Load(root, document, scene, error);
        INFO(error.toStdString());
        REQUIRE(isLoaded == true);
        REQUIRE(HasTerrainLayers(scene) == true);
        return scene;
    };
    const auto isSameTerrain = [](const RenderScene& first, const RenderScene& second) {
        bool isSame = first.Textures.size() == second.Textures.size();
        for (qsizetype i = 0; i < first.Textures.size() && isSame == true; ++i)
        {
            isSame = first.Textures[i].Pixels == second.Textures[i].Pixels;
        }
        return isSame;
    };

    // Paint survives undo, redo, save and reopen, and moves neither heights nor physical IDs.
    edit(unpainted);
    const RenderScene before = cook(world);
    edit(painted);
    const RenderScene accepted = cook(world);
    REQUIRE(isSameTerrain(before, accepted) == false);
    REQUIRE(before.Meshes.size() == accepted.Meshes.size());
    for (qsizetype i = 0; i < before.Meshes.size(); ++i)
    {
        CHECK(before.Meshes[i].Positions == accepted.Meshes[i].Positions);
    }
    const TerrainMaterialLayers& materials = accepted.TerrainMaterials[ground];
    CHECK(materials.PhysicalIds.contains(7) == true);
    CHECK(before.TerrainMaterials[ground].PhysicalIds == materials.PhysicalIds);
    REQUIRE(world.Undo() == true);
    CHECK(isSameTerrain(cook(world), before) == true);
    REQUIRE(world.Redo() == true);
    WorldDocument reopened;
    LoadWorld(reopened);
    REQUIRE(reopened.Load(world.Encode(), error) == true);
    CHECK(isSameTerrain(cook(reopened), accepted) == true);

    // Neighbouring patches hold one material in different local channels.
    const QImage& control =
        accepted.Textures[accepted.Surfaces[accepted.Objects.first().Surface].TerrainControl].Pixels;
    format::TerrainLayerDimensions dimensions;
    REQUIRE(format::TryReadTerrainControl({control.constBits(), static_cast<usize>(control.sizeInBytes())},
                                          static_cast<uint32>(control.width()),
                                          static_cast<uint32>(control.height()),
                                          dimensions) == true);
    const qsizetype patchesX = dimensions.CellsX / dimensions.CellsPerPatch;
    bool hasReorderedSeam = false;
    for (qsizetype patch = 0; patch + 1 < materials.Palettes.size(); ++patch)
    {
        if ((patch + 1) % patchesX == 0)
        {
            continue;
        }
        const uint8* left = GetPixel(control, static_cast<int32>(patch), LUDUS_TERRAIN_CONTROL_PALETTE_ROW);
        const uint8* right = left + 4;
        for (int32 channel = 0; channel < LUDUS_TERRAIN_LAYER_CHANNELS; ++channel)
        {
            for (int32 other = 0; other < LUDUS_TERRAIN_LAYER_CHANNELS; ++other)
            {
                hasReorderedSeam = hasReorderedSeam == true ||
                                   (channel != other && left[channel] != 0 && left[channel] == right[other]);
            }
        }
    }
    CHECK(hasReorderedSeam == true);

    constexpr int32 LOAD_TIMEOUT_MILLISECONDS = 60000;
    RenderPanel panel;
    panel.SetWorld(root, &world);
    panel.Stop();
    QSignalSpy loaded(&panel, &RenderPanel::Loaded);
    REQUIRE(panel.Refresh(false) == true);
    REQUIRE(loaded.wait(LOAD_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(loaded.last()[0].toBool() == true);
    CHECK(isSameTerrain(panel.Preview().Scene(), accepted) == true);
    const QByteArray acceptedIdentity = panel.Preview().Scene().Identity;

    // Hold back the rock texture while the paint changes: neither the new weights nor the built-in rock appears.
    REQUIRE(QFile::remove(rockPath) == true);
    edit(repainted);
    panel.WorldChanged();
    REQUIRE(loaded.wait(LOAD_TIMEOUT_MILLISECONDS) == true);
    CHECK(loaded.last()[0].toBool() == false);
    CHECK(panel.Preview().Scene().Identity == acceptedIdentity);
    CHECK(isSameTerrain(panel.Preview().Scene(), accepted) == true);
    INFO(panel.GetLoadError().toStdString());
    CHECK(panel.GetLoadError().contains("Rock (material 3, patch"_L1) == true);
    CHECK(panel.GetLoadError().contains("assets/rock-color.png"_L1) == true);
    CHECK(panel.GetLoadError().contains("square PNG"_L1) == true);

    // Correct the binding. The load of the previous paint is already running when the newer paint arrives, and its
    // late result is dropped.
    REQUIRE(rock.save(rockPath) == true);
    edit(painted);
    const qsizetype deliveries = loaded.size();
    panel.WorldChanged();
    REQUIRE(panel.Refresh(false) == true);
    edit(repainted);
    panel.WorldChanged();
    REQUIRE(loaded.wait(LOAD_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(loaded.last()[0].toBool() == true);
    CHECK(loaded.size() == deliveries + 1);
    CHECK(panel.GetLoadError().isEmpty() == true);
    // The published seam is the clean cook of the newest World, with no page left from an earlier revision.
    const RenderScene clean = cook(world);
    CHECK(isSameTerrain(panel.Preview().Scene(), clean) == true);
    CHECK(isSameTerrain(clean, accepted) == false);
}
} // namespace ludus::editor
