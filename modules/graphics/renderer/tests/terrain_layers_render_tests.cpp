// Layered terrain pixels against a double-precision oracle. The oracle filters each repeating tile from its own box
// chain, without atlas slots or gutters, so a slot, gutter or repeat-edge mistake in the renderer shows as a
// difference. The base-colour, normal and roughness debug views make each blended term directly readable.

#include "internal/readback.h"
#include "renderer_clustered_authored_debug.h"
#include "renderer_clustered_authored_debug_shadow.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_output.h"
#include "renderer_shadow.h"

#include <ludus/content/scene_format/terrain_layers.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/texture_mip_chain.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <cmath>
#include <cstdlib>

#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

namespace
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace threading = ludus::foundation::threading;
namespace timing = ludus::foundation::time;
namespace format = ludus::content::scene_format;
using Status = rhi::RasterStatus;

constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr usize CHANNELS = 4;
constexpr usize IMAGE_BYTES = usize{WIDTH} * HEIGHT * CHANNELS;
constexpr usize RGB = 3;
constexpr uint32 TILE = LUDUS_TERRAIN_LAYER_TILE_TEXELS;
constexpr usize TILE_BYTES = usize{TILE} * TILE * CHANNELS;
constexpr usize LEVELS = LUDUS_TERRAIN_LAYER_MAX_LEVEL + 1;
constexpr float64 BYTE = 255.0;
constexpr float64 TWO_PI = 2 * math::kPi;
constexpr float64 PROJECTION_CUTOFF = 0.01;
/// Display codes: 8-bit sources and weights, fixed-point filter fractions and the 8-bit output.
constexpr int32 CODE_TOLERANCE = 3;
/// The normal view inverts PBR Neutral's steep highlights, which amplifies the same errors: the UHD 620 stays within
/// CODE_TOLERANCE, and llvmpipe's coarser filter fractions reach six codes.
constexpr int32 NORMAL_CODE_TOLERANCE = 6;
constexpr uint32 LAYERS = 4;
constexpr uint64 TIMEOUT_NANOSECONDS = 30 * timing::NANOSECONDS_PER_SECOND;
constexpr format::TerrainLayerDimensions DIMENSIONS
{
    .CellsX = 8,
    .CellsZ = 4,
    .CellsPerPatch = 4,
    .LayerCount = LAYERS,
    .MacroWidth = 8,
    .MacroHeight = 4,
};
constexpr uint32 PATCHES_X = DIMENSIONS.CellsX / DIMENSIONS.CellsPerPatch;
constexpr uint32 SAMPLES_PER_PATCH = DIMENSIONS.CellsPerPatch + 1;

[[nodiscard]] math::Vector3d Normalized(math::Vector3d value)
{
    return value * (1 / math::Sqrt(math::LengthSquared(value)));
}

[[nodiscard]] float64 DecodeSrgb(float64 value)
{
    return value <= 0.04045 ? value / 12.92 : math::Pow((value + 0.055) / 1.055, 2.4);
}

[[nodiscard]] float64 EncodeSrgb(float64 value)
{
    return value <= 0.0031308 ? value * 12.92 : 1.055 * math::Pow(value, 1 / 2.4) - 0.055;
}

[[nodiscard]] uint8 Quantize(float64 value)
{
    return static_cast<uint8>(math::Floor(math::Clamp(value, 0.0, 1.0) * BYTE + 0.5));
}

/// Decoded texel: linear colour, encoded normal XY, roughness and metallic.
struct Texel final
{
    float64 Values[7]{};
};
constexpr usize TEXEL_VALUES = 7;
constexpr usize NORMAL_X = 3;
constexpr usize ROUGHNESS = 5;
constexpr usize METALLIC = 6;

struct Tile final
{
    Array<uint8> Color;
    Array<uint8> Surface;
    /// Level zero through LUDUS_TERRAIN_LAYER_MAX_LEVEL, and the one-texel mean last.
    Array<Texel> Levels[LEVELS];
    Texel Mean;
    float64 RepeatMetres = 1;
    float64 NormalScale = 1;
    bool IsCliff = false;
};

/// A smooth periodic tile, asymmetric in U, V and between channels, so a swapped, mirrored or shifted read differs.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): seed, repeat, then normal strength, and cliff before neutral.
[[nodiscard]] Tile MakeTile(uint32 seed, float64 repeatMetres, float64 normalScale, bool isCliff, bool isNeutral)
{
    Tile tile;
    tile.RepeatMetres = repeatMetres;
    tile.NormalScale = normalScale;
    tile.IsCliff = isCliff;
    REQUIRE(tile.Color.TryResize(TILE_BYTES) == true);
    REQUIRE(tile.Surface.TryResize(TILE_BYTES) == true);
    for (Array<Texel>& level : tile.Levels)
    {
        const usize side = TILE >> static_cast<usize>(&level - tile.Levels);
        REQUIRE(level.TryResize(side * side) == true);
    }
    const float64 phase = 0.9 * seed;
    for (usize row = 0; row < TILE; ++row)
    {
        for (usize column = 0; column < TILE; ++column)
        {
            const float64 u = TWO_PI * (static_cast<float64>(column) + 0.5) / TILE;
            const float64 v = TWO_PI * (static_cast<float64>(row) + 0.5) / TILE;
            const usize index = row * TILE + column;
            uint8* color = tile.Color.GetData() + index * CHANNELS;
            uint8* surface = tile.Surface.GetData() + index * CHANNELS;
            const float64 waves[RGB]{math::Cos(u + phase), math::Sin(v + 2 * u - phase), math::Cos(2 * v + phase)};
            for (usize channel = 0; channel < RGB; ++channel)
            {
                color[channel] = Quantize(0.62 + 0.25 * waves[channel]);
            }
            color[RGB] = 255;
            surface[0] = isNeutral == true ? 128 : Quantize(0.5 + 0.22 * math::Sin(u + phase));
            surface[1] = isNeutral == true ? 128 : Quantize(0.5 + 0.18 * math::Cos(v + u + phase));
            surface[2] = Quantize(0.55 + 0.3 * math::Sin(v - phase));
            surface[3] = Quantize(0.2 + 0.2 * math::Cos(u + v));
            Texel& texel = tile.Levels[0][index];
            for (usize channel = 0; channel < RGB; ++channel)
            {
                texel.Values[channel] = DecodeSrgb(color[channel] / BYTE);
            }
            for (usize channel = 0; channel < CHANNELS; ++channel)
            {
                texel.Values[RGB + channel] = surface[channel] / BYTE;
            }
        }
    }
    for (usize level = 1; level < LEVELS; ++level)
    {
        const usize side = TILE >> level;
        for (usize index = 0; index < side * side; ++index)
        {
            const usize parent = (index / side * 2 * side + index % side) * 2;
            const Array<Texel>& source = tile.Levels[level - 1];
            for (usize value = 0; value < TEXEL_VALUES; ++value)
            {
                tile.Levels[level][index].Values[value] =
                    (source[parent].Values[value] + source[parent + 1].Values[value] +
                     source[parent + 2 * side].Values[value] + source[parent + 2 * side + 1].Values[value]) /
                    4;
            }
        }
    }
    const Array<Texel>& last = tile.Levels[LEVELS - 1];
    for (usize index = 0; index < last.GetSize(); ++index)
    {
        for (usize value = 0; value < TEXEL_VALUES; ++value)
        {
            tile.Mean.Values[value] += last[index].Values[value] / static_cast<float64>(last.GetSize());
        }
    }
    return tile;
}

