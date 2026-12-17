#pragma once

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace ludus::resources
{
struct SceneDefinition;
struct SceneMaterial;
} // namespace ludus::resources

namespace ludus::editor
{
struct RenderScene;

[[nodiscard]] QJsonObject MakeProjectBrdfRoughnessProperty();

/// Material model label shared by the inspector and diagnostics.
[[nodiscard]] QString DescribeMaterialModel(content::scene_format::MaterialModel model);

/// One editable field of a World coating instance: a scalar member of the coat or conductor, or one RGB channel of
/// the conductor's index or extinction. Key names the member of the slot's "coating" object; a channel field reads
/// and writes element Channel of the array stored under Key. The scene cook reads the same names.
struct CoatingField final
{
    const char* Key;   ///< Member of the coating object.
    const char* Label; ///< Field label and the name its rejection names.
    /// Scalar member of MaterialScattering, or nullptr for a channel field.
    foundation::float32 content::scene_format::MaterialScattering::* Member;
    /// RGB member of MaterialScattering of a channel field, or nullptr for a scalar field.
    foundation::StaticArray<foundation::float32, content::scene_format::MATERIAL_RGB_CHANNELS>
        content::scene_format::MaterialScattering::* Channels;
    foundation::usize Channel; ///< Element of Channels; zero for a scalar field.
    foundation::float32 Minimum;
    foundation::float32 Maximum;

    /// Number property with this field's label and bounds, for WorldDocument::ParseValue.
    [[nodiscard]] QJsonObject MakeNumberProperty() const;
    /// Unique name of the field, for widget object names: Key, or Key and the channel index.
    [[nodiscard]] QString GetName() const;
    /// Read the field's value from a record's scattering.
    [[nodiscard]] foundation::float32 Read(const content::scene_format::MaterialScattering& scattering) const;
    /// Read the field's value from a coating object; Undefined when absent.
    [[nodiscard]] QJsonValue Read(const QJsonObject& coating) const;
    /// Write the field's value into a coating object, keeping the other channels of its array.
    void Write(const QJsonValue& value, QJsonObject& inoutCoating) const;
};

/// Smallest conductor index the World fields accept. Measured metals stay above it (silver's blue index is near
/// 0.13); the scene format admits any positive index.
inline constexpr foundation::float32 MIN_FIELD_CONDUCTOR_ETA = 0.001F;

/// The coat fields of every coated model, then a coated conductor's conductor fields. The coat alpha is AlphaU; a
/// coated diffuse also stores it in AlphaV, a coated conductor stores its conductor alpha there. Bounds are the
/// reference coating's admission limits.
inline const CoatingField COATING_FIELDS[] = {
    {"alpha",
     "Coating GGX alpha",
     &content::scene_format::MaterialScattering::AlphaU,
     nullptr,
     0,
     content::scene_format::LUDUS_COATING_MIN_ALPHA,
     1},
    {"eta",
     "Coating IOR",
     &content::scene_format::MaterialScattering::CoatingEta,
     nullptr,
     0,
     1,
     content::scene_format::MAX_MATERIAL_OPTICAL_CONSTANT},
    {"thickness",
     "Coating optical thickness",
     &content::scene_format::MaterialScattering::CoatingThickness,
     nullptr,
     0,
     0,
     content::scene_format::MAX_MATERIAL_OPTICAL_CONSTANT},
    {"conductor_alpha",
     "Conductor GGX alpha",
     &content::scene_format::MaterialScattering::AlphaV,
     nullptr,
     0,
     content::scene_format::MIN_MATERIAL_ALPHA,
     1},
    {"conductor_eta",
     "Conductor IOR η red",
     nullptr,
     &content::scene_format::MaterialScattering::Eta,
     0,
     MIN_FIELD_CONDUCTOR_ETA,
     content::scene_format::MAX_MATERIAL_OPTICAL_CONSTANT},
    {"conductor_eta",
     "Conductor IOR η green",
     nullptr,
     &content::scene_format::MaterialScattering::Eta,
     1,
     MIN_FIELD_CONDUCTOR_ETA,
     content::scene_format::MAX_MATERIAL_OPTICAL_CONSTANT},
    {"conductor_eta",
     "Conductor IOR η blue",
     nullptr,
     &content::scene_format::MaterialScattering::Eta,
     2,
     MIN_FIELD_CONDUCTOR_ETA,
     content::scene_format::MAX_MATERIAL_OPTICAL_CONSTANT},
    {"conductor_k",
     "Conductor extinction k red",
     nullptr,
     &content::scene_format::MaterialScattering::K,
     0,
     0,
     content::scene_format::MAX_MATERIAL_OPTICAL_CONSTANT},
    {"conductor_k",
     "Conductor extinction k green",
     nullptr,
     &content::scene_format::MaterialScattering::K,
     1,
     0,
     content::scene_format::MAX_MATERIAL_OPTICAL_CONSTANT},
    {"conductor_k",
     "Conductor extinction k blue",
     nullptr,
     &content::scene_format::MaterialScattering::K,
     2,
     0,
     content::scene_format::MAX_MATERIAL_OPTICAL_CONSTANT},
};
/// Number of COATING_FIELDS a coated diffuse edits: its coat.
inline constexpr foundation::usize COATED_DIFFUSE_COATING_FIELD_COUNT = 3;
/// Members of a coated conductor's coating object: the three coat scalars, the conductor alpha and two RGB arrays.
inline constexpr foundation::usize COATED_CONDUCTOR_COATING_MEMBER_COUNT = 6;

/// The coating fields a coated model edits: the coat, and for a coated conductor also its conductor. Empty for
/// other models.
[[nodiscard]] foundation::BorrowedView<const CoatingField>
GetCoatingFields(content::scene_format::MaterialModel model) noexcept;

/// The coating fields that a coating object holds: a coated conductor's when it has a conductor alpha, otherwise a
/// coated diffuse's.
[[nodiscard]] foundation::BorrowedView<const CoatingField> GetCoatingFields(const QJsonObject& coating) noexcept;

/// One editable strand control of a World hair-card slot, stored under Key in the slot's "hair_card" object.
struct HairCardField final
{
    const char* Key;
    const char* Label;
    foundation::float32 content::scene_format::HairCardParameters::* Member;
    foundation::float32 Minimum;
    foundation::float32 Maximum;

