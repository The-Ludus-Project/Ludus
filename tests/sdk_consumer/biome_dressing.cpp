// EG3. Compile only against installed APIs. A slope crosses the X seam of two tiles.
// Reversing the tile and page jobs must preserve quantized ground and the complete LUFOL manifest.
#include <ludus/content/foliage_cook/foliage_cook.h>
#include <ludus/content/foliage_format/lufol.h>
#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/content/procedural/biome/biome_dressing.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::content;
using namespace foliage_cook;
constexpr uint32 EDGE = 16;
constexpr uint32 WIDTH = 2 * EDGE + 1;
constexpr uint32 HEIGHT = EDGE + 1;
constexpr usize COUNT = WIDTH * HEIGHT;
constexpr usize TILE_COUNT = 2;
constexpr usize LAYERS = 4;
constexpr uint32 FOOT = 6;
constexpr uint32 HUT_EDGE = 4;
constexpr uint32 ROAD = 12;
constexpr uint32 CELL = foliage_format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
constexpr uint32 HEIGHT_SCALE = foliage_format::ROOT_HEIGHT_UNITS_PER_METRE;
constexpr uint16 TREE = 1;
constexpr uint16 SHRUB = 2;
constexpr uint16 STONE = 3;
constexpr uint16 DEBRIS = 4;
constexpr uint16 SOIL = 17;
constexpr terrain::TerrainFieldGrid GRID{WIDTH, HEIGHT, 1, 1};
constexpr terrain::TerrainPatchLayout LAYOUT{EDGE, 1};
constexpr usize PATCH_SAMPLES = terrain::GetTerrainPatchSampleCount(LAYOUT);

struct Cook final
{
    StaticArray<terrain::TerrainPatchPalette, TILE_COUNT> Palettes{};
    StaticArray<terrain::TerrainMaterialWeights, TILE_COUNT * PATCH_SAMPLES> Weights{};
    Array<uint8> Manifest;
};

[[nodiscard]] bool CheckRoots(const FoliageCookedPages& pages) noexcept
{
    StaticArray<bool, LAYERS> seen{};
    bool hasWest = false;
    bool hasEast = false;
    for (const foliage_pages::FoliagePlacement& plant : pages.GetPlacements())
    {
        const foliage_pages::FoliageRoot root = foliage_pages::ComputeFoliageRoot(CELL, plant);
        if ((root.X >= ROAD * CELL && root.X < (ROAD + 1) * CELL) ||
            (root.X < HUT_EDGE * CELL && root.Z < HUT_EDGE * CELL) || plant.Layer < TREE || plant.Layer > DEBRIS)
        {
            return false;
        }
        const int64 aboveFoot = root.Z - FOOT * CELL;
        const int64 expected = aboveFoot <= 0      ? 0
                               : aboveFoot <= CELL ? aboveFoot * HEIGHT_SCALE / (2 * CELL)
                                                   : ((aboveFoot * HEIGHT_SCALE) / CELL) - HEIGHT_SCALE / 2;
        if (plant.Height != expected)
        {
            return false;
        }
        seen[plant.Layer - 1] = true;
        hasWest = hasWest == true || root.X < EDGE * CELL;
        hasEast = hasEast == true || root.X >= EDGE * CELL;
    }
    return hasWest == true && hasEast == true && seen[TREE - 1] == true && seen[SHRUB - 1] == true &&
           seen[STONE - 1] == true && seen[DEBRIS - 1] == true;
}

