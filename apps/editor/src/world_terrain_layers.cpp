// Layer textures of World terrain. The built-in tiles are the editor's authored starting profile: coherent noise around
// each palette colour, not scanned materials. See docs/architecture/terrain.md ("Layered materials in World").

#include "internal/world_terrain_layers.h"

#include "internal/render_scene_limits.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_surface.h"

#include <ludus/content/scene_format/terrain_layers.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonArray>
#include <QStringList>

#include <cstring>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace terrain = content::terrain;
namespace math = foundation::math;
namespace format = content::scene_format;

static_assert(TERRAIN_LAYER_MATERIAL_COUNT <= LUDUS_TERRAIN_LAYER_MAX_COUNT);
static_assert(terrain::TERRAIN_PATCH_MATERIAL_CHANNELS == LUDUS_TERRAIN_LAYER_CHANNELS);
static_assert(terrain::TERRAIN_MATERIAL_WEIGHT_ONE == format::TERRAIN_LAYER_WEIGHT_ONE);

constexpr usize TEXEL_BYTES = format::TERRAIN_LAYER_TEXEL_BYTES;
constexpr uint32 TILE_TEXELS = LUDUS_TERRAIN_LAYER_TILE_TEXELS;
constexpr usize TILE_TEXEL_COUNT = usize{TILE_TEXELS} * TILE_TEXELS;
constexpr usize TILE_BYTES = TILE_TEXEL_COUNT * TEXEL_BYTES;
constexpr float32 BYTE_MAXIMUM = 255;
/// Byte offsets of a surface atlas texel.
constexpr usize NORMAL_X_CHANNEL = 0;
constexpr usize NORMAL_Y_CHANNEL = 1;
constexpr usize ROUGHNESS_CHANNEL = 2;
constexpr usize METALLIC_CHANNEL = 3;
constexpr usize ALPHA_CHANNEL = 3;

/// Tint strength of a new payload, as in the baked surface.
constexpr float64 STARTING_TINT_STRENGTH = 0.12;
/// Authored ranges. The control image stores the repeat and normal scale with more headroom than either needs.
constexpr float64 MIN_REPEAT_METRES = 0.25;
constexpr float64 MAX_REPEAT_METRES = 64;
constexpr float64 MAX_NORMAL_SCALE = 3;
constexpr float64 MAX_TINT_STRENGTH = 0.9;
constexpr float64 MIN_TINT_WAVELENGTH_METRES = 1;
constexpr float64 MAX_TINT_WAVELENGTH_METRES = 256;
/// Tint wavelength of a new payload: several tiles wide, so it breaks up their repetition.
constexpr float64 STARTING_TINT_WAVELENGTH_METRES = 12;
constexpr qsizetype MAX_TEXTURE_PATH_LENGTH = 128;
constexpr usize BYTES_PER_MEBIBYTE = usize{1024} * 1024;

constexpr QLatin1StringView PLANAR_PROJECTION("Planar");
constexpr QLatin1StringView CLIFF_PROJECTION("Cliff");

/// Starting values of one palette material and its built-in tile.
struct BuiltInLayer final
{
    const char* Name = "";
    float32 RepeatMetres = 1;
    bool IsCliff = false;
    /// Relative colour variation at the noise's extremes.
    float32 ColorVariation = 0;
    /// Height of the noise's extremes in tile texels, which sets the normal.
    float32 ReliefTexels = 0;
    float32 Roughness = 1;
    float32 RoughnessVariation = 0;
    /// Noise lattice cells across the tile at the first octave. The octaves double it, so the tile repeats.
    uint32 LatticeCells = 1;
};
constexpr StaticArray<BuiltInLayer, TERRAIN_LAYER_MATERIAL_COUNT> BUILT_IN_LAYERS{{
    {"Grass", 2, false, 0.45F, 5, 0.92F, 0.06F, 16},
    {"Dirt", 2, false, 0.35F, 6, 0.9F, 0.08F, 8},
    {"Rock", 4, true, 0.3F, 14, 0.8F, 0.15F, 4},
    {"Mud", 2, false, 0.2F, 4, 0.55F, 0.2F, 4},
    {"Snow", 4, false, 0.04F, 4, 0.7F, 0.1F, 4},
}};
constexpr uint32 TILE_NOISE_OCTAVES = 4;
/// Random domain of the built-in tiles, independent of the terrain's own noise.
constexpr uint32 TILE_RANDOM_DOMAIN = 3;

/// Base colour and surface maps of one tile, RGBA8 in atlas channel order, with their averages.
struct LayerTile final
{
    QByteArray Color;
    QByteArray Surface;
    math::Vector3 MeanColorLinear{};
    float32 MeanRoughness = 1;
};

