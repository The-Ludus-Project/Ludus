#include "internal/world_foliage_cook.h"

#include "internal/world_foliage_species.h"
#include "internal/world_terrain_cook.h"

#include <ludus/content/foliage_format/lufol.h>
#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>

namespace ludus::editor
{
/// Exact inputs of the last cook and its pages.
struct WorldFoliageCookState final
{
    /// Every input whose change recooks all pages: domain, grid, scale and layer rules.
    QByteArray Rules;
    /// Terrain-local sample spacing, without the terrain's scale.
    foundation::float32 LatticeSpacingMetres = 1;
    QList<foundation::float32> HeightsWorld;
    /// The shared ground channel, then one channel per layer.
    QList<QList<foundation::uint16>> Masks;
    QList<content::foliage_cook::FoliageCandidateKey> Removals;
    content::foliage_cook::FoliageCookedPages Pages;
};

namespace
{
namespace math = foundation::math;
namespace terrain_content = content::terrain;
namespace foliage_cook = content::foliage_cook;
namespace foliage_format = content::foliage_format;
namespace foliage_pages = content::foliage_pages;
using foliage_cook::FoliageCookStatus;
using foundation::Array;
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::int64;
using foundation::Move;
using foundation::uint16;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// Mask channel of ground that no layer may use. Layer channels follow their layer IDs.
constexpr uint16 GROUND_MASK_ID = 1;
/// Relative tolerance of a density at its lattice limit, which JSON and binary32 round.
constexpr float64 DENSITY_TOLERANCE = 1.0e-5;
/// Decimals of metres and densities in messages.
constexpr int32 MESSAGE_DECIMALS = 3;
/// Terrain extents the World schema admits, in metres.
constexpr float64 MINIMUM_EXTENT_METRES = 1;
constexpr float64 MAXIMUM_EXTENT_METRES = 256;

template <typename ElementType>
[[nodiscard]] BorrowedView<const ElementType> View(const QList<ElementType>& values)
{
    return {values.constData(), static_cast<usize>(values.size())};
}

[[nodiscard]] QString FormatNumber(float64 value)
{
    return QString::number(value, 'g', MESSAGE_DECIMALS);
}

[[nodiscard]] uint16 QuantizeMask(float32 value) noexcept
{
    return static_cast<uint16>(math::Floor(
        (static_cast<float64>(math::Clamp(value, 0.0F, 1.0F)) * foliage_cook::FOLIAGE_FIELD_UNITS_ONE) + 0.5));
}

[[nodiscard]] bool IsGroundExcluded(const TerrainBuild& terrain, qsizetype sample)
{
    return (terrain.WaterLevels.IsWet.isEmpty() == false && terrain.WaterLevels.IsWet[sample] != 0) ||
           (terrain.Waterways.Exclusions.isEmpty() == false && terrain.Waterways.Exclusions[sample] != 0);
}

/// Cook input with the arrays its views borrow. Not movable: the views point into this object.
class FoliageCookSource final
{
public:
    FoliageCookSource() = default;
    FoliageCookSource(const FoliageCookSource&) = delete;
    FoliageCookSource& operator=(const FoliageCookSource&) = delete;

    /// Quantize the terrain and describe the layers. @return False with the cause.
    [[nodiscard]] bool
    Build(const TerrainBuild& terrain, const WorldFoliageSettings& settings, float32 uniformScale, QString& outError)
    {
        State = QSharedPointer<WorldFoliageCookState>::create();
        if (buildFields(terrain, settings, uniformScale, outError) == false ||
            buildTiles(terrain.Grid, uniformScale, outError) == false ||
            buildLayers(settings, uniformScale, outError) == false)
        {
            return false;
        }
        State->LatticeSpacingMetres = settings.Lattice.SpacingMetres;
        State->Removals = settings.Removals;
        for (qsizetype index = 0; index < State->Masks.size(); ++index)
        {
            foliage_cook::FoliageMaskChannel channel;
            channel.Id = index == 0 ? GROUND_MASK_ID : getLayerMaskId(settings.Layers[index - 1].Id);
            channel.Values = View(State->Masks[index]);
            mChannels.append(channel);
        }
        Input.Domain =
        {
            .Id = settings.Lattice.DomainId,
            .OriginX = static_cast<int64>(GetOriginColumn(terrain.Grid)),
            .OriginZ = static_cast<int64>(GetOriginRow(terrain.Grid)),
            .PageSize = WORLD_FOLIAGE_PAGE_UNITS,
        };
        Input.Terrain.Masks = View(mChannels);
        Input.Layers = View(mLayers);
        Input.Species = View(mSpecies);
        Input.Suppressions = View(State->Removals);
        writeRules(terrain.Grid, settings, uniformScale);
        return true;
    }
    [[nodiscard]] static uint32 GetOriginColumn(const terrain_content::TerrainFieldGrid& grid) noexcept
    {
        return (grid.Columns - 1) / 2;
    }
    [[nodiscard]] static uint32 GetOriginRow(const terrain_content::TerrainFieldGrid& grid) noexcept
    {
        return (grid.Rows - 1) / 2;
    }

    foliage_cook::FoliageCookInput Input;
    QSharedPointer<WorldFoliageCookState> State;
    uint64 TerrainRevision = 0;

private:
    [[nodiscard]] static uint16 getLayerMaskId(uint16 layerId) noexcept
    {
        return static_cast<uint16>(layerId + GROUND_MASK_ID);
    }