    /// Number property with this field's label and bounds, for WorldDocument::ParseValue.
    [[nodiscard]] QJsonObject MakeNumberProperty() const;
};

/// The strand controls of a World hair-card slot, in the order the inspector lists them. Bounds are the
/// scene format's admission limits.
inline const HairCardField HAIR_CARD_FIELDS[] = {
    {"strand_direction_degrees",
     "Strand direction (°)",
     &content::scene_format::HairCardParameters::StrandDirectionDegrees,
     -content::scene_format::MAX_HAIR_CARD_STRAND_DEGREES,
     content::scene_format::MAX_HAIR_CARD_STRAND_DEGREES},
    {"primary_shift_degrees",
     "Primary highlight shift (°)",
     &content::scene_format::HairCardParameters::PrimaryShiftDegrees,
     -content::scene_format::MAX_HAIR_CARD_SHIFT_DEGREES,
     content::scene_format::MAX_HAIR_CARD_SHIFT_DEGREES},
    {"secondary_shift_degrees",
     "Secondary highlight shift (°)",
     &content::scene_format::HairCardParameters::SecondaryShiftDegrees,
     -content::scene_format::MAX_HAIR_CARD_SHIFT_DEGREES,
     content::scene_format::MAX_HAIR_CARD_SHIFT_DEGREES},
    {"primary_weight", "Primary highlight weight", &content::scene_format::HairCardParameters::PrimaryWeight, 0, 1},
    {"secondary_weight",
     "Tinted secondary highlight weight",
     &content::scene_format::HairCardParameters::SecondaryWeight,
     0,
     1},
};

/// Key of a hair-card slot's optional mask cutoff override; only masked materials accept it.
inline constexpr const char* HAIR_CARD_CUTOFF_KEY = "alpha_cutoff";

/// Number property of the hair-card mask cutoff, in [0, 1].
[[nodiscard]] QJsonObject MakeHairCardCutoffProperty();

/// A "hair_card" slot object with every strand control at its scene-format default and no cutoff override.
[[nodiscard]] QJsonObject MakeDefaultHairCard();

/// Key of a World skin slot's scattering distance in its "skin" object: linear RGB metres, as in the scene source
/// format.
inline constexpr const char* SKIN_DISTANCE_KEY = "scattering_distance";
/// The inspector edits skin scattering distances in millimetres; slots store metres.
inline constexpr foundation::float64 MILLIMETRES_PER_METRE = 1000;

/// One channel of a World skin slot's scattering distance, edited in millimetres.
struct SkinDistanceField final
{
    const char* Key;   ///< Field key below "scene/skin/".
    const char* Label; ///< Short inspector label.
    foundation::usize Channel;

