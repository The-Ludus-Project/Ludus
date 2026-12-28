#pragma once

#include "internal/world_foliage.h"
#include "internal/world_foliage_build.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_repair.h"

#include <ludus/content/foliage_cook/foliage_cook.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QByteArray>
#include <QList>
#include <QString>

// Cook of authored World foliage through Ludus::FoliageCook: the terrain's final heights and the layers' masks
// become one LUFOL page set, reusing the pages an edit cannot reach.

namespace ludus::editor
{
/// Most placements of one terrain, so one World view and its shadow faces stay within the renderer's default budget.
inline constexpr foundation::uint32 MAX_WORLD_FOLIAGE_PLACEMENTS = 60000;

/// Cook a terrain's foliage, reusing the pages of a previous build whose inputs did not change.
///
/// The result equals a clean cook of the same inputs byte for byte. Water, banks and crossings of authored water, and
/// the wet samples of carved rivers, grow nothing.
/// @param terrain Finished terrain ground: mesh, grid and water.
/// @param settings Validated foliage of the same recipe.
/// @param uniformScale Scale of the terrain's World transform, positive.
/// @param inoutBuild Previous build, or an empty one. Unchanged on failure.
/// @param outError The layer or input to change on failure.
[[nodiscard]] bool RefreshWorldFoliage(const TerrainBuild& terrain,
                                       const WorldFoliageSettings& settings,
                                       foundation::float32 uniformScale,
                                       WorldFoliageBuild& inoutBuild,
                                       QString& outError);

/// Find the change that lets a recipe's foliage cook: square cells, a replaced lattice or a lower density.
/// @param freshDomainId Nonzero ID of a replacement lattice.
/// @param uniformScale Scale of the terrain's World transform, positive.
/// @return False when no single change does; the cook's message then names the next step.
[[nodiscard]] bool ProposeWorldFoliageRepair(const QJsonObject& recipe,
                                             foundation::uint64 freshDomainId,
                                             foundation::float32 uniformScale,
                                             TerrainRepair& outRepair);

/// One cooked plant, for inspection.
struct WorldFoliagePlant final
{
    content::foliage_cook::FoliageCandidateKey Key; ///< Persistent identity in the domain.
    foundation::uint64 SpeciesKey = 0;              ///< foliage_species key.
    foundation::math::Vector3 PositionMesh{};       ///< Terrain-local root.
    foundation::float32 Scale = 1;                  ///< Uniform plant scale.
};
/// Every cooked plant of one layer, or of all layers for ID zero, in identity order within each page.
[[nodiscard]] QList<WorldFoliagePlant> CollectWorldFoliagePlants(const WorldFoliageBuild& build,
                                                                 foundation::uint16 layerId);

/// Why ground inside a stroke grows no plants, in square metres of World ground. Each sample counts once, in the
/// order of the fields.
struct WorldFoliageStrokeReport final
{
    foundation::float32 PaintedSquareMetres = 0; ///< Ground the stroke covers.
    foundation::float32 WaterSquareMetres = 0;   ///< Water, banks and crossings.
    foundation::float32 SteepSquareMetres = 0;   ///< Steeper than the layer's limit.
    foundation::float32 ClearedSquareMetres = 0; ///< Kept free by a clearing.
    foundation::uint32 PlantCount = 0;           ///< Plants of the layer standing inside the stroke.
    /// Short crosses over the water, steep and cleared samples, in terrain-local space.
    QList<QList<foundation::math::Vector3>> ExcludedLinesMesh;
    /// Border of the stroke draped over the ground, in terrain-local space.
    QList<QList<foundation::math::Vector3>> BorderLinesMesh;
};
/// Explain a stroke against the terrain and the cook that includes it. The slope is measured from the terrain heights
/// here, independently of the cook.
[[nodiscard]] WorldFoliageStrokeReport ReportWorldFoliageStroke(const TerrainBuild& terrain,
                                                                const WorldFoliageBuild& build,
                                                                const WorldFoliageLayer& layer,
                                                                const TerrainStroke& stroke,
                                                                foundation::float32 uniformScale);
/// Steepest rise over run of the triangles that meet at a terrain sample.
[[nodiscard]] foundation::float32
ComputeTerrainSampleRise(const TerrainBuild& terrain, foundation::uint32 column, foundation::uint32 row);
/// SHA-256 of a page set's layers, species, pages and placements, as lower-case hexadecimal. It omits the header, so
/// two page sets with equal digests place the same plants even when another input changed.
[[nodiscard]] QString ComputeWorldFoliageDigest(const QByteArray& pages);
/// Plants of a page set, or zero when the bytes are not one of this lattice domain and terrain revision.
[[nodiscard]] foundation::uint32
CountWorldFoliagePlacements(const QByteArray& pages, foundation::uint64 domainId, foundation::uint64 terrainRevision);
} // namespace ludus::editor