/// Nearest whole step of a value that is not negative.
[[nodiscard]] uint32 RoundToStep(float32 value)
{
    return static_cast<uint32>(math::Floor(static_cast<float64>(value) + 0.5));
}

[[nodiscard]] uint8 EncodeUnorm(float32 value)
{
    return static_cast<uint8>(RoundToStep(math::Clamp(value, 0.0F, 1.0F) * BYTE_MAXIMUM));
}

[[nodiscard]] uint8 EncodeColor(float32 linear)
{
    return EncodeUnorm(math::EncodeSrgb(math::Clamp(linear, 0.0F, 1.0F)));
}

[[nodiscard]] float32 DecodeUnorm(uint8 value)
{
    return static_cast<float32>(value) / BYTE_MAXIMUM;
}

[[nodiscard]] uint8* GetTexel(QByteArray& inoutTile, usize texel)
{
    return reinterpret_cast<uint8*>(inoutTile.data()) + texel * TEXEL_BYTES;
}

/// Average the stored bytes, so a distant tile fades to what its texels hold after quantization.
void MeasureTile(LayerTile& inoutTile)
{
    math::Vector3d color{};
    float64 roughness = 0;
    for (usize texel = 0; texel < TILE_TEXEL_COUNT; ++texel)
    {
        const uint8* source = GetTexel(inoutTile.Color, texel);
        color = color + math::Vector3d{static_cast<float64>(math::DecodeSrgb(DecodeUnorm(source[0]))),
                                       static_cast<float64>(math::DecodeSrgb(DecodeUnorm(source[1]))),
                                       static_cast<float64>(math::DecodeSrgb(DecodeUnorm(source[2])))};
        roughness += static_cast<float64>(DecodeUnorm(GetTexel(inoutTile.Surface, texel)[ROUGHNESS_CHANNEL]));
    }
    constexpr float64 WEIGHT = 1.0 / static_cast<float64>(TILE_TEXEL_COUNT);
    inoutTile.MeanColorLinear = {static_cast<float32>(color.X * WEIGHT),
                                 static_cast<float32>(color.Y * WEIGHT),
                                 static_cast<float32>(color.Z * WEIGHT)};
    inoutTile.MeanRoughness = static_cast<float32>(roughness * WEIGHT);
}

/// Smoothly interpolated lattice values that repeat with the tile, in [-1, 1] and with a zero mean.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the noise stream, then the cells it repeats over.
[[nodiscard]] QList<float32> MakeTileNoise(math::RandomKey key, uint32 material, uint32 latticeCells)
{
    QList<float32> values(static_cast<qsizetype>(TILE_TEXEL_COUNT), 0.0F);
    float32 amplitude = 0.5F;
    uint32 cells = latticeCells;
    for (uint32 octave = 0; octave < TILE_NOISE_OCTAVES; ++octave)
    {
        QList<float32> lattice(static_cast<qsizetype>(cells) * cells);
        for (uint32 node = 0; node < cells * cells; ++node)
        {
            const math::RandomAddress address
            {
                .Scope = material,
                .Event = node,
                .Dimension = static_cast<uint16>(octave),
            };
            lattice[node] = math::SampleFloat01(key, address) * 2 - 1;
        }
        const float32 scale = static_cast<float32>(cells) / static_cast<float32>(TILE_TEXELS);
        for (usize texel = 0; texel < TILE_TEXEL_COUNT; ++texel)
        {
            const float32 x = (static_cast<float32>(texel % TILE_TEXELS) + 0.5F) * scale;
            const usize texelRow = texel / TILE_TEXELS;
            const float32 y = (static_cast<float32>(texelRow) + 0.5F) * scale;
            const uint32 x0 = static_cast<uint32>(x);
            const uint32 y0 = static_cast<uint32>(y);
            const uint32 x1 = (x0 + 1) % cells;
            const uint32 y1 = (y0 + 1) % cells;
            const float32 tx = math::SmoothStep01(x - static_cast<float32>(x0));
            const float32 ty = math::SmoothStep01(y - static_cast<float32>(y0));
            const float32 near = math::Lerp(lattice[y0 * cells + x0], lattice[y0 * cells + x1], tx);
            const float32 far = math::Lerp(lattice[y1 * cells + x0], lattice[y1 * cells + x1], tx);
            values[static_cast<qsizetype>(texel)] += amplitude * math::Lerp(near, far, ty);
        }
        amplitude *= 0.5F;
        cells *= 2;
    }
    float64 total = 0;
    for (const float32 value : values)
    {
        total += static_cast<float64>(value);
    }
    const float32 mean = static_cast<float32>(total / static_cast<float64>(TILE_TEXEL_COUNT));
    for (float32& value : values)
    {
        value -= mean;
    }
    return values;
}