/// Bilinear read of one level of the endlessly repeated tile.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the level, then U and V.
[[nodiscard]] Texel ReadLevel(const Tile& tile, usize level, float64 u, float64 v)
{
    const int64 side = TILE >> level;
    const float64 column = u * static_cast<float64>(side) - 0.5;
    const float64 row = v * static_cast<float64>(side) - 0.5;
    const float64 fractionU = column - math::Floor(column);
    const float64 fractionV = row - math::Floor(row);
    Texel result;
    for (int64 corner = 0; corner < 4; ++corner)
    {
        const int64 x = ((static_cast<int64>(math::Floor(column)) + corner % 2) % side + side) % side;
        const int64 y = ((static_cast<int64>(math::Floor(row)) + corner / 2) % side + side) % side;
        const float64 weight =
            (corner % 2 == 0 ? 1 - fractionU : fractionU) * (corner / 2 == 0 ? 1 - fractionV : fractionV);
        for (usize value = 0; value < TEXEL_VALUES; ++value)
        {
            result.Values[value] += tile.Levels[level][static_cast<usize>(y * side + x)].Values[value] * weight;
        }
    }
    return result;
}

/// A viewed rectangle: Right and Up span the image and their cross product faces the camera.
struct Face final
{
    math::Vector3d Right{1, 0, 0};
    math::Vector3d Up{0, 0, -1};
    /// Shading normal; may lean away from the face to blend projections. A debug view cannot show every normal within
    /// about 15 degrees of an axis (see ShowDebugColor), so the default leans further.
    math::Vector3d Normal{0.36, 0.8, -0.48};
    math::Vector3d Center{};
    float64 HalfWidth = 2;
    /// Metres that a pixel covers along Up, relative to Right. A grazing view stretches the footprint this way.
    float64 Stretch = 1;
    bool IsUvMirrored = false;
};

/// Everything one capture and its oracle share.
struct Terrain final
{
    Tile Tiles[LAYERS];
    Array<uint8> Control;
    math::Vector3d OriginWorld{};
    /// Fixed level, or -1 to select it from the footprint.
    float32 Lod = 0;
};

[[nodiscard]] usize GetControlOffset(uint32 column, uint32 row)
{
    return (usize{row} * format::GetTerrainControlWidth(DIMENSIONS) + column) * format::TERRAIN_LAYER_TEXEL_BYTES;
}

[[nodiscard]] uint32 GetLayer(const Terrain& terrain, uint32 patch, usize channel)
{
    return terrain.Control[GetControlOffset(patch, LUDUS_TERRAIN_CONTROL_PALETTE_ROW) + channel];
}

/// Weight of a layer at a grid sample: smooth, and shared by both patches of an edge.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the layer, then column and row.
[[nodiscard]] uint32 GetWantedWeight(uint32 layer, uint32 column, uint32 row)
{
    const uint32 first = 30 + 20 * column + 9 * row;
    const uint32 second = (format::TERRAIN_LAYER_WEIGHT_ONE - first) / 3;
    switch (layer)
    {
        case 0:
            return first;
        case 1:
            return second;
        case 2:
            return format::TERRAIN_LAYER_WEIGHT_ONE - first - second - second / 2;
        default:
            return second / 2;
    }
}

