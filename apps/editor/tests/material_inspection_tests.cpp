// The World inspector's read-only Material rows describe the decoded material a scene object uses.

#include "internal/material_inspection.h"
#include "internal/material_scattering_check.h"
#include "internal/render_scene.h"

#include <ludus/foundation/base/types.h>

#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/runtime/resources/scene.h>

#include <QLatin1StringView>
#include <QString>
#include <QVector>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;

namespace
{
namespace format = ludus::content::scene_format;
using ludus::foundation::usize;

constexpr QLatin1StringView CONDUCTOR_ID{"00000000-0000-4000-8000-000000000001"};
constexpr QLatin1StringView COATED_ID{"00000000-0000-4000-8000-000000000002"};
constexpr QLatin1StringView LEGACY_ID{"00000000-0000-4000-8000-000000000003"};
/// Objects, and materials, in MakeScene.
constexpr usize OBJECT_COUNT = 3;

/// Value of the row labelled label, or a null string when rows has none.
QString FindValue(const QVector<MaterialPropertyRow>& rows, const QString& label)
{
    for (const MaterialPropertyRow& row : rows)
    {
        if (row.Label == label)
        {
            return row.Value;
        }
    }
    return {};
}
/// The row labelled label, or null when rows has none.
const MaterialPropertyRow* FindRowOrNull(const QVector<MaterialPropertyRow>& rows, const QString& label)
{
    for (const MaterialPropertyRow& row : rows)
    {
        if (row.Label == label)
        {
            return &row;
        }
    }
    return nullptr;
}
/// A cooked scene of three objects: a named textured conductor, an emissive masked coated diffuse
/// with a surface map, and an untextured third material of thirdModel (legacy by default).
/// @param dielectricAbbeNumber The third material's Abbe number when it is a dielectric; zero is nondispersive.
/// @param conductorSpectrum The conductor's measured index spectrum, whose RGB index replaces the authored one.
RenderScene MakeScene(format::MaterialModel thirdModel = format::MaterialModel::MetallicRoughness,
                      ludus::foundation::float32 dielectricAbbeNumber = 0,
                      format::ConductorSpectrum conductorSpectrum = format::ConductorSpectrum::None)
{
    using namespace ludus::foundation;
    SharedPtr<ludus::resources::SceneDefinition> definition;
    REQUIRE(TryMakeShared<ludus::resources::SceneDefinition>(GetSystemAllocationDomain(), definition) ==
            OwnershipStatus::Ok);
    REQUIRE(definition->Textures.TryResize(2) == true);
    definition->Textures[0].Width = 2;
    definition->Textures[0].Height = 1;
    // Two RGBA8 texels, red then blue, so the base colour map has something to show as a thumbnail.
    constexpr usize BASE_TEXTURE_BYTES = 8;
    REQUIRE(definition->Textures[0].Pixels.TryResize(BASE_TEXTURE_BYTES) == true);
    const StaticArray<ludus::foundation::uint8, BASE_TEXTURE_BYTES> texels{{255, 0, 0, 255, 0, 0, 255, 255}};
    for (usize index = 0; index < BASE_TEXTURE_BYTES; ++index)
    {
        definition->Textures[0].Pixels[index] = texels[index];
    }
    definition->Textures[1].Width = 4;
    definition->Textures[1].Height = 4;
    definition->Textures[1].IsLinear = true;
    const usize surfaceTexelCount = static_cast<usize>(definition->Textures[1].Width) * definition->Textures[1].Height;
    REQUIRE(definition->Textures[1].Pixels.TryResize(surfaceTexelCount * format::TEXEL_BYTES) == true);
    const StaticArray<uint8, format::TEXEL_BYTES> surfaceTexel{{128, 128, 192, 0}};
    for (usize index = 0; index < definition->Textures[1].Pixels.GetSize(); ++index)
    {
        definition->Textures[1].Pixels[index] = surfaceTexel[index % format::TEXEL_BYTES];
    }
    // The second texel carries an independent roughness and a nonzero metallic multiplier.
    definition->Textures[1].Pixels[format::TEXEL_BYTES + 2] = 32;
    definition->Textures[1].Pixels[format::TEXEL_BYTES + 3] = 224;
    REQUIRE(definition->Materials.TryResize(OBJECT_COUNT) == true);

    ludus::resources::SceneMaterial& conductor = definition->Materials[0];
    REQUIRE(conductor.Name.Set("brushed_copper") == true);
    conductor.HasSourceMaterial = true;
    conductor.Reflectance = {.5F, .25F, 1};
    conductor.Texture = 0;
    conductor.Repeat = true;
    conductor.Metallic = 1;
    conductor.Roughness = .3F;
    conductor.Scattering.Model = format::MaterialModel::Conductor;
    conductor.Scattering.Eta = {{.2F, .9F, 1.1F}};
    conductor.Scattering.K = {{3.9F, 2.4F, 2.2F}};
    conductor.Scattering.AlphaU = .09F;
    conductor.Scattering.AlphaV = .09F;
    if (conductorSpectrum != format::ConductorSpectrum::None)
    {
        format::SetConductorSpectrumRgbIndex(conductorSpectrum, conductor.Scattering);
        conductor.Scattering.IndexSpectrum = conductorSpectrum;
    }

    ludus::resources::SceneMaterial& coated = definition->Materials[1];
    coated.HasSourceMaterial = true;
    coated.Scattering.Model = format::MaterialModel::CoatedDiffuse;
    coated.Scattering.CoatingEta = 1.5F;
    coated.Scattering.CoatingThickness = .01F;
    coated.Scattering.AlphaU = .001F;
    coated.Scattering.AlphaV = .001F;
    coated.SurfaceTexture = 1;
    coated.NormalScale = 2;
    coated.IsAlphaMasked = true;
    coated.AlphaCutoff = .5F;
    coated.Emission = {10, 20, 0};
    coated.IsEmissionTwoSided = false;
    coated.HasEmissionPower = true;
    coated.EmissionPower = 800;

    ludus::resources::SceneMaterial& legacy = definition->Materials[2];
    legacy.Texture = format::NO_TEXTURE;
    legacy.Scattering.Model = thirdModel;
    if (thirdModel == format::MaterialModel::Dielectric || thirdModel == format::MaterialModel::ThinDielectric)
    {
        legacy.Scattering.Eta = {
            {format::DEFAULT_DIELECTRIC_ETA, format::DEFAULT_DIELECTRIC_ETA, format::DEFAULT_DIELECTRIC_ETA}};
        legacy.Scattering.K = {{dielectricAbbeNumber, 0, 0}};
    }
    if (thirdModel == format::MaterialModel::HairCard)
    {
        format::HairCardParameters hair;
        hair.StrandDirectionDegrees = 90;
        hair.PrimaryShiftDegrees = -8;
        hair.SecondaryShiftDegrees = 12;
        hair.PrimaryWeight = .25F;
        hair.SecondaryWeight = .5F;
        legacy.Scattering = format::MakeHairCardScattering(hair);
    }

    RenderScene scene;
    scene.Definition = definition;
    const StaticArray<QLatin1StringView, OBJECT_COUNT> ids{{CONDUCTOR_ID, COATED_ID, LEGACY_ID}};
    for (usize index = 0; index < OBJECT_COUNT; ++index)
    {
        PreviewObject object;
        object.Id = QString(ids[index]);
        object.Surface = static_cast<ludus::foundation::int32>(index);
        scene.Objects.append(object);
    }
    return scene;
}
} // namespace

