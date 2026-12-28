#pragma once

#include "internal/world_terrain_stroke.h"

#include <ludus/content/foliage_cook/foliage_cook.h>
#include <ludus/content/foliage_format/lufol.h>
#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonObject>
#include <QList>
#include <QString>

// Authored foliage of World terrain: the saved layers, sparse mask strokes and removed plants. The cook reads these
// settings (internal/world_foliage_cook.h). See docs/architecture/foliage.md#paint-foliage-in-world.

namespace ludus::editor
{
/// Optional terrain recipe payload with the foliage layers. A recipe without it grows nothing.
inline constexpr QLatin1StringView TERRAIN_FOLIAGE_FIELD("foliage");
/// Most layers of one terrain; each needs its own mask channel.
inline constexpr qsizetype MAX_WORLD_FOLIAGE_LAYERS = 8;
/// Most strokes of one layer.
inline constexpr qsizetype MAX_WORLD_FOLIAGE_STROKES = 64;
/// Most plants removed one by one from a terrain.
inline constexpr qsizetype MAX_WORLD_FOLIAGE_REMOVALS = 1024;
/// Page edge in lattice units, 16 terrain samples, so a stroke recooks a small part of a terrain.
inline constexpr foundation::uint32 WORLD_FOLIAGE_PAGE_UNITS =
    16 * content::foliage_format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
/// Densest authored layer in plants per square metre.
inline constexpr foundation::float64 MAX_WORLD_FOLIAGE_DENSITY = 64;
/// Steepest authored ground limit, rise over run.
inline constexpr foundation::float64 MAX_WORLD_FOLIAGE_RISE = 10;

/// What a foliage stroke does to its layer's mask.
enum class WorldFoliageStrokeKind : foundation::uint8
{
    Density, ///< Blend the coverage toward the stroke's amount.
    Clear,   ///< Keep the ground free. Later density strokes respect it unless they replant.
};
/// One saved stroke in terrain-local metres.
struct WorldFoliageStroke final
{
    TerrainStroke Shape;                                           ///< Points and radius; Value is the amount, 0 to 1.
    WorldFoliageStrokeKind Kind = WorldFoliageStrokeKind::Density; ///< Effect on the mask.
    bool ShouldReplant = false; ///< Whether a density stroke also lifts the clearings below it.
};
/// One layer: a species, its lattice and the ground it may grow on.
struct WorldFoliageLayer final
{
    foundation::uint16 Id = 0;           ///< Persistent layer ID, nonzero and ascending.
    foundation::uint64 SpeciesKey = 0;   ///< foliage_species key.
    foundation::uint32 CellUnits = 0;    ///< Lattice cell edge; a power of two that divides a page.
    foundation::uint16 SlotsPerCell = 0; ///< Candidates per cell.
    foundation::int32 Seed = 0;          ///< Root seed of the layer's random placement.
    foundation::float32 Density = 0;     ///< Plants per square metre where the mask is one.
    foundation::float32 MaximumRise = 0; ///< Steepest ground, rise over run.
    foundation::float32 Coverage = 0;    ///< Mask before any stroke, 0 to 1.
    QList<WorldFoliageStroke> Strokes;   ///< Applied in order.
};
/// Terrain samples a lattice was started on. Placement identity depends on them.
struct WorldFoliageLattice final
{
    foundation::uint64 DomainId = 0;       ///< Nonzero persistent domain; a replacement starts another one.
    foundation::float32 SpacingMetres = 0; ///< Terrain-local sample spacing.
    foundation::uint32 Columns = 0;        ///< Samples along X.
    foundation::uint32 Rows = 0;           ///< Samples along Z.
};
/// Saved foliage of one terrain.
struct WorldFoliageSettings final
{
    WorldFoliageLattice Lattice;
    QList<WorldFoliageLayer> Layers;
    /// Removed plants in foliage_cook identity order.
    QList<content::foliage_cook::FoliageCandidateKey> Removals;
};

/// Read a recipe's foliage. A recipe without it yields empty settings and true.
/// @param outError The field to change and its range on failure, which preserves outSettings.
[[nodiscard]] bool ReadWorldFoliage(const QJsonObject& recipe, WorldFoliageSettings& outSettings, QString& outError);
/// Store settings in a recipe and update its version. Settings without layers remove the payload.
void WriteWorldFoliage(const WorldFoliageSettings& settings, QJsonObject& inoutRecipe);

/// Add a layer of a species with its default density and an empty mask, and start the lattice for the first one.
/// @param grid The terrain's sample grid, which needs square cells.
/// @param domainId Fresh nonzero ID used when a lattice starts.
/// @param outLayerId ID of the new layer.
/// @param outError The next step on failure, which preserves inoutSettings.
[[nodiscard]] bool AddWorldFoliageLayer(const content::terrain::TerrainFieldGrid& grid,
                                        foundation::uint64 speciesKey,
                                        foundation::uint64 domainId,
                                        WorldFoliageSettings& inoutSettings,
                                        foundation::uint16& outLayerId,
                                        QString& outError);
/// Remove a layer and its removed plants. @return False when no layer has the ID.
[[nodiscard]] bool RemoveWorldFoliageLayer(foundation::uint16 layerId, WorldFoliageSettings& inoutSettings);
/// Append a stroke to one layer of a recipe; every other layer keeps its exact payload.
/// @param outError The next step on failure, which preserves inoutRecipe.
[[nodiscard]] bool AppendWorldFoliageStroke(foundation::uint16 layerId,
                                            const WorldFoliageStroke& stroke,
                                            QJsonObject& inoutRecipe,
                                            QString& outError);
/// Remove a plant, or let a removed one grow back, and keep the list in identity order.
/// @param outError The next step on failure, which preserves inoutSettings.
[[nodiscard]] bool SetWorldFoliageRemoval(const content::foliage_cook::FoliageCandidateKey& key,
                                          bool isRemoved,
                                          WorldFoliageSettings& inoutSettings,
                                          QString& outError);
/// Remove strokes centred outside a footprint smaller than previous. Returns the count for commit confirmation.
[[nodiscard]] qsizetype RemoveClippedWorldFoliage(const QJsonObject& previous, QJsonObject& inoutRecipe);

/// Densest layer its lattice can hold, in plants per square metre.
/// @param sampleMetres World metres per terrain sample.
[[nodiscard]] foundation::float64 GetWorldFoliageDensityLimit(const WorldFoliageLayer& layer,
                                                              foundation::float32 sampleMetres) noexcept;
/// Whether a terrain grid keeps the identities a lattice started with: the same sample positions, over any extent.
[[nodiscard]] bool IsWorldFoliageLatticeCompatible(const WorldFoliageLattice& lattice,
                                                   const content::terrain::TerrainFieldGrid& grid) noexcept;

/// Mask of one layer at a terrain position.
struct WorldFoliageMask final
{
    foundation::float32 Coverage = 0; ///< Painted coverage before clearings, 0 to 1.
    foundation::float32 Clearing = 0; ///< Share a clearing removes, 0 to 1.
};
[[nodiscard]] WorldFoliageMask ComputeWorldFoliageMask(const WorldFoliageLayer& layer,
                                                       foundation::math::Vector2 positionMesh);
/// "Broadleaf tree" with its layer number, for messages and lists.
[[nodiscard]] QString GetWorldFoliageLayerName(const WorldFoliageLayer& layer);
} // namespace ludus::editor