/// Builds the control image. A patch may store its layers in its own channel order.
void BuildControl(Terrain& inoutTerrain, const uint8 (&palettes)[PATCHES_X][LUDUS_TERRAIN_LAYER_CHANNELS])
{
    Array<uint8>& control = inoutTerrain.Control;
    control.Clear();
    REQUIRE(control.TryResize(GetControlOffset(0, format::GetTerrainControlHeight(DIMENSIONS))) == true);
    StaticArray<uint8, LUDUS_TERRAIN_CONTROL_HEADER_TEXELS * format::TERRAIN_LAYER_TEXEL_BYTES> header{};
    format::WriteTerrainControlHeader(DIMENSIONS, header);
    for (usize index = 0; index < header.GetSize(); ++index)
    {
        control[index] = header[index];
    }
    uint8* records = control.GetData() + GetControlOffset(0, LUDUS_TERRAIN_CONTROL_LAYER_ROW);
    for (uint32 layer = 0; layer < LAYERS; ++layer)
    {
        const Tile& tile = inoutTerrain.Tiles[layer];
        format::TerrainLayerRecord record;
        record.RepeatSteps = static_cast<uint16>(tile.RepeatMetres * LUDUS_TERRAIN_LAYER_REPEAT_STEPS_PER_METRE);
        record.NormalScaleSteps = static_cast<uint8>(tile.NormalScale * LUDUS_TERRAIN_LAYER_NORMAL_SCALE_STEPS);
        record.Projection =
            tile.IsCliff == true ? LUDUS_TERRAIN_LAYER_PROJECTION_CLIFF : LUDUS_TERRAIN_LAYER_PROJECTION_PLANAR;
        for (usize channel = 0; channel < RGB; ++channel)
        {
            record.MeanColorSrgb[channel] = Quantize(EncodeSrgb(tile.Mean.Values[channel]));
        }
        record.MeanRoughness = Quantize(tile.Mean.Values[ROUGHNESS]);
        record.MeanMetallic = Quantize(tile.Mean.Values[METALLIC]);
        format::WriteTerrainLayerRecord(record, layer, records);
    }
    const uint8 bed[CHANNELS]{90, 140, 200, 77};
    for (usize channel = 0; channel < CHANNELS; ++channel)
    {
        control[GetControlOffset(LUDUS_TERRAIN_CONTROL_BED_TEXEL, LUDUS_TERRAIN_CONTROL_LAYER_ROW) + channel] =
            bed[channel];
    }
    for (uint32 patch = 0; patch < PATCHES_X; ++patch)
    {
        for (usize channel = 0; channel < LUDUS_TERRAIN_LAYER_CHANNELS; ++channel)
        {
            control[GetControlOffset(patch, LUDUS_TERRAIN_CONTROL_PALETTE_ROW) + channel] = palettes[patch][channel];
        }
        for (uint32 row = 0; row < SAMPLES_PER_PATCH; ++row)
        {
            for (uint32 column = 0; column < SAMPLES_PER_PATCH; ++column)
            {
                const usize offset =
                    GetControlOffset(patch * SAMPLES_PER_PATCH + column, LUDUS_TERRAIN_CONTROL_WEIGHT_ROW + row);
                for (usize channel = 0; channel < LUDUS_TERRAIN_LAYER_CHANNELS; ++channel)
                {
                    control[offset + channel] = static_cast<uint8>(
                        GetWantedWeight(palettes[patch][channel] - 1U, patch * DIMENSIONS.CellsPerPatch + column, row));
                }
            }
        }
    }
    for (uint32 row = 0; row < DIMENSIONS.MacroHeight; ++row)
    {
        for (uint32 column = 0; column < DIMENSIONS.MacroWidth; ++column)
        {
            const usize offset = GetControlOffset(column, format::GetTerrainMacroRow(DIMENSIONS) + row);
            control[offset] = static_cast<uint8>(100 + 8 * column);
            control[offset + 1] = static_cast<uint8>(140 - 6 * row);
            control[offset + 2] = static_cast<uint8>(120 + 4 * row);
            // The last column falls to the bed colour.
            control[offset + 3] = column + 1 == DIMENSIONS.MacroWidth ? 0 : 255;
        }
    }
}

constexpr uint8 PALETTES[PATCHES_X][LUDUS_TERRAIN_LAYER_CHANNELS]{{1, 2, 3, 4}, {3, 1, 4, 2}};

[[nodiscard]] Terrain MakeTerrain(bool isNeutral = false)
{
    Terrain terrain;
    terrain.Tiles[0] = MakeTile(1, 1, 1, false, isNeutral);
    terrain.Tiles[1] = MakeTile(2, 0.75, 0.5, true, isNeutral);
    terrain.Tiles[2] = MakeTile(3, 2, 1.5, false, isNeutral);
    terrain.Tiles[3] = MakeTile(4, 1.5, 1, true, isNeutral);
    BuildControl(terrain, PALETTES);
    return terrain;
}

/// Oracle surface at one point.
struct Expected final
{
    math::Vector3d Color{};
    math::Vector3d Normal{};
    float64 Roughness = 0;
};

// NOLINTBEGIN(bugprone-easily-swappable-parameters): X before Y for the position, origin and size of a region.
[[nodiscard]] float64 ReadBilinear(const Terrain& terrain,
                                   float64 column,
                                   float64 row,
                                   uint32 originColumn,
                                   uint32 originRow,
                                   uint32 width,
                                   uint32 height,
                                   usize channel)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const float64 x = math::Clamp(column - 0.5, 0.0, static_cast<float64>(width - 1));
    const float64 y = math::Clamp(row - 0.5, 0.0, static_cast<float64>(height - 1));
    const uint32 left = math::Min(static_cast<uint32>(x), width - 1);
    const uint32 top = math::Min(static_cast<uint32>(y), height - 1);
    const uint32 right = math::Min(left + 1, width - 1);
    const uint32 bottom = math::Min(top + 1, height - 1);
    const auto read = [&](uint32 texelColumn, uint32 texelRow) {
        return terrain.Control[GetControlOffset(originColumn + texelColumn, originRow + texelRow) + channel] / BYTE;
    };
    const float64 fractionX = x - left;
    const float64 fractionY = y - top;
    return (read(left, top) * (1 - fractionX) + read(right, top) * fractionX) * (1 - fractionY) +
           (read(left, bottom) * (1 - fractionX) + read(right, bottom) * fractionX) * fractionY;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): the surface point, its normal and UVs, then the pixel footprint.
