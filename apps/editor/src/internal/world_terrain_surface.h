#pragma once

#include "internal/preview_geometry.h"

#include "internal/world_terrain_materials.h"
#include "internal/world_terrain_stroke.h"

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_noise.h>
#include <ludus/content/terrain/terrain_rivers.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QImage>
#include <QList>
#include <QString>

// Generated presentation of World terrain: river carving of the base surface, the baked surface material and the
// river water mesh. The kernels are Ludus::ContentTerrain's (docs/modules/content/terrain.md); this file owns the
// editor's parameters, colours and mesh layout. World extraction calls it through BuildTerrain.

namespace ludus::editor
{
/// Water a river carve leaves on the base surface, one entry per terrain sample.
struct TerrainWaterLevels final
{
    /// Water surface elevation in local metres where IsWet is set.
    QList<foundation::float32> LevelMesh;
    /// One where the carve left water; strokes applied afterwards can still raise the ground above it.
    QList<foundation::uint8> IsWet;
    /// Water of a waterways solve ends on lower ground beside it instead of extending at its level, so a river on a
    /// slope does not float over the ground downhill. The original carve keeps its saved mesh.
    bool ShouldFollowGround = false;
};

/// River channel rule and cross-section of the editor, shared by the original carve and the waterways solve.
/// @param grid The terrain's sample grid.
/// @param sourceShare Share of the terrain's area that must drain to a sample to start a channel, 0 to 1.
[[nodiscard]] content::terrain::TerrainRiverParameters
MakeTerrainRiverParameters(const content::terrain::TerrainFieldGrid& grid, foundation::float32 sourceShare);

/// Carve river channels into a terrain's base elevation.
///
/// @param grid The terrain's sample grid; positions are row-major in the same order.
/// @param sourceShare Share of the terrain's area that must drain to a sample to start a channel, 0 to 1.
/// @param inoutPositionsMesh Base positions; their heights become the carved surface on success.
/// @param outWater Water levels and wet samples; written only on success.
/// @param outError The cause and the next step on failure, which leaves both outputs unchanged.
[[nodiscard]] bool CarveTerrainRivers(const content::terrain::TerrainFieldGrid& grid,
                                      foundation::float32 sourceShare,
                                      QList<foundation::math::Vector3>& inoutPositionsMesh,
                                      TerrainWaterLevels& outWater,
                                      QString& outError);

/// Linear base colour of a built-in palette material.
/// @param materialId A terrain_palette ID.
[[nodiscard]] foundation::math::Vector3 GetTerrainPaletteColor(foundation::uint16 materialId);

/// Linear base colour of the ground under water.
[[nodiscard]] foundation::math::Vector3 GetTerrainRiverbedColor();

/// Coherent brightness variation of a terrain surface.
struct TerrainTint final
{
    foundation::float32 Strength = 0;
    foundation::float32 WavelengthMetres = 1;
};

/// Surface images of one terrain, whose rows run along +Z over the mesh UVs.
struct TerrainSurfaceImages final
{
    /// RGBA8 sRGB base colour.
    QImage BaseColor;
    /// Linear mean of BaseColor's RGB.
    foundation::math::Vector3 BaseColorMean{};
    /// Linear RGBA8 factors for tiled layers: the brightness variation in RGB, with LUDUS_TERRAIN_MACRO_NEUTRAL as
    /// one, and the share of ground that no riverbed covers in alpha.
    QImage Tint;
};

/// Bake a terrain's sRGB base colour from slope, wetness, elevation and water over its mesh UVs.
///
/// Grass, dirt, rock, mud and snow follow the terrain material rules; samples under water blend to riverbed
/// gravel. Each texel adds a small coherent brightness variation so large areas of one material do not read flat.
/// The variation and riverbed cover are also stored apart from the materials, for a layered surface.
/// @param grid The terrain's sample grid.
/// @param positionsMesh The final terrain positions, row-major over the grid.
/// @param waterOrNull Water from CarveTerrainRivers, or null without rivers.
/// @param snowLineMetres Local elevation above which snow settles on gentle slopes.
/// @param variationKey Random key of the surface variation domain.
/// @param variationLayout Noise layout of the variation; the terrain recipe's, so a saved World keeps its surface.
/// @param tint Strength and wavelength of the variation.
/// @param source Optional named material rules, replacing the legacy snow line profile.
/// @param cellsPerPage Shared patch and height page size.
/// @param inoutLayers Previous visual pages for incremental refresh. Use a private candidate until success.
/// @param paint Validated paint strokes in authored order, evaluated after generated weights.
/// @param outImages Written only on success.
/// @param outError The cause and the next step on failure.
[[nodiscard]] bool BakeTerrainSurface(const content::terrain::TerrainFieldGrid& grid,
                                      const QList<foundation::math::Vector3>& positionsMesh,
                                      const TerrainWaterLevels* waterOrNull,
                                      foundation::float32 snowLineMetres,
                                      foundation::math::RandomKey variationKey,
                                      content::terrain::TerrainNoiseLayout variationLayout,
                                      const TerrainTint& tint,
                                      const TerrainRuleSet& source,
                                      foundation::uint32 cellsPerPage,
                                      const QList<TerrainStroke>& paint,
                                      TerrainMaterialLayers& inoutLayers,
                                      TerrainSurfaceImages& outImages,
                                      QString& outError);

/// Build the water surface over every grid cell with a wet corner that still lies below its water level.
///
/// Dry corners of a wet cell take the cell's highest water level, so the surface ends under the bank and the
/// terrain's depth test draws the shoreline. With ShouldFollowGround a dry corner never lies above its ground. An
/// empty mesh means no water.
/// @param grid The terrain's sample grid.
/// @param positionsMesh The final terrain positions, row-major over the grid.
/// @param uvs The terrain UVs, one per position.
/// @param water Water from CarveTerrainRivers or SolveTerrainWaterways.
/// @param outWater Indexed, Y-up water mesh; its Id is left unchanged.
void BuildTerrainWaterMesh(const content::terrain::TerrainFieldGrid& grid,
                           const QList<foundation::math::Vector3>& positionsMesh,
                           const QList<foundation::math::Vector2>& uvs,
                           const TerrainWaterLevels& water,
                           PreviewMesh& outWater);
} // namespace ludus::editor