[[nodiscard]] bool CookHighland(bool shouldReverse, Cook& outCook) noexcept
{
    StaticArray<float32, COUNT> elevations{};
    StaticArray<uint8, COUNT> excluded{};
    for (uint32 z = 0; z < HEIGHT; ++z)
    {
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            elevations[z * WIDTH + x] = z <= FOOT ? 0 : static_cast<float32>(z - FOOT) - 0.5F;
            excluded[z * WIDTH + x] = (x == ROAD || x == ROAD + 1 || (x <= HUT_EDGE && z <= HUT_EDGE)) ? 1 : 0;
        }
    }
    procedural::EnvironmentTerrainSource source;
    source.SourceRevision = 1;
    source.Grid = GRID;
    source.ElevationMetres = elevations;
    procedural::BiomeDressing dressing;
    if (procedural::TryBuildHighlandDressing(source, excluded, dressing) != procedural::BiomeDressingStatus::Success ||
        dressing.Woodland[EDGE] == 0 || dressing.Scree[FOOT * WIDTH + EDGE] == 0 || dressing.Rock[COUNT - 1] == 0)
    {
        return false;
    }
    StaticArray<terrain::TerrainMaterialRule, procedural::BIOME_DRESSING_PLANES> rules{};
    for (usize i = 0; i < rules.GetSize(); ++i)
    {
        rules[i].MaterialId = static_cast<uint16>(i + 1);
        rules[i].PhysicalId = SOIL;
    }
    if (shouldReverse == true)
    {
        // Submit the visual rules in the opposite order, with their matching planes.
        rules[0].MaterialId = 3;
        rules[2].MaterialId = 1;
        for (usize i = 0; i < COUNT; ++i)
        {
            const float32 woodland = dressing.Ground[i];
            dressing.Ground[i] = dressing.Ground[2 * COUNT + i];
            dressing.Ground[2 * COUNT + i] = woodland;
        }
    }
    terrain::TerrainPaletteSummary summary;
    if (terrain::TryBuildTerrainPatchPalettes(GRID,
                                              LAYOUT,
                                              rules,
                                              dressing.Ground.AsView(),
                                              outCook.Palettes,
                                              outCook.Weights,
                                              summary) != terrain::TerrainMaterialStatus::Success)
    {
        return false;
    }
    // The same transition bytes as the Editor, at the foot and one metre uphill.
    const usize seam = FOOT * HEIGHT + EDGE;
    if (outCook.Weights[seam].Channels[0] != 51 || outCook.Weights[seam].Channels[1] != 204 ||
        outCook.Weights[seam + HEIGHT].Channels[1] != 51 || outCook.Weights[seam + HEIGHT].Channels[2] != 204)
    {
        return false;
    }
    StaticArray<terrain::TerrainTile, TILE_COUNT> tiles;
    for (uint32 job = 0; job < TILE_COUNT; ++job)
    {
        const uint32 x = shouldReverse == true ? 1 - job : job;
        const terrain::TerrainTileDescription description
        {
            .Revision = 1,
            .Address = {x, 0},
            .CellsPerSide = EDGE,
            .Codec = { .Encoding = terrain::TerrainHeightEncoding::Signed32, .QuantumMetres = 1.0F / HEIGHT_SCALE },
        };
        if (terrain::TryCookTerrainTile(description, GRID, elevations, x * EDGE, 0, tiles[x]) !=
            terrain::TerrainTileStatus::Success)
        {
            return false;
        }
    }
    StaticArray<FoliageMaskChannel, procedural::BIOME_DRESSING_PLANES> channels{};
    channels[0] = {TREE, dressing.Woodland.AsView()};
    channels[1] = {STONE, dressing.Rock.AsView()};
    channels[2] = {DEBRIS, dressing.Scree.AsView()};
    StaticArray<FoliageCookSpecies, LAYERS> species{};
    StaticArray<FoliageCookLayer, LAYERS> layers{};
    StaticArray<FoliagePaletteEntry, LAYERS> palette{};
    StaticArray<FoliageMaskRule, LAYERS> masks{};
    for (uint16 i = 0; i < LAYERS; ++i)
    {
        const uint16 id = static_cast<uint16>(i + 1);
        species[i].Key = id;
        species[i].PlacementRevision = 1;
        species[i].ExclusionRadii[0] = CELL / 4;
        palette[i] = {i, 1};
        masks[i] = {id == SHRUB ? TREE : id, true};
        layers[i].Id = id;
        layers[i].Stratum = id == STONE ? 0 : id == TREE ? 1 : 2;
        layers[i].CellSize = CELL;
        layers[i].Density = FOLIAGE_DENSITY_UNITS_PER_PLACEMENT;
        layers[i].Palette = {&palette[i], 1};
        layers[i].Masks = {&masks[i], 1};
    }
    FoliageCookInput input;
    input.Domain.Id = 1;
    input.Domain.PageSize = EDGE * CELL;
    input.Terrain.Grid = { .Tiles = tiles, .TileColumns = TILE_COUNT, .TileRows = 1 };
    input.Terrain.Masks = channels;
    input.Layers = layers;
    input.Species = species;
    FoliageCookDiagnostic diagnostic;
    species[STONE - 1].VariantCount = 0;
    if (ValidateFoliageCookInput(input, diagnostic) == FoliageCookStatus::Ok ||
        diagnostic.Issue != FoliageCookIssue::SpeciesVariants || diagnostic.Index != STONE - 1)
    {
        return false;
    }
    species[STONE - 1].VariantCount = 1;
    input.Terrain.Masks = {channels.GetData(), channels.GetSize() - 1};
    if (ValidateFoliageCookInput(input, diagnostic) != FoliageCookStatus::MissingField ||
        diagnostic.Issue != FoliageCookIssue::MissingMask || diagnostic.Index != DEBRIS - 1 ||
        diagnostic.FieldId != DEBRIS)
    {
        return false;
    }
    input.Terrain.Masks = channels;
    FoliageCookedPages pages;
    for (int32 job = 0; job < 2; ++job)
    {
        const FoliagePageAddress address{shouldReverse == true ? 1 - job : job, 0};
        FoliageCookedPages part;
        if (TryCookFoliagePages(input, {&address, 1}, part, diagnostic) != FoliageCookStatus::Ok ||
            TryMergeFoliageCookedPages(part, pages, diagnostic) != FoliageCookStatus::Ok)
        {
            return false;
        }
    }
    return CheckRoots(pages) == true &&
           TryWriteFoliageCookedPageSet(input, pages, outCook.Manifest, diagnostic) == FoliageCookStatus::Ok;
}
} // namespace

bool ExerciseInstalledBiomeDressing() noexcept
{
    Cook first;
    Cook reversed;
    if (CookHighland(false, first) == false || CookHighland(true, reversed) == false ||
        first.Manifest.IsEmpty() == true || first.Manifest.GetSize() != reversed.Manifest.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < first.Manifest.GetSize(); ++i)
    {
        if (first.Manifest[i] != reversed.Manifest[i])
        {
            return false;
        }
    }
    for (usize i = 0; i < TILE_COUNT; ++i)
    {
        if (first.Palettes[i].Count != reversed.Palettes[i].Count ||
            first.Palettes[i].MaterialIds != reversed.Palettes[i].MaterialIds)
        {
            return false;
        }
    }
    for (usize i = 0; i < first.Weights.GetSize(); ++i)
    {
        if (first.Weights[i].Channels != reversed.Weights[i].Channels)
        {
            return false;
        }
    }
    return true;
}
