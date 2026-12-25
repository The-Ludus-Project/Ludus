#pragma once

#include "internal/render_scene.h"
#include "internal/world_terrain_materials.h"
#include "internal/world_terrain_stroke.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QString>

// Layered surface of World terrain: the authored texture bindings of each palette material and the three images that
// the World raster material samples. content::scene_format's terrain_layers.h owns the image layout. The contract is
// docs/architecture/terrain.md ("Layered materials in World").

namespace ludus::editor
{
/// Optional recipe payload. Its presence replaces the baked surface image by tiled layers.
inline constexpr QLatin1StringView TERRAIN_LAYERS_FIELD("materialLayers");

/// Materials of the built-in terrain palette, one layer each. Layer index is material ID minus one.
inline constexpr foundation::usize TERRAIN_LAYER_MATERIAL_COUNT = terrain_palette::SNOW;

/// Strength and wavelength of the broad tint without authored values, the ones the baked surface uses.
inline constexpr foundation::float32 DEFAULT_TERRAIN_TINT_STRENGTH = 0.12F;
inline constexpr foundation::float32 DEFAULT_TERRAIN_TINT_WAVELENGTH_METRES = 3;

/// Tiled maps and mapping of one palette material. An empty texture ID selects the built-in tile's map.
struct TerrainLayerBinding final
{
    /// World texture asset with sRGB colour.
    QString BaseColor;
    /// World texture asset with a tangent normal in RG. Green points to the top of the image.
    QString Normal;
    /// World texture asset whose red channel holds perceptual roughness.
    QString Roughness;
    /// Width in metres that one tile covers.
    foundation::float32 RepeatMetres = 0;
    /// Strength of the tangent normal's XY.
    foundation::float32 NormalScale = 1;
    /// Project on the three world planes instead of from above.
    bool IsCliff = false;
};

/// Parsed layer payload.
struct TerrainLayerSet final
{
    /// False without a payload, when the terrain keeps its baked surface.
    bool IsEnabled = false;
    foundation::float32 TintStrength = DEFAULT_TERRAIN_TINT_STRENGTH;
    foundation::float32 TintWavelengthMetres = DEFAULT_TERRAIN_TINT_WAVELENGTH_METRES;
    foundation::StaticArray<TerrainLayerBinding, TERRAIN_LAYER_MATERIAL_COUNT> Bindings;
};

/// Images of one layered terrain, all RGBA8 with tightly packed rows.
struct TerrainLayerImages final
{
    QImage ColorAtlas;   ///< sRGB tiles.
    QImage SurfaceAtlas; ///< Linear RG normal, B roughness and A metallic tiles.
    QImage Control;      ///< Linear layer records, patch palettes and weights, and the broad tint.
};

/// Payload that gives every palette material its built-in tile, a cliff projection to rock and the default tint.
[[nodiscard]] QJsonObject MakeDefaultTerrainLayers();

/// Validate the optional payload against the recipe's named rules.
/// @param recipe The terrain recipe.
/// @param rules Its parsed rules; layers need their patch palettes.
/// @param outLayers Written only on success.
/// @param outError The offending material and the repair on failure.
[[nodiscard]] bool ReadTerrainLayers(const QJsonObject& recipe,
                                     const TerrainRuleSet& rules,
                                     TerrainLayerSet& outLayers,
                                     QString& outError);

/// Compose the images a layered terrain material samples from accepted patch weights.
/// @param layers Enabled layer set.
/// @param materials Accepted palettes and painted weights of the same recipe.
/// @param tint Linear broad tint over the terrain's UVs: RGB with LUDUS_TERRAIN_MACRO_NEUTRAL as one, and the
/// layers' share over the riverbed in alpha.
/// @param textures World texture assets the bindings name.
/// @param outImages Written only on success, so a caller keeps its last accepted images.
/// @param outError Names the material, the patches that use it, the missing binding and the repair.
[[nodiscard]] bool ComposeTerrainLayers(const TerrainLayerSet& layers,
                                        const TerrainMaterialLayers& materials,
                                        const QImage& tint,
                                        const QList<PreviewTexture>& textures,
                                        TerrainLayerImages& outImages,
                                        QString& outError);
} // namespace ludus::editor