[[nodiscard]] Expected Evaluate(const Terrain& terrain,
                                const math::Vector3d& position,
                                const math::Vector3d& normal,
                                float64 u,
                                float64 v,
                                float64 metresPerPixel)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const float64 gridX = u * DIMENSIONS.CellsX;
    const float64 gridZ = v * DIMENSIONS.CellsZ;
    const uint32 patch = math::Min(static_cast<uint32>(gridX / DIMENSIONS.CellsPerPatch), PATCHES_X - 1);
    float64 axes[RGB]{math::Pow(normal.X, 4), math::Pow(normal.Y, 4), math::Pow(normal.Z, 4)};
    const float64 total = axes[0] + axes[1] + axes[2];
    float64 kept = 0;
    for (float64& axis : axes)
    {
        axis = math::Max(axis / total - PROJECTION_CUTOFF, 0.0);
        kept += axis;
    }
    const math::Vector3d anchored = position + terrain.OriginWorld;
    const float64 signs[RGB]{normal.X < 0 ? -1.0 : 1.0, normal.Y < 0 ? -1.0 : 1.0, normal.Z < 0 ? -1.0 : 1.0};
    const float64 planes[RGB][2]{{-signs[0] * anchored.Z, anchored.Y},
                                 {signs[1] * anchored.X, -anchored.Z},
                                 {signs[2] * anchored.X, anchored.Y}};
    Expected blended;
    for (usize channel = 0; channel < LUDUS_TERRAIN_LAYER_CHANNELS; ++channel)
    {
        const Tile& tile = terrain.Tiles[GetLayer(terrain, patch, channel) - 1];
        const float64 weight = ReadBilinear(terrain,
                                            gridX - patch * DIMENSIONS.CellsPerPatch + 0.5,
                                            gridZ + 0.5,
                                            patch * SAMPLES_PER_PATCH,
                                            LUDUS_TERRAIN_CONTROL_WEIGHT_ROW,
                                            SAMPLES_PER_PATCH,
                                            SAMPLES_PER_PATCH,
                                            channel);
        const float64 level =
            terrain.Lod >= 0 ? static_cast<float64>(terrain.Lod) : std::log2(metresPerPixel * TILE / tile.RepeatMetres);
        const float64 readLevel = math::Clamp(level, 0.0, static_cast<float64>(LEVELS - 1));
        const float64 fade = math::Clamp((level - (LEVELS - 1)) / LUDUS_TERRAIN_LAYER_FADE_LEVELS, 0.0, 1.0);
        const usize fine = static_cast<usize>(readLevel);
        const usize coarse = math::Min(fine + 1, LEVELS - 1);
        for (usize axis = 0; axis < RGB; ++axis)
        {
            const float64 share = tile.IsCliff == true ? axes[axis] / kept : (axis == 1 ? 1.0 : 0.0);
            if (share <= 0)
            {
                continue;
            }
            const float64 tileU = planes[axis][0] / tile.RepeatMetres;
            const float64 tileV = planes[axis][1] / tile.RepeatMetres;
            const Texel first = ReadLevel(tile, fine, tileU, tileV);
            const Texel second = ReadLevel(tile, coarse, tileU, tileV);
            Texel texel;
            for (usize value = 0; value < TEXEL_VALUES; ++value)
            {
                const float64 filtered = first.Values[value] + (second.Values[value] - first.Values[value]) *
                                                                   (readLevel - static_cast<float64>(fine));
                texel.Values[value] = filtered + (tile.Mean.Values[value] - filtered) * fade;
            }
            const float64 x = (first.Values[NORMAL_X] + (second.Values[NORMAL_X] - first.Values[NORMAL_X]) *
                                                            (readLevel - static_cast<float64>(fine))) *
                                  2 -
                              1;
            const float64 y = (first.Values[NORMAL_X + 1] + (second.Values[NORMAL_X + 1] - first.Values[NORMAL_X + 1]) *
                                                                (readLevel - static_cast<float64>(fine))) *
                                  2 -
                              1;
            const math::Vector3d tangent =
                math::Vector3d{0, 0, fade} +
                Normalized(
                    {x * tile.NormalScale, y * tile.NormalScale, math::Sqrt(math::Max(0.0, 1 - x * x - y * y))}) *
                    (1 - fade);
            math::Vector3d world{};
            switch (axis)
            {
                case 0:
                    world = {normal.X * tangent.Z, normal.Y + tangent.Y, normal.Z - signs[0] * tangent.X};
                    break;
                case 1:
                    world = {normal.X + signs[1] * tangent.X, normal.Y * tangent.Z, normal.Z - tangent.Y};
                    break;
                default:
                    world = {normal.X + signs[2] * tangent.X, normal.Y + tangent.Y, normal.Z * tangent.Z};
                    break;
            }
            blended.Color =
                blended.Color + math::Vector3d{texel.Values[0], texel.Values[1], texel.Values[2]} * (weight * share);
            blended.Normal = blended.Normal + world * (weight * share);
            blended.Roughness += texel.Values[ROUGHNESS] * weight * share;
        }
    }
    float64 macro[CHANNELS]{};
    for (usize channel = 0; channel < CHANNELS; ++channel)
    {
        macro[channel] = ReadBilinear(terrain,
                                      u * DIMENSIONS.MacroWidth,
                                      v * DIMENSIONS.MacroHeight,
                                      0,
                                      format::GetTerrainMacroRow(DIMENSIONS),
                                      DIMENSIONS.MacroWidth,
                                      DIMENSIONS.MacroHeight,
                                      channel);
    }
    const uint8* bed =
        terrain.Control.GetData() + GetControlOffset(LUDUS_TERRAIN_CONTROL_BED_TEXEL, LUDUS_TERRAIN_CONTROL_LAYER_ROW);
    const float64 share = macro[RGB];
    const float64 tint = BYTE / LUDUS_TERRAIN_MACRO_NEUTRAL;
    Expected result;
    result.Color = {blended.Color.X * macro[0] * tint * share + DecodeSrgb(bed[0] / BYTE) * (1 - share),
                    blended.Color.Y * macro[1] * tint * share + DecodeSrgb(bed[1] / BYTE) * (1 - share),
                    blended.Color.Z * macro[2] * tint * share + DecodeSrgb(bed[2] / BYTE) * (1 - share)};
    result.Normal = Normalized(normal * (1 - share) + blended.Normal * share);
    result.Roughness = blended.Roughness * share + bed[RGB] / BYTE * (1 - share);
    return result;
}

[[nodiscard]] bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

[[nodiscard]] math::Vector3 ToFloat(const math::Vector3d& value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}

/// The display value of a debug colour. The shader inverts PBR Neutral, which cannot produce a bright saturated colour.
[[nodiscard]] math::Vector3d ShowDebugColor(const math::Vector3d& displaySrgb)
{
    constexpr float64 DISPLAY_LINEAR_LIMIT = 0.995;
    const math::Vector3 linear = ToFloat({math::Min(DecodeSrgb(displaySrgb.X), DISPLAY_LINEAR_LIMIT),
                                          math::Min(DecodeSrgb(displaySrgb.Y), DISPLAY_LINEAR_LIMIT),
                                          math::Min(DecodeSrgb(displaySrgb.Z), DISPLAY_LINEAR_LIMIT)});
    const math::Vector3 shown = rr::ApplyPbrNeutral(rr::InvertPbrNeutral(linear));
    return {EncodeSrgb(static_cast<float64>(shown.X)),
            EncodeSrgb(static_cast<float64>(shown.Y)),
            EncodeSrgb(static_cast<float64>(shown.Z))};
}

/// One device and renderer. Each capture draws one face of one terrain through a debug view.
class TerrainScene final
{
public:
    TerrainScene()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.RequiredProfile.Raster.MinBindings = rr::CLUSTERED_AUTHORED_BINDING_COUNT;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, mDevice, mSurface, &failure);
#if defined(LUDUS_TEST_METAL)
        if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("[capability-unavailable:portable-raster] No Metal adapter on this host");
        }
