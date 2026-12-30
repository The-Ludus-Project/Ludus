#include "internal/world_foliage.h"
#include "internal/world_foliage_build.h"
#include "internal/world_foliage_cook.h"
#include "internal/world_foliage_species.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_materials.h"
#include "internal/world_terrain_stroke.h"

#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using namespace foundation;
constexpr uint32 PATCH = 16;
constexpr uint32 WIDTH = PATCH * 2 + 1;
constexpr uint32 HEIGHT = PATCH + 1;
constexpr uint32 FOOT = 6;
constexpr uint16 SOIL = 17;

struct Highland final
{
    TerrainBuild Ground;
    TerrainRuleSet Rules;
    QList<float32> Elevations;
    QList<float32> Flat;
    WorldFoliageSettings Settings;
    QString Error;

    void Prepare()
    {
        Ground.Grid = {WIDTH, HEIGHT, 1, 1};
        for (uint32 z = 0; z < HEIGHT; ++z)
        {
            for (uint32 x = 0; x < WIDTH; ++x)
            {
                const float32 y = z <= FOOT ? 0 : static_cast<float32>(z - FOOT) - 0.5F;
                Ground.Mesh.Positions.append({static_cast<float32>(x), y, static_cast<float32>(z)});
                Elevations.append(y);
                Flat.append(0);
            }
        }
        const QJsonObject recipe = QJsonDocument::fromJson(R"({
            "materialRules":{"seed":1,"highland":{"clear":[[12,0,13,16],[0,0,4,4]]},
                "rules":[{"name":"Woodland","material":1,"weight":1,"physicalId":17},
                         {"name":"Talus","material":2,"weight":1},
                         {"name":"Cliff","material":3,"weight":1}]}
        })")
                                       .object();
        REQUIRE(ReadTerrainRules(recipe, Rules, Error) == true);
        for (uint64 key :
             {foliage_species::BROADLEAF, foliage_species::SHRUB, foliage_species::ROCK, foliage_species::SCREE})
        {
            uint16 id = 0;
            REQUIRE(AddWorldFoliageLayer(Ground.Grid, key, 1, Settings, id, Error) == true);
            Settings.Layers.last().Coverage = 1;
        }
    }

    bool Cook(const QList<TerrainStroke>& paint = {})
    {
        constexpr usize COUNT = WIDTH * HEIGHT;
        const content::terrain::TerrainMaterialFields fields
        {
            .ElevationMetres = {Elevations.constData(), COUNT},
            .Slope = {Flat.constData(), COUNT},
            .Wetness = {Flat.constData(), COUNT},
        };
        return CookTerrainMaterials(Rules,
                                    Ground.Grid,
                                    PATCH,
                                    paint,
                                    Ground.Mesh.Positions,
                                    fields,
                                    Ground.Materials,
                                    Error);
    }
};