TEST_CASE("Material inspection names a conductor's measured index spectrum", "[editor][world][material]")
{
    const RenderScene scene = MakeScene(format::MaterialModel::MetallicRoughness, 0, format::ConductorSpectrum::Copper);
    QVector<MaterialPropertyRow> rows;
    REQUIRE(DescribeSceneObjectMaterial(scene, QString(CONDUCTOR_ID), rows) == true);
    CHECK(FindValue(rows, QStringLiteral("Index spectrum")) == QStringLiteral("Measured copper"));
    // Only rough conductor lobes carry the row.
    REQUIRE(DescribeSceneObjectMaterial(scene, QString(LEGACY_ID), rows) == true);
    CHECK(FindValue(rows, QStringLiteral("Index spectrum")).isNull() == true);
}

TEST_CASE("Material inspection follows the scattering model of the selected object", "[editor][world][material]")
{
    const RenderScene scene = MakeScene();
    QVector<MaterialPropertyRow> rows;
    REQUIRE(DescribeSceneObjectMaterial(scene, QString(CONDUCTOR_ID), rows) == true);
    CHECK(FindValue(rows, QStringLiteral("Name")) == QStringLiteral("brushed_copper"));
    CHECK(FindValue(rows, QStringLiteral("Model")) == QStringLiteral("Conductor"));
    CHECK(FindValue(rows, QStringLiteral("Reflectance")) == QStringLiteral("0.5, 0.25, 1"));
    CHECK(FindValue(rows, QStringLiteral("Base colour")) == QStringLiteral("2 × 1 · sRGB"));
    CHECK(FindValue(rows, QStringLiteral("Addressing")) == QStringLiteral("Repeat"));
    CHECK(FindValue(rows, QStringLiteral("Metallic")) == QStringLiteral("1"));
    CHECK(FindValue(rows, QStringLiteral("Roughness")) == QStringLiteral("0.3"));
    CHECK(FindValue(rows, QStringLiteral("IOR η (RGB)")) == QStringLiteral("0.2, 0.9, 1.1"));
    CHECK(FindValue(rows, QStringLiteral("Extinction k (RGB)")) == QStringLiteral("3.9, 2.4, 2.2"));
    CHECK(FindValue(rows, QStringLiteral("GGX α (U, V)")) == QStringLiteral("0.09, 0.09"));
    CHECK(FindValue(rows, QStringLiteral("Index spectrum")) == QStringLiteral("RGB"));
    CHECK(FindValue(rows, QStringLiteral("Coating IOR")).isNull() == true);
    CHECK(FindValue(rows, QStringLiteral("Surface map")) == QStringLiteral("None"));
    CHECK(FindValue(rows, QStringLiteral("Normal scale")).isNull() == true);
    CHECK(FindValue(rows, QStringLiteral("Alpha")) == QStringLiteral("Opaque"));
    CHECK(FindValue(rows, QStringLiteral("Emission")) == QStringLiteral("0, 0, 0"));
    CHECK(FindValue(rows, QStringLiteral("Emitting sides")).isNull() == true);

    REQUIRE(DescribeSceneObjectMaterial(scene, QString(COATED_ID), rows) == true);
    // An unnamed material is called by its position instead of "(unnamed)".
    CHECK(FindValue(rows, QStringLiteral("Name")) == QStringLiteral("Material 2"));
    CHECK(FindValue(rows, QStringLiteral("Name")) == GetFallbackMaterialName(2));
    CHECK(FindValue(rows, QStringLiteral("Model")) == QStringLiteral("Coated diffuse"));
    CHECK(FindValue(rows, QStringLiteral("Base colour")) == QStringLiteral("None"));
    CHECK(FindValue(rows, QStringLiteral("Addressing")).isNull() == true);
    CHECK(FindValue(rows, QStringLiteral("IOR η (RGB)")).isNull() == true);
    CHECK(FindValue(rows, QStringLiteral("Coating IOR")) == QStringLiteral("1.5"));
    CHECK(FindValue(rows, QStringLiteral("Coating thickness")) == QStringLiteral("0.01"));
    CHECK(FindValue(rows, QStringLiteral("Coating GGX α (U, V)")) == QStringLiteral("0.001, 0.001"));
    CHECK(FindValue(rows, QStringLiteral("Surface map")) == QStringLiteral("4 × 4 · linear"));
    CHECK(FindValue(rows, QStringLiteral("Normal scale")) == QStringLiteral("2"));
    CHECK(FindValue(rows, QStringLiteral("Alpha")) == QStringLiteral("Masked below 0.5"));
    CHECK(FindValue(rows, QStringLiteral("Emission")) == QStringLiteral("10, 20, 0"));
    CHECK(FindValue(rows, QStringLiteral("Emitting sides")) == QStringLiteral("Front"));
    CHECK(FindValue(rows, QStringLiteral("Emission power (lm)")) == QStringLiteral("800"));
    CHECK(FindValue(rows, QStringLiteral("Emission map")) == QStringLiteral("None"));

    // A legacy material without source parameters renders black when it has no texture.
    REQUIRE(DescribeSceneObjectMaterial(scene, QString(LEGACY_ID), rows) == true);
    CHECK(FindValue(rows, QStringLiteral("Model")) == QStringLiteral("Metallic-roughness"));
    CHECK(FindValue(rows, QStringLiteral("Reflectance")) == QStringLiteral("0, 0, 0"));
}