#endif
        REQUIRE(started == rhi::DeviceStatus::Ready);
        REQUIRE(mRenderer.Initialize(mDevice, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
                Status::Ready);
        REQUIRE(mRenderer.InitializeViews(shaders::renderer_composite::Vertex(),
                                          shaders::renderer_composite::Fragment()) == Status::Ready);
        REQUIRE(mRenderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                             shaders::renderer_output::Fragment(),
                                             shaders::renderer_shadow::Fragment()) == Status::Ready);
        REQUIRE(IsAccepted(mRenderer.PrewarmLitProgram(shaders::renderer_clustered_authored_debug::Vertex(),
                                                       shaders::renderer_clustered_authored_debug::Fragment(),
                                                       shaders::renderer_clustered_authored_debug_shadow::Fragment(),
                                                       mProgram)));
        wait(mProgram);
        REQUIRE(rhi::CreateTexture(mDevice, {WIDTH, HEIGHT, rhi::RasterFormat::Rgba16Float, true}, {}, mTarget) ==
                Status::Ready);
        rr::ViewMapping mapping;
        REQUIRE(rr::ResolveViewMapping({static_cast<float32>(WIDTH), static_cast<float32>(HEIGHT)},
                                       {0, 0, WIDTH, HEIGHT},
                                       WIDTH,
                                       HEIGHT,
                                       mapping) == Status::Ready);
        // Debug views undo this curve, so the captured bytes are the authored display values.
        rr::LightingOutput output;
        output.Curve = rr::ToneCurve::PbrNeutral;
        REQUIRE(IsAccepted(mRenderer.PrepareLightingPresentation(mTarget, mapping, output, mOutput)));
        wait(mOutput);
    }
    ~TerrainScene()
    {
        mRenderer.Reset();
        rhi::Shutdown();
    }
    TerrainScene(const TerrainScene&) = delete;
    TerrainScene& operator=(const TerrainScene&) = delete;

    void Upload(const Terrain& terrain)
    {
        const uint32 atlasHeight = format::GetTerrainAtlasHeight(LAYERS);
        Array<uint8> atlas;
        REQUIRE(atlas.TryResize(usize{format::TERRAIN_LAYER_ATLAS_WIDTH} * atlasHeight * CHANNELS) == true);
        for (usize map = 0; map < ATLASES; ++map)
        {
            for (uint32 layer = 0; layer < LAYERS; ++layer)
            {
                const Tile& tile = terrain.Tiles[layer];
                format::WriteTerrainLayerTile(map == 0 ? tile.Color.GetData() : tile.Surface.GetData(),
                                              layer,
                                              atlas.GetData());
            }
            createTexture(atlas,
                          LUDUS_TERRAIN_LAYER_ATLAS_WIDTH,
                          atlasHeight,
                          map == 0 ? rhi::RasterFormat::Rgba8Srgb : rhi::RasterFormat::Rgba8Unorm,
                          rr::CountRgba8MipLevels(LUDUS_TERRAIN_LAYER_ATLAS_WIDTH, atlasHeight),
                          mMaps[map]);
        }
        createTexture(terrain.Control,
                      format::GetTerrainControlWidth(DIMENSIONS),
                      format::GetTerrainControlHeight(DIMENSIONS),
                      rhi::RasterFormat::Rgba8Unorm,
                      1,
                      mMaps[ATLASES]);
    }

    [[nodiscard]] rr::LitMaterialDescription Describe(const Terrain& terrain, rr::MaterialDebugView view) const
    {
        rr::LitMaterialDescription material;
        material.AreAuthoredInputsEnabled = true;
        material.Surface.Texture = mMaps[0];
        material.Surface.Sampler.Filter = rhi::RasterFilter::Linear;
        material.Surface.Sampler.MipFilter = rhi::RasterMipFilter::Linear;
        material.Surface.Lod = terrain.Lod;
        material.SurfaceMap = mMaps[1];
        material.TerrainControlMap = mMaps[ATLASES];
        material.TerrainDimensions = DIMENSIONS;
        material.CliffOriginWorld = ToFloat(terrain.OriginWorld);
        material.Clusters = &mCluster;
        material.DebugView = view;
        return material;
    }

    [[nodiscard]] Status CreateMaterial(const rr::LitMaterialDescription& description)
    {
        rr::MaterialVersion material;
        rr::LightSelection selected;
        return mRenderer.CreateLitMaterial(mProgram, description, material, selected);
    }

    void Capture(const Terrain& terrain, const Face& face, rr::MaterialDebugView view, Array<uint8>& outImage)
    {
        constexpr usize VERTICES = 4;
        const float64 halfHeight = face.HalfWidth * face.Stretch * HEIGHT / WIDTH;
        StaticArray<math::Vector3, VERTICES> positions{};
        StaticArray<math::Vector3, VERTICES> normals{};
        StaticArray<math::Vector2, VERTICES> uvs{};
        for (usize vertex = 0; vertex < VERTICES; ++vertex)
        {
            const float64 u = vertex == 1 || vertex == 2 ? 1 : 0;
            const float64 v = vertex < 2 ? 1 : 0;
            positions[vertex] = ToFloat(face.Center + face.Right * ((u * 2 - 1) * face.HalfWidth) +
                                        face.Up * ((1 - v * 2) * halfHeight));
            normals[vertex] = ToFloat(face.Normal);
            uvs[vertex] = {static_cast<float32>(face.IsUvMirrored == true ? 1 - u : u), static_cast<float32>(v)};
        }
        const uint32 indices[]{0, 1, 2, 0, 2, 3};
        rr::MeshDescription geometry{positions.GetData(), VERTICES, indices, sizeof(indices) / sizeof(indices[0])};
        geometry.Normals = normals.GetData();
        geometry.Texcoords = uvs.GetData();
        rr::Mesh mesh;
        REQUIRE(mRenderer.CreateMesh(geometry, mesh) == Status::Ready);
        rr::MaterialVersion material;
        rr::LightSelection selected;
        REQUIRE(IsAccepted(mRenderer.CreateLitMaterial(mProgram, Describe(terrain, view), material, selected)));
        wait(material);
        rr::SceneItem item;
        item.Geometry = mesh;
        item.Surface = material;
        item.SourceId = 1;
        rr::Snapshot snapshot;
        REQUIRE(mRenderer.CreateSnapshot(&item, 1, snapshot) == Status::Ready);
        const math::Vector3 right = ToFloat(face.Right);
        const math::Vector3 up = ToFloat(face.Up);
        const math::Vector3 toEye = math::Cross(right, up);
        const math::Vector3 center = ToFloat(face.Center);
        const float32 scaleX = static_cast<float32>(1 / face.HalfWidth);
        const float32 scaleY = static_cast<float32>(1 / halfHeight);
        rr::ViewDescription view3;
        view3.WorldToClip = {{{right.X * scaleX, up.X * scaleY, toEye.X * -DEPTH_SCALE, 0},
                              {right.Y * scaleX, up.Y * scaleY, toEye.Y * -DEPTH_SCALE, 0},
                              {right.Z * scaleX, up.Z * scaleY, toEye.Z * -DEPTH_SCALE, 0},
                              {-math::Dot(right, center) * scaleX,
                               -math::Dot(up, center) * scaleY,
                               0.5F + math::Dot(toEye, center) * DEPTH_SCALE,
                               1}}};
        view3.OrthographicCamera = true;
        view3.CameraForward = -toEye;
        rr::PreparedView prepared;
        rr::ViewReport report;
        REQUIRE(IsAccepted(mRenderer.PrepareView(snapshot, view3, prepared, report)));
        wait(prepared);
        REQUIRE(rhi::BeginFrame(mDevice, mSurface) == rhi::DeviceStatus::Ready);
        rhi::RasterPassDescription pass;
        pass.Color = mTarget;
        REQUIRE(mRenderer.DrawView(prepared, pass) == Status::Ready);
        REQUIRE(mRenderer.DrawLightingPresentation(mOutput) == Status::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(mDevice, completion) == Status::Ready);
        REQUIRE(outImage.TryResize(IMAGE_BYTES) == true);
        REQUIRE(rhi::backend::ReadHeadlessPixels({outImage.GetData(), IMAGE_BYTES}) == true);
        REQUIRE(mRenderer.Release(prepared) == Status::Ready);
        REQUIRE(mRenderer.Release(snapshot) == Status::Ready);
        REQUIRE(mRenderer.Release(material) == Status::Ready);
        REQUIRE(mRenderer.Release(mesh) == Status::Ready);
    }

    /// Captures base colour, normal and roughness and compares every pixel with the oracle.
    void Check(const Terrain& terrain, const Face& face)
    {
        const float64 halfHeight = face.HalfWidth * face.Stretch * HEIGHT / WIDTH;
        const math::Vector3d normal = Normalized(face.Normal);
        for (const rr::MaterialDebugView view :
             {rr::MaterialDebugView::BaseColor, rr::MaterialDebugView::NormalWorld, rr::MaterialDebugView::Roughness})
        {
            Array<uint8> image;
            Capture(terrain, face, view, image);
            int32 largest = 0;
            usize lowest = BYTE_RANGE;
            usize highest = 0;
            for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
            {
                const float64 u = (static_cast<float64>(pixel % WIDTH) + 0.5) / WIDTH;
                const usize pixelRow = pixel / WIDTH;
                const float64 v = (static_cast<float64>(pixelRow) + 0.5) / HEIGHT;
                const math::Vector3d position =
                    face.Center + face.Right * ((u * 2 - 1) * face.HalfWidth) + face.Up * ((1 - v * 2) * halfHeight);
                const Expected expected = Evaluate(terrain,
                                                   position,
                                                   normal,
                                                   face.IsUvMirrored == true ? 1 - u : u,
                                                   v,
                                                   2 * face.HalfWidth * math::Max(face.Stretch, 1.0) / WIDTH);
                math::Vector3d display{expected.Roughness, expected.Roughness, expected.Roughness};
                if (view == rr::MaterialDebugView::BaseColor)
                {
                    display = {EncodeSrgb(expected.Color.X),
                               EncodeSrgb(expected.Color.Y),
                               EncodeSrgb(expected.Color.Z)};
                }
                else if (view == rr::MaterialDebugView::NormalWorld)
                {
                    display = math::Vector3d{0.5, 0.5, 0.5} + expected.Normal * 0.5;
                }
                display = ShowDebugColor(display);
                const float64 channels[RGB]{display.X, display.Y, display.Z};
                for (usize channel = 0; channel < RGB; ++channel)
                {
                    const uint8 actual = image[pixel * CHANNELS + channel];
                    largest = math::Max(largest, std::abs(int32{actual} - int32{Quantize(channels[channel])}));
                    lowest = math::Min(lowest, usize{actual});
                    highest = math::Max(highest, usize{actual});
                }
            }
            CAPTURE(static_cast<uint32>(view), terrain.Lod, face.HalfWidth);
            CHECK(largest <= (view == rr::MaterialDebugView::NormalWorld ? NORMAL_CODE_TOLERANCE : CODE_TOLERANCE));
            // Agreement is not vacuous: the image varies.
            CHECK(highest > lowest + CODE_TOLERANCE);
        }
    }