    [[nodiscard]] bool buildFields(const TerrainBuild& terrain,
                                   const WorldFoliageSettings& settings,
                                   float32 uniformScale,
                                   QString& outError)
    {
        const qsizetype sampleCount = terrain.Mesh.Positions.size();
        State->HeightsWorld.reserve(sampleCount);
        QList<uint16> ground;
        ground.reserve(sampleCount);
        for (qsizetype sample = 0; sample < sampleCount; ++sample)
        {
            State->HeightsWorld.append(terrain.Mesh.Positions[sample].Y * uniformScale);
            ground.append(IsGroundExcluded(terrain, sample) == true
                              ? uint16{0}
                              : static_cast<uint16>(foliage_cook::FOLIAGE_FIELD_UNITS_ONE));
        }
        State->Masks.append(Move(ground));
        for (const WorldFoliageLayer& layer : settings.Layers)
        {
            const TerrainMaterialLayers& materials = terrain.Materials;
            const bool isHighland = materials.Source.HasHighland;
            const QList<uint16>& biome = layer.SpeciesKey == foliage_species::ROCK    ? materials.RockMask
                                         : layer.SpeciesKey == foliage_species::SCREE ? materials.ScreeMask
                                                                                      : materials.WoodlandMask;
            if (FindWorldFoliageSpeciesOrNull(layer.SpeciesKey) == nullptr)
            {
                outError = QStringLiteral("Foliage layer %1 has an incompatible variant %2 on every patch. "
                                          "Choose a built-in species in Paint Foliage.")
                               .arg(layer.Id)
                               .arg(layer.SpeciesKey);
                return false;
            }
            if (isHighland == true && biome.size() != sampleCount)
            {
                const qsizetype first = biome.size() < sampleCount ? biome.size() : 0;
                const uint32 cells = materials.Layout.CellsPerPatch;
                const uint32 column = static_cast<uint32>(first % terrain.Grid.Columns);
                const uint32 row = static_cast<uint32>(first / terrain.Grid.Columns);
                outError = QStringLiteral("Highland mask for %1 is incomplete at patch (%2, %3). "
                                          "Rebuild the ground from the material rules before placing foliage.")
                               .arg(GetWorldFoliageLayerName(layer))
                               .arg(math::Min(column, terrain.Grid.Columns - 2) / cells)
                               .arg(math::Min(row, terrain.Grid.Rows - 2) / cells);
                return false;
            }
            QList<uint16> values;
            values.reserve(sampleCount);
            for (const math::Vector3& positionMesh : terrain.Mesh.Positions)
            {
                const WorldFoliageMask mask = ComputeWorldFoliageMask(layer, {positionMesh.X, positionMesh.Z});
                const float32 factor = isHighland == true ? static_cast<float32>(biome[values.size()]) /
                                                                foliage_cook::FOLIAGE_FIELD_UNITS_ONE
                                                          : 1.0F;
                values.append(QuantizeMask(mask.Coverage * (1 - mask.Clearing) * factor));
            }
            State->Masks.append(Move(values));
        }
        return true;
    }

    [[nodiscard]] bool
    buildTiles(const terrain_content::TerrainFieldGrid& meshGrid, float32 uniformScale, QString& outError)
    {
        terrain_content::TerrainFieldGrid grid = meshGrid;
        grid.SpacingXMetres *= uniformScale;
        grid.SpacingZMetres *= uniformScale;
        foundation::Fingerprint128 digest;
        if (terrain_content::TryComputeTerrainFieldDigest(grid, View(State->HeightsWorld), digest) !=
            terrain_content::TerrainCookStatus::Success)
        {
            outError = QStringLiteral("Could not identify the terrain surface for its foliage. Refresh the terrain "
                                      "preview and try again.");
            return false;
        }
        TerrainRevision = digest.Low;
        const uint32 cellsX = grid.Columns - 1;
        const uint32 cellsZ = grid.Rows - 1;
        const uint32 tileCells = ChooseTerrainInspectionPageCells(cellsX, cellsZ);
        Input.Terrain.Grid.TileColumns = cellsX / tileCells;
        Input.Terrain.Grid.TileRows = cellsZ / tileCells;
        const usize tileCount = static_cast<usize>(Input.Terrain.Grid.TileColumns) * Input.Terrain.Grid.TileRows;
        if (mTiles.TryResize(tileCount) == false)
        {
            outError = QStringLiteral("Not enough memory to cook foliage. Close other Worlds and refresh the terrain.");
            return false;
        }
        for (usize index = 0; index < tileCount; ++index)
        {
            const uint32 column = static_cast<uint32>(index % Input.Terrain.Grid.TileColumns);
            const uint32 row = static_cast<uint32>(index / Input.Terrain.Grid.TileColumns);
            const terrain_content::TerrainTileDescription description
            {
                .Revision = TerrainRevision,
                .Address = {static_cast<int64>(column), static_cast<int64>(row)},
                .CellsPerSide = tileCells,
                .SpacingMetres = grid.SpacingXMetres,
                .Codec =
                {
                    .Encoding = terrain_content::TerrainHeightEncoding::Signed32,
                    .OriginMetres = 0,
                    .QuantumMetres = TERRAIN_INSPECTION_QUANTUM_METRES,
                },
            };
            if (terrain_content::TryCookTerrainTile(description,
                                                    grid,
                                                    View(State->HeightsWorld),
                                                    column * tileCells,
                                                    row * tileCells,
                                                    mTiles[index]) != terrain_content::TerrainTileStatus::Success)
            {
                outError = QStringLiteral("Foliage cannot use this terrain's heights. Reduce the terrain's elevation "
                                          "range or its Scale.");
                return false;
            }
        }
        Input.Terrain.Grid.Tiles = {mTiles.GetData(), tileCount};
        return true;
    }