    /// Number property in millimetres, bounded by content::scene_format::MAX_SKIN_SCATTERING_DISTANCE.
    [[nodiscard]] QJsonObject MakeNumberProperty() const;
};

/// The red, green and blue scattering-distance fields of a World skin slot, in that order.
inline const foundation::StaticArray<SkinDistanceField, content::scene_format::MATERIAL_RGB_CHANNELS>
    SKIN_DISTANCE_FIELDS{{
        {"scattering_red_mm", "Scattering red (mm)", 0},
        {"scattering_green_mm", "Scattering green (mm)", 1},
        {"scattering_blue_mm", "Scattering blue (mm)", 2},
    }};

/// Key of a World skin slot's optional linear RGB base colour in its "skin" object, in [0, 1] as in the scene source
/// format. It replaces the inherited material's reflectance, which scales the base colour map.
inline constexpr const char* SKIN_BASE_COLOR_KEY = "base_color";
/// Key of a World skin slot's optional perceptual roughness in its "skin" object, in
/// [content::scene_format::MIN_AUTHORED_ROUGHNESS, 1].
inline constexpr const char* SKIN_ROUGHNESS_KEY = "roughness";
/// SkinSurfaceField::Channel of the roughness field; the base colour fields use their colour channel.
inline constexpr foundation::usize SKIN_ROUGHNESS_CHANNEL = content::scene_format::MATERIAL_RGB_CHANNELS;
/// Base colour channels and the roughness.
inline constexpr foundation::usize SKIN_SURFACE_FIELD_COUNT = content::scene_format::MATERIAL_RGB_CHANNELS + 1;

/// One surface value of a World skin slot, edited beside its scattering distance: a base colour channel or the
/// roughness. A slot without the key inherits the value from its imported material.
struct SkinSurfaceField final
{
    const char* Key;           ///< Field key below "scene/skin/".
    const char* Label;         ///< Short inspector label.
    foundation::usize Channel; ///< Base colour channel, or SKIN_ROUGHNESS_CHANNEL.