private:
    static constexpr usize ATLASES = 2;
    static constexpr usize BYTE_RANGE = 255;
    static constexpr float32 DEPTH_SCALE = 0.1F;

    template <typename Handle>
    void wait(const Handle& handle)
    {
        const uint64 start = timing::NowTicks();
        Status status = mRenderer.GetStatus(handle);
        while (status == Status::Pending && timing::NowTicks() - start < TIMEOUT_NANOSECONDS)
        {
            threading::YieldThread();
            status = mRenderer.GetStatus(handle);
        }
        REQUIRE(status == Status::Ready);
    }

    void createTexture(const Array<uint8>& bytes,
                       uint32 width,
                       uint32 height,
                       rhi::RasterFormat textureFormat,
                       uint32 levels,
                       rhi::TextureHandle& inoutTexture)
    {
        if (rhi::IsNull(inoutTexture) == false)
        {
            REQUIRE(rhi::Destroy(mDevice, inoutTexture) == Status::Ready);
        }
        rr::Rgba8MipChain chain;
        REQUIRE(rr::BuildRgba8MipChain(
                    {bytes.GetData(), bytes.GetSize(), usize{width} * CHANNELS, width, height, textureFormat},
                    levels,
                    chain) == Status::Ready);
        rhi::TextureDescription description{width, height, textureFormat};
        description.MipLevels = chain.LevelCount;
        Status status = rhi::CreateTexture(
            mDevice,
            description,
            {{chain.Bytes.GetData(), chain.Bytes.GetSize()}, 0, {chain.Mips.GetData(), chain.Mips.GetSize()}},
            inoutTexture);
        const uint64 start = timing::NowTicks();
        while (status == Status::Pending && timing::NowTicks() - start < TIMEOUT_NANOSECONDS)
        {
            threading::YieldThread();
            status = rhi::GetStatus(mDevice, inoutTexture);
        }
        REQUIRE(status == Status::Ready);
    }

    rhi::DeviceHandle mDevice{};
    rhi::SurfaceHandle mSurface{};
    rr::Renderer mRenderer;
    rr::MaterialProgram mProgram;
    rr::LightClusterDescription mCluster;
    rhi::TextureHandle mMaps[ATLASES + 1]{};
    rhi::TextureHandle mTarget{};
    rr::Presentation mOutput;
};