[[nodiscard]] LayerTile MakeBuiltInTile(math::RandomKey key, uint32 layer)
{
    const BuiltInLayer& source = BUILT_IN_LAYERS[layer];
    const QList<float32> noise = MakeTileNoise(key, layer + 1, source.LatticeCells);
    const math::Vector3 paletteColor = GetTerrainPaletteColor(static_cast<uint16>(layer + 1));
    LayerTile tile;
    tile.Color.resize(static_cast<qsizetype>(TILE_BYTES));
    tile.Surface.resize(static_cast<qsizetype>(TILE_BYTES));
    const auto getNoise = [&noise](uint32 column, uint32 row) {
        return noise[static_cast<qsizetype>(usize{row % TILE_TEXELS} * TILE_TEXELS + column % TILE_TEXELS)];
    };
    for (uint32 row = 0; row < TILE_TEXELS; ++row)
    {
        for (uint32 column = 0; column < TILE_TEXELS; ++column)
        {
            const usize texel = usize{row} * TILE_TEXELS + column;
            const float32 value = getNoise(column, row);
            const math::Vector3 colorLinear = paletteColor * (1 + source.ColorVariation * value);
            uint8* color = GetTexel(tile.Color, texel);
            color[0] = EncodeColor(colorLinear.X);
            color[1] = EncodeColor(colorLinear.Y);
            color[2] = EncodeColor(colorLinear.Z);
            color[ALPHA_CHANNEL] = static_cast<uint8>(BYTE_MAXIMUM);
            const float32 slopeX = (getNoise(column + 1, row) - getNoise(column + TILE_TEXELS - 1, row)) * 0.5F;
            const float32 slopeY = (getNoise(column, row + 1) - getNoise(column, row + TILE_TEXELS - 1)) * 0.5F;
            math::Vector3 normalTangent{0, 0, 1};
            (void)math::TryNormalize(math::Vector3{-slopeX * source.ReliefTexels, -slopeY * source.ReliefTexels, 1},
                                     normalTangent);
            uint8* surface = GetTexel(tile.Surface, texel);
            surface[NORMAL_X_CHANNEL] = EncodeUnorm(normalTangent.X * 0.5F + 0.5F);
            surface[NORMAL_Y_CHANNEL] = EncodeUnorm(normalTangent.Y * 0.5F + 0.5F);
            // Hollows hold finer material and read rougher than the raised, worn parts.
            surface[ROUGHNESS_CHANNEL] = EncodeUnorm(source.Roughness - source.RoughnessVariation * value);
            surface[METALLIC_CHANNEL] = 0;
        }
    }
    MeasureTile(tile);
    return tile;
}

/// The built-in tiles, generated once per process. Function-local initialization is safe across load jobs.
[[nodiscard]] const QList<LayerTile>& GetBuiltInTiles()
{
    static const QList<LayerTile> tiles = [] {
        math::RandomKey key;
        LUDUS_REQUIRE(math::TryMakeRandomKey(0, TILE_RANDOM_DOMAIN, key) == math::MathStatus::Success);
        QList<LayerTile> result;
        for (uint32 layer = 0; layer < TERRAIN_LAYER_MATERIAL_COUNT; ++layer)
        {
            result.append(MakeBuiltInTile(key, layer));
        }
        return result;
    }();
    return tiles;
}

/// How an image channel is averaged while a texture is resampled to the tile size.
enum class TexelEncoding : uint8
{
    Srgb,
    Linear,
};

