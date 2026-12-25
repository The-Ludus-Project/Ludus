#include "terrain_layers_oracle.h"

#include <ludus/graphics/renderer/tone_mapping.hpp>

#include <cmath>

namespace ludus::graphics::renderer::testing::terrain_layers
{
namespace
{
constexpr float64 TWO_PI = 2 * math::kPi;
constexpr float64 PROJECTION_CUTOFF = 0.01;
constexpr uint32 SAMPLES_PER_PATCH = DIMENSIONS.CellsPerPatch + 1;
constexpr usize NORMAL_X = 3;
constexpr usize ROUGHNESS = 5;
constexpr usize METALLIC = 6;
/// Clip depth that one metre along the view covers.
constexpr float32 DEPTH_SCALE = 0.1F;

[[nodiscard]] float64 EncodeSrgb(float64 value)
{
    return value <= 0.0031308 ? value * 12.92 : 1.055 * math::Pow(value, 1 / 2.4) - 0.055;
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

/// The display value of a debug colour. The shader inverts PBR Neutral, which cannot produce a bright saturated colour.
[[nodiscard]] math::Vector3d ShowDebugColor(const math::Vector3d& displaySrgb)
{
    constexpr float64 DISPLAY_LINEAR_LIMIT = 0.995;
    const math::Vector3 linear = ToFloat({math::Min(DecodeSrgb(displaySrgb.X), DISPLAY_LINEAR_LIMIT),
                                          math::Min(DecodeSrgb(displaySrgb.Y), DISPLAY_LINEAR_LIMIT),
                                          math::Min(DecodeSrgb(displaySrgb.Z), DISPLAY_LINEAR_LIMIT)});
    const math::Vector3 shown = ApplyPbrNeutral(InvertPbrNeutral(linear));
    return {EncodeSrgb(static_cast<float64>(shown.X)),
            EncodeSrgb(static_cast<float64>(shown.Y)),
            EncodeSrgb(static_cast<float64>(shown.Z))};
}

[[nodiscard]] float64 GetHalfHeight(const Face& face)
{
    return face.HalfWidth * face.Stretch * HEIGHT / WIDTH;
}
} // namespace

math::Vector3d Normalized(math::Vector3d value)
{
    return value * (1 / math::Sqrt(math::LengthSquared(value)));
}

float64 DecodeSrgb(float64 value)
{
    return value <= 0.04045 ? value / 12.92 : math::Pow((value + 0.055) / 1.055, 2.4);
}

uint8 Quantize(float64 value)
{
    return static_cast<uint8>(math::Floor(math::Clamp(value, 0.0, 1.0) * BYTE + 0.5));
}

math::Vector3 ToFloat(const math::Vector3d& value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}

usize GetControlOffset(uint32 column, uint32 row)
{
    return (usize{row} * format::GetTerrainControlWidth(DIMENSIONS) + column) * format::TERRAIN_LAYER_TEXEL_BYTES;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): seed, repeat, then normal strength, and cliff before neutral.
bool TryMakeTile(uint32 seed, float64 repeatMetres, float64 normalScale, bool isCliff, bool isNeutral, Tile& outTile)
{
    Tile tile;
    tile.RepeatMetres = repeatMetres;
    tile.NormalScale = normalScale;
    tile.IsCliff = isCliff;
    if (tile.Color.TryResize(TILE_BYTES) == false || tile.Surface.TryResize(TILE_BYTES) == false)
    {
        return false;
    }
    for (Array<Texel>& level : tile.Levels)
    {
        const usize side = TILE >> static_cast<usize>(&level - tile.Levels);
        if (level.TryResize(side * side) == false)
        {
            return false;
        }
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
    outTile = Move(tile);
    return true;
}

bool TryBuildControl(Terrain& inoutTerrain, const uint8 (&palettes)[PATCHES_X][LUDUS_TERRAIN_LAYER_CHANNELS])
{
    Array<uint8>& control = inoutTerrain.Control;
    control.Clear();
    if (control.TryResize(GetControlOffset(0, format::GetTerrainControlHeight(DIMENSIONS))) == false)
    {
        return false;
    }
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
    return true;
}

bool TryMakeTerrain(bool isNeutral, Terrain& outTerrain)
{
    Terrain terrain;
    if (TryMakeTile(1, 1, 1, false, isNeutral, terrain.Tiles[0]) == false ||
        TryMakeTile(2, 0.75, 0.5, true, isNeutral, terrain.Tiles[1]) == false ||
        TryMakeTile(3, 2, 1.5, false, isNeutral, terrain.Tiles[2]) == false ||
        TryMakeTile(4, 1.5, 1, true, isNeutral, terrain.Tiles[3]) == false ||
        TryBuildControl(terrain, PALETTES) == false)
    {
        return false;
    }
    outTerrain = Move(terrain);
    return true;
}

bool TryBuildAtlas(const Terrain& terrain, usize atlas, Array<uint8>& outAtlas)
{
    if (outAtlas.TryResize(usize{format::TERRAIN_LAYER_ATLAS_WIDTH} * format::GetTerrainAtlasHeight(LAYERS) *
                           CHANNELS) == false)
    {
        return false;
    }
    for (uint32 layer = 0; layer < LAYERS; ++layer)
    {
        const Tile& tile = terrain.Tiles[layer];
        format::WriteTerrainLayerTile(atlas == 0 ? tile.Color.GetData() : tile.Surface.GetData(),
                                      layer,
                                      outAtlas.GetData());
    }
    return true;
}

FaceMesh MakeFaceMesh(const Face& face)
{
    const float64 halfHeight = GetHalfHeight(face);
    FaceMesh mesh;
    for (usize vertex = 0; vertex < FACE_VERTICES; ++vertex)
    {
        const float64 u = vertex == 1 || vertex == 2 ? 1 : 0;
        const float64 v = vertex < 2 ? 1 : 0;
        mesh.Positions[vertex] =
            ToFloat(face.Center + face.Right * ((u * 2 - 1) * face.HalfWidth) + face.Up * ((1 - v * 2) * halfHeight));
        mesh.Normals[vertex] = ToFloat(face.Normal);
        mesh.Uvs[vertex] = {static_cast<float32>(face.IsUvMirrored == true ? 1 - u : u), static_cast<float32>(v)};
    }
    mesh.Indices = {{0, 1, 2, 0, 2, 3}};
    return mesh;
}

ViewDescription MakeFaceView(const Face& face)
{
    const math::Vector3 right = ToFloat(face.Right);
    const math::Vector3 up = ToFloat(face.Up);
    const math::Vector3 toEye = math::Cross(right, up);
    const math::Vector3 center = ToFloat(face.Center);
    const float32 scaleX = static_cast<float32>(1 / face.HalfWidth);
    const float32 scaleY = static_cast<float32>(1 / GetHalfHeight(face));
    ViewDescription view;
    view.WorldToClip = {{{right.X * scaleX, up.X * scaleY, toEye.X * -DEPTH_SCALE, 0},
                         {right.Y * scaleX, up.Y * scaleY, toEye.Y * -DEPTH_SCALE, 0},
                         {right.Z * scaleX, up.Z * scaleY, toEye.Z * -DEPTH_SCALE, 0},
                         {-math::Dot(right, center) * scaleX,
                          -math::Dot(up, center) * scaleY,
                          0.5F + math::Dot(toEye, center) * DEPTH_SCALE,
                          1}}};
    view.OrthographicCamera = true;
    view.CameraForward = -toEye;
    return view;
}

LitMaterialDescription MakeMaterial(const Terrain& terrain,
                                    const rhi::TextureHandle (&maps)[ATLASES + 1],
                                    const LightClusterDescription& cluster,
                                    MaterialDebugView view)
{
    LitMaterialDescription material;
    material.AreAuthoredInputsEnabled = true;
    material.Surface.Texture = maps[0];
    material.Surface.Sampler.Filter = rhi::RasterFilter::Linear;
    material.Surface.Sampler.MipFilter = rhi::RasterMipFilter::Linear;
    material.Surface.Lod = terrain.Lod;
    material.SurfaceMap = maps[1];
    material.TerrainControlMap = maps[ATLASES];
    material.TerrainDimensions = DIMENSIONS;
    material.CliffOriginWorld = ToFloat(terrain.OriginWorld);
    material.Clusters = &cluster;
    material.DebugView = view;
    return material;
}

FaceComparison CompareFace(const Terrain& terrain, const Face& face, MaterialDebugView view, const Array<uint8>& image)
{
    LUDUS_ASSERT(image.GetSize() == IMAGE_BYTES);
    const float64 halfHeight = GetHalfHeight(face);
    const math::Vector3d normal = Normalized(face.Normal);
    FaceComparison comparison;
    uint8 lowest = format::TERRAIN_LAYER_WEIGHT_ONE;
    uint8 highest = 0;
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
        if (view == MaterialDebugView::BaseColor)
        {
            display = {EncodeSrgb(expected.Color.X), EncodeSrgb(expected.Color.Y), EncodeSrgb(expected.Color.Z)};
        }
        else if (view == MaterialDebugView::NormalWorld)
        {
            display = math::Vector3d{0.5, 0.5, 0.5} + expected.Normal * 0.5;
        }
        display = ShowDebugColor(display);
        const float64 channels[RGB]{display.X, display.Y, display.Z};
        for (usize channel = 0; channel < RGB; ++channel)
        {
            const uint8 actual = image[pixel * CHANNELS + channel];
            const int32 difference = int32{actual} - int32{Quantize(channels[channel])};
            comparison.Largest = math::Max(comparison.Largest, math::Max(difference, -difference));
            lowest = math::Min(lowest, actual);
            highest = math::Max(highest, actual);
        }
    }
    comparison.HasVariation = int32{highest} > int32{lowest} + CODE_TOLERANCE;
    return comparison;
}

int32 GetTolerance(MaterialDebugView view) noexcept
{
    return view == MaterialDebugView::NormalWorld ? NORMAL_CODE_TOLERANCE : CODE_TOLERANCE;
}
} // namespace ludus::graphics::renderer::testing::terrain_layers
