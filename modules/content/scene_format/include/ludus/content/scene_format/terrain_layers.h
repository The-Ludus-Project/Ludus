#pragma once

#include <ludus/content/scene_format/terrain_layer_layout.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::scene_format
{
/// Sixteen-bit little-endian words after the magic, in TerrainLayerDimensions member order.
inline constexpr foundation::usize TERRAIN_CONTROL_WORD_COUNT = 6;
/// Bytes of one RGBA8 texel of every layered terrain image.
inline constexpr foundation::usize TERRAIN_LAYER_TEXEL_BYTES = 4;
/// Width in texels of both layer atlases, typed for size arithmetic.
inline constexpr foundation::uint32 TERRAIN_LAYER_ATLAS_WIDTH = LUDUS_TERRAIN_LAYER_ATLAS_WIDTH;
/// Column of the bed record in the layer row, typed for offset arithmetic.
inline constexpr foundation::uint32 TERRAIN_CONTROL_BED_TEXEL = LUDUS_TERRAIN_CONTROL_BED_TEXEL;
/// Byte of a layer record's first texel that holds the projection.
inline constexpr foundation::usize TERRAIN_LAYER_PROJECTION_CHANNEL = 3;
/// Colour channels of one mean colour.
inline constexpr foundation::usize TERRAIN_LAYER_COLOR_CHANNELS = 3;
/// First control texel: "LTL" and the layout version.
inline constexpr foundation::StaticArray<foundation::uint8, TERRAIN_LAYER_TEXEL_BYTES> TERRAIN_CONTROL_MAGIC{
    {'L', 'T', 'L', 1}};
/// Most patches along either axis of one layered terrain.
inline constexpr foundation::uint32 MAX_TERRAIN_LAYER_PATCHES = 8;
/// Most grid cells along one patch edge.
inline constexpr foundation::uint32 MAX_TERRAIN_LAYER_PATCH_CELLS = 256;
/// Largest side of the macro tint in texels.
inline constexpr foundation::uint32 MAX_TERRAIN_MACRO_TEXELS = 1024;
/// Quantized channel weights of one control sample sum to this value.
inline constexpr foundation::uint32 TERRAIN_LAYER_WEIGHT_ONE = 255;

/// @brief Dimensions a control image's header stores.
///
/// A layered terrain material replaces its base colour, surface and emission images with a colour atlas (sRGB base
/// colour), a surface atlas (linear RG tangent normal, B roughness, A metallic) and this linear control image. Patch
/// weights are blended linearly; every patch stores its shared edges, so neighbours read equal weights there.
struct TerrainLayerDimensions final
{
    /// Grid cells along local X.
    foundation::uint32 CellsX = 0;
    /// Grid cells along local Z.
    foundation::uint32 CellsZ = 0;
    /// Cells along each patch edge; divides both cell counts.
    foundation::uint32 CellsPerPatch = 0;
    /// Layers in the atlases, 1 through LUDUS_TERRAIN_LAYER_MAX_COUNT.
    foundation::uint32 LayerCount = 0;
    /// Macro tint columns.
    foundation::uint32 MacroWidth = 0;
    /// Macro tint rows.
    foundation::uint32 MacroHeight = 0;
    /// Compares every dimension.
    [[nodiscard]] constexpr bool operator==(const TerrainLayerDimensions&) const noexcept = default;
};

/// @brief Whether the dimensions are nonzero, bounded and tiled exactly by their patches.
[[nodiscard]] constexpr bool AreTerrainLayerDimensionsValid(const TerrainLayerDimensions& dimensions) noexcept
{
    return dimensions.CellsPerPatch != 0 && dimensions.CellsPerPatch <= MAX_TERRAIN_LAYER_PATCH_CELLS &&
           dimensions.CellsX != 0 && dimensions.CellsZ != 0 && dimensions.CellsX % dimensions.CellsPerPatch == 0 &&
           dimensions.CellsZ % dimensions.CellsPerPatch == 0 &&
           dimensions.CellsX / dimensions.CellsPerPatch <= MAX_TERRAIN_LAYER_PATCHES &&
           dimensions.CellsZ / dimensions.CellsPerPatch <= MAX_TERRAIN_LAYER_PATCHES && dimensions.LayerCount != 0 &&
           dimensions.LayerCount <= LUDUS_TERRAIN_LAYER_MAX_COUNT && dimensions.MacroWidth != 0 &&
           dimensions.MacroWidth <= MAX_TERRAIN_MACRO_TEXELS && dimensions.MacroHeight != 0 &&
           dimensions.MacroHeight <= MAX_TERRAIN_MACRO_TEXELS;
}

/// @brief Texel columns the patch weights occupy. The dimensions must be valid.
[[nodiscard]] constexpr foundation::uint32 GetTerrainWeightWidth(const TerrainLayerDimensions& dimensions) noexcept
{
    return dimensions.CellsX / dimensions.CellsPerPatch * (dimensions.CellsPerPatch + 1);
}

/// @brief Texel rows the patch weights occupy. The dimensions must be valid.
[[nodiscard]] constexpr foundation::uint32 GetTerrainWeightHeight(const TerrainLayerDimensions& dimensions) noexcept
{
    return dimensions.CellsZ / dimensions.CellsPerPatch * (dimensions.CellsPerPatch + 1);
}

/// @brief First row of the macro tint. The dimensions must be valid.
[[nodiscard]] constexpr foundation::uint32 GetTerrainMacroRow(const TerrainLayerDimensions& dimensions) noexcept
{
    return LUDUS_TERRAIN_CONTROL_WEIGHT_ROW + GetTerrainWeightHeight(dimensions);
}

/// @brief Patches of the grid, row-major along X; each has one palette texel. The dimensions must be valid.
[[nodiscard]] constexpr foundation::uint32 GetTerrainPatchCount(const TerrainLayerDimensions& dimensions) noexcept
{
    return dimensions.CellsX / dimensions.CellsPerPatch * (dimensions.CellsZ / dimensions.CellsPerPatch);
}

/// @brief Exact control image width in texels. The dimensions must be valid.
[[nodiscard]] constexpr foundation::uint32 GetTerrainControlWidth(const TerrainLayerDimensions& dimensions) noexcept
{
    foundation::uint32 width = LUDUS_TERRAIN_CONTROL_MIN_WIDTH;
    const foundation::uint32 weights = GetTerrainWeightWidth(dimensions);
    const foundation::uint32 patches = GetTerrainPatchCount(dimensions);
    width = weights > width ? weights : width;
    width = patches > width ? patches : width;
    return dimensions.MacroWidth > width ? dimensions.MacroWidth : width;
}

/// @brief Exact control image height in texels. The dimensions must be valid.
[[nodiscard]] constexpr foundation::uint32 GetTerrainControlHeight(const TerrainLayerDimensions& dimensions) noexcept
{
    return GetTerrainMacroRow(dimensions) + dimensions.MacroHeight;
}

/// @brief Height of both tile atlases in texels for a layer count from 1 through LUDUS_TERRAIN_LAYER_MAX_COUNT.
[[nodiscard]] constexpr foundation::uint32 GetTerrainAtlasHeight(foundation::uint32 layerCount) noexcept
{
    return (layerCount + LUDUS_TERRAIN_LAYER_ATLAS_COLUMNS - 1) / LUDUS_TERRAIN_LAYER_ATLAS_COLUMNS *
           LUDUS_TERRAIN_LAYER_SLOT_TEXELS;
}

/// @brief Store validated dimensions in the control image's first texels.
/// @param dimensions Dimensions that satisfy AreTerrainLayerDimensionsValid.
/// @param outHeader The image's first LUDUS_TERRAIN_CONTROL_HEADER_TEXELS texels.
constexpr void WriteTerrainControlHeader(
    const TerrainLayerDimensions& dimensions,
    foundation::StaticArray<foundation::uint8, LUDUS_TERRAIN_CONTROL_HEADER_TEXELS * TERRAIN_LAYER_TEXEL_BYTES>&
        outHeader) noexcept
{
    constexpr foundation::uint32 BYTE_BITS = 8;
    constexpr foundation::uint32 BYTE_MASK = 0xFF;
    const foundation::StaticArray<foundation::uint32, TERRAIN_CONTROL_WORD_COUNT> words{{dimensions.CellsX,
                                                                                         dimensions.CellsZ,
                                                                                         dimensions.CellsPerPatch,
                                                                                         dimensions.LayerCount,
                                                                                         dimensions.MacroWidth,
                                                                                         dimensions.MacroHeight}};
    for (foundation::usize index = 0; index < TERRAIN_CONTROL_MAGIC.GetSize(); ++index)
    {
        outHeader[index] = TERRAIN_CONTROL_MAGIC[index];
    }
    for (foundation::usize index = 0; index < words.GetSize(); ++index)
    {
        const foundation::usize offset = TERRAIN_CONTROL_MAGIC.GetSize() + index * 2;
        outHeader[offset] = static_cast<foundation::uint8>(words[index] & BYTE_MASK);
        outHeader[offset + 1] = static_cast<foundation::uint8>(words[index] >> BYTE_BITS & BYTE_MASK);
    }
}

/// @brief One layer's mapping and averages, quantized as the control image stores them.
struct TerrainLayerRecord final
{
    /// Texture repeat in 1/LUDUS_TERRAIN_LAYER_REPEAT_STEPS_PER_METRE metres, nonzero.
    foundation::uint16 RepeatSteps = LUDUS_TERRAIN_LAYER_REPEAT_STEPS_PER_METRE;
    /// Tangent normal XY strength in 1/LUDUS_TERRAIN_LAYER_NORMAL_SCALE_STEPS units.
    foundation::uint8 NormalScaleSteps = LUDUS_TERRAIN_LAYER_NORMAL_SCALE_STEPS;
    /// LUDUS_TERRAIN_LAYER_PROJECTION_PLANAR or LUDUS_TERRAIN_LAYER_PROJECTION_CLIFF.
    foundation::uint8 Projection = LUDUS_TERRAIN_LAYER_PROJECTION_PLANAR;
    /// sRGB encoding of the tile's linear mean colour, which replaces the tile once it is too small to filter.
    foundation::StaticArray<foundation::uint8, TERRAIN_LAYER_COLOR_CHANNELS> MeanColorSrgb{};
    /// Mean perceptual roughness.
    foundation::uint8 MeanRoughness = 0;
    /// Mean metallic fraction.
    foundation::uint8 MeanMetallic = 0;
};

/// @brief Store one layer record.
/// @param record Values to store.
/// @param layer Layer index below LUDUS_TERRAIN_LAYER_MAX_COUNT.
/// @param outRow The control image's LUDUS_TERRAIN_CONTROL_LAYER_ROW, of at least LUDUS_TERRAIN_CONTROL_MIN_WIDTH
/// texels.
constexpr void
WriteTerrainLayerRecord(const TerrainLayerRecord& record, foundation::uint32 layer, foundation::uint8* outRow) noexcept
{
    constexpr foundation::uint32 BYTE_BITS = 8;
    constexpr foundation::uint32 BYTE_MASK = 0xFF;
    const foundation::StaticArray<foundation::uint8, LUDUS_TERRAIN_CONTROL_LAYER_TEXELS * TERRAIN_LAYER_TEXEL_BYTES>
        bytes{{static_cast<foundation::uint8>(record.RepeatSteps & BYTE_MASK),
               static_cast<foundation::uint8>(record.RepeatSteps >> BYTE_BITS),
               record.NormalScaleSteps,
               record.Projection,
               record.MeanColorSrgb[0],
               record.MeanColorSrgb[1],
               record.MeanColorSrgb[2],
               record.MeanRoughness,
               record.MeanMetallic,
               0,
               0,
               0}};
    for (foundation::usize index = 0; index < bytes.GetSize(); ++index)
    {
        outRow[layer * bytes.GetSize() + index] = bytes[index];
    }
}

/// @brief Copy one repeating tile into its atlas slot and wrap it through the slot's gutter.
///
/// The wrapped gutter makes every mip through LUDUS_TERRAIN_LAYER_MAX_LEVEL filter across the repeat edge.
/// @param tile Tightly packed RGBA8 rows of LUDUS_TERRAIN_LAYER_TILE_TEXELS squared texels.
/// @param layer Layer index below LUDUS_TERRAIN_LAYER_MAX_COUNT.
/// @param outAtlas Tightly packed RGBA8 atlas of LUDUS_TERRAIN_LAYER_ATLAS_WIDTH by at least
/// GetTerrainAtlasHeight(layer + 1) texels.
constexpr void
WriteTerrainLayerTile(const foundation::uint8* tile, foundation::uint32 layer, foundation::uint8* outAtlas) noexcept
{
    const foundation::usize slotColumn =
        foundation::usize{layer % LUDUS_TERRAIN_LAYER_ATLAS_COLUMNS} * LUDUS_TERRAIN_LAYER_SLOT_TEXELS;
    const foundation::usize slotRow =
        foundation::usize{layer / LUDUS_TERRAIN_LAYER_ATLAS_COLUMNS} * LUDUS_TERRAIN_LAYER_SLOT_TEXELS;
    // Offsetting by a whole tile keeps the wrapped index unsigned left of the tile.
    constexpr foundation::usize WRAP_OFFSET = LUDUS_TERRAIN_LAYER_TILE_TEXELS - LUDUS_TERRAIN_LAYER_GUTTER_TEXELS;
    for (foundation::usize row = 0; row < LUDUS_TERRAIN_LAYER_SLOT_TEXELS; ++row)
    {
        const foundation::usize tileRow = (row + WRAP_OFFSET) % LUDUS_TERRAIN_LAYER_TILE_TEXELS;
        for (foundation::usize column = 0; column < LUDUS_TERRAIN_LAYER_SLOT_TEXELS; ++column)
        {
            const foundation::usize tileColumn = (column + WRAP_OFFSET) % LUDUS_TERRAIN_LAYER_TILE_TEXELS;
            const foundation::usize source =
                (tileRow * LUDUS_TERRAIN_LAYER_TILE_TEXELS + tileColumn) * TERRAIN_LAYER_TEXEL_BYTES;
            const foundation::usize destination =
                ((slotRow + row) * TERRAIN_LAYER_ATLAS_WIDTH + slotColumn + column) * TERRAIN_LAYER_TEXEL_BYTES;
            for (foundation::usize channel = 0; channel < TERRAIN_LAYER_TEXEL_BYTES; ++channel)
            {
                outAtlas[destination + channel] = tile[source + channel];
            }
        }
    }
}

/// @brief Validate a complete control image and read its dimensions.
///
/// Checks the magic, the exact extent, every layer record, every palette reference and that each sample's weights
/// sum to TERRAIN_LAYER_WEIGHT_ONE without weighting an unused channel, so a shader never reads an absent layer.
/// @param texels Tightly packed RGBA8 rows of the whole image, borrowed for the call.
/// @param width Image width in texels.
/// @param height Image height in texels.
/// @param outDimensions Written only on success.
/// @return False for any malformed image.
[[nodiscard]] constexpr bool TryReadTerrainControl(foundation::BorrowedView<const foundation::uint8> texels,
                                                   foundation::uint32 width,
                                                   foundation::uint32 height,
                                                   TerrainLayerDimensions& outDimensions) noexcept
{
    constexpr foundation::uint32 BYTE_BITS = 8;
    constexpr foundation::usize HEADER_BYTES = LUDUS_TERRAIN_CONTROL_HEADER_TEXELS * TERRAIN_LAYER_TEXEL_BYTES;
    const foundation::uint8* bytesOrNull = texels.GetDataOrNull();
    if (bytesOrNull == nullptr || width < LUDUS_TERRAIN_CONTROL_MIN_WIDTH || texels.GetSize() < HEADER_BYTES)
    {
        return false;
    }
    for (foundation::usize index = 0; index < TERRAIN_CONTROL_MAGIC.GetSize(); ++index)
    {
        if (bytesOrNull[index] != TERRAIN_CONTROL_MAGIC[index])
        {
            return false;
        }
    }
    TerrainLayerDimensions dimensions;
    const foundation::StaticArray<foundation::uint32*, TERRAIN_CONTROL_WORD_COUNT> members{{&dimensions.CellsX,
                                                                                            &dimensions.CellsZ,
                                                                                            &dimensions.CellsPerPatch,
                                                                                            &dimensions.LayerCount,
                                                                                            &dimensions.MacroWidth,
                                                                                            &dimensions.MacroHeight}};
    for (foundation::usize index = 0; index < members.GetSize(); ++index)
    {
        const foundation::usize offset = TERRAIN_CONTROL_MAGIC.GetSize() + index * 2;
        *members[index] = bytesOrNull[offset] | static_cast<foundation::uint32>(bytesOrNull[offset + 1]) << BYTE_BITS;
    }
    if (AreTerrainLayerDimensionsValid(dimensions) == false || width != GetTerrainControlWidth(dimensions) ||
        height != GetTerrainControlHeight(dimensions) ||
        texels.GetSize() != foundation::usize{width} * height * TERRAIN_LAYER_TEXEL_BYTES)
    {
        return false;
    }
    const foundation::usize rowBytes = foundation::usize{width} * TERRAIN_LAYER_TEXEL_BYTES;
    for (foundation::usize layer = 0; layer < dimensions.LayerCount; ++layer)
    {
        const foundation::uint8* record = bytesOrNull + LUDUS_TERRAIN_CONTROL_LAYER_ROW * rowBytes +
                                          layer * LUDUS_TERRAIN_CONTROL_LAYER_TEXELS * TERRAIN_LAYER_TEXEL_BYTES;
        if ((record[0] == 0 && record[1] == 0) ||
            record[TERRAIN_LAYER_PROJECTION_CHANNEL] > LUDUS_TERRAIN_LAYER_PROJECTION_CLIFF)
        {
            return false;
        }
    }
    const foundation::uint32 patchesX = dimensions.CellsX / dimensions.CellsPerPatch;
    const foundation::uint32 patchSamples = dimensions.CellsPerPatch + 1;
    for (foundation::uint32 patch = 0; patch < GetTerrainPatchCount(dimensions); ++patch)
    {
        const foundation::uint8* palette =
            bytesOrNull + LUDUS_TERRAIN_CONTROL_PALETTE_ROW * rowBytes + patch * TERRAIN_LAYER_TEXEL_BYTES;
        for (foundation::usize channel = 0; channel < LUDUS_TERRAIN_LAYER_CHANNELS; ++channel)
        {
            if (palette[channel] > dimensions.LayerCount)
            {
                return false;
            }
        }
        for (foundation::uint32 sample = 0; sample < patchSamples * patchSamples; ++sample)
        {
            const foundation::usize row = LUDUS_TERRAIN_CONTROL_WEIGHT_ROW +
                                          foundation::usize{patch / patchesX} * patchSamples + sample / patchSamples;
            const foundation::usize column = foundation::usize{patch % patchesX} * patchSamples + sample % patchSamples;
            const foundation::uint8* weights = bytesOrNull + row * rowBytes + column * TERRAIN_LAYER_TEXEL_BYTES;
            foundation::uint32 total = 0;
            for (foundation::usize channel = 0; channel < LUDUS_TERRAIN_LAYER_CHANNELS; ++channel)
            {
                if (palette[channel] == 0 && weights[channel] != 0)
                {
                    return false;
                }
                total += weights[channel];
            }
            if (total != TERRAIN_LAYER_WEIGHT_ONE)
            {
                return false;
            }
        }
    }
    outDimensions = dimensions;
    return true;
}
} // namespace ludus::content::scene_format