/// Area-average a square image into tile texels, bottom row first: V grows towards the top of the authored image, which
/// keeps a cliff texture upright and its green normal channel pointing up.
[[nodiscard]] QList<math::Vector3> ResampleTile(const QImage& image, TexelEncoding encoding)
{
    const QImage source = image.convertToFormat(QImage::Format_RGBA8888);
    const float32 scale = static_cast<float32>(source.width()) / static_cast<float32>(TILE_TEXELS);
    // Rows first, then columns.
    QList<math::Vector3> rows(static_cast<qsizetype>(source.height()) * TILE_TEXELS);
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a tile texel, then the image extent.
    const auto forEachOverlap = [scale](uint32 texel, int32 limit, auto&& visit) {
        const float32 first = static_cast<float32>(texel) * scale;
        const float32 last = first + scale;
        for (int32 index = static_cast<int32>(first); index < limit && static_cast<float32>(index) < last; ++index)
        {
            const float32 low = math::Max(first, static_cast<float32>(index));
            const float32 high = math::Min(last, static_cast<float32>(index + 1));
            visit(index, math::Max(high - low, 0.0F) / scale);
        }
    };
    StaticArray<float32, terrain::TERRAIN_MATERIAL_WEIGHT_ONE + 1> decoded;
    for (usize code = 0; code < decoded.GetSize(); ++code)
    {
        const float32 value = DecodeUnorm(static_cast<uint8>(code));
        decoded[code] = encoding == TexelEncoding::Srgb ? math::DecodeSrgb(value) : value;
    }
    for (int32 row = 0; row < source.height(); ++row)
    {
        const uint8* pixels = source.constScanLine(row);
        for (uint32 column = 0; column < TILE_TEXELS; ++column)
        {
            math::Vector3 total{};
            forEachOverlap(column, source.width(), [&](int32 index, float32 weight) {
                const uint8* texel = pixels + static_cast<usize>(index) * TEXEL_BYTES;
                total = total + math::Vector3{decoded[texel[0]], decoded[texel[1]], decoded[texel[2]]} * weight;
            });
            rows[static_cast<qsizetype>(row) * TILE_TEXELS + column] = total;
        }
    }
    QList<math::Vector3> result(static_cast<qsizetype>(TILE_TEXEL_COUNT));
    for (uint32 row = 0; row < TILE_TEXELS; ++row)
    {
        const qsizetype tileRow = static_cast<qsizetype>(TILE_TEXELS - 1 - row);
        forEachOverlap(row, source.height(), [&](int32 index, float32 weight) {
            for (uint32 column = 0; column < TILE_TEXELS; ++column)
            {
                math::Vector3& texel = result[tileRow * TILE_TEXELS + column];
                texel = texel + rows[static_cast<qsizetype>(index) * TILE_TEXELS + column] * weight;
            }
        });
    }
    return result;
}

[[nodiscard]] QString DescribePatches(const TerrainMaterialLayers& materials, uint16 materialId)
{
    constexpr qsizetype MAX_LISTED_PATCHES = 6;
    const uint32 columns = (materials.Grid.Columns - 1) / materials.Layout.CellsPerPatch;
    QStringList patches;
    qsizetype count = 0;
    for (qsizetype patch = 0; patch < materials.Palettes.size(); ++patch)
    {
        const terrain::TerrainPatchPalette& palette = materials.Palettes[patch];
        for (usize channel = 0; channel < palette.Count; ++channel)
        {
            if (palette.MaterialIds[channel] == materialId)
            {
                ++count;
                if (patches.size() < MAX_LISTED_PATCHES)
                {
                    patches.append(QStringLiteral("(%1,%2)").arg(patch % columns).arg(patch / columns));
                }
            }
        }
    }
    if (count == 0)
    {
        return QStringLiteral("not used by a patch yet");
    }
    const QString listed = patches.join(u' ');
    return count > patches.size()
               ? QStringLiteral("patches %1 and %2 more").arg(listed).arg(count - patches.size())
               : (count == 1 ? QStringLiteral("patch %1") : QStringLiteral("patches %1")).arg(listed);
}

/// Resolve one named map. An empty ID is the built-in tile's map, which leaves outImage null.
[[nodiscard]] bool FindMap(const QString& texturePath,
                           const QString& mapName,
                           uint32 layer,
                           const TerrainMaterialLayers& materials,
                           const QList<PreviewTexture>& textures,
                           QImage& outImage,
                           QString& outError)
{
    if (texturePath.isEmpty() == true)
    {
        return true;
    }
    const uint16 materialId = static_cast<uint16>(layer + 1);
    const QString owner = QStringLiteral("%1 (material %2, %3)")
                              .arg(QLatin1StringView(BUILT_IN_LAYERS[layer].Name))
                              .arg(materialId)
                              .arg(DescribePatches(materials, materialId));
    for (const PreviewTexture& texture : textures)
    {
        if (texture.Id != texturePath)
        {
            continue;
        }
        if (texture.Pixels.isNull() == true || texture.Pixels.width() != texture.Pixels.height())
        {
            outError = QStringLiteral("%1 needs a square %2 texture. “%3” is %4 × %5 pixels. Resize it, or clear the "
                                      "binding to use the built-in tile.")
                           .arg(owner, mapName, texturePath)
                           .arg(texture.Pixels.width())
                           .arg(texture.Pixels.height());
            return false;
        }
        outImage = texture.Pixels;
        return true;
    }
    outError =
        QStringLiteral("%1 has no readable %2 texture “%3”. Put a square PNG of at most %4 pixels per side and %5 "
                       "MiB at that path in the project, or clear the binding to use the built-in tile.")
            .arg(owner, mapName, texturePath)
            .arg(MAX_PREVIEW_TEXTURE_EXTENT)
            .arg(MAX_PREVIEW_TEXTURE_FILE_BYTES / BYTES_PER_MEBIBYTE);
    return false;
}