TEST_CASE("Material inspection offers swatches and thumbnails beside the numbers", "[editor][world][material]")
{
    const RenderScene scene = MakeScene();
    QVector<MaterialPropertyRow> rows;
    REQUIRE(DescribeSceneObjectMaterial(scene, QString(CONDUCTOR_ID), rows) == true);
    const MaterialPropertyRow* reflectanceOrNull = FindRowOrNull(rows, QStringLiteral("Reflectance"));
    REQUIRE(reflectanceOrNull != nullptr);
    CHECK(reflectanceOrNull->Swatch.isValid() == true);
    // 0.5 linear is about 188 as displayed, so the swatch is not the raw number scaled to 255.
    CHECK(reflectanceOrNull->Swatch.red() > 180);
    CHECK(reflectanceOrNull->Swatch.red() < 195);
    const MaterialPropertyRow* baseOrNull = FindRowOrNull(rows, QStringLiteral("Base colour"));
    REQUIRE(baseOrNull != nullptr);
    CHECK(baseOrNull->Thumbnail.isNull() == false);
    CHECK(baseOrNull->Thumbnail.width() <= MATERIAL_THUMBNAIL_EXTENT);
    CHECK(baseOrNull->Thumbnail.height() <= MATERIAL_THUMBNAIL_EXTENT);
    const MaterialPropertyRow* surfaceOrNull = FindRowOrNull(rows, QStringLiteral("Surface map"));
    REQUIRE(surfaceOrNull != nullptr);
    CHECK(surfaceOrNull->Thumbnail.isNull() == true);
    CHECK(FindRowOrNull(rows, QStringLiteral("Roughness map")) == nullptr);
    CHECK(FindRowOrNull(rows, QStringLiteral("Metallic map")) == nullptr);
    // A material that emits nothing shows no emission swatch; an emitter does.
    const MaterialPropertyRow* dormantOrNull = FindRowOrNull(rows, QStringLiteral("Emission"));
    REQUIRE(dormantOrNull != nullptr);
    CHECK(dormantOrNull->Swatch.isValid() == false);
    REQUIRE(DescribeSceneObjectMaterial(scene, QString(COATED_ID), rows) == true);
    const MaterialPropertyRow* emitterOrNull = FindRowOrNull(rows, QStringLiteral("Emission"));
    REQUIRE(emitterOrNull != nullptr);
    CHECK(emitterOrNull->Swatch.isValid() == true);
}

