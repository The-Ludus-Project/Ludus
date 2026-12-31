#pragma once

#include "internal/preview_geometry.h"

#include <ludus/content/foliage_cook/foliage_cook.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/foliage_wind.hpp>

#include <QList>
#include <QString>

// Built-in plants of World foliage: the placement properties the cook reads and the meshes and materials drawn at
// every placement. See docs/architecture/foliage.md#paint-foliage-in-world.

namespace ludus::editor
{
/// Persistent species keys, saved in World recipes and cooked page sets. Never reuse or renumber one.
namespace foliage_species
{
inline constexpr foundation::uint64 BROADLEAF = 1;
inline constexpr foundation::uint64 CONIFER = 2;
inline constexpr foundation::uint64 SHRUB = 3;
inline constexpr foundation::uint64 GRASS = 4;
inline constexpr foundation::uint64 ROCK = 5;
inline constexpr foundation::uint64 SCREE = 6;
} // namespace foliage_species

/// Placement properties of one built-in plant, in metres at scale one.
struct WorldFoliageSpecies final
{
    foundation::uint64 Key = 0;               ///< foliage_species key.
    foundation::uint64 PlacementRevision = 1; ///< Raise when a field below changes, so cooked digests change too.
    QString Name;                             ///< Name in the Paint Foliage dock.
    foundation::uint8 Stratum = 0;            ///< Evaluation order of its layers.
    /// Exclusion class it occupies. Each growth form has its own, so painting one form never moves another.
    foundation::uint32 ExclusionClass = 0;
    foundation::float32 ExclusionRadiusMetres = 0; ///< Half of the smallest distance between two of them.
    foundation::float32 BoundsRadiusMetres = 0;    ///< Radius around the root that encloses the plant.
    foundation::float32 MinimumScale = 1;          ///< Smallest random scale.
    foundation::float32 MaximumScale = 1;          ///< Largest random scale.
    bool IsAlignedToTerrain = false;               ///< Whether it leans with the ground.
    bool IsCosmetic = false;                       ///< Whether distant camera views may thin it.
    foundation::float32 CellMetres = 1;            ///< Preferred lattice cell of a new layer.
    foundation::uint16 SlotsPerCell = 1;           ///< Candidates per cell of a new layer.
    foundation::float32 DefaultDensity = 1;        ///< Plants per square metre of a new layer.
    foundation::float32 DefaultMaximumRise = 1;    ///< Steepest ground of a new layer, rise over run.
};

/// Every built-in species, ascending by key.
[[nodiscard]] const QList<WorldFoliageSpecies>& GetWorldFoliageSpecies();
/// Find a species by key. @return Null when this editor has no such species.
[[nodiscard]] const WorldFoliageSpecies* FindWorldFoliageSpeciesOrNull(foundation::uint64 key);

/// Material of plant parts. Parts of different species share one.
struct WorldFoliageMaterial final
{
    QString Id;                          ///< Stable texture and material name.
    QImage BaseColor;                    ///< RGBA8 sRGB image with coverage in alpha.
    bool IsAlphaMasked = false;          ///< Discard texels whose alpha is below AlphaCutoff.
    foundation::float32 AlphaCutoff = 0; ///< Coverage threshold of a masked material.
    foundation::float32 Roughness = 1;   ///< Perceptual roughness.
};
/// One mesh of a species with its coarse replacement, both in metres with the root at the origin and +Y up.
struct WorldFoliagePart final
{
    foundation::uint64 SpeciesKey = 0;             ///< Species that draws this part.
    foundation::int32 Material = 0;                ///< Index into WorldFoliageAssets::Materials.
    PreviewMesh Mesh;                              ///< Mesh near the camera.
    PreviewMesh LodMesh;                           ///< Mesh below LodPixels.
    foundation::float32 LodPixels = 0;             ///< Projected plant diameter in pixels that selects LodMesh.
    graphics::renderer::FoliageWindProfile Wind{}; ///< Root-preserving wind response; trunks stay anchored.
};
/// Render assets of every built-in species.
struct WorldFoliageAssets final
{
    QList<WorldFoliageMaterial> Materials;
    QList<WorldFoliagePart> Parts;
};
/// The render assets, generated once on first use. Safe to call from any thread.
[[nodiscard]] const WorldFoliageAssets& GetWorldFoliageAssets();
} // namespace ludus::editor