    [[nodiscard]] bool buildLayers(const WorldFoliageSettings& settings, float32 uniformScale, QString& outError)
    {
        const float32 sampleMetres = settings.Lattice.SpacingMetres * uniformScale;
        QList<uint64> usedKeys;
        for (const WorldFoliageSpecies& species : GetWorldFoliageSpecies())
        {
            for (const WorldFoliageLayer& layer : settings.Layers)
            {
                if (layer.SpeciesKey == species.Key)
                {
                    usedKeys.append(species.Key);
                    if (appendSpecies(species, sampleMetres, outError) == false)
                    {
                        return false;
                    }
                    break;
                }
            }
        }
        // Reserve first: the layers hold views into these lists.
        mPalettes.reserve(settings.Layers.size());
        mRules.reserve(settings.Layers.size());
        for (const WorldFoliageLayer& layer : settings.Layers)
        {
            const float64 limit = GetWorldFoliageDensityLimit(layer, sampleMetres);
            if (static_cast<float64>(layer.Density) > limit * (1 + DENSITY_TOLERANCE))
            {
                outError = QStringLiteral("%1 asks for %2 plants/m², but its lattice fits at most %3 at this terrain "
                                          "scale. Lower Density.")
                               .arg(GetWorldFoliageLayerName(layer))
                               .arg(FormatNumber(static_cast<float64>(layer.Density)), FormatNumber(limit));
                return false;
            }
            mPalettes.append(QList<foliage_cook::FoliagePaletteEntry>{
                { .Species = static_cast<uint16>(usedKeys.indexOf(layer.SpeciesKey)), .Weight = 1 }});
            mRules.append(
                QList<foliage_cook::FoliageMaskRule>{{ .MaskId = GROUND_MASK_ID, .IsRequired = true },
                                                     { .MaskId = getLayerMaskId(layer.Id), .IsRequired = true }});
            foliage_cook::FoliageCookLayer record;
            record.Id = layer.Id;
            record.Stratum = FindWorldFoliageSpeciesOrNull(layer.SpeciesKey)->Stratum;
            record.SlotsPerCell = layer.SlotsPerCell;
            record.CellSize = layer.CellUnits;
            record.Seed = static_cast<uint64>(layer.Seed);
            record.Density = static_cast<uint32>(math::Floor(math::Min(static_cast<float64>(layer.Density), limit) *
                                                             foliage_cook::FOLIAGE_DENSITY_UNITS_PER_PLACEMENT));
            record.Palette = View(mPalettes.last());
            record.Slope =
            {
                .IsEnabled = true,
                .Minimum = 0,
                .Maximum = static_cast<int64>(
                    math::Floor(static_cast<float64>(layer.MaximumRise) * foliage_cook::FOLIAGE_SLOPE_UNITS_PER_ONE)),
            };
            record.Masks = View(mRules.last());
            mLayers.append(record);
        }
        return true;
    }

    [[nodiscard]] bool appendSpecies(const WorldFoliageSpecies& species, float32 sampleMetres, QString& outError)
    {
        const auto toUnits = [&](float32 metres) -> uint32 {
            const float64 units = math::Ceil(static_cast<float64>(metres) / static_cast<float64>(sampleMetres) *
                                             foliage_format::LATTICE_UNITS_PER_TERRAIN_SAMPLE);
            return units > foliage_cook::MAX_FOLIAGE_RADIUS ? foliage_cook::MAX_FOLIAGE_RADIUS + 1
                                                            : static_cast<uint32>(units);
        };
        const auto toScale = [](float32 scale) -> uint16 {
            return static_cast<uint16>(
                math::Floor((static_cast<float64>(scale) * foliage_format::SCALE_UNITS_PER_ONE) + 0.5));
        };
        foliage_cook::FoliageCookSpecies record;
        record.Key = species.Key;
        record.PlacementRevision = species.PlacementRevision;
        record.MinimumScale = toScale(species.MinimumScale);
        record.MaximumScale = toScale(species.MaximumScale);
        record.IsAlignedToTerrain = species.IsAlignedToTerrain;
        record.ExclusionRadii[species.ExclusionClass] = toUnits(species.ExclusionRadiusMetres);
        record.BoundsRadius = toUnits(species.BoundsRadiusMetres);
        record.BoundsHeight = static_cast<uint32>(
            math::Ceil(static_cast<float64>(species.BoundsRadiusMetres) * foliage_format::ROOT_HEIGHT_UNITS_PER_METRE));
        if (record.BoundsRadius > foliage_cook::MAX_FOLIAGE_RADIUS)
        {
            outError = QStringLiteral("%1 is too large for terrain samples %2 m apart. Increase the terrain's Width "
                                      "and Depth, or reduce Samples per side.")
                           .arg(species.Name, FormatNumber(static_cast<float64>(sampleMetres)));
            return false;
        }
        mSpecies.append(record);
        return true;
    }

    void writeRules(const terrain_content::TerrainFieldGrid& grid,
                    const WorldFoliageSettings& settings,
                    float32 uniformScale)
    {
        QDataStream stream(&State->Rules, QIODevice::WriteOnly);
        stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
        stream << static_cast<quint64>(settings.Lattice.DomainId) << grid.Columns << grid.Rows << grid.SpacingXMetres
               << uniformScale;
        for (const WorldFoliageLayer& layer : settings.Layers)
        {
            stream << layer.Id << static_cast<quint64>(layer.SpeciesKey) << layer.CellUnits << layer.SlotsPerCell
                   << layer.Seed << layer.Density << layer.MaximumRise;
        }
    }