TEST_CASE("Material inspection previews cooked surface multipliers independently", "[editor][world][material]")
{
    QVector<MaterialPropertyRow> rows;
    REQUIRE(DescribeSceneObjectMaterial(MakeScene(), QString(COATED_ID), rows) == true);
    const MaterialPropertyRow* surfaceOrNull = FindRowOrNull(rows, QStringLiteral("Surface map"));
    REQUIRE(surfaceOrNull != nullptr);
    CHECK(surfaceOrNull->Detail.contains(QStringLiteral("R/G encode tangent-space normal X/Y")) == true);
    const MaterialPropertyRow* roughnessOrNull = FindRowOrNull(rows, QStringLiteral("Roughness map"));
    REQUIRE(roughnessOrNull != nullptr);
    CHECK(roughnessOrNull->Value == QStringLiteral("Blue (B)"));
    REQUIRE(roughnessOrNull->Thumbnail.isNull() == false);
    CHECK(roughnessOrNull->Thumbnail.pixelColor(0, 0) == QColor(192, 192, 192));
    CHECK(roughnessOrNull->Thumbnail.pixelColor(1, 0) == QColor(32, 32, 32));
    const MaterialPropertyRow* metallicOrNull = FindRowOrNull(rows, QStringLiteral("Metallic map"));
    REQUIRE(metallicOrNull != nullptr);
    CHECK(metallicOrNull->Value == QStringLiteral("Alpha (A)"));
    REQUIRE(metallicOrNull->Thumbnail.isNull() == false);
    CHECK(metallicOrNull->Thumbnail.pixelColor(0, 0) == QColor(0, 0, 0));
    CHECK(metallicOrNull->Thumbnail.pixelColor(1, 0) == QColor(224, 224, 224));
}