[[nodiscard]] int32 GetLargestDifference(const Array<uint8>& first, const Array<uint8>& second)
{
    REQUIRE(first.GetSize() == second.GetSize());
    int32 largest = 0;
    for (usize index = 0; index < first.GetSize(); ++index)
    {
        largest = math::Max(largest, std::abs(int32{first[index]} - int32{second[index]}));
    }
    return largest;
}
} // namespace

TEST_CASE("Layered terrain blends known mixes, macro tint and bed colour", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    Terrain terrain = MakeTerrain();
    scene.Upload(terrain);
    scene.Check(terrain, {});

    // The weights follow the mesh's own UVs; the tiles stay anchored to world metres.
    Face mirrored;
    mirrored.IsUvMirrored = true;
    scene.Check(terrain, mirrored);
}

TEST_CASE("Layered terrain keeps the surface normal under neutral tiles", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    const Terrain terrain = MakeTerrain(true);
    scene.Upload(terrain);
    Face face;
    face.Normal = Normalized({0.35, 0.8, -0.2});
    Array<uint8> image;
    scene.Capture(terrain, face, rr::MaterialDebugView::NormalWorld, image);
    const float64 normal[RGB]{face.Normal.X, face.Normal.Y, face.Normal.Z};
    int32 largest = 0;
    for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
    {
        for (usize channel = 0; channel < RGB; ++channel)
        {
            largest = math::Max(
                largest,
                std::abs(int32{image[pixel * CHANNELS + channel]} - int32{Quantize(normal[channel] * 0.5 + 0.5)}));
        }
    }
    // An 8-bit normal map stores zero as 128, a tilt of 0.2 degrees per axis.
    CHECK(largest <= 1);
}

TEST_CASE("Layered terrain projects cliffs on every signed axis", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    const Terrain terrain = MakeTerrain();
    scene.Upload(terrain);
    struct Axis final
    {
        const char* Name = "";
        math::Vector3d Right{};
        math::Vector3d Up{};
        math::Vector3d Normal{};
    };
    for (const Axis& axis : {Axis{"+X", {0, 0, -1}, {0, 1, 0}, {1, 0, 0}},
                             Axis{"-X", {0, 0, 1}, {0, 1, 0}, {-1, 0, 0}},
                             Axis{"+Y", {1, 0, 0}, {0, 0, -1}, {0, 1, 0}},
                             Axis{"-Y", {1, 0, 0}, {0, 0, 1}, {0, -1, 0}},
                             Axis{"+Z", {1, 0, 0}, {0, 1, 0}, {0, 0, 1}},
                             Axis{"-Z", {-1, 0, 0}, {0, 1, 0}, {0, 0, -1}}})
    {
        INFO(axis.Name);
        Face face;
        face.Right = axis.Right;
        face.Up = axis.Up;
        face.Center = {0.3, -0.2, 0.7};
        face.Normal = axis.Normal;
        scene.Check(terrain, face);
        // A leaning normal blends all three planes.
        face.Normal = Normalized(axis.Normal + axis.Right * 0.7 + axis.Up * 0.55);
        scene.Check(terrain, face);
    }
}

TEST_CASE("Layered terrain matches its tiles through every mip and the far mean", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    Terrain terrain = MakeTerrain();
    scene.Upload(terrain);
    for (uint32 level = 0; level < LEVELS; ++level)
    {
        terrain.Lod = static_cast<float32>(level);
        scene.Check(terrain, {});
    }
    // The footprint selects the level: from one texel per pixel, between levels and past the last filtered one.
    terrain.Lod = -1;
    constexpr float64 NEAREST_HALF_WIDTH = 0.25;
    constexpr usize DISTANCES = 10;
    constexpr float64 STEP = 2.7;
    float64 halfWidth = NEAREST_HALF_WIDTH;
    for (usize distance = 0; distance < DISTANCES; ++distance)
    {
        CAPTURE(halfWidth);
        Face face;
        face.HalfWidth = halfWidth;
        scene.Check(terrain, face);
        halfWidth *= STEP;
    }
}

TEST_CASE("Layered terrain is continuous where neighbours store a layer in other channels",
          "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    Terrain terrain = MakeTerrain();
    Face face;
    face.Normal = Normalized({0.4, 0.8, 0.3});
    for (const rr::MaterialDebugView view :
         {rr::MaterialDebugView::BaseColor, rr::MaterialDebugView::NormalWorld, rr::MaterialDebugView::Roughness})
    {
        CAPTURE(static_cast<uint32>(view));
        BuildControl(terrain, PALETTES);
        scene.Upload(terrain);
        Array<uint8> reordered;
        scene.Capture(terrain, face, view, reordered);
        BuildControl(terrain, {{1, 2, 3, 4}, {1, 2, 3, 4}});
        scene.Upload(terrain);
        Array<uint8> aligned;
        scene.Capture(terrain, face, view, aligned);
        CHECK(GetLargestDifference(reordered, aligned) <= 1);
    }
}

TEST_CASE("Layered terrain keeps its texture through an origin rebase", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    Terrain terrain = MakeTerrain();
    scene.Upload(terrain);
    Face face;
    face.Normal = Normalized({0.5, 0.7, 0.4});
    Array<uint8> before;
    scene.Capture(terrain, face, rr::MaterialDebugView::BaseColor, before);

    // The same ground after the World origin moves by the offset the material now carries.
    const math::Vector3d offset{17.25, -3.5, 40.75};
    terrain.OriginWorld = offset;
    Face moved = face;
    moved.Center = face.Center - offset;
    Array<uint8> after;
    scene.Capture(terrain, moved, rr::MaterialDebugView::BaseColor, after);
    CHECK(GetLargestDifference(before, after) <= 1);

    // Without the offset the ground swims.
    terrain.OriginWorld = {};
    scene.Capture(terrain, moved, rr::MaterialDebugView::BaseColor, after);
    CHECK(GetLargestDifference(before, after) > CODE_TOLERANCE);
}