[[nodiscard]] bool MakeTile(const TerrainLayerBinding& binding,
                            uint32 layer,
                            const TerrainMaterialLayers& materials,
                            const QList<PreviewTexture>& textures,
                            LayerTile& outTile,
                            QString& outError)
{
    QImage color;
    QImage normal;
    QImage roughness;
    if (FindMap(binding.BaseColor, QStringLiteral("base colour"), layer, materials, textures, color, outError) ==
            false ||
        FindMap(binding.Normal, QStringLiteral("normal"), layer, materials, textures, normal, outError) == false ||
        FindMap(binding.Roughness, QStringLiteral("roughness"), layer, materials, textures, roughness, outError) ==
            false)
    {
        return false;
    }
    outTile = GetBuiltInTiles()[static_cast<qsizetype>(layer)];
    if (color.isNull() == true && normal.isNull() == true && roughness.isNull() == true)
    {
        return true;
    }
    if (color.isNull() == false)
    {
        const QList<math::Vector3> texels = ResampleTile(color, TexelEncoding::Srgb);
        for (usize texel = 0; texel < TILE_TEXEL_COUNT; ++texel)
        {
            const math::Vector3 value = texels[static_cast<qsizetype>(texel)];
            uint8* destination = GetTexel(outTile.Color, texel);
            destination[0] = EncodeColor(value.X);
            destination[1] = EncodeColor(value.Y);
            destination[2] = EncodeColor(value.Z);
        }
    }
    if (normal.isNull() == false)
    {
        const QList<math::Vector3> texels = ResampleTile(normal, TexelEncoding::Linear);
        for (usize texel = 0; texel < TILE_TEXEL_COUNT; ++texel)
        {
            const math::Vector3 value = texels[static_cast<qsizetype>(texel)];
            uint8* destination = GetTexel(outTile.Surface, texel);
            destination[NORMAL_X_CHANNEL] = EncodeUnorm(value.X);
            destination[NORMAL_Y_CHANNEL] = EncodeUnorm(value.Y);
        }
    }
    if (roughness.isNull() == false)
    {
        const QList<math::Vector3> texels = ResampleTile(roughness, TexelEncoding::Linear);
        for (usize texel = 0; texel < TILE_TEXEL_COUNT; ++texel)
        {
            GetTexel(outTile.Surface, texel)[ROUGHNESS_CHANNEL] = EncodeUnorm(texels[static_cast<qsizetype>(texel)].X);
        }
    }
    MeasureTile(outTile);
    return true;
}

[[nodiscard]] bool
ReadBounded(QJsonObject& inoutObject, QLatin1StringView key, float64 minimum, float64 maximum, float32& inoutValue)
{
    if (inoutObject.contains(key) == false)
    {
        return true;
    }
    const QJsonValue value = inoutObject.take(key);
    if (value.isDouble() == false || (value.toDouble() >= minimum && value.toDouble() <= maximum) == false)
    {
        return false;
    }
    inoutValue = static_cast<float32>(value.toDouble());
    return true;
}

[[nodiscard]] bool ReadTexturePath(QJsonObject& inoutObject, QLatin1StringView key, QString& outPath)
{
    if (inoutObject.contains(key) == false)
    {
        return true;
    }
    const QJsonValue value = inoutObject.take(key);
    outPath = value.toString();
    return value.isString() == true && outPath.size() <= MAX_TEXTURE_PATH_LENGTH;
}

[[nodiscard]] TerrainLayerSet MakeStartingLayers()
{
    TerrainLayerSet layers;
    for (usize layer = 0; layer < TERRAIN_LAYER_MATERIAL_COUNT; ++layer)
    {
        layers.Bindings[layer].RepeatMetres = BUILT_IN_LAYERS[layer].RepeatMetres;
        layers.Bindings[layer].IsCliff = BUILT_IN_LAYERS[layer].IsCliff;
    }
    return layers;
}