TEST_CASE("Material inspection names dielectrics and their index", "[editor][world][material]")
{
    QVector<MaterialPropertyRow> rows;
    REQUIRE(DescribeSceneObjectMaterial(MakeScene(format::MaterialModel::Dielectric), QString(LEGACY_ID), rows) ==
            true);
    CHECK(FindValue(rows, QStringLiteral("Model")) == QStringLiteral("Dielectric"));
    CHECK(FindValue(rows, QStringLiteral("IOR η")) == QStringLiteral("1.5"));
    CHECK(FindValue(rows, QStringLiteral("Abbe number")) == QStringLiteral("Nondispersive"));
    CHECK(FindValue(rows, QStringLiteral("Coating IOR")).isNull() == true);

    // A dispersive glass shows its declared Abbe number beside n_d.
    REQUIRE(DescribeSceneObjectMaterial(MakeScene(format::MaterialModel::Dielectric, 25.7F),
                                        QString(LEGACY_ID),
                                        rows) == true);
    CHECK(FindValue(rows, QStringLiteral("IOR η")) == QStringLiteral("1.5"));
    CHECK(FindValue(rows, QStringLiteral("Abbe number")) == QStringLiteral("25.7"));

    REQUIRE(DescribeSceneObjectMaterial(MakeScene(format::MaterialModel::ThinDielectric), QString(LEGACY_ID), rows) ==
            true);
    CHECK(FindValue(rows, QStringLiteral("Model")) == QStringLiteral("Thin dielectric"));
    CHECK(FindValue(rows, QStringLiteral("IOR η")) == QStringLiteral("1.5"));
}

TEST_CASE("Material inspection lists a hair card's strand controls", "[editor][world][material][hair-card]")
{
    QVector<MaterialPropertyRow> rows;
    REQUIRE(DescribeSceneObjectMaterial(MakeScene(format::MaterialModel::HairCard), QString(LEGACY_ID), rows) == true);
    CHECK(FindValue(rows, QStringLiteral("Model")) == QStringLiteral("Hair card"));
    CHECK(FindValue(rows, QStringLiteral("Strand direction (°)")) == QStringLiteral("90"));
    CHECK(FindValue(rows, QStringLiteral("Shifts (°)")) == QStringLiteral("-8 / 12"));
    CHECK(FindValue(rows, QStringLiteral("Highlights")) == QStringLiteral("0.25 / 0.5"));
    CHECK(FindValue(rows, QStringLiteral("IOR η")).isNull() == true);
}

TEST_CASE("Material inspection preserves output without a cooked definition or object", "[editor][world][material]")
{
    const QVector<MaterialPropertyRow> previous = {{QStringLiteral("Model"), QStringLiteral("Diffuse")}};
    QVector<MaterialPropertyRow> rows = previous;
    RenderScene scene = MakeScene();
    CHECK(DescribeSceneObjectMaterial(scene, QStringLiteral("missing"), rows) == false);
    CHECK(rows.size() == previous.size());
    CHECK(rows[0].Value == previous[0].Value);
    scene.Objects[0].Surface = 7;
    CHECK(DescribeSceneObjectMaterial(scene, QString(CONDUCTOR_ID), rows) == false);
    scene.Definition = {};
    CHECK(DescribeSceneObjectMaterial(scene, QString(COATED_ID), rows) == false);
    CHECK(rows[0].Value == previous[0].Value);
}