    /// Report whether this field edits the roughness rather than a base colour channel.
    [[nodiscard]] bool IsRoughness() const noexcept
    {
        return Channel == SKIN_ROUGHNESS_CHANNEL;
    }
    /// Number property bounded as the scene format admits the value: [0, 1] for a base colour channel and
    /// [MIN_AUTHORED_ROUGHNESS, 1] for the roughness.
    [[nodiscard]] QJsonObject MakeNumberProperty() const;
};

/// The base colour red, green and blue fields and the roughness field of a World skin slot, in that order.
inline const foundation::StaticArray<SkinSurfaceField, SKIN_SURFACE_FIELD_COUNT> SKIN_SURFACE_FIELDS{{
    {"base_color_red", "Base colour red", 0},
    {"base_color_green", "Base colour green", 1},
    {"base_color_blue", "Base colour blue", 2},
    {"roughness", "Roughness", SKIN_ROUGHNESS_CHANNEL},
}};

/// The shortest decimal that reads back as `value` in float32, so a cooked value shows as it was authored ("0.6",
/// not "0.600000024").
[[nodiscard]] foundation::float64 GetShortestFloat32Decimal(foundation::float32 value);

/// Read the World eye object, returning a field key and a repair for invalid controls.
[[nodiscard]] bool ReadWorldEye(const QJsonObject& eye, QString& outField, QString& outError);
/// Build the World eye object using authoring values from the typed optical record.
[[nodiscard]] QJsonObject MakeWorldEye(content::scene_format::EyeParameters eye);
/// Give a single eye field its user-facing label and authoring range.
[[nodiscard]] QJsonObject MakeEyeNumberProperty(const content::scene_format::EyeField& field);

/// A "skin" slot object. A material that is already skin keeps its scattering distance; any other starts from human
/// skin's normalized-diffusion distance d, (1.50, 0.94, 0.57) mm. It comes from the measured skin1 coefficients of
/// Henrik Wann Jensen, Stephen R. Marschner, Marc Levoy and Pat Hanrahan, "A Practical Model for Subsurface Light
/// Transport", SIGGRAPH 2001, Table 2 (sigma_s' = 0.74, 0.88, 1.01 and sigma_a = 0.032, 0.17, 0.48 per mm), as the
/// mean free path l = 1 / sigma_t' over Per H. Christensen's scale s = 1.85 - A + 7 (0.8 - A)^3 with A =
/// sigma_s' / sigma_t' ("An Approximate Reflectance Profile for Efficient Subsurface Scattering", SIGGRAPH 2015
/// Talks, Eq. 2, DOI 10.1145/2775280.2792555). Skin1's diffuse mean free path, (3.67, 1.37, 0.68) mm, is a different
/// distance and blurs the profile about twice as wide.
[[nodiscard]] QJsonObject MakeDefaultSkin(const resources::SceneMaterial* materialOrNull);

/// Borrow the resolved material for as long as the scene definition is retained.
[[nodiscard]] const resources::SceneMaterial* GetSceneObjectMaterialOrNull(const RenderScene& scene,
                                                                           const QString& objectId);

/// One read-only row of the World inspector's Material group.
struct MaterialPropertyRow final
{
    QString Label;                   ///< Short property name; a short unit such as "(lm)" stays, the rest is Detail.
    QString Value;                   ///< Displayed value; colours are comma-separated linear RGB.
    bool IsCoatingParameter = false; ///< Editable separately in a coated-diffuse or coated-conductor slot.
    /// Display colour of a colour row, shown as a swatch beside Value; invalid for other rows.
    QColor Swatch{};
    /// Small preview of a texture row, shown beside Value; null for other rows and for missing textures.
    QImage Thumbnail{};
    /// What the short Label leaves out (its colour space, unit or meaning) and, for a texture, which texture it is;
    /// shown as the row's tooltip. Empty when Label and Value say everything.
    QString Detail{};
    /// Editable separately in a World hair-card slot.
    bool IsHairCardParameter = false;
    /// Editable separately in a World skin slot.
    bool IsSkinParameter = false;
};

/// Edge of a texture thumbnail in pixels; the longer side of the texture is scaled to it.
inline constexpr int MATERIAL_THUMBNAIL_EXTENT = 48;

/// Name shown for a material the source scene does not name: "Material N", N counting from one in scene order.
[[nodiscard]] QString GetFallbackMaterialName(int materialIndex);

// Base colour authoring ranges for the metallic/roughness workflow, as 8-bit display (sRGB) codes, from Wes
// McDermott, "The PBR Guide - Part 2", Allegorithmic, 2018 edition, Metal/Roughness Workflow: "Base Color (RGB -
// sRGB)" and "Metallic (Grayscale - Linear)". https://academy.substance3d.com/courses/the-pbr-guide-part-2
// The guide states single values; Ludus applies them to a colour's brightest channel.

/// Darkest non-metal base colour the guide tolerates.
inline constexpr foundation::float32 BASE_COLOUR_DARK_TOLERANT_SRGB = 30;
/// Darkest non-metal base colour under the guide's strict range.
inline constexpr foundation::float32 BASE_COLOUR_DARK_STRICT_SRGB = 50;
/// Brightest non-metal base colour the guide admits.
inline constexpr foundation::float32 BASE_COLOUR_BRIGHT_SRGB = 240;
/// Smallest metallic-map code, out of 255, the guide treats as raw metal.
inline constexpr foundation::float32 RAW_METAL_METALLIC_CODE = 235;
/// Darkest raw-metal base colour: the guide maps 70 to 100 percent measured reflectance to 180 to 255.
inline constexpr foundation::float32 RAW_METAL_BASE_COLOUR_SRGB = 180;
/// Most samples taken along each texture axis; larger maps are sampled on an evenly spaced grid.
inline constexpr foundation::usize BASE_COLOUR_RANGE_SAMPLE_EXTENT = 128;

/// Base colour samples of one metallic/roughness material sorted by the guide's ranges. Each count is of samples on
/// the grid AssessBaseColourRange takes; masked-out samples are left out of every count.
struct BaseColourRange final
{
    foundation::usize SampleCount = 0;     ///< Samples taken, masked-out ones included.
    foundation::usize NonMetalCount = 0;   ///< Samples whose metallic rounds to map code 0.
    foundation::usize DarkCount = 0;       ///< Non-metal samples darker than BASE_COLOUR_DARK_TOLERANT_SRGB.
    foundation::usize StrictDarkCount = 0; ///< Non-metal samples darker than BASE_COLOUR_DARK_STRICT_SRGB.
    foundation::usize BrightCount = 0;     ///< Non-metal samples brighter than BASE_COLOUR_BRIGHT_SRGB.
    foundation::usize RawMetalCount = 0;   ///< Samples whose metallic is at least RAW_METAL_METALLIC_CODE / 255.
    foundation::usize DimMetalCount = 0;   ///< Raw-metal samples darker than RAW_METAL_BASE_COLOUR_SRGB.
    /// Samples with metallic between the two classes, such as dirt over metal; the guide gives them no fixed range.
    foundation::usize TransitionCount = 0;
};

/// True when the base colour factor is unchanged by texturing, including a white import swatch.
[[nodiscard]] bool HasNeutralBaseTexture(const resources::SceneDefinition& definition,
                                         const resources::SceneMaterial& material) noexcept;

/// Sample a metallic/roughness material's base colour (reflectance times the decoded base colour map) and metallic
/// (factor times the surface map's alpha), and sort the samples by the PBR Guide's authoring ranges. Samples follow
/// the base colour map's texels, or the surface map's without one, at most BASE_COLOUR_RANGE_SAMPLE_EXTENT along
/// each axis; an untextured material is one sample. Samples below an alpha mask's cutoff are skipped.
/// Reads the definition only and allocates nothing.
/// @param definition Cooked scene that owns the material's textures.
/// @param material A MetallicRoughness or Diffuse material of definition; Diffuse is treated as non-metal.
/// @param outRange Replaced on success; preserved on failure.
/// @return False for another scattering model, or when a referenced texture is missing or its pixel storage does
/// not match its size.
[[nodiscard]] bool AssessBaseColourRange(const resources::SceneDefinition& definition,
                                         const resources::SceneMaterial& material,
                                         BaseColourRange& outRange) noexcept;

/// Describe the decoded material a scene object of a loaded render scene uses, as the renderer
/// receives it: its source name, scattering model, the parameters common to every model, the
/// optical parameters of the conductor and coated-diffuse models, alpha, emission and texture maps.
/// Parameters of other scattering models are omitted. Reads the immutable definition only.
/// @param scene Presented viewport scene; only cooked scenes (a Definition) carry materials.
/// @param objectId Stable World/scene object ID.
/// @param outRows Replaced on success; preserved on failure.
/// @return False when the scene has no cooked definition, no object objectId, or the object's
/// material index is outside the definition.
[[nodiscard]] bool
DescribeSceneObjectMaterial(const RenderScene& scene, const QString& objectId, QVector<MaterialPropertyRow>& outRows);
} // namespace ludus::editor