/// Read one authored binding over the material's starting values.
[[nodiscard]] bool ReadBinding(QJsonObject object, uint32& inoutSeen, TerrainLayerSet& inoutLayers, QString& outError)
{
    const int32 material = object.take("material"_L1).toInt();
    if (material < terrain_palette::GRASS || material > terrain_palette::SNOW || (inoutSeen >> material & 1U) != 0)
    {
        outError = QStringLiteral("In materialLayers give each layer its own material ID from %1 to %2.")
                       .arg(terrain_palette::GRASS)
                       .arg(terrain_palette::SNOW);
        return false;
    }
    inoutSeen |= 1U << material;
    const usize layer = static_cast<usize>(material - 1);
    const QString name{QLatin1StringView(BUILT_IN_LAYERS[layer].Name)};
    TerrainLayerBinding& binding = inoutLayers.Bindings[layer];
    if (ReadBounded(object, "repeatMetres"_L1, MIN_REPEAT_METRES, MAX_REPEAT_METRES, binding.RepeatMetres) == false ||
        ReadBounded(object, "normalScale"_L1, 0, MAX_NORMAL_SCALE, binding.NormalScale) == false)
    {
        outError = QStringLiteral("In materialLayers set %1's repeatMetres from %2 to %3 and normalScale from 0 to %4.")
                       .arg(name)
                       .arg(MIN_REPEAT_METRES)
                       .arg(MAX_REPEAT_METRES)
                       .arg(MAX_NORMAL_SCALE);
        return false;
    }
    if (object.contains("projection"_L1) == true)
    {
        const QString projection = object.take("projection"_L1).toString();
        if (projection != PLANAR_PROJECTION && projection != CLIFF_PROJECTION)
        {
            outError = QStringLiteral("In materialLayers set %1's projection to %2 or %3.")
                           .arg(name, PLANAR_PROJECTION, CLIFF_PROJECTION);
            return false;
        }
        binding.IsCliff = projection == CLIFF_PROJECTION;
    }
    if (ReadTexturePath(object, "baseColor"_L1, binding.BaseColor) == false ||
        ReadTexturePath(object, "normal"_L1, binding.Normal) == false ||
        ReadTexturePath(object, "roughness"_L1, binding.Roughness) == false)
    {
        outError = QStringLiteral("In materialLayers name %1's textures by their PNG path in the project, for "
                                  "example assets/rock-color.png.")
                       .arg(name);
        return false;
    }
    if (object.isEmpty() == false)
    {
        outError = QStringLiteral("In materialLayers remove or correct %1's unknown field %2.")
                       .arg(name, object.keys().first());
        return false;
    }
    return true;
}

void WriteLayers(const TerrainLayerSet& layers, const QList<LayerTile>& tiles, TerrainLayerImages& inoutImages)
{
    uint8* records = inoutImages.Control.scanLine(LUDUS_TERRAIN_CONTROL_LAYER_ROW);
    uint8* color = inoutImages.ColorAtlas.bits();
    uint8* surface = inoutImages.SurfaceAtlas.bits();
    for (uint32 layer = 0; layer < TERRAIN_LAYER_MATERIAL_COUNT; ++layer)
    {
        const LayerTile& tile = tiles[static_cast<qsizetype>(layer)];
        const TerrainLayerBinding& binding = layers.Bindings[layer];
        format::WriteTerrainLayerTile(reinterpret_cast<const uint8*>(tile.Color.constData()), layer, color);
        format::WriteTerrainLayerTile(reinterpret_cast<const uint8*>(tile.Surface.constData()), layer, surface);
        format::TerrainLayerRecord record;
        record.RepeatSteps =
            static_cast<uint16>(RoundToStep(binding.RepeatMetres * LUDUS_TERRAIN_LAYER_REPEAT_STEPS_PER_METRE));
        record.NormalScaleSteps =
            static_cast<uint8>(RoundToStep(binding.NormalScale * LUDUS_TERRAIN_LAYER_NORMAL_SCALE_STEPS));
        record.Projection =
            binding.IsCliff == true ? LUDUS_TERRAIN_LAYER_PROJECTION_CLIFF : LUDUS_TERRAIN_LAYER_PROJECTION_PLANAR;
        record.MeanColorSrgb = {EncodeColor(tile.MeanColorLinear.X),
                                EncodeColor(tile.MeanColorLinear.Y),
                                EncodeColor(tile.MeanColorLinear.Z)};
        record.MeanRoughness = EncodeUnorm(tile.MeanRoughness);
        format::WriteTerrainLayerRecord(record, layer, records);
    }
    const math::Vector3 riverbed = GetTerrainRiverbedColor();
    uint8* bed = records + usize{format::TERRAIN_CONTROL_BED_TEXEL} * TEXEL_BYTES;
    bed[0] = EncodeColor(riverbed.X);
    bed[1] = EncodeColor(riverbed.Y);
    bed[2] = EncodeColor(riverbed.Z);
    bed[ALPHA_CHANNEL] = EncodeUnorm(TERRAIN_SURFACE_ROUGHNESS);
}

