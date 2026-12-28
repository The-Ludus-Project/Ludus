#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QByteArray>
#include <QHash>
#include <QSharedPointer>
#include <QString>

// Result of a World foliage cook, kept apart from the cook so that scene snapshots can hold it.

namespace ludus::editor
{
/// Inputs and pages kept for the next incremental cook. Opaque to consumers.
struct WorldFoliageCookState;

/// Cooked foliage of one terrain.
struct WorldFoliageBuild final
{
    QByteArray Pages;                                              ///< LUFOL page set; empty without layers.
    foundation::uint64 DomainId = 0;                               ///< Lattice domain in Pages.
    foundation::uint64 TerrainRevision = 0;                        ///< Digest of the cooked heights, in Pages.
    foundation::float32 SampleMetres = 1;                          ///< World metres per terrain sample.
    foundation::math::Vector2 OriginMesh{};                        ///< Terrain-local XZ of the lattice origin.
    foundation::uint32 PlacementCount = 0;                         ///< Plants in Pages.
    foundation::float32 TallestPlantMetres = 0;                    ///< Largest root distance of a used species, scaled.
    QHash<foundation::uint16, foundation::uint32> LayerPlacements; ///< Plants per layer ID.
    foundation::uint32 ActiveRemovals = 0;                         ///< Removed plants that would otherwise stand.
    foundation::uint32 RecookedPages = 0;                          ///< Pages the last refresh cooked.
    foundation::uint32 ReusedPages = 0;                            ///< Pages the last refresh kept.
    QSharedPointer<const WorldFoliageCookState> State; ///< Shared by copies; never modified after publication.
};
/// Previous builds by terrain entity, for reuse across scene extractions.
using WorldFoliageCache = QHash<QString, WorldFoliageBuild>;
} // namespace ludus::editor