namespace
{
constexpr QLatin1StringView RANGE_ID{"00000000-0000-4000-8000-000000000004"};
/// Byte count of one RGBA8 texel in the range fixtures.
constexpr usize RANGE_TEXEL_BYTES = format::TEXEL_BYTES;

/// Append a width × 1 texture whose texel i has grey colour greys[i] and alpha alphas[i]; returns its index.
ludus::foundation::uint32 AppendRangeTexture(ludus::resources::SceneDefinition& inoutDefinition,
                                             const QVector<ludus::foundation::uint8>& greys,
                                             const QVector<ludus::foundation::uint8>& alphas,
                                             bool isLinear)
{
    REQUIRE(greys.size() == alphas.size());
    const usize index = inoutDefinition.Textures.GetSize();
    REQUIRE(inoutDefinition.Textures.TryResize(index + 1) == true);
    ludus::resources::SceneTexture& texture = inoutDefinition.Textures[index];
    texture.Width = static_cast<ludus::foundation::uint32>(greys.size());
    texture.Height = 1;
    texture.IsLinear = isLinear;
    REQUIRE(texture.Pixels.TryResize(static_cast<usize>(greys.size()) * RANGE_TEXEL_BYTES) == true);
    for (qsizetype texel = 0; texel < greys.size(); ++texel)
    {
        const usize offset = static_cast<usize>(texel) * RANGE_TEXEL_BYTES;
        texture.Pixels[offset] = greys[texel];
        texture.Pixels[offset + 1] = greys[texel];
        texture.Pixels[offset + 2] = greys[texel];
        texture.Pixels[offset + 3] = alphas[texel];
    }
    return static_cast<ludus::foundation::uint32>(index);
}

/// A cooked scene of one metallic/roughness object, RANGE_ID, whose material a test fills in.
RenderScene MakeRangeScene(ludus::foundation::SharedPtr<ludus::resources::SceneDefinition>& outDefinition)
{
    using namespace ludus::foundation;
    REQUIRE(TryMakeShared<ludus::resources::SceneDefinition>(GetSystemAllocationDomain(), outDefinition) ==
            OwnershipStatus::Ok);
    REQUIRE(outDefinition->Materials.TryResize(1) == true);
    ludus::resources::SceneMaterial& material = outDefinition->Materials[0];
    material.HasSourceMaterial = true;
    material.Scattering.Model = format::MaterialModel::MetallicRoughness;
    RenderScene scene;
    scene.Definition = outDefinition;
    PreviewObject object;
    object.Id = QString(RANGE_ID);
    object.Surface = 0;
    scene.Objects.append(object);
    return scene;
}
} // namespace