TEST_CASE("Layered terrain keeps a broad colour feature from close to distant and grazing views",
          "[renderer][gpu][terrain-layers]")
{
    // The baseline of the near-to-far check: a macro tint over high-contrast tiles. Two materials share the ground, a
    // darker reddish band crosses the patch edge, and the tiles average to grey. Each view shows the whole terrain, so
    // only the tiles' size on screen changes. The band and its surroundings must keep one scene-linear colour.
    TerrainScene scene;
    Terrain terrain;
    terrain.Tiles[0] = MakeTile(1, 1, 1, false, true);
    terrain.Tiles[1] = MakeTile(2, 1.5, 1, false, true);
    terrain.Tiles[2] = MakeTile(3, 1, 1, false, true);
    terrain.Tiles[3] = MakeTile(4, 1, 1, false, true);
    constexpr usize CHECK_TEXELS = 16;
    for (Tile& tile : terrain.Tiles)
    {
        for (usize texel = 0; texel < TILE_BYTES / CHANNELS; ++texel)
        {
            const bool isLight = ((texel % TILE / CHECK_TEXELS + texel / TILE / CHECK_TEXELS) & 1) == 0;
            for (usize channel = 0; channel < RGB; ++channel)
            {
                tile.Color[texel * CHANNELS + channel] = isLight == true ? 230 : 25;
            }
        }
        const float64 mean = (DecodeSrgb(230 / BYTE) + DecodeSrgb(25 / BYTE)) / 2;
        tile.Mean.Values[0] = mean;
        tile.Mean.Values[1] = mean;
        tile.Mean.Values[2] = mean;
    }
    BuildControl(terrain, PALETTES);
    // Macro texels 3 and 4 meet at the patch edge.
    constexpr uint8 GROUND_TINT[CHANNELS]{110, 128, 90, 255};
    constexpr uint8 BAND_TINT[CHANNELS]{120, 64, 48, 255};
    for (uint32 row = 0; row < DIMENSIONS.MacroHeight; ++row)
    {
        for (uint32 column = 0; column < DIMENSIONS.MacroWidth; ++column)
        {
            const bool isBand = column >= 2 && column <= 5;
            for (usize channel = 0; channel < CHANNELS; ++channel)
            {
                terrain.Control[GetControlOffset(column, format::GetTerrainMacroRow(DIMENSIONS) + row) + channel] =
                    isBand == true ? BAND_TINT[channel] : GROUND_TINT[channel];
            }
        }
    }
    scene.Upload(terrain);

    // Mean scene-linear colour of the pixels between two horizontal terrain coordinates.
    const auto measure = [&](const Array<uint8>& image, float64 begin, float64 end) {
        math::Vector3d sum{};
        float64 count = 0;
        for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
        {
            const float64 u = (static_cast<float64>(pixel % WIDTH) + 0.5) / WIDTH;
            if (u < begin || u >= end)
            {
                continue;
            }
            sum = sum + math::Vector3d{DecodeSrgb(image[pixel * CHANNELS] / BYTE),
                                       DecodeSrgb(image[pixel * CHANNELS + 1] / BYTE),
                                       DecodeSrgb(image[pixel * CHANNELS + 2] / BYTE)};
            count += 1;
        }
        return sum * (1 / count);
    };
    const float64 tileMean = (DecodeSrgb(230 / BYTE) + DecodeSrgb(25 / BYTE)) / 2;
    const auto expect = [&](const uint8(&tint)[CHANNELS]) {
        return math::Vector3d{static_cast<float64>(tint[0]),
                              static_cast<float64>(tint[1]),
                              static_cast<float64>(tint[2])} *
               (tileMean / LUDUS_TERRAIN_MACRO_NEUTRAL);
    };
    // Two percent of full scale: 8-bit output, checks cut by the view's edge and the four-texel tiles of level six.
    constexpr float64 COLOR_TOLERANCE = 0.02;
    constexpr float64 GRAZING_STRETCH = 12;
    for (const float64 stretch : {1.0, GRAZING_STRETCH})
    {
        for (const float64 halfWidth : {4.0, 16.0, 64.0, 256.0, 1024.0, 4096.0})
        {
            CAPTURE(stretch, halfWidth);
            Face face;
            face.HalfWidth = halfWidth;
            face.Stretch = stretch;
            Array<uint8> image;
            scene.Capture(terrain, face, rr::MaterialDebugView::BaseColor, image);
            // The band is flat between the centres of texels 2 and 5, across the patch edge at one half.
            for (const bool isBand : {true, false})
            {
                CAPTURE(isBand);
                const math::Vector3d actual = isBand == true ? measure(image, 0.32, 0.68) : measure(image, 0, 0.18);
                const math::Vector3d expected = isBand == true ? expect(BAND_TINT) : expect(GROUND_TINT);
                CHECK(math::Abs(actual.X - expected.X) <= COLOR_TOLERANCE);
                CHECK(math::Abs(actual.Y - expected.Y) <= COLOR_TOLERANCE);
                CHECK(math::Abs(actual.Z - expected.Z) <= COLOR_TOLERANCE);
            }
        }
    }
}

TEST_CASE("Layered terrain rejects incomplete or incompatible materials", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    const Terrain terrain = MakeTerrain();
    scene.Upload(terrain);
    const rr::LitMaterialDescription valid = scene.Describe(terrain, rr::MaterialDebugView::None);
    REQUIRE(IsAccepted(scene.CreateMaterial(valid)));

    rr::LitMaterialDescription material = valid;
    material.Surface.Texture = {};
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.SurfaceMap = material.TerrainControlMap;
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.TerrainDimensions.CellsZ *= 2;
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.TerrainDimensions = {};
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.Surface.Sampler.Filter = rhi::RasterFilter::Nearest;
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.CliffRepeatMetres = 1;
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.EmissionMap = material.SurfaceMap;
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.Surface.Alpha = rr::MaterialAlpha::Masked;
    CHECK(scene.CreateMaterial(material) == Status::Unsupported);
    material = valid;
    material.Scattering.Model = format::MaterialModel::Diffuse;
    CHECK(scene.CreateMaterial(material) == Status::Unsupported);
}