void WriteWeights(const TerrainMaterialLayers& materials, uint32 patchesX, QImage& inoutControl)
{
    const uint32 samplesPerEdge = materials.Layout.CellsPerPatch + 1;
    const usize samplesPerPatch = usize{samplesPerEdge} * samplesPerEdge;
    for (uint32 patch = 0; patch < static_cast<uint32>(materials.Palettes.size()); ++patch)
    {
        const terrain::TerrainPatchPalette& palette = materials.Palettes[patch];
        uint8* entry = inoutControl.scanLine(LUDUS_TERRAIN_CONTROL_PALETTE_ROW) + usize{patch} * TEXEL_BYTES;
        for (usize channel = 0; channel < palette.Count; ++channel)
        {
            // Entries count layers from one, and layer indices are material IDs less one.
            entry[channel] = static_cast<uint8>(palette.MaterialIds[channel]);
        }
        for (uint32 row = 0; row < samplesPerEdge; ++row)
        {
            const uint32 controlRow = LUDUS_TERRAIN_CONTROL_WEIGHT_ROW + patch / patchesX * samplesPerEdge + row;
            uint8* destination = inoutControl.scanLine(static_cast<int32>(controlRow)) +
                                 usize{patch % patchesX} * samplesPerEdge * TEXEL_BYTES;
            for (uint32 column = 0; column < samplesPerEdge; ++column)
            {
                const usize sample = patch * samplesPerPatch + usize{row} * samplesPerEdge + column;
                const terrain::TerrainMaterialWeights& weights = materials.Weights[static_cast<qsizetype>(sample)];
                for (usize channel = 0; channel < weights.Channels.GetSize(); ++channel)
                {
                    destination[column * TEXEL_BYTES + channel] = weights.Channels[channel];
                }
            }
        }
    }
}
} // namespace

QJsonObject MakeDefaultTerrainLayers()
{
    QJsonArray layers;
    for (usize layer = 0; layer < TERRAIN_LAYER_MATERIAL_COUNT; ++layer)
    {
        const BuiltInLayer& source = BUILT_IN_LAYERS[layer];
        layers.append(QJsonObject{
            {"material"_L1, static_cast<int32>(layer + 1)},
            {"repeatMetres"_L1, static_cast<float64>(source.RepeatMetres)},
            {"normalScale"_L1, 1},
            {"projection"_L1, QString(source.IsCliff == true ? CLIFF_PROJECTION : PLANAR_PROJECTION)},
        });
    }
    return {{"tintStrength"_L1, STARTING_TINT_STRENGTH},
            {"tintWavelengthMetres"_L1, STARTING_TINT_WAVELENGTH_METRES},
            {"layers"_L1, layers}};
}

bool ReadTerrainLayers(const QJsonObject& recipe,
                       const TerrainRuleSet& rules,
                       TerrainLayerSet& outLayers,
                       QString& outError)
{
    TerrainLayerSet result = MakeStartingLayers();
    if (recipe.contains(TERRAIN_LAYERS_FIELD) == true)
    {
        QJsonObject source = recipe.value(TERRAIN_LAYERS_FIELD).toObject();
        if (rules.Names.isEmpty() == true || recipe.value("surface"_L1).toString() == "Plain"_L1)
        {
            outError = QStringLiteral("Layered materials blend named material rules. Paint surface materials and add "
                                      "material rules, or turn off Layered materials.");
            return false;
        }
        if (ReadBounded(source, "tintStrength"_L1, 0, MAX_TINT_STRENGTH, result.TintStrength) == false ||
            ReadBounded(source,
                        "tintWavelengthMetres"_L1,
                        MIN_TINT_WAVELENGTH_METRES,
                        MAX_TINT_WAVELENGTH_METRES,
                        result.TintWavelengthMetres) == false)
        {
            outError = QStringLiteral("In materialLayers set tintStrength from 0 to %1 and tintWavelengthMetres from "
                                      "%2 to %3.")
                           .arg(MAX_TINT_STRENGTH)
                           .arg(MIN_TINT_WAVELENGTH_METRES)
                           .arg(MAX_TINT_WAVELENGTH_METRES);
            return false;
        }
        const QJsonValue layers = source.take("layers"_L1);
        if (layers.isArray() == false || source.isEmpty() == false)
        {
            outError = source.isEmpty() == true
                           ? QStringLiteral("In materialLayers supply a layers list. It may be empty to use the "
                                            "built-in tiles.")
                           : QStringLiteral("In materialLayers remove or correct unknown field %1.")
                                 .arg(source.keys().first());
            return false;
        }
        uint32 seen = 0;
        const QJsonArray entries = layers.toArray();
        for (const QJsonValue entry : entries)
        {
            if (ReadBinding(entry.toObject(), seen, result, outError) == false)
            {
                return false;
            }
        }
        result.IsEnabled = true;
    }
    outLayers = Move(result);
    return true;
}