TEST_CASE("Base colour range sorts non-metal samples by the PBR Guide's brightness range",
          "[editor][world][material][pbr-range]")
{
    ludus::foundation::SharedPtr<ludus::resources::SceneDefinition> definition;
    const RenderScene scene = MakeRangeScene(definition);
    ludus::resources::SceneMaterial& material = definition->Materials[0];
    // Below 30, between 30 and 50, mid grey and above 240; the white factor keeps the sRGB codes as authored.
    material.Texture = AppendRangeTexture(*definition, {20, 40, 128, 250}, {255, 255, 255, 255}, false);
    BaseColourRange range;
    REQUIRE(AssessBaseColourRange(*definition, material, range) == true);
    CHECK(range.SampleCount == 4);
    CHECK(range.NonMetalCount == 4);
    CHECK(range.DarkCount == 1);
    CHECK(range.StrictDarkCount == 2);
    CHECK(range.BrightCount == 1);
    CHECK(range.RawMetalCount == 0);
    CHECK(range.TransitionCount == 0);

    QVector<MaterialPropertyRow> rows;
    REQUIRE(DescribeSceneObjectMaterial(scene, QString(RANGE_ID), rows) == true);
    const MaterialPropertyRow* rowOrNull = FindRowOrNull(rows, QStringLiteral("Colour range"));
    REQUIRE(rowOrNull != nullptr);
    CHECK(rowOrNull->Value == QStringLiteral("25% too dark · 25% too bright"));
    // The failure names its counts and the repair.
    CHECK(rowOrNull->Detail.contains(QStringLiteral("Non-metal: 4 samples; 1 below 30, 2 below 50, 1 above 240.")) ==
          true);
    CHECK(rowOrNull->Detail.contains(QStringLiteral("re-import")) == true);

    // The ends of the tolerant range are inside it despite the sRGB transfer's rounding.
    material.Texture = AppendRangeTexture(*definition, {30, 240}, {255, 255}, false);
    REQUIRE(AssessBaseColourRange(*definition, material, range) == true);
    CHECK(range.DarkCount == 0);
    CHECK(range.StrictDarkCount == 1);
    CHECK(range.BrightCount == 0);
    REQUIRE(DescribeSceneObjectMaterial(scene, QString(RANGE_ID), rows) == true);
    rowOrNull = FindRowOrNull(rows, QStringLiteral("Colour range"));
    REQUIRE(rowOrNull != nullptr);
    CHECK(rowOrNull->Value == QStringLiteral("Within the tolerant range"));
    CHECK(rowOrNull->Detail.contains(QStringLiteral("re-import")) == false);

    // The linear factor scales the decoded map: half of linear 0.5 grey (code 188) is code 137, within range.
    material.Texture = AppendRangeTexture(*definition, {188}, {255}, false);
    material.Reflectance = {.5F, .5F, .5F};
    REQUIRE(AssessBaseColourRange(*definition, material, range) == true);
    CHECK(range.StrictDarkCount == 0);
    CHECK(range.BrightCount == 0);
}

TEST_CASE("Base colour range checks raw metal and skips transitional metallic", "[editor][world][material][pbr-range]")
{
    ludus::foundation::SharedPtr<ludus::resources::SceneDefinition> definition;
    const RenderScene scene = MakeRangeScene(definition);
    ludus::resources::SceneMaterial& material = definition->Materials[0];
    material.Metallic = 1;
    // Bright and dim raw metal (metallic codes 255 and 235), then a dirt-like blend at 128.
    material.Texture = AppendRangeTexture(*definition, {200, 100, 60}, {255, 255, 255}, false);
    material.SurfaceTexture = AppendRangeTexture(*definition, {128, 128, 128}, {255, 235, 128}, true);
    BaseColourRange range;
    REQUIRE(AssessBaseColourRange(*definition, material, range) == true);
    CHECK(range.SampleCount == 3);
    CHECK(range.NonMetalCount == 0);
    CHECK(range.RawMetalCount == 2);
    CHECK(range.DimMetalCount == 1);
    CHECK(range.TransitionCount == 1);
    QVector<MaterialPropertyRow> rows;
    REQUIRE(DescribeSceneObjectMaterial(scene, QString(RANGE_ID), rows) == true);
    CHECK(FindValue(rows, QStringLiteral("Colour range")) == QStringLiteral("50% of raw metal too dim"));

    // Only transitional metallic: nothing is compared, and the row says so.
    material.Metallic = .5F;
    material.SurfaceTexture = format::NO_TEXTURE;
    REQUIRE(DescribeSceneObjectMaterial(scene, QString(RANGE_ID), rows) == true);
    CHECK(FindValue(rows, QStringLiteral("Colour range")) == QStringLiteral("Not checked: metallic between ranges"));

    // A Diffuse material has no metallic lobe, so the same record is all non-metal.
    material.Scattering.Model = format::MaterialModel::Diffuse;
    REQUIRE(AssessBaseColourRange(*definition, material, range) == true);
    CHECK(range.NonMetalCount == 3);
    CHECK(range.RawMetalCount == 0);
}