    Array<terrain_content::TerrainTile> mTiles;
    QList<foliage_cook::FoliageMaskChannel> mChannels;
    QList<QList<foliage_cook::FoliagePaletteEntry>> mPalettes;
    QList<QList<foliage_cook::FoliageMaskRule>> mRules;
    QList<foliage_cook::FoliageCookLayer> mLayers;
    QList<foliage_cook::FoliageCookSpecies> mSpecies;
};

[[nodiscard]] QString DescribeCookFailure(const foliage_cook::FoliageCookDiagnostic& diagnostic,
                                          const WorldFoliageSettings& settings)
{
    const bool hasLayer = diagnostic.Index < static_cast<usize>(settings.Layers.size());
    const QString layer = hasLayer == true
                              ? GetWorldFoliageLayerName(settings.Layers[static_cast<qsizetype>(diagnostic.Index)])
                              : QStringLiteral("Foliage");
    switch (diagnostic.Issue)
    {
        case foliage_cook::FoliageCookIssue::LayerDensity:
            return QStringLiteral("%1 is denser than its lattice allows. Lower Density.").arg(layer);
        case foliage_cook::FoliageCookIssue::CandidateLimit:
            return QStringLiteral("Foliage needs too many candidate positions per page at this terrain scale. Reduce "
                                  "the terrain's Scale, or remove a dense layer such as Grass.");
        case foliage_cook::FoliageCookIssue::TerrainSpacing:
        case foliage_cook::FoliageCookIssue::TerrainHeight:
        case foliage_cook::FoliageCookIssue::TerrainCoordinates:
            return QStringLiteral("The terrain is too large or too high for foliage. Reduce its Scale or elevation "
                                  "range.");
        case foliage_cook::FoliageCookIssue::SuppressionCount:
        case foliage_cook::FoliageCookIssue::SuppressionOrder:
            return QStringLiteral("The list of removed plants is damaged. Undo the change that damaged it.");
        case foliage_cook::FoliageCookIssue::Allocation:
            return QStringLiteral("Not enough memory to cook foliage. Lower a layer's Density or Coverage.");
        default:
            return QStringLiteral("%1 could not be cooked (rule %2). Undo the last foliage change and report this "
                                  "message.")
                .arg(layer)
                .arg(static_cast<uint32>(diagnostic.Issue));
    }
}

/// Inclusive rectangle of samples that differ. @return False when none does.
template <typename ElementType>
[[nodiscard]] bool FindChangedSamples(const QList<ElementType>& previous,
                                      const QList<ElementType>& next,
                                      uint32 columns,
                                      terrain_content::TerrainSampleAddress& outFirst,
                                      terrain_content::TerrainSampleAddress& outLast)
{
    bool hasChange = false;
    for (qsizetype sample = 0; sample < next.size(); ++sample)
    {
        if (previous[sample] == next[sample])
        {
            continue;
        }
        const int64 column = sample % columns;
        const int64 row = sample / columns;
        outFirst.X = hasChange == true ? math::Min(outFirst.X, column) : column;
        outFirst.Z = hasChange == true ? math::Min(outFirst.Z, row) : row;
        outLast.X = hasChange == true ? math::Max(outLast.X, column) : column;
        outLast.Z = row;
        hasChange = true;
    }
    return hasChange;
}

/// Collect the pages an edit can change. @return False when only a complete cook is safe.
[[nodiscard]] bool FindDirtyPages(const foliage_cook::FoliageCookInput& input,
                                  const WorldFoliageCookState& previous,
                                  const WorldFoliageCookState& next,
                                  uint32 columns,
                                  Array<foliage_cook::FoliagePageAddress>& outPages)
{
    if (previous.Rules != next.Rules || previous.HeightsWorld.size() != next.HeightsWorld.size() ||
        previous.Masks.size() != next.Masks.size())
    {
        return false;
    }
    foliage_cook::FoliageCookDiagnostic diagnostic;
    QList<foliage_cook::FoliageLatticeRectangle> changes;
    const auto appendSamples = [&](terrain_content::TerrainSampleAddress first,
                                   terrain_content::TerrainSampleAddress last) -> bool {
        foliage_cook::FoliageLatticeRectangle roots;
        if (foliage_cook::TryGetFoliageSampleEditRoots(input, first, last, roots, diagnostic) != FoliageCookStatus::Ok)
        {
            return false;
        }
        changes.append(roots);
        return true;
    };
    terrain_content::TerrainSampleAddress first;
    terrain_content::TerrainSampleAddress last;
    if (FindChangedSamples(previous.HeightsWorld, next.HeightsWorld, columns, first, last) == true &&
        appendSamples(first, last) == false)
    {
        return false;
    }
    for (qsizetype channel = 0; channel < next.Masks.size(); ++channel)
    {
        if (FindChangedSamples(previous.Masks[channel], next.Masks[channel], columns, first, last) == true &&
            appendSamples(first, last) == false)
        {
            return false;
        }
    }
    const auto appendRemovals = [&](const QList<foliage_cook::FoliageCandidateKey>& keys,
                                    const QList<foliage_cook::FoliageCandidateKey>& others) -> bool {
        for (const foliage_cook::FoliageCandidateKey& key : keys)
        {
            foliage_cook::FoliageLatticeRectangle roots;
            if (others.contains(key) == true)
            {
                continue;
            }
            if (foliage_cook::TryGetFoliageCandidateRoots(input, key, roots, diagnostic) != FoliageCookStatus::Ok)
            {
                return false;
            }
            changes.append(roots);
        }
        return true;
    };
    if (appendRemovals(previous.Removals, next.Removals) == false ||
        appendRemovals(next.Removals, previous.Removals) == false)
    {
        return false;
    }
    const BorrowedView<const foliage_pages::FoliagePage> cooked = previous.Pages.GetPages();
    for (const foliage_cook::FoliageLatticeRectangle& roots : changes)
    {
        Array<foliage_cook::FoliagePageAddress> dirty;
        if (foliage_cook::TryGetFoliageDirtyPages(input, roots, dirty, diagnostic) != FoliageCookStatus::Ok)
        {
            return false;
        }
        for (const foliage_cook::FoliagePageAddress& page : dirty)
        {
            bool isNew = true;
            for (const foliage_cook::FoliagePageAddress& known : outPages)
            {
                isNew = isNew == true && known != page;
            }
            bool isTerrainPage = false;
            for (const foliage_pages::FoliagePage& candidate : cooked)
            {
                isTerrainPage = isTerrainPage == true || (candidate.PageX == page.X && candidate.PageZ == page.Z);
            }
            // A dependency reach can cross the terrain's border, where a clean cook has no page.
            if (isNew == true && isTerrainPage == true && outPages.TryAdd(page) == false)
            {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool ReadPages(const WorldFoliageBuild& build, foliage_pages::FoliagePageSetView& outPages)
{
    foliage_pages::FoliagePageDiagnostic diagnostic;
    return build.Pages.isEmpty() == false &&
           foliage_pages::ReadFoliagePageSet(
               {reinterpret_cast<const uint8*>(build.Pages.constData()), static_cast<usize>(build.Pages.size())},
               { .DomainId = build.DomainId, .TerrainRevision = build.TerrainRevision },
               {},
               outPages,
               diagnostic) == foliage_pages::FoliagePageStatus::Ok;
}

[[nodiscard]] QString DescribeLatticeChange(const WorldFoliageLattice& lattice)
{
    return QStringLiteral("The foliage was planted on terrain samples %1 m apart and the terrain's samples have moved. "
                          "Restore Width, Depth and Samples per side, or replace the lattice.")
        .arg(FormatNumber(static_cast<float64>(lattice.SpacingMetres)));
}
} // namespace

bool RefreshWorldFoliage(const TerrainBuild& terrain,
                         const WorldFoliageSettings& settings,
                         float32 uniformScale,
                         WorldFoliageBuild& inoutBuild,
                         QString& outError)
{
    if (settings.Layers.isEmpty() == true)
    {
        inoutBuild = {};
        return true;
    }
    if (terrain.Grid.SpacingXMetres != terrain.Grid.SpacingZMetres)
    {
        outError = QStringLiteral("Foliage needs square terrain cells, but these are %1 m along X and %2 m along Z. "
                                  "Change Width or Depth so that both match.")
                       .arg(FormatNumber(static_cast<float64>(terrain.Grid.SpacingXMetres)),
                            FormatNumber(static_cast<float64>(terrain.Grid.SpacingZMetres)));
        return false;
    }
    if (IsWorldFoliageLatticeCompatible(settings.Lattice, terrain.Grid) == false)
    {
        outError = DescribeLatticeChange(settings.Lattice);
        return false;
    }
    FoliageCookSource source;
    if (source.Build(terrain, settings, uniformScale, outError) == false)
    {
        return false;
    }
    foliage_cook::FoliageCookDiagnostic diagnostic;
    if (foliage_cook::ValidateFoliageCookInput(source.Input, diagnostic) != FoliageCookStatus::Ok)
    {
        outError = DescribeCookFailure(diagnostic, settings);
        return false;
    }
    Array<foliage_cook::FoliagePageAddress> pages;
    foliage_cook::FoliageCookedPages cooked;
    bool isIncremental =
        inoutBuild.State.isNull() == false &&
        FindDirtyPages(source.Input, *inoutBuild.State, *source.State, terrain.Grid.Columns, pages) == true;
    if (isIncremental == true && pages.IsEmpty() == true && inoutBuild.TerrainRevision == source.TerrainRevision)
    {
        inoutBuild.ReusedPages += inoutBuild.RecookedPages;
        inoutBuild.RecookedPages = 0;
        return true;
    }
    if (isIncremental == true)
    {
        isIncremental =
            foliage_cook::TryMergeFoliageCookedPages(inoutBuild.State->Pages, source.State->Pages, diagnostic) ==
            FoliageCookStatus::Ok;
    }
    if (isIncremental == false)
    {
        pages.Clear();
        if (foliage_cook::TryGetFoliageTerrainPages(source.Input, pages, diagnostic) != FoliageCookStatus::Ok)
        {
            outError = DescribeCookFailure(diagnostic, settings);
            return false;
        }
    }
    Array<uint8> bytes;
    if ((pages.IsEmpty() == false &&
         (foliage_cook::TryCookFoliagePages(source.Input, pages.AsView(), cooked, diagnostic) !=
              FoliageCookStatus::Ok ||
          foliage_cook::TryMergeFoliageCookedPages(cooked, source.State->Pages, diagnostic) !=
              FoliageCookStatus::Ok)) ||
        foliage_cook::TryWriteFoliageCookedPageSet(source.Input, source.State->Pages, bytes, diagnostic) !=
            FoliageCookStatus::Ok)
    {
        outError = DescribeCookFailure(diagnostic, settings);
        return false;
    }
    WorldFoliageBuild build;
    build.Pages = QByteArray(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qsizetype>(bytes.GetSize()));
    build.DomainId = settings.Lattice.DomainId;
    build.TerrainRevision = source.TerrainRevision;
    build.SampleMetres = settings.Lattice.SpacingMetres * uniformScale;
    const qsizetype originSample =
        (static_cast<qsizetype>(FoliageCookSource::GetOriginRow(terrain.Grid)) * terrain.Grid.Columns) +
        FoliageCookSource::GetOriginColumn(terrain.Grid);
    build.OriginMesh = {terrain.Mesh.Positions[originSample].X, terrain.Mesh.Positions[originSample].Z};
    for (const foliage_pages::FoliagePlacement& placement : source.State->Pages.GetPlacements())
    {
        ++build.LayerPlacements[placement.Layer];
        ++build.PlacementCount;
    }
    for (const WorldFoliageLayer& layer : settings.Layers)
    {
        const WorldFoliageSpecies& species = *FindWorldFoliageSpeciesOrNull(layer.SpeciesKey);
        build.TallestPlantMetres =
            math::Max(build.TallestPlantMetres, species.BoundsRadiusMetres * species.MaximumScale);
    }
    if (build.PlacementCount > MAX_WORLD_FOLIAGE_PLACEMENTS)
    {
        outError = QStringLiteral("This terrain would grow %1 plants and the limit is %2. Lower Density or Coverage, "
                                  "or erase part of the largest layer.")
                       .arg(build.PlacementCount)
                       .arg(MAX_WORLD_FOLIAGE_PLACEMENTS);
        return false;
    }
    build.ActiveRemovals = static_cast<uint32>(source.State->Pages.GetActiveSuppressionCount());
    build.RecookedPages = static_cast<uint32>(pages.GetSize());
    build.ReusedPages = static_cast<uint32>(source.State->Pages.GetPages().GetSize()) - build.RecookedPages;
    build.State = source.State;
    inoutBuild = Move(build);
    return true;
}

bool ProposeWorldFoliageRepair(const QJsonObject& recipe,
                               uint64 freshDomainId,
                               float32 uniformScale,
                               TerrainRepair& outRepair)
{
    WorldFoliageSettings settings;
    TerrainBuild terrain;
    QString error;
    if (ReadWorldFoliage(recipe, settings, error) == false || settings.Layers.isEmpty() == true ||
        BuildTerrainGround(recipe, terrain, error) == false)
    {
        return false;
    }
    const terrain_content::TerrainFieldGrid& grid = terrain.Grid;
    const float64 spacing = static_cast<float64>(settings.Lattice.SpacingMetres);
    TerrainRepair repair;
    repair.Recipe = recipe;
    if (grid.SpacingXMetres != grid.SpacingZMetres)
    {
        const float64 width = spacing * (grid.Columns - 1);
        const float64 depth = spacing * (grid.Rows - 1);
        if (math::Min(width, depth) < MINIMUM_EXTENT_METRES || math::Max(width, depth) > MAXIMUM_EXTENT_METRES ||
            recipe.value(QStringLiteral("shape")).toString() == QStringLiteral("Sampled Heights"))
        {
            return false;
        }
        repair.Recipe.insert(QStringLiteral("width"), width);
        repair.Recipe.insert(QStringLiteral("depth"), depth);
        repair.Action = QStringLiteral("Set the terrain to %1 × %2 m").arg(width).arg(depth);
        repair.Consequence = QStringLiteral("This restores the %1 m sample spacing the foliage was planted on. Every "
                                            "plant keeps its place.")
                                 .arg(FormatNumber(spacing));
        outRepair = Move(repair);
        return true;
    }
    if (IsWorldFoliageLatticeCompatible(settings.Lattice, grid) == false)
    {
        const qsizetype removalCount = settings.Removals.size();
        const QList<WorldFoliageLayer> layers = settings.Layers;
        WorldFoliageSettings replaced;
        for (const WorldFoliageLayer& layer : layers)
        {
            uint16 layerId = 0;
            if (AddWorldFoliageLayer(grid, layer.SpeciesKey, freshDomainId, replaced, layerId, error) == false)
            {
                return false;
            }
            WorldFoliageLayer& target = replaced.Layers.last();
            const uint32 cellUnits = target.CellUnits;
            target = layer;
            target.CellUnits = cellUnits;
            target.Density = static_cast<float32>(
                math::Min(static_cast<float64>(layer.Density),
                          GetWorldFoliageDensityLimit(target, grid.SpacingXMetres * uniformScale)));
        }
        WriteWorldFoliage(replaced, repair.Recipe);
        repair.Action = QStringLiteral("Replace lattice and remove affected overrides");
        repair.Consequence =
            QStringLiteral("Every plant gets a new position and identity on the terrain's %1 m samples. %2 removed "
                           "plants are forgotten and can grow again. Layers, strokes and clearings stay.")
                .arg(FormatNumber(static_cast<float64>(grid.SpacingXMetres)))
                .arg(removalCount);
        outRepair = Move(repair);
        return true;
    }
    for (WorldFoliageLayer& layer : settings.Layers)
    {
        const float64 limit = GetWorldFoliageDensityLimit(layer, settings.Lattice.SpacingMetres * uniformScale);
        if (static_cast<float64>(layer.Density) > limit * (1 + DENSITY_TOLERANCE))
        {
            layer.Density = static_cast<float32>(limit);
            WriteWorldFoliage(settings, repair.Recipe);
            repair.Action = QStringLiteral("Lower Density to %1 plants/m²").arg(FormatNumber(limit));
            repair.Consequence = QStringLiteral("%1 becomes sparser. Its strokes and removed plants stay.")
                                     .arg(GetWorldFoliageLayerName(layer));
            outRepair = Move(repair);
            return true;
        }
    }
    return false;
}

QList<WorldFoliagePlant> CollectWorldFoliagePlants(const WorldFoliageBuild& build, uint16 layerId)
{
    QList<WorldFoliagePlant> plants;
    foliage_pages::FoliagePageSetView pages;
    if (ReadPages(build, pages) == false)
    {
        return plants;
    }
    QHash<uint16, uint32> cellSizes;
    for (usize index = 0; index < pages.GetLayerCount(); ++index)
    {
        foliage_pages::FoliageLayer layer;
        if (pages.TryGetLayer(index, layer) == foliage_pages::FoliagePageStatus::Ok)
        {
            cellSizes.insert(layer.Id, layer.CellSize);
        }
    }
    for (usize index = 0; index < pages.GetPlacementCount(); ++index)
    {
        foliage_pages::FoliagePlacement placement;
        foliage_pages::FoliageSpecies species;
        if (pages.TryGetPlacement(index, placement) != foliage_pages::FoliagePageStatus::Ok ||
            (layerId != 0 && placement.Layer != layerId) ||
            pages.TryGetSpecies(placement.Species, species) != foliage_pages::FoliagePageStatus::Ok)
        {
            continue;
        }
        const foliage_pages::FoliageRoot root =
            foliage_pages::ComputeFoliageRoot(cellSizes.value(placement.Layer), placement);
        // SampleMetres includes the terrain's scale, which the terrain-local position must not.
        const float64 unitMetresMesh =
            static_cast<float64>(build.State->LatticeSpacingMetres) / foliage_format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
        const float64 scale =
            static_cast<float64>(build.SampleMetres) / static_cast<float64>(build.State->LatticeSpacingMetres);
        plants.append(
        {
            .Key =
            {
                .Layer = placement.Layer,
                .Slot = placement.Slot,
                .CellX = placement.CellX,
                .CellZ = placement.CellZ,
            },
            .SpeciesKey = species.Key,
            .PositionMesh = {static_cast<float32>(static_cast<float64>(build.OriginMesh.X) +
                                                  (static_cast<float64>(root.X) * unitMetresMesh)),
                             static_cast<float32>(static_cast<float64>(placement.Height) /
                                                  foliage_format::ROOT_HEIGHT_UNITS_PER_METRE / scale),
                             static_cast<float32>(static_cast<float64>(build.OriginMesh.Y) +
                                                  (static_cast<float64>(root.Z) * unitMetresMesh))},
            .Scale = static_cast<float32>(placement.Scale) / static_cast<float32>(foliage_format::SCALE_UNITS_PER_ONE),
        });
    }
    return plants;
}

float32 ComputeTerrainSampleRise(const TerrainBuild& terrain, uint32 column, uint32 row)
{
    const terrain_content::TerrainFieldGrid& grid = terrain.Grid;
    const auto getHeight = [&](uint32 sampleColumn, uint32 sampleRow) -> float32 {
        return terrain.Mesh.Positions[(static_cast<qsizetype>(sampleRow) * grid.Columns) + sampleColumn].Y;
    };
    float32 steepest = 0;
    const uint32 firstColumn = column == 0 ? 0 : column - 1;
    const uint32 firstRow = row == 0 ? 0 : row - 1;
    for (uint32 cellRow = firstRow; cellRow <= row && cellRow + 1 < grid.Rows; ++cellRow)
    {
        for (uint32 cellColumn = firstColumn; cellColumn <= column && cellColumn + 1 < grid.Columns; ++cellColumn)
        {
            const float32 height = getHeight(cellColumn, cellRow);
            const float32 heightX = getHeight(cellColumn + 1, cellRow);
            const float32 heightZ = getHeight(cellColumn, cellRow + 1);
            const float32 heightBoth = getHeight(cellColumn + 1, cellRow + 1);
            const auto includeTriangle = [&](float32 differenceX, float32 differenceZ) -> void {
                const float32 riseX = differenceX / grid.SpacingXMetres;
                const float32 riseZ = differenceZ / grid.SpacingZMetres;
                steepest = math::Max(steepest, math::Sqrt((riseX * riseX) + (riseZ * riseZ)));
            };
            // The diagonal joins (0,0) to (1,1), so each remaining corner touches only the triangle on its side.
            const bool isOnDiagonal = (cellColumn == column) == (cellRow == row);
            if (isOnDiagonal == true || cellRow == row)
            {
                includeTriangle(heightX - height, heightBoth - heightX);
            }
            if (isOnDiagonal == true || cellColumn == column)
            {
                includeTriangle(heightBoth - heightZ, heightZ - height);
            }
        }
    }
    return steepest;
}

namespace
{
/// Lift of overlay lines above the ground they describe.
constexpr float32 OVERLAY_LIFT_METRES = 0.05F;

/// Distance from the polyline's centre line minus the radius: negative inside the stroke.
[[nodiscard]] float32 ComputeStrokeDistance(const TerrainStroke& stroke, math::Vector2 positionMesh)
{
    float32 nearest = math::Distance(stroke.PointsMesh.first(), positionMesh);
    for (qsizetype i = 1; i < stroke.PointsMesh.size(); ++i)
    {
        const math::Vector2 start = stroke.PointsMesh[i - 1];
        const math::Vector2 segment = stroke.PointsMesh[i] - start;
        const float32 lengthSquared = math::Dot(segment, segment);
        const float32 position =
            lengthSquared > 0 ? math::Clamp(math::Dot(positionMesh - start, segment) / lengthSquared, 0.0F, 1.0F) : 0;
        nearest = math::Min(nearest, math::Distance(start + (segment * position), positionMesh));
    }
    return nearest - stroke.Radius;
}

/// Contour where the stroke ends, from the two triangles of every terrain cell.
void AppendStrokeBorder(const TerrainBuild& terrain,
                        const TerrainStroke& stroke,
                        QList<QList<math::Vector3>>& inoutLinesMesh)
{
    const terrain_content::TerrainFieldGrid& grid = terrain.Grid;
    QList<float32> distances;
    distances.reserve(terrain.Mesh.Positions.size());
    for (const math::Vector3& positionMesh : terrain.Mesh.Positions)
    {
        distances.append(ComputeStrokeDistance(stroke, {positionMesh.X, positionMesh.Z}));
    }
    constexpr uint32 TRIANGLES = 2;
    constexpr uint32 CORNERS = 3;
    for (uint32 row = 0; row + 1 < grid.Rows; ++row)
    {
        for (uint32 column = 0; column + 1 < grid.Columns; ++column)
        {
            const qsizetype first = (static_cast<qsizetype>(row) * grid.Columns) + column;
            const qsizetype below = first + grid.Columns;
            const foundation::core::StaticArray<foundation::core::StaticArray<qsizetype, CORNERS>, TRIANGLES> triangles{
                {{{first, first + 1, below}}, {{first + 1, below + 1, below}}}};
            for (const foundation::core::StaticArray<qsizetype, CORNERS>& corners : triangles)
            {
                QList<math::Vector3> crossings;
                for (uint32 corner = 0; corner < CORNERS; ++corner)
                {
                    const qsizetype from = corners[corner];
                    const qsizetype to = corners[(corner + 1) % CORNERS];
                    if ((distances[from] < 0) != (distances[to] < 0))
                    {
                        const math::Vector3 start = terrain.Mesh.Positions[from];
                        const float32 share = distances[from] / (distances[from] - distances[to]);
                        crossings.append(start + ((terrain.Mesh.Positions[to] - start) * share) +
                                         math::Vector3{0, OVERLAY_LIFT_METRES, 0});
                    }
                }
                if (crossings.size() == 2)
                {
                    inoutLinesMesh.append(crossings);
                }
            }
        }
    }
}
} // namespace

WorldFoliageStrokeReport ReportWorldFoliageStroke(const TerrainBuild& terrain,
                                                  const WorldFoliageBuild& build,
                                                  const WorldFoliageLayer& layer,
                                                  const TerrainStroke& stroke,
                                                  float32 uniformScale)
{
    /// Half of an exclusion cross in terrain samples.
    constexpr float32 CROSS_SAMPLES = 0.25F;
    WorldFoliageStrokeReport report;
    if (stroke.PointsMesh.isEmpty() == true)
    {
        return report;
    }
    AppendStrokeBorder(terrain, stroke, report.BorderLinesMesh);
    const terrain_content::TerrainFieldGrid& grid = terrain.Grid;
    const float32 sampleSquareMetres = grid.SpacingXMetres * grid.SpacingZMetres * uniformScale * uniformScale;
    for (uint32 row = 0; row < grid.Rows; ++row)
    {
        for (uint32 column = 0; column < grid.Columns; ++column)
        {
            const qsizetype sample = (static_cast<qsizetype>(row) * grid.Columns) + column;
            const math::Vector3 positionMesh = terrain.Mesh.Positions[sample];
            const math::Vector2 groundMesh{positionMesh.X, positionMesh.Z};
            if (ComputeTerrainStrokeWeight(stroke, groundMesh) <= 0)
            {
                continue;
            }
            report.PaintedSquareMetres += sampleSquareMetres;
            if (IsGroundExcluded(terrain, sample) == true)
            {
                report.WaterSquareMetres += sampleSquareMetres;
            }
            else if (ComputeTerrainSampleRise(terrain, column, row) > layer.MaximumRise)
            {
                report.SteepSquareMetres += sampleSquareMetres;
            }
            else if (ComputeWorldFoliageMask(layer, groundMesh).Clearing >= 0.5F)
            {
                report.ClearedSquareMetres += sampleSquareMetres;
            }
            else
            {
                continue;
            }
            const float32 half = grid.SpacingXMetres * CROSS_SAMPLES;
            const float32 y = positionMesh.Y + OVERLAY_LIFT_METRES;
            report.ExcludedLinesMesh.append(
                {{positionMesh.X - half, y, positionMesh.Z - half}, {positionMesh.X + half, y, positionMesh.Z + half}});
            report.ExcludedLinesMesh.append(
                {{positionMesh.X - half, y, positionMesh.Z + half}, {positionMesh.X + half, y, positionMesh.Z - half}});
        }
    }
    for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(build, layer.Id))
    {
        if (ComputeTerrainStrokeWeight(stroke, {plant.PositionMesh.X, plant.PositionMesh.Z}) > 0)
        {
            ++report.PlantCount;
        }
    }
    return report;
}

uint32 CountWorldFoliagePlacements(const QByteArray& pages, uint64 domainId, uint64 terrainRevision)
{
    WorldFoliageBuild build;
    build.Pages = pages;
    build.DomainId = domainId;
    build.TerrainRevision = terrainRevision;
    foliage_pages::FoliagePageSetView view;
    return ReadPages(build, view) == true ? view.GetPlacementCount() : 0;
}

QString ComputeWorldFoliageDigest(const QByteArray& pages)
{
    // Records start after the header, whose terrain revision and input digest change with render-independent inputs.
    if (pages.size() < static_cast<qsizetype>(foliage_format::HEADER_BYTES))
    {
        return {};
    }
    return QString::fromLatin1(
        QCryptographicHash::hash(QByteArrayView(pages).sliced(static_cast<qsizetype>(foliage_format::HEADER_BYTES)),
                                 QCryptographicHash::Sha256)
            .toHex());
}
} // namespace ludus::editor