bool ComposeTerrainLayers(const TerrainLayerSet& layers,
                          const TerrainMaterialLayers& materials,
                          const QImage& tint,
                          const QList<PreviewTexture>& textures,
                          TerrainLayerImages& outImages,
                          QString& outError)
{
    LUDUS_REQUIRE(layers.IsEnabled == true && materials.Weights.isEmpty() == false && tint.isNull() == false);
    const format::TerrainLayerDimensions dimensions
    {
        .CellsX = materials.Grid.Columns - 1,
        .CellsZ = materials.Grid.Rows - 1,
        .CellsPerPatch = materials.Layout.CellsPerPatch,
        .LayerCount = TERRAIN_LAYER_MATERIAL_COUNT,
        .MacroWidth = static_cast<uint32>(tint.width()),
        .MacroHeight = static_cast<uint32>(tint.height()),
    };
    const uint32 patchesX = dimensions.CellsX / dimensions.CellsPerPatch;
    if (format::AreTerrainLayerDimensionsValid(dimensions) == false)
    {
        // Only an imported grid whose axes share no useful divisor splits this finely.
        outError = QStringLiteral("Layered materials support up to %1 patches along each side, but these heights split "
                                  "into %2 × %3. Import heights whose sample counts, less one, share a larger divisor, "
                                  "such as 33 × 33, or turn off Layered materials.")
                       .arg(format::MAX_TERRAIN_LAYER_PATCHES)
                       .arg(patchesX)
                       .arg(dimensions.CellsZ / dimensions.CellsPerPatch);
        return false;
    }
    QList<LayerTile> tiles;
    for (uint32 layer = 0; layer < TERRAIN_LAYER_MATERIAL_COUNT; ++layer)
    {
        LayerTile tile;
        if (MakeTile(layers.Bindings[layer], layer, materials, textures, tile, outError) == false)
        {
            return false;
        }
        tiles.append(Move(tile));
    }
    const QSize atlasSize(LUDUS_TERRAIN_LAYER_ATLAS_WIDTH,
                          static_cast<int32>(format::GetTerrainAtlasHeight(dimensions.LayerCount)));
    TerrainLayerImages images;
    images.ColorAtlas = QImage(atlasSize, QImage::Format_RGBA8888);
    images.SurfaceAtlas = QImage(atlasSize, QImage::Format_RGBA8888);
    images.Control = QImage(static_cast<int32>(format::GetTerrainControlWidth(dimensions)),
                            static_cast<int32>(format::GetTerrainControlHeight(dimensions)),
                            QImage::Format_RGBA8888);
    if (images.ColorAtlas.isNull() == true || images.SurfaceAtlas.isNull() == true || images.Control.isNull() == true)
    {
        outError = QStringLiteral("The layered terrain images could not be allocated. Turn off Layered materials.");
        return false;
    }
    // Clear through the bytes: QImage::fill(QColor) would convert, and unused slots must cook deterministically.
    for (QImage* image : {&images.ColorAtlas, &images.SurfaceAtlas, &images.Control})
    {
        std::memset(image->bits(), 0, static_cast<usize>(image->sizeInBytes()));
    }
    StaticArray<uint8, LUDUS_TERRAIN_CONTROL_HEADER_TEXELS * format::TERRAIN_LAYER_TEXEL_BYTES> header{};
    format::WriteTerrainControlHeader(dimensions, header);
    std::memcpy(images.Control.scanLine(LUDUS_TERRAIN_CONTROL_HEADER_ROW), header.GetData(), header.GetSize());
    WriteLayers(layers, tiles, images);
    WriteWeights(materials, patchesX, images.Control);
    const int32 macroRow = static_cast<int32>(format::GetTerrainMacroRow(dimensions));
    for (int32 row = 0; row < tint.height(); ++row)
    {
        std::memcpy(images.Control.scanLine(macroRow + row),
                    tint.constScanLine(row),
                    static_cast<usize>(tint.width()) * TEXEL_BYTES);
    }
    outImages = Move(images);
    return true;
}
QStringList GetTerrainLayerTexturePaths(const TerrainLayerSet& layers)
{
    QStringList paths;
    for (const TerrainLayerBinding& binding : layers.Bindings)
    {
        for (const QString& path : {binding.BaseColor, binding.Normal, binding.Roughness})
        {
            if (path.isEmpty() == false && paths.contains(path) == false)
            {
                paths.append(path);
            }
        }
    }
    return paths;
}
} // namespace ludus::editor