TEST_CASE("Base colour range skips masked texels and bounds its samples", "[editor][world][material][pbr-range]")
{
    ludus::foundation::SharedPtr<ludus::resources::SceneDefinition> definition;
    static_cast<void>(MakeRangeScene(definition));
    ludus::resources::SceneMaterial& material = definition->Materials[0];
    material.IsAlphaMasked = true;
    material.AlphaCutoff = .5F;
    // The black texel is cut out, so only the mid grey is compared.
    material.Texture = AppendRangeTexture(*definition, {0, 128}, {0, 255}, false);
    BaseColourRange range;
    REQUIRE(AssessBaseColourRange(*definition, material, range) == true);
    CHECK(range.SampleCount == 2);
    CHECK(range.NonMetalCount == 1);
    CHECK(range.DarkCount == 0);

    // A map wider than the sample grid is sampled at most BASE_COLOUR_RANGE_SAMPLE_EXTENT times along that axis.
    material.IsAlphaMasked = false;
    const QVector<ludus::foundation::uint8> wide(static_cast<qsizetype>(2 * BASE_COLOUR_RANGE_SAMPLE_EXTENT), 128);
    material.Texture = AppendRangeTexture(*definition, wide, wide, false);
    REQUIRE(AssessBaseColourRange(*definition, material, range) == true);
    CHECK(range.SampleCount == BASE_COLOUR_RANGE_SAMPLE_EXTENT);

    // An untextured material is one sample of its factor.
    material.Texture = format::NO_TEXTURE;
    material.Reflectance = {0, 0, 0};
    REQUIRE(AssessBaseColourRange(*definition, material, range) == true);
    CHECK(range.SampleCount == 1);
    CHECK(range.DarkCount == 1);
}

TEST_CASE("Base colour range preserves output for other models and malformed textures",
          "[editor][world][material][pbr-range]")
{
    ludus::foundation::SharedPtr<ludus::resources::SceneDefinition> definition;
    static_cast<void>(MakeRangeScene(definition));
    ludus::resources::SceneMaterial& material = definition->Materials[0];
    material.Texture = AppendRangeTexture(*definition, {20}, {255}, false);
    BaseColourRange range;
    range.SampleCount = 7;
    material.Texture = 9;
    CHECK(AssessBaseColourRange(*definition, material, range) == false);
    CHECK(range.SampleCount == 7);
    material.Texture = 0;
    REQUIRE(definition->Textures[0].Pixels.TryResize(1) == true);
    CHECK(AssessBaseColourRange(*definition, material, range) == false);
    CHECK(range.SampleCount == 7);

    // A conductor's base colour is not metallic/roughness data; its inspector has no range row.
    const RenderScene other = MakeScene();
    QVector<MaterialPropertyRow> rows;
    REQUIRE(DescribeSceneObjectMaterial(other, QString(CONDUCTOR_ID), rows) == true);
    CHECK(FindRowOrNull(rows, QStringLiteral("Colour range")) == nullptr);
}

TEST_CASE("The sharpest white project BRDF stays within the scattering integral tolerance",
          "[editor][scattering-check]")
{
    ludus::resources::SceneMaterial white;
    white.HasSourceMaterial = true;
    white.Scattering.Model = format::MaterialModel::ProjectBrdf;
    white.Scattering.CoatingThickness = 1;
    white.Roughness = format::MIN_ROUGHNESS;
    for (ludus::foundation::float32& power : white.Scattering.K)
    {
        power = format::LUDUS_PROJECT_BRDF_MAX_POWER;
    }
    ludus::resources::SceneDefinition definition;
    const QString report = CheckMaterialScattering(definition, white);
    INFO(report.toStdString());
    CHECK(report.startsWith(QStringLiteral("PASS")) == true);
    CHECK(report.count(QStringLiteral("uniform pass")) == 3);
    CHECK(report.count(QStringLiteral("reciprocity pass")) == 3);

    white.Texture = AppendRangeTexture(definition, {255, 255}, {255, 255}, false);
    CHECK(CheckMaterialScattering(definition, white) == report);
    definition.Textures[white.Texture].Pixels[format::TEXEL_BYTES] = 0;
    CHECK(CheckMaterialScattering(definition, white).contains(QStringLiteral("unavailable")) == true);
    white.Texture = 1;
    CHECK(CheckMaterialScattering(definition, white).contains(QStringLiteral("unavailable")) == true);
}
