#include "internal/material_inspection.h"

#include "internal/inspector_fields.h"
#include "internal/render_scene.h"

#include <ludus/foundation/base/types.h>

#include <ludus/content/scene_format/limits.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/runtime/resources/scene.h>

#include <algorithm>
#include <limits>
#include <string_view>

#include <QJsonArray>
#include <QSize>
#include <QStringList>

namespace ludus::editor
{
namespace
{
namespace format = content::scene_format;
using foundation::float32;
using foundation::uint32;
using foundation::usize;

/// Significant digits shown for a material scalar; enough to round-trip typical source values.
constexpr foundation::int32 DISPLAYED_DIGITS = 6;
/// Most texels a texture may have and still read as a constant when every texel is the same (4 × 4).
constexpr usize MAX_CONSTANT_TEXTURE_TEXELS = 16;
// Cooked surface-map byte offsets from the MaterialRecordV6 channel layout.
constexpr usize SURFACE_ROUGHNESS_CHANNEL = 2;
constexpr usize SURFACE_METALLIC_CHANNEL = format::TEXEL_BYTES - 1;

/// Largest 8-bit texel or display code; a code divided by it is a fraction in [0, 1].
constexpr float32 MAX_BYTE_CODE = 255;
/// Byte of a cooked RGBA8 texel holding alpha, after the three colour bytes.
constexpr usize BASE_COLOUR_ALPHA_CHANNEL = format::MATERIAL_RGB_CHANNELS;
/// Percentages the Colour range row prints.
constexpr usize PERCENT = 100;

/// The base colour the renderer uses before the map: legacy materials without source parameters reflect their
/// texture unscaled, or black untextured; the same resolution the World composition writes into merged scenes.
foundation::math::Vector3 ResolveReflectance(const resources::SceneMaterial& material)
{
    if (material.HasSourceMaterial == true)
    {
        return material.Reflectance;
    }
    return material.Texture == format::NO_TEXTURE ? foundation::math::Vector3{} : foundation::math::Vector3{1, 1, 1};
}

/// Look up an optional texture. NO_TEXTURE gives null; a missing texture or one whose pixel storage does not match
/// its size fails and preserves outTextureOrNull.
bool TryGetTexture(const resources::SceneDefinition& definition,
                   uint32 texture,
                   const resources::SceneTexture*& outTextureOrNull) noexcept
{
    if (texture == format::NO_TEXTURE)
    {
        outTextureOrNull = nullptr;
        return true;
    }
    if (static_cast<usize>(texture) >= definition.Textures.GetSize())
    {
        return false;
    }
    const resources::SceneTexture& source = definition.Textures[texture];
    if (source.Width == 0 || source.Height == 0 || source.Width > format::MAX_TEXTURE_DIMENSION ||
        source.Height > format::MAX_TEXTURE_DIMENSION ||
        source.Pixels.GetSize() != static_cast<usize>(source.Width) * source.Height * format::TEXEL_BYTES)
    {
        return false;
    }
    outTextureOrNull = &source;
    return true;
}

/// The first byte of the texel nearest the centre of cell (column, row) of a columns × rows grid over the texture.
const foundation::uint8*
GetGridTexel(const resources::SceneTexture& texture, usize column, usize columns, usize row, usize rows) noexcept
{
    const usize x = ((2 * column + 1) * texture.Width) / (2 * columns);
    const usize y = ((2 * row + 1) * texture.Height) / (2 * rows);
    return texture.Pixels.GetData() + (y * texture.Width + x) * format::TEXEL_BYTES;
}

/// A count as a percentage of total for the Colour range row: "<1%" for a count too small to round to one.
QString FormatShare(usize count, usize total)
{
    const usize percent = total == 0 ? 0 : (count * PERCENT + total / 2) / total;
    return percent == 0 && count > 0 ? QStringLiteral("<1%") : QStringLiteral("%1%").arg(percent);
}

/// The Colour range row, which checks the base colour: a short verdict in Value and the counts, ranges and repair in
/// Detail.
MaterialPropertyRow MakeBaseColourRangeRow(const BaseColourRange& range)
{
    QStringList findings;
    if (range.DarkCount > 0)
    {
        findings.append(QStringLiteral("%1 too dark").arg(FormatShare(range.DarkCount, range.NonMetalCount)));
    }
    if (range.BrightCount > 0)
    {
        findings.append(QStringLiteral("%1 too bright").arg(FormatShare(range.BrightCount, range.NonMetalCount)));
    }
    if (range.DimMetalCount > 0)
    {
        findings.append(
            QStringLiteral("%1 of raw metal too dim").arg(FormatShare(range.DimMetalCount, range.RawMetalCount)));
    }
    const usize checkedCount = range.NonMetalCount + range.RawMetalCount;
    QString value = findings.join(QStringLiteral(" · "));
    if (findings.isEmpty() == true)
    {
        value = checkedCount == 0           ? QStringLiteral("Not checked: metallic between ranges")
                : range.StrictDarkCount > 0 ? QStringLiteral("Within the tolerant range")
                                            : QStringLiteral("Within range");
    }
    QString detail =
        QStringLiteral("Compares %1 samples of the base colour with The PBR Guide's metallic-roughness ranges, by "
                       "each colour's brightest channel in sRGB codes: non-metal %2 (tolerant) or %3 (strict) to "
                       "%4, raw metal (metallic at least %5/255) %6 to 255.")
            .arg(range.SampleCount)
            .arg(static_cast<foundation::int32>(BASE_COLOUR_DARK_TOLERANT_SRGB))
            .arg(static_cast<foundation::int32>(BASE_COLOUR_DARK_STRICT_SRGB))
            .arg(static_cast<foundation::int32>(BASE_COLOUR_BRIGHT_SRGB))
            .arg(static_cast<foundation::int32>(RAW_METAL_METALLIC_CODE))
            .arg(static_cast<foundation::int32>(RAW_METAL_BASE_COLOUR_SRGB));
    detail += QStringLiteral("\nNon-metal: %1 samples; %2 below %3, %4 below %5, %6 above %7.")
                  .arg(range.NonMetalCount)
                  .arg(range.DarkCount)
                  .arg(static_cast<foundation::int32>(BASE_COLOUR_DARK_TOLERANT_SRGB))
                  .arg(range.StrictDarkCount)
                  .arg(static_cast<foundation::int32>(BASE_COLOUR_DARK_STRICT_SRGB))
                  .arg(range.BrightCount)
                  .arg(static_cast<foundation::int32>(BASE_COLOUR_BRIGHT_SRGB));
    detail += QStringLiteral("\nRaw metal: %1 samples; %2 below %3.")
                  .arg(range.RawMetalCount)
                  .arg(range.DimMetalCount)
                  .arg(static_cast<foundation::int32>(RAW_METAL_BASE_COLOUR_SRGB));
    detail += QStringLiteral("\nNot checked: %1 samples with metallic between the ranges, such as dirt over metal.")
                  .arg(range.TransitionCount);
    if (findings.isEmpty() == false)
    {
        detail += QStringLiteral(
            "\nTo fix, correct the source base colour texture or factor and re-import: brighten coal-dark "
            "non-metals, darken colours brighter than fresh snow, and give raw metal its measured "
            "reflectance, or lower its metallic where dirt or rust covers it. Switch the viewport to Albedo "
            "to find the regions. Rendering uses the authored values unchanged.");
    }
    return {QStringLiteral("Colour range"), value, false, {}, {}, detail};
}

QString FormatScalar(float32 value)
{
    return QString::number(static_cast<foundation::float64>(value), 'g', DISPLAYED_DIGITS);
}
QString FormatRgb(float32 red, float32 green, float32 blue)
{
    return QStringLiteral("%1, %2, %3").arg(FormatScalar(red), FormatScalar(green), FormatScalar(blue));
}
QString FormatRgb(const foundation::math::Vector3& value)
{
    return FormatRgb(value.X, value.Y, value.Z);
}
QString FormatRgb(const foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS>& value)
{
    return FormatRgb(value[0], value[1], value[2]);
}
/// One closure-program lobe: its operation and the parameters it carries.
QString DescribeProgramLobe(const format::MaterialProgramLobe& lobe)
{
    switch (lobe.Operation)
    {
        case format::MaterialLobeOperation::Diffuse:
            return QStringLiteral("Diffuse");
        case format::MaterialLobeOperation::Conductor:
            return QStringLiteral("Conductor (η %1; k %2)").arg(FormatRgb(lobe.Eta), FormatRgb(lobe.K));
        case format::MaterialLobeOperation::CosinePower:
            return QStringLiteral("Cosine power %1").arg(FormatScalar(lobe.Power));
        case format::MaterialLobeOperation::OrenNayar:
            return QStringLiteral("Oren–Nayar diffuse (σ in radians)");
        case format::MaterialLobeOperation::None:
            break;
    }
    return QStringLiteral("Unknown");
}
/// The capabilities a pass requirement tests, in reading order.
QString DescribeCapabilities(format::MaterialCapabilityBits capabilities)
{
    struct Capability final
    {
        format::MaterialCapabilityBits Bit;
        const char* Label;
    };
    constexpr usize CAPABILITY_COUNT = 5;
    constexpr foundation::StaticArray<Capability, CAPABILITY_COUNT> CAPABILITIES{{
        {format::LUDUS_MATERIAL_CAPABILITY_CONTINUOUS_REFLECTION, "continuous reflection"},
        {format::LUDUS_MATERIAL_CAPABILITY_FIXED_DIMENSION_SAMPLER, "fixed three-value sampler"},
        {format::LUDUS_MATERIAL_CAPABILITY_TRANSMISSION, "transmission"},
        {format::LUDUS_MATERIAL_CAPABILITY_INTERNAL_WALK, "internal walk"},
        {format::LUDUS_MATERIAL_CAPABILITY_DELTA, "delta events"},
    }};
    QStringList names;
    for (const Capability& capability : CAPABILITIES)
    {
        if ((capabilities & capability.Bit) != 0)
        {
            names.append(QString::fromLatin1(capability.Label));
        }
    }
    if (names.isEmpty() == true)
    {
        return QStringLiteral("None");
    }
    names.front()[0] = names.front()[0].toUpper();
    return names.join(QStringLiteral(", "));
}
/// The Index spectrum row of a rough conductor lobe: its measured metal and the source of its table, or the RGB
/// fallback that spectral wave tracing uses for an RGB-authored conductor (polarimetric-wave-tracing.md, "Spectral
/// conductor indices").
MaterialPropertyRow DescribeIndexSpectrum(format::ConductorSpectrum spectrum)
{
    MaterialPropertyRow row{QStringLiteral("Index spectrum"), QStringLiteral("RGB")};
    row.Detail = QStringLiteral("Spectral wave tracing reflects polarization with the channel means of η and k");
    if (spectrum == format::ConductorSpectrum::None)
    {
        return row;
    }
    const std::string_view name = format::GetConductorSpectrumName(spectrum);
    row.Value = QStringLiteral("Measured %1").arg(QLatin1StringView(name.data(), static_cast<qsizetype>(name.size())));
    const QString source = spectrum == format::ConductorSpectrum::Aluminium
                               ? QStringLiteral("Rakić 1995")
                               : QStringLiteral("Johnson and Christy 1972");
    row.Detail = QStringLiteral("%1, 380–780 nm. Spectral wave tracing reads the complex index at each path's "
                                "wavelength; η and k above are its values at 630, 532 and 465 nm")
                     .arg(source);
    return row;
}
/// Significant digits of the slab rows: enough to compare two slabs at a glance.
constexpr foundation::int32 SLAB_DISPLAYED_DIGITS = 3;
QString FormatSlabScalar(float32 value)
{
    return QString::number(static_cast<foundation::float64>(value), 'g', SLAB_DISPLAYED_DIGITS);
}
QString FormatSlabRgb(const foundation::math::Vector3& value)
{
    return QStringLiteral("%1, %2, %3")
        .arg(FormatSlabScalar(value.X), FormatSlabScalar(value.Y), FormatSlabScalar(value.Z));
}
QString FormatSlab(const graphics::renderer::ReferenceSurfaceSlab& slab)
{
    return QStringLiteral("Diffuse %1 · specular %2 · roughness %3")
        .arg(FormatSlabRgb(slab.DiffuseReflectance),
             FormatSlabRgb(slab.SpecularReflectance),
             FormatSlabScalar(slab.SpecularRoughness));
}
/// Largest absolute difference over the channels of both reflectances and the roughness of two slabs.
float32 GetLargestSlabDifference(const graphics::renderer::ReferenceSurfaceSlab& first,
                                 const graphics::renderer::ReferenceSurfaceSlab& second)
{
    const foundation::math::Vector3 diffuse = first.DiffuseReflectance - second.DiffuseReflectance;
    const foundation::math::Vector3 specular = first.SpecularReflectance - second.SpecularReflectance;
    float32 largest = foundation::math::Abs(first.SpecularRoughness - second.SpecularRoughness);
    for (const float32 channel : {diffuse.X, diffuse.Y, diffuse.Z, specular.X, specular.Y, specular.Z})
    {
        largest = foundation::math::Max(largest, foundation::math::Abs(channel));
    }
    return largest;
}
/// The raster approximation of a closure program beside the program's lobes collapsed into one slab at the same
/// untextured inputs, so an author can see how far the raster view departs from the reference paths.
void AppendProgramSlabRows(const resources::SceneMaterial& material,
                           const foundation::math::Vector3& reflectance,
                           QVector<MaterialPropertyRow>& inoutRows)
{
    namespace renderer = graphics::renderer;
    const renderer::ReferenceSurfaceSlab drawn =
        renderer::ComputeMetallicRoughnessSlab(reflectance, material.Metallic, material.Roughness);
    MaterialPropertyRow raster{QStringLiteral("Raster approximation"), FormatSlab(drawn)};
    raster.Detail = QStringLiteral("What raster profiles draw: the metallic-roughness model of the reflectance, "
                                   "metallic and roughness inputs, before textures. Diffuse is the albedo and "
                                   "specular the reflectance at normal incidence");
    inoutRows.append(raster);
    renderer::ReferenceBsdf bsdf;
    bsdf.Scattering = material.Scattering;
    bsdf.ProgramOrNull = &material.Program;
    bsdf.BaseColor = reflectance;
    bsdf.Metallic = material.Metallic;
    bsdf.Roughness = material.Roughness;
    renderer::ReferenceSurfaceSlab collapsed;
    MaterialPropertyRow lobes{QStringLiteral("Lobes as one slab"), QStringLiteral("Unavailable")};
    if (renderer::CollapseReferenceProgram(bsdf, collapsed) != graphics::rhi::RasterStatus::Ready)
    {
        lobes.Detail = QStringLiteral("The reflectance, metallic or roughness input is outside the range the "
                                      "reference paths admit. Set roughness from %1 to 1 and the other inputs "
                                      "from 0 to 1 in the scene source, then import it again")
                           .arg(FormatSlabScalar(format::MIN_ROUGHNESS));
        inoutRows.append(lobes);
        return;
    }
    lobes.Value = FormatSlab(collapsed);
    lobes.Detail = QStringLiteral("The program's lobes blended into one diffuse and one specular layer at the same "
                                  "inputs, after Hillaire and de Rousiers, Substrate, SIGGRAPH 2023. Where it "
                                  "differs from the raster approximation, the raster view departs from the "
                                  "reference paths");
    inoutRows.append(lobes);
    MaterialPropertyRow difference{QStringLiteral("Raster difference"),
                                   FormatSlabScalar(GetLargestSlabDifference(drawn, collapsed))};
    difference.Detail = QStringLiteral("Largest difference over the diffuse and specular channels and the roughness "
                                       "of the two slabs. To reduce it, adjust the reflectance, metallic and "
                                       "roughness inputs; the program reads them too");
    inoutRows.append(difference);
}
} // namespace

QString DescribeMaterialModel(format::MaterialModel model)
{
    switch (model)
    {
        case format::MaterialModel::MetallicRoughness:
            return QStringLiteral("Metallic-roughness");
        case format::MaterialModel::Diffuse:
            return QStringLiteral("Diffuse");
        case format::MaterialModel::Conductor:
            return QStringLiteral("Conductor");
        case format::MaterialModel::CoatedDiffuse:
            return QStringLiteral("Coated diffuse");
        case format::MaterialModel::Dielectric:
            return QStringLiteral("Dielectric");
        case format::MaterialModel::ThinDielectric:
            return QStringLiteral("Thin dielectric");
        case format::MaterialModel::DiffuseConductorMix:
            return QStringLiteral("Diffuse / rough conductor Mix");
        case format::MaterialModel::ProjectBrdf:
            return QStringLiteral("Project BRDF");
        case format::MaterialModel::Program:
            return QStringLiteral("Closure program");
        case format::MaterialModel::Unresolved:
            return QStringLiteral("Unsupported imported material");
        case format::MaterialModel::MediumInterface:
            return QStringLiteral("Absorbing medium boundary");
        case format::MaterialModel::HairCard:
            return QStringLiteral("Hair card");
        case format::MaterialModel::AnisotropicMetal:
            return QStringLiteral("Anisotropic metal");
        case format::MaterialModel::Eye:
            return QStringLiteral("Eye");
        case format::MaterialModel::Skin:
            return QStringLiteral("Skin");
        case format::MaterialModel::CoatedConductor:
            return QStringLiteral("Coated conductor");
    }
    return QStringLiteral("Unknown (%1)").arg(static_cast<uint32>(model));
}
namespace
{
/// A small copy of a texture's first mip for a row; null when the texture is missing or malformed.
QImage MakeThumbnail(const resources::SceneDefinition& definition, uint32 texture)
{
    if (texture == format::NO_TEXTURE || static_cast<usize>(texture) >= definition.Textures.GetSize())
    {
        return {};
    }
    const resources::SceneTexture& source = definition.Textures[texture];
    constexpr usize BYTES_PER_TEXEL = 4;
    if (source.Width == 0 || source.Height == 0 ||
        source.Pixels.GetSize() != static_cast<usize>(source.Width) * source.Height * BYTES_PER_TEXEL)
    {
        return {};
    }
    // A view over the decoded pixels; scaling copies, so the definition is never retained.
    const QImage view(source.Pixels.GetData(),
                      static_cast<int>(source.Width),
                      static_cast<int>(source.Height),
                      static_cast<qsizetype>(source.Width * BYTES_PER_TEXEL),
                      QImage::Format_RGBA8888);
    return view.scaled(MATERIAL_THUMBNAIL_EXTENT,
                       MATERIAL_THUMBNAIL_EXTENT,
                       Qt::KeepAspectRatio,
                       Qt::SmoothTransformation);
}

/// Preview one linear multiplier as opaque gray. Sample only the thumbnail's texels.
/// Named packed-map previews are adapted from Alloy's texture inspector.
/// https://github.com/Josh015/Alloy/blob/1c46654ffe783650644bda82b4e06998e34d6cf0/Scripts/MaterialInspectors/Editor/FieldBased/Drawers/AlloyTextureDrawer.cs#L147-L224
QImage MakeSurfaceChannelThumbnail(const resources::SceneTexture& source, usize channel)
{
    if (source.IsLinear == false || source.Width == 0 || source.Height == 0 ||
        source.Width > format::MAX_TEXTURE_DIMENSION || source.Height > format::MAX_TEXTURE_DIMENSION ||
        source.Pixels.GetSize() != static_cast<usize>(source.Width) * source.Height * format::TEXEL_BYTES)
    {
        return {};
    }
    QSize extent(static_cast<int>(source.Width), static_cast<int>(source.Height));
    if (extent.width() > MATERIAL_THUMBNAIL_EXTENT || extent.height() > MATERIAL_THUMBNAIL_EXTENT)
    {
        extent.scale(MATERIAL_THUMBNAIL_EXTENT, MATERIAL_THUMBNAIL_EXTENT, Qt::KeepAspectRatio);
    }
    QImage thumbnail(std::max(1, extent.width()), std::max(1, extent.height()), QImage::Format_Grayscale8);
    if (thumbnail.isNull() == true)
    {
        return {};
    }
    const usize width = static_cast<usize>(thumbnail.width());
    const usize height = static_cast<usize>(thumbnail.height());
    for (usize y = 0; y < height; ++y)
    {
        foundation::uint8* row = thumbnail.scanLine(static_cast<int>(y));
        const usize sourceY = ((2 * y + 1) * source.Height) / (2 * height);
        for (usize x = 0; x < width; ++x)
        {
            const usize sourceX = ((2 * x + 1) * source.Width) / (2 * width);
            row[x] = source.Pixels[(sourceY * source.Width + sourceX) * format::TEXEL_BYTES + channel];
        }
    }
    return thumbnail;
}

/// A colour row: its text, the display colour that stands for it, and what its short label leaves out.
MaterialPropertyRow MakeColourRow(const QString& label, const foundation::math::Vector3& linear, const QString& detail)
{
    return {label,
            FormatRgb(linear),
            false,
            ConvertLinearToDisplayColour(static_cast<foundation::float64>(linear.X),
                                         static_cast<foundation::float64>(linear.Y),
                                         static_cast<foundation::float64>(linear.Z)),
            {},
            detail};
}

/// Recognize small, uniform sRGB maps such as the importer's white stand-in without scanning large images.
bool IsConstantColour(const resources::SceneTexture& source) noexcept
{
    const usize texelCount = static_cast<usize>(source.Width) * source.Height;
    if (source.IsLinear == true || texelCount == 0 || texelCount > MAX_CONSTANT_TEXTURE_TEXELS ||
        source.Pixels.GetSize() != texelCount * format::TEXEL_BYTES)
    {
        return false;
    }
    for (usize i = format::TEXEL_BYTES; i < source.Pixels.GetSize(); ++i)
    {
        if (source.Pixels[i] != source.Pixels[i % format::TEXEL_BYTES])
        {
            return false;
        }
    }
    return true;
}

/// Read the RGB of a verified constant colour.
bool IsWhite(const resources::SceneTexture& source) noexcept
{
    constexpr foundation::uint8 WHITE = std::numeric_limits<foundation::uint8>::max();
    return source.Pixels[0] == WHITE && source.Pixels[1] == WHITE && source.Pixels[2] == WHITE;
}

/// What a texture is, readably: "1024 × 512 · sRGB", "Constant white" for an importer's one-texel stand-in, "None"
/// for format::NO_TEXTURE or "Missing" for an index past the scene's textures. A cooked scene keeps no texture
/// names, so its size and encoding (with the thumbnail beside them) say which texture it is; the scene's own texture
/// number is in DescribeTextureDetail, not in a "Texture 3 · …" prefix that shortened to "Texture 3…48".
QString DescribeTexture(const resources::SceneDefinition& definition, uint32 texture)
{
    if (texture == format::NO_TEXTURE)
    {
        return QStringLiteral("None");
    }
    if (static_cast<usize>(texture) >= definition.Textures.GetSize())
    {
        return QStringLiteral("Missing");
    }
    const resources::SceneTexture& source = definition.Textures[texture];
    const QString encoding = source.IsLinear == true ? QStringLiteral("linear") : QStringLiteral("sRGB");
    if (IsConstantColour(source) == true)
    {
        const bool isBlack = source.Pixels[0] == 0 && source.Pixels[1] == 0 && source.Pixels[2] == 0;
        return IsWhite(source) == true ? QStringLiteral("Constant white")
               : isBlack == true       ? QStringLiteral("Constant black")
                                       : QStringLiteral("Constant colour");
    }
    return QStringLiteral("%1 × %2 · %3").arg(source.Width).arg(source.Height).arg(encoding);
}

/// The tooltip of a texture row: its role, then the scene's texture number, size and encoding.
QString DescribeTextureDetail(const QString& role, const resources::SceneDefinition& definition, uint32 texture)
{
    if (texture == format::NO_TEXTURE)
    {
        return QStringLiteral("%1: none").arg(role);
    }
    if (static_cast<usize>(texture) >= definition.Textures.GetSize())
    {
        return QStringLiteral("%1: texture %2 is missing from the cooked scene").arg(role).arg(texture);
    }
    const resources::SceneTexture& source = definition.Textures[texture];
    return QStringLiteral("%1: texture %2 of the cooked scene, %3 × %4, %5")
        .arg(role)
        .arg(texture)
        .arg(source.Width)
        .arg(source.Height)
        .arg(source.IsLinear == true ? QStringLiteral("linear data") : QStringLiteral("sRGB colour"));
}

/// A texture row: what the texture is, its thumbnail, and its role and number in the tooltip.
MaterialPropertyRow
MakeTextureRow(const QString& label, const QString& role, const resources::SceneDefinition& definition, uint32 texture)
{
    return {label,
            DescribeTexture(definition, texture),
            false,
            {},
            MakeThumbnail(definition, texture),
            DescribeTextureDetail(role, definition, texture)};
}
} // namespace

bool HasNeutralBaseTexture(const resources::SceneDefinition& definition,
                           const resources::SceneMaterial& material) noexcept
{
    const resources::SceneTexture* baseOrNull = nullptr;
    return TryGetTexture(definition, material.Texture, baseOrNull) == true &&
           (baseOrNull == nullptr || (IsConstantColour(*baseOrNull) == true && IsWhite(*baseOrNull) == true));
}

bool AssessBaseColourRange(const resources::SceneDefinition& definition,
                           const resources::SceneMaterial& material,
                           BaseColourRange& outRange) noexcept
{
    const format::MaterialModel model = material.Scattering.Model;
    if (model != format::MaterialModel::MetallicRoughness && model != format::MaterialModel::Diffuse)
    {
        return false;
    }
    const resources::SceneTexture* baseOrNull = nullptr;
    const resources::SceneTexture* surfaceOrNull = nullptr;
    if (TryGetTexture(definition, material.Texture, baseOrNull) == false ||
        TryGetTexture(definition, material.SurfaceTexture, surfaceOrNull) == false)
    {
        return false;
    }
    // The surface map shares the base colour map's coordinates, so one grid in texture space addresses both.
    const resources::SceneTexture* gridOrNull = baseOrNull != nullptr ? baseOrNull : surfaceOrNull;
    const usize columns =
        gridOrNull == nullptr ? 1 : foundation::math::Min<usize>(gridOrNull->Width, BASE_COLOUR_RANGE_SAMPLE_EXTENT);
    const usize rows =
        gridOrNull == nullptr ? 1 : foundation::math::Min<usize>(gridOrNull->Height, BASE_COLOUR_RANGE_SAMPLE_EXTENT);
    const foundation::math::Vector3 reflectance = ResolveReflectance(material);
    const foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS> factor{
        {reflectance.X, reflectance.Y, reflectance.Z}};
    for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
    {
        if (foundation::math::IsFinite(factor[channel]) == false)
        {
            return false;
        }
    }
    // A Diffuse material has no metallic lobe, whatever its record's metallic field holds.
    const float32 metallicFactor = model == format::MaterialModel::Diffuse ? 0 : material.Metallic;
    BaseColourRange range;
    for (usize row = 0; row < rows; ++row)
    {
        for (usize column = 0; column < columns; ++column)
        {
            ++range.SampleCount;
            float32 brightestCode = 0;
            if (baseOrNull != nullptr)
            {
                const foundation::uint8* texel = GetGridTexel(*baseOrNull, column, columns, row, rows);
                if (material.IsAlphaMasked == true &&
                    static_cast<float32>(texel[BASE_COLOUR_ALPHA_CHANNEL]) / MAX_BYTE_CODE < material.AlphaCutoff)
                {
                    continue;
                }
                for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
                {
                    const float32 decoded =
                        foundation::math::DecodeSrgb(static_cast<float32>(texel[channel]) / MAX_BYTE_CODE);
                    const float32 linear = foundation::math::Clamp<float32>(factor[channel] * decoded, 0, 1);
                    brightestCode =
                        foundation::math::Max(brightestCode, foundation::math::EncodeSrgb(linear) * MAX_BYTE_CODE);
                }
            }
            else
            {
                for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
                {
                    const float32 linear = foundation::math::Clamp<float32>(factor[channel], 0, 1);
                    brightestCode =
                        foundation::math::Max(brightestCode, foundation::math::EncodeSrgb(linear) * MAX_BYTE_CODE);
                }
            }
            // Compare whole display codes, so an 8-bit texel at a range's end is inside it despite transfer rounding.
            brightestCode = static_cast<float32>(static_cast<foundation::int32>(brightestCode + 0.5F));
            float32 metallic = metallicFactor;
            if (surfaceOrNull != nullptr)
            {
                const foundation::uint8* texel = GetGridTexel(*surfaceOrNull, column, columns, row, rows);
                metallic *= static_cast<float32>(texel[SURFACE_METALLIC_CHANNEL]) / MAX_BYTE_CODE;
            }
            // Metallic that rounds to map code 0 is a non-metal; the guide's raw metal starts at code 235.
            const float32 metallicCode =
                static_cast<float32>(static_cast<foundation::int32>(metallic * MAX_BYTE_CODE + 0.5F));
            if (metallicCode == 0)
            {
                ++range.NonMetalCount;
                range.DarkCount += brightestCode < BASE_COLOUR_DARK_TOLERANT_SRGB ? 1 : 0;
                range.StrictDarkCount += brightestCode < BASE_COLOUR_DARK_STRICT_SRGB ? 1 : 0;
                range.BrightCount += brightestCode > BASE_COLOUR_BRIGHT_SRGB ? 1 : 0;
            }
            else if (metallicCode >= RAW_METAL_METALLIC_CODE)
            {
                ++range.RawMetalCount;
                range.DimMetalCount += brightestCode < RAW_METAL_BASE_COLOUR_SRGB ? 1 : 0;
            }
            else
            {
                ++range.TransitionCount;
            }
        }
    }
    outRange = range;
    return true;
}

QString GetFallbackMaterialName(int materialIndex)
{
    return QStringLiteral("Material %1").arg(materialIndex);
}

QJsonObject MakeProjectBrdfRoughnessProperty()
{
    return {{QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("label"), QStringLiteral("Project BRDF roughness")},
            {QStringLiteral("min"), format::MIN_AUTHORED_ROUGHNESS},
            {QStringLiteral("max"), 1}};
}

QJsonObject HairCardField::MakeNumberProperty() const
{
    return {{QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("label"), QString::fromUtf8(Label)},
            {QStringLiteral("min"), static_cast<foundation::float64>(Minimum)},
            {QStringLiteral("max"), static_cast<foundation::float64>(Maximum)}};
}

QJsonObject MakeHairCardCutoffProperty()
{
    return {{QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("label"), QStringLiteral("Mask cutoff")},
            {QStringLiteral("min"), 0},
            {QStringLiteral("max"), 1}};
}

QJsonObject MakeDefaultHairCard()
{
    const format::HairCardParameters defaults;
    QJsonObject hair;
    for (const HairCardField& field : HAIR_CARD_FIELDS)
    {
        hair.insert(QString::fromLatin1(field.Key), static_cast<foundation::float64>(defaults.*field.Member));
    }
    return hair;
}

QJsonObject SkinDistanceField::MakeNumberProperty() const
{
    return {{QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("label"), QString::fromUtf8(Label)},
            {QStringLiteral("min"), 0},
            {QStringLiteral("max"),
             static_cast<foundation::float64>(format::MAX_SKIN_SCATTERING_DISTANCE) * MILLIMETRES_PER_METRE}};
}

QJsonObject SkinSurfaceField::MakeNumberProperty() const
{
    return {{QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("label"), QString::fromUtf8(Label)},
            {QStringLiteral("min"), IsRoughness() == true ? format::MIN_AUTHORED_ROUGHNESS : 0.0},
            {QStringLiteral("max"), 1}};
}

foundation::float64 GetShortestFloat32Decimal(float32 value)
{
    // Nine significant digits round-trip every float32.
    constexpr foundation::int32 FLOAT32_ROUND_TRIP_DIGITS = 9;
    for (foundation::int32 digits = 1; digits < FLOAT32_ROUND_TRIP_DIGITS; ++digits)
    {
        const foundation::float64 candidate =
            QString::number(static_cast<foundation::float64>(value), 'g', digits).toDouble();
        if (static_cast<float32>(candidate) == value)
        {
            return candidate;
        }
    }
    return static_cast<foundation::float64>(value);
}

QJsonObject MakeEyeNumberProperty(const format::EyeField& field)
{
    QString label = QStringLiteral("Wetness");
    if (field.Member == &format::EyeParameters::CorneaIndex)
    {
        label = QStringLiteral("Cornea index of refraction");
    }
    else if (field.Member == &format::EyeParameters::IrisRadius)
    {
        label = QStringLiteral("Iris radius (globe radii)");
    }
    else if (field.Member == &format::EyeParameters::LimbusRadius)
    {
        label = QStringLiteral("Outer limbus radius (globe radii)");
    }
    else if (field.Member == &format::EyeParameters::IrisDepth)
    {
        label = QStringLiteral("Iris depth (globe radii)");
    }
    return {{QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("label"), label},
            {QStringLiteral("min"), GetShortestFloat32Decimal(field.Minimum)},
            {QStringLiteral("max"), GetShortestFloat32Decimal(field.Maximum)}};
}

QJsonObject MakeWorldEye(format::EyeParameters eye)
{
    QJsonObject result;
    for (const format::EyeField& field : format::EYE_FIELDS)
    {
        result.insert(QString::fromLatin1(field.Key), GetShortestFloat32Decimal(eye.*field.Member));
    }
    return result;
}

bool ReadWorldEye(const QJsonObject& eye, QString& outField, QString& outError)
{
    format::EyeParameters parameters;
    if (eye.size() != static_cast<qsizetype>(format::EYE_FIELD_COUNT))
    {
        outError = QStringLiteral("Set the cornea index, iris radius, outer limbus radius, iris depth and wetness.");
        return false;
    }
    for (const format::EyeField& field : format::EYE_FIELDS)
    {
        const QString key = QString::fromLatin1(field.Key);
        const QJsonValue number = eye.value(key);
        const QJsonObject property = MakeEyeNumberProperty(field);
        if (number.isDouble() == false ||
            (number.toDouble() >= property.value(QStringLiteral("min")).toDouble() &&
             number.toDouble() <= property.value(QStringLiteral("max")).toDouble()) == false)
        {
            outField = key;
            outError = QStringLiteral("%1: enter a value from %2 to %3.")
                           .arg(property.value(QStringLiteral("label")).toString(),
                                FormatScalar(field.Minimum),
                                FormatScalar(field.Maximum));
            return false;
        }
        parameters.*field.Member = static_cast<float32>(number.toDouble());
    }
    if (format::IsEyeParametersValid(parameters) == false)
    {
        outField = QStringLiteral("limbus_radius");
        outError = QStringLiteral("Set the outer limbus radius at least %1 globe radii beyond the iris radius.")
                       .arg(FormatScalar(format::MIN_EYE_LAYER_EXTENT));
        return false;
    }
    return true;
}

QJsonObject MakeDefaultSkin(const resources::SceneMaterial* materialOrNull)
{
    // Human skin's normalized-diffusion distance in metres (see the declaration for its derivation).
    constexpr foundation::StaticArray<foundation::float64, format::MATERIAL_RGB_CHANNELS> HUMAN_SKIN_DISTANCE{
        {0.0015, 0.00094, 0.00057}};
    const bool isSkin = materialOrNull != nullptr && materialOrNull->Scattering.Model == format::MaterialModel::Skin;
    QJsonArray distance;
    for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
    {
        distance.append(isSkin == true ? static_cast<foundation::float64>(materialOrNull->Scattering.K[channel])
                                       : HUMAN_SKIN_DISTANCE[channel]);
    }
    return {{QString::fromLatin1(SKIN_DISTANCE_KEY), distance}};
}

QJsonObject CoatingField::MakeNumberProperty() const
{
    return {{QStringLiteral("type"), QStringLiteral("number")},
            {QStringLiteral("label"), QString::fromUtf8(Label)},
            {QStringLiteral("min"), static_cast<foundation::float64>(Minimum)},
            {QStringLiteral("max"), static_cast<foundation::float64>(Maximum)}};
}

QString CoatingField::GetName() const
{
    const QString key = QString::fromLatin1(Key);
    return Channels == nullptr ? key : QStringLiteral("%1/%2").arg(key).arg(Channel);
}

foundation::float32 CoatingField::Read(const content::scene_format::MaterialScattering& scattering) const
{
    return Channels == nullptr ? scattering.*Member : (scattering.*Channels)[Channel];
}

QJsonValue CoatingField::Read(const QJsonObject& coating) const
{
    const QJsonValue value = coating.value(QString::fromLatin1(Key));
    if (Channels == nullptr)
    {
        return value;
    }
    const QJsonArray channels = value.toArray();
    return value.isArray() == true && channels.size() == static_cast<qsizetype>(format::MATERIAL_RGB_CHANNELS)
               ? channels.at(static_cast<qsizetype>(Channel))
               : QJsonValue(QJsonValue::Undefined);
}

void CoatingField::Write(const QJsonValue& value, QJsonObject& inoutCoating) const
{
    const QString key = QString::fromLatin1(Key);
    if (Channels == nullptr)
    {
        inoutCoating.insert(key, value);
        return;
    }
    QJsonArray channels = inoutCoating.value(key).toArray();
    while (channels.size() < static_cast<qsizetype>(format::MATERIAL_RGB_CHANNELS))
    {
        channels.append(0);
    }
    channels.replace(static_cast<qsizetype>(Channel), value);
    inoutCoating.insert(key, channels);
}

foundation::BorrowedView<const CoatingField> GetCoatingFields(format::MaterialModel model) noexcept
{
    if (model == format::MaterialModel::CoatedConductor)
    {
        return COATING_FIELDS;
    }
    if (model == format::MaterialModel::CoatedDiffuse)
    {
        return {COATING_FIELDS, COATED_DIFFUSE_COATING_FIELD_COUNT};
    }
    return {};
}

foundation::BorrowedView<const CoatingField> GetCoatingFields(const QJsonObject& coating) noexcept
{
    return GetCoatingFields(coating.contains(QStringLiteral("conductor_alpha")) == true
                                ? format::MaterialModel::CoatedConductor
                                : format::MaterialModel::CoatedDiffuse);
}

const resources::SceneMaterial* GetSceneObjectMaterialOrNull(const RenderScene& scene, const QString& objectId)
{
    if (scene.Definition == nullptr)
    {
        return nullptr;
    }
    const resources::SceneDefinition& definition = *scene.Definition;
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Id == objectId)
        {
            return object.Surface >= 0 && static_cast<usize>(object.Surface) < definition.Materials.GetSize()
                       ? &definition.Materials[static_cast<usize>(object.Surface)]
                       : nullptr;
        }
    }
    return nullptr;
}