TEST_CASE("Highland masks and visual patches survive reordered work across a seam", "[editor][world][foliage]")
{
    Highland fixture;
    fixture.Prepare();
    fixture.Rules.HasHighland = false;
    REQUIRE(fixture.Cook() == true);
    const QList<uint16> physical = fixture.Ground.Materials.PhysicalIds;
    REQUIRE(physical.first() == SOIL);
    fixture.Rules.HasHighland = true;
    REQUIRE(fixture.Cook() == true);
    const TerrainMaterialLayers accepted = fixture.Ground.Materials;
    CHECK(accepted.PhysicalIds == physical);
    REQUIRE(accepted.Palettes.size() == 2);
    for (uint32 row = 0; row < HEIGHT; ++row)
    {
        const uint32 west = row * HEIGHT + PATCH;
        const uint32 east = HEIGHT * HEIGHT + row * HEIGHT;
        CHECK(accepted.Weights[west].Channels == accepted.Weights[east].Channels);
    }
    constexpr uint32 SEAM = FOOT * HEIGHT + PATCH;
    CHECK(accepted.Weights[SEAM].Channels[0] == 51);
    CHECK(accepted.Weights[SEAM].Channels[1] == 204);
    CHECK(accepted.Weights[SEAM + HEIGHT].Channels[1] == 51);
    CHECK(accepted.Weights[SEAM + HEIGHT].Channels[2] == 204);
    WorldFoliageBuild first;
    REQUIRE(RefreshWorldFoliage(fixture.Ground, fixture.Settings, 1, first, fixture.Error) == true);
    for (const WorldFoliageLayer& layer : fixture.Settings.Layers)
    {
        INFO(layer.Id);
        CHECK(first.LayerPlacements.value(layer.Id) > 0);
    }
    for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(first, 0))
    {
        const math::Vector3 point = plant.PositionMesh;
        CHECK((point.X < 12 || point.X > 13));
        CHECK((point.X > 4 || point.Z > 4));
        const float32 rise = point.Z - FOOT;
        const float32 expected = rise <= 0 ? 0 : rise <= 1 ? rise * 0.5F : rise - 0.5F;
        CHECK(point.Y == expected);
    }

    fixture.Rules.Rules.swapItemsAt(0, 2);
    fixture.Rules.Names.swapItemsAt(0, 2);
    fixture.Rules.Clearings.swapItemsAt(0, 1);
    REQUIRE(fixture.Cook() == true);
    CHECK(fixture.Ground.Materials.Composed == accepted.Composed);
    CHECK(fixture.Ground.Materials.PhysicalIds == physical);
    WorldFoliageBuild second;
    REQUIRE(RefreshWorldFoliage(fixture.Ground, fixture.Settings, 1, second, fixture.Error) == true);
    CHECK(second.Pages == first.Pages);
    // Restore opposite halves in different orders. The last incremental publication must equal a clean one.
    for (bool shouldReverse : {false, true})
    {
        const QRectF west(0, 0, 5, 16);
        const QRectF east(26, 0, 5, 16);
        fixture.Rules.Clearings.append(shouldReverse == true ? west : east);
        fixture.Rules.Clearings.append(shouldReverse == true ? east : west);
        for (int32 step = 0; step < 3; ++step)
        {
            REQUIRE(fixture.Cook() == true);
            REQUIRE(RefreshWorldFoliage(fixture.Ground, fixture.Settings, 1, second, fixture.Error) == true);
            if (step < 2)
            {
                fixture.Rules.Clearings.removeLast();
            }
        }
        CHECK(second.Pages == first.Pages);
    }
}

TEST_CASE("Highland failures name the patch or layer and preserve the accepted cook", "[editor][world][foliage]")
{
    Highland fixture;
    fixture.Prepare();
    REQUIRE(fixture.Cook() == true);
    WorldFoliageBuild build;
    REQUIRE(RefreshWorldFoliage(fixture.Ground, fixture.Settings, 1, build, fixture.Error) == true);
    const QByteArray previous = build.Pages;
    const QList<float32> ground = fixture.Ground.Materials.Composed;
    TerrainStroke mud;
    mud.Brush = TerrainBrush::Paint;
    mud.Radius = 1;
    mud.PointsMesh = {{6, 3}};
    mud.MaterialId = terrain_palette::MUD;
    mud.Value = 1;
    TerrainStroke snow = mud;
    snow.MaterialId = terrain_palette::SNOW;
    snow.PointsMesh = {{9, 3}};
    REQUIRE(fixture.Cook({mud, snow}) == false);
    CHECK(fixture.Error.contains(QStringLiteral("(0,0)")) == true);
    CHECK(fixture.Error.contains(QStringLiteral("Talus")) == true);
    CHECK(fixture.Ground.Materials.Composed == ground);
    fixture.Ground.Materials.ScreeMask.removeLast();
    REQUIRE(RefreshWorldFoliage(fixture.Ground, fixture.Settings, 1, build, fixture.Error) == false);
    CHECK(fixture.Error.contains(QStringLiteral("(1, 0)")) == true);
    fixture.Ground.Materials.ScreeMask.clear();
    REQUIRE(RefreshWorldFoliage(fixture.Ground, fixture.Settings, 1, build, fixture.Error) == false);
    CHECK(fixture.Error.contains(QStringLiteral("Scree")) == true);
    CHECK(fixture.Error.contains(QStringLiteral("(0, 0)")) == true);
    CHECK(build.Pages == previous);
    REQUIRE(fixture.Cook() == true);
    fixture.Settings.Layers.last().SpeciesKey = 999;
    REQUIRE(RefreshWorldFoliage(fixture.Ground, fixture.Settings, 1, build, fixture.Error) == false);
    CHECK(fixture.Error.contains(QStringLiteral("variant 999")) == true);
    CHECK(build.Pages == previous);
}
} // namespace
} // namespace ludus::editor