bool DescribeSceneObjectMaterial(const RenderScene& scene,
                                 const QString& objectId,
                                 QVector<MaterialPropertyRow>& outRows)
{
    foundation::int32 surface = 0;
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Id == objectId)
        {
            surface = object.Surface;
        }
    }
    const resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(scene, objectId);
    if (materialOrNull == nullptr)
    {
        return false;
    }
    const resources::SceneDefinition& definition = *scene.Definition;
    const resources::SceneMaterial& material = *materialOrNull;
    QVector<MaterialPropertyRow> rows;
    const std::string_view name = material.Name.View();
    rows.append({QStringLiteral("Name"),
                 name.empty() == true ? GetFallbackMaterialName(surface + 1)
                                      : QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size()))});
    rows.append({QStringLiteral("Model"), DescribeMaterialModel(material.Scattering.Model)});
    if (material.Scattering.Model == format::MaterialModel::Unresolved)
    {
        outRows = foundation::Move(rows);
        return true;
    }
    const foundation::math::Vector3 reflectance = ResolveReflectance(material);
    // A skin slot edits its base colour and roughness beside its scattering distance.
    const bool isSkin = material.Scattering.Model == format::MaterialModel::Skin;
    rows.append(MakeColourRow(QStringLiteral("Reflectance"), reflectance, QStringLiteral("Reflectance, linear RGB")));
    rows.last().IsSkinParameter = isSkin;
    rows.append(
        MakeTextureRow(QStringLiteral("Base colour"), QStringLiteral("Base colour map"), definition, material.Texture));
    if (material.Texture != format::NO_TEXTURE)
    {
        rows.append({QStringLiteral("Addressing"),
                     material.Repeat == true ? QStringLiteral("Repeat") : QStringLiteral("Clamp")});
    }
    const bool isMix = material.Scattering.Model == format::MaterialModel::DiffuseConductorMix;
    const bool isProgram = material.Scattering.Model == format::MaterialModel::Program;
    if (material.Scattering.Model != format::MaterialModel::ProjectBrdf)
    {
        MaterialPropertyRow metallic{isMix == true ? QStringLiteral("Conductor weight") : QStringLiteral("Metallic"),
                                     FormatScalar(material.Metallic)};
        MaterialPropertyRow roughness{QStringLiteral("Roughness"), FormatScalar(material.Roughness)};
        metallic.Detail = isProgram == true ? QStringLiteral("Metallic, an input of the closure program") : QString();
        roughness.Detail = isProgram == true ? QStringLiteral("Roughness, an input of the closure program")
                                             : QStringLiteral("Perceptual roughness, 0.045 to 1");
        rows.append(metallic);
        roughness.IsSkinParameter = isSkin;
        rows.append(roughness);
    }
    const format::MaterialScattering& scattering = material.Scattering;
    if (isProgram == true)
    {
        const format::MaterialProgram& program = material.Program;
        for (usize lobe = 0; lobe < program.LobeCount; ++lobe)
        {
            rows.append({QStringLiteral("Lobe %1").arg(lobe + 1), DescribeProgramLobe(program.Lobes[lobe])});
        }
        rows.append({QStringLiteral("Weights and roughness"),
                     QStringLiteral("%1 instructions over %2 constants")
                         .arg(program.InstructionCount)
                         .arg(program.ConstantCount)});
        rows.append(
            {QStringLiteral("Capabilities"), DescribeCapabilities(format::GetMaterialProgramCapabilities(program))});
        AppendProgramSlabRows(material, reflectance, rows);
    }
    else if (scattering.Model == format::MaterialModel::ProjectBrdf)
    {
        rows.append({QStringLiteral("Lobe weights"), FormatRgb(scattering.Eta)});
        rows.append({QStringLiteral("Lobe powers"), FormatRgb(scattering.K)});
        rows.append({QStringLiteral("Fixed-dimension reflection"),
                     scattering.CoatingThickness == 1 ? QStringLiteral("Declared") : QStringLiteral("Undeclared")});
    }
    else if (format::HasRoughConductorLobe(scattering.Model) == true)
    {
        rows.append({QStringLiteral("IOR η (RGB)"), FormatRgb(scattering.Eta)});
        rows.append({QStringLiteral("Extinction k (RGB)"), FormatRgb(scattering.K)});
        rows.append({QStringLiteral("GGX α (U, V)"),
                     QStringLiteral("%1, %2").arg(FormatScalar(scattering.AlphaU), FormatScalar(scattering.AlphaV))});
        rows.append(DescribeIndexSpectrum(scattering.IndexSpectrum));
    }
    else if (scattering.Model == format::MaterialModel::CoatedDiffuse)
    {
        rows.append({QStringLiteral("Coating IOR"), FormatScalar(scattering.CoatingEta), true});
        rows.append({QStringLiteral("Coating thickness"), FormatScalar(scattering.CoatingThickness), true});
        rows.append({QStringLiteral("Coating GGX α (U, V)"),
                     QStringLiteral("%1, %2").arg(FormatScalar(scattering.AlphaU), FormatScalar(scattering.AlphaV)),
                     true});
    }
    else if (scattering.Model == format::MaterialModel::CoatedConductor)
    {
        // World edits these through the coating fields, which replace the read-only rows.
        rows.append({QStringLiteral("Coating IOR"), FormatScalar(scattering.CoatingEta), true});
        rows.append({QStringLiteral("Coating thickness"), FormatScalar(scattering.CoatingThickness), true});
        rows.append({QStringLiteral("Coating GGX α"), FormatScalar(scattering.AlphaU), true});
        MaterialPropertyRow index{QStringLiteral("Conductor IOR η (RGB)"), FormatRgb(scattering.Eta)};
        index.Detail = QStringLiteral("Complex index outside the coat; the layer divides it by the coating IOR");
        index.IsCoatingParameter = true;
        rows.append(index);
        rows.append({QStringLiteral("Conductor extinction k (RGB)"), FormatRgb(scattering.K), true});
        rows.append({QStringLiteral("Conductor GGX α"), FormatScalar(scattering.AlphaV), true});
    }
    else if (scattering.Model == format::MaterialModel::Dielectric ||
             scattering.Model == format::MaterialModel::ThinDielectric)
    {
        const format::DielectricDispersion dispersion = format::GetDielectricDispersion(scattering);
        MaterialPropertyRow index{QStringLiteral("IOR η"), FormatScalar(dispersion.IndexD)};
        index.Detail = QStringLiteral("Index n_d at the 587.6 nm d line; RGB renderers use it for every channel");
        rows.append(index);
        MaterialPropertyRow abbe{QStringLiteral("Abbe number"),
                                 dispersion.AbbeNumber == 0 ? QStringLiteral("Nondispersive")
                                                            : FormatScalar(dispersion.AbbeNumber)};
        abbe.Detail = QStringLiteral("Dispersion (n_d - 1) / (n_F - n_C); spectral renderers refract each wavelength "
                                     "at its own index");
        rows.append(abbe);
    }
    else if (scattering.Model == format::MaterialModel::HairCard)
    {
        const format::HairCardParameters hair = format::GetHairCardParameters(scattering);
        rows.append({QStringLiteral("Strand direction (°)"), FormatScalar(hair.StrandDirectionDegrees)});
        rows.last().IsHairCardParameter = true;
        MaterialPropertyRow shifts{QStringLiteral("Shifts (°)"),
                                   QStringLiteral("%1 / %2").arg(FormatScalar(hair.PrimaryShiftDegrees),
                                                                 FormatScalar(hair.SecondaryShiftDegrees))};
        shifts.Detail = QStringLiteral("Highlight shifts in degrees, primary / secondary");
        MaterialPropertyRow weights{
            QStringLiteral("Highlights"),
            QStringLiteral("%1 / %2").arg(FormatScalar(hair.PrimaryWeight), FormatScalar(hair.SecondaryWeight))};
        weights.Detail = QStringLiteral("Highlight weights, primary / tinted secondary");
        shifts.IsHairCardParameter = true;
        weights.IsHairCardParameter = true;
        rows.append(shifts);
        rows.append(weights);
    }
    else if (scattering.Model == format::MaterialModel::Skin)
    {
        MaterialPropertyRow distance{QStringLiteral("Scattering (m)"), FormatRgb(scattering.K)};
        distance.Detail = QStringLiteral("Subsurface scattering distance in metres, linear RGB");
        distance.IsSkinParameter = true;
        rows.append(distance);
    }
    const uint32 surfaceTexture = material.SurfaceTexture;
    const QString surfaceMapLabel = QStringLiteral("Surface map");
    MaterialPropertyRow surfaceMap{surfaceMapLabel, DescribeTexture(definition, surfaceTexture)};
    surfaceMap.Detail = DescribeTextureDetail(surfaceMapLabel, definition, surfaceTexture);
    rows.append(surfaceMap);
    if (surfaceTexture != format::NO_TEXTURE && static_cast<usize>(surfaceTexture) < definition.Textures.GetSize())
    {
        rows.last().Detail +=
            QStringLiteral("\nR/G encode tangent-space normal X/Y. B multiplies roughness. A multiplies metallic.");
        const resources::SceneTexture& texture = definition.Textures[surfaceTexture];
        MaterialPropertyRow roughnessMap{QStringLiteral("Roughness map"), QStringLiteral("Blue (B)")};
        roughnessMap.Detail = QStringLiteral("Linear blue channel, multiplied by the material roughness");
        roughnessMap.Thumbnail = MakeSurfaceChannelThumbnail(texture, SURFACE_ROUGHNESS_CHANNEL);
        MaterialPropertyRow metallicMap{QStringLiteral("Metallic map"), QStringLiteral("Alpha (A)")};
        metallicMap.Detail = QStringLiteral("Linear alpha channel, multiplied by the material metallic factor");
        metallicMap.Thumbnail = MakeSurfaceChannelThumbnail(texture, SURFACE_METALLIC_CHANNEL);
        rows.append(roughnessMap);
        rows.append(metallicMap);
    }
    BaseColourRange baseColourRange;
    if (AssessBaseColourRange(definition, material, baseColourRange) == true)
    {
        rows.append(MakeBaseColourRangeRow(baseColourRange));
    }
    if (material.SurfaceTexture != format::NO_TEXTURE)
    {
        rows.append({QStringLiteral("Normal scale"), FormatScalar(material.NormalScale)});
    }
    rows.append({QStringLiteral("Alpha"),
                 material.IsAlphaMasked == true
                     ? QStringLiteral("Masked below %1").arg(FormatScalar(material.AlphaCutoff))
                     : QStringLiteral("Opaque")});
    const bool isEmissive = material.Emission.X > 0 || material.Emission.Y > 0 || material.Emission.Z > 0;
    MaterialPropertyRow emission{QStringLiteral("Emission"),
                                 FormatRgb(material.Emission),
                                 false,
                                 {},
                                 {},
                                 QStringLiteral("Emission, linear RGB in nits")};
    if (isEmissive == true)
    {
        // Emission is in nits and can exceed one; the swatch shows its hue at full brightness.
        const float32 brightest = std::max({material.Emission.X, material.Emission.Y, material.Emission.Z});
        emission.Swatch =
            ConvertLinearToDisplayColour(static_cast<foundation::float64>(material.Emission.X / brightest),
                                         static_cast<foundation::float64>(material.Emission.Y / brightest),
                                         static_cast<foundation::float64>(material.Emission.Z / brightest));
    }
    rows.append(emission);
    if (material.IsEmissionDisplayOnly == true)
    {
        rows.append({QStringLiteral("Resolved emission"), QStringLiteral("Display-only")});
    }
    if (isEmissive == true)
    {
        rows.append({QStringLiteral("Emitting sides"),
                     material.IsEmissionTwoSided == true ? QStringLiteral("Both") : QStringLiteral("Front")});
        if (material.HasEmissionPower == true)
        {
            rows.append({QStringLiteral("Emission power (lm)"), FormatScalar(material.EmissionPower)});
        }
        rows.append(MakeTextureRow(QStringLiteral("Emission map"),
                                   QStringLiteral("Emission map"),
                                   definition,
                                   material.EmissionTexture));
    }
    outRows = rows;
    return true;
}
} // namespace ludus::editor
