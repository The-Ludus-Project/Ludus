#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/content/scene_cook/scene_assets.h>

#include "asset_store.h"
#include "bundle_trailers.h"
#include "file_digests.h"
#include "importers/front_end_support.h"
#include "native_files.h"
#include "python_compat.h"
#include "python_json.h"
#include "scene_import_cache.h"
#include "source_reconciliation.h"
#include "uuid.h"

#include <ludus/content/camera_source/physical_camera_source.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <bit>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <numbers>
#include <utility>

namespace ludus::content::scene_cook
{
namespace
{
namespace math = ludus::foundation::math;
using namespace detail;
using foundation::Array;
using foundation::String;
namespace format = scene_format;

// The reference recorded SHA-256 digests of its own source files in every
// artifact's build record. They are frozen so artifact keys stay identical
// to the Phase 0 goldens (tests/goldens/scene_pipeline/expected/goldens.json,
// "python_files").
constexpr std::string_view IMPORTER_SHA256 = "d0d1e78b7e206b3034c7897cf27794cf311a628050621deadece39596b55f3eb";
constexpr std::string_view PUBLISHER_SHA256 = "ba9bd32092878c5ba7e06d1c8472ddabb805e51e6a72c5a460cfb5a87f3c96e1";
constexpr std::string_view IMPORTER_NAME = "pbrt-reference-v1";
constexpr std::string_view BUILD_TARGET = "portable-rgba8-f32-le";
// Artifact build records list every source input and its digest ("source_inputs").
constexpr int64 INPUT_MAP_BUILD_SCHEMA = 1;
// Artifact build records carry one digest of the import's canonical input map
// ("source_inputs_sha256"); the scene manifest keeps the map.
constexpr int64 INPUT_DIGEST_BUILD_SCHEMA = 2;
// A level places at most the version 5 import profile's objects.
constexpr usize MAX_LEVEL_OBJECTS = format::IMPORT_LIMITS.Objects;
constexpr usize MAX_NAME_CODE_POINTS = 128;
static_assert(MAX_ASSET_BYTES >= format::IMPORT_LIMITS.BundleBytes, "an artifact holds any single-source cook");
static_assert(MAX_RESIDENT_CLOSURE_BYTES > format::MAX_ASSEMBLED_BUNDLE_BYTES, "closures also carry encoded metadata");
constexpr usize MATERIAL_RECORD_BYTES = 24;
constexpr usize MATERIAL_RECORD_V2_BYTES = 28;
constexpr usize MATERIAL_RECORD_V3_BYTES = sizeof(format::MaterialRecordV3);
constexpr usize MATERIAL_RECORD_V5_BYTES = sizeof(format::MaterialRecordV5);
constexpr usize MATERIAL_RECORD_V6_BYTES = sizeof(format::MaterialRecordV6);
/// Offsets of the version 6 map fields after the version 3 fields.
constexpr usize MATERIAL_V6_SURFACE_OFFSET =
    offsetof(format::MaterialRecordV6, SurfaceTexture) - MATERIAL_RECORD_V3_BYTES;
constexpr usize MATERIAL_V6_EMISSION_OFFSET =
    offsetof(format::MaterialRecordV6, EmissionTexture) - MATERIAL_RECORD_V3_BYTES;
constexpr usize MATERIAL_V6_NORMAL_SCALE_OFFSET =
    offsetof(format::MaterialRecordV6, NormalScale) - MATERIAL_RECORD_V3_BYTES;
/// Offset of the version 3 reserved word (the version 5 alpha mode) after the version 2 fields.
constexpr usize MATERIAL_V3_RESERVED_OFFSET = offsetof(format::MaterialRecordV3, Reserved) - MATERIAL_RECORD_V2_BYTES;
constexpr std::string_view LIGHTING_BUILD_TARGET = "portable-rgba8-f32-le-v3";
/// Parts split from a LUSCN version 4 bundle: version 3 lighting records with
/// indexed VertexRecord meshes whose bake charts are implicit.
constexpr std::string_view INDEXED_LIGHTING_BUILD_TARGET = "portable-rgba8-f32-le-v4";
/// Parts split from a LUSCN version 5 bundle: version 4 records with alpha-masked
/// materials, within the import profile's limits.
constexpr std::string_view IMPORT_PROFILE_BUILD_TARGET = "portable-rgba8-f32-le-v5";
/// Parts split from a LUSCN version 6 bundle: tangent-framed meshes and materials with
/// surface and emission maps, within the import profile.
constexpr std::string_view SURFACE_MAP_BUILD_TARGET = "portable-rgba8-f32-le-v6";
constexpr float64 MAX_AUTHORED_MAGNITUDE = 1e12;
constexpr float64 MAX_WORLD_MAGNITUDE = 3e38;
constexpr float64 MIN_DIRECTION_SQUARED = 1e-12;
// The reference compared widened float32 values with the float64 literal .045,
// not with the float32 format constant.
constexpr float64 MIN_ROUGHNESS_REFERENCE = .045;
constexpr float64 MAX_EMISSION_REFERENCE = 10000.0;
constexpr usize CAMERA_FLOATS = 10;

/// Report the HashFile failure @p status of source input @p path.
bool FailSourceInputHash(Status status, std::string_view path, Failure& inoutFailure) noexcept
{
    switch (status)
    {
        case Status::NotFound:
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, {"No such file or directory: '", path, "'"});
        case Status::Unsupported:
            return inoutFailure.FailStatus(status, "Read", path);
        default:
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, {"Cannot read '", path, "'"});
    }
}

/// Stream-hash a source input in bounded memory; source files may exceed MAX_ASSET_BYTES.
[[nodiscard]] bool HashSourceInput(std::string_view path, HexDigest& outHex, Failure& inoutFailure) noexcept
{
    Digest digest;
    const Status status = HashFile(path, digest);
    if (status != Status::Ok)
    {
        return FailSourceInputHash(status, path, inoutFailure);
    }
    FormatHexDigest(digest, outHex);
    return true;
}

[[nodiscard]] bool IsResourceId(const JsonTree& tree, JsonIndex node, std::string_view kind) noexcept
{
    return node != NO_JSON_NODE && tree.GetKind(node) == JsonKind::String && IsResourceIdText(tree.GetText(node), kind);
}

[[nodiscard]] PythonNumber MakeNumber(float64 value) noexcept
{
    PythonNumber number;
    number.IsFloat = true;
    number.Float = value;
    return number;
}

[[nodiscard]] PythonNumber MakeNumber(int64 value) noexcept
{
    PythonNumber number;
    number.Integer = foundation::Int128(value);
    return number;
}

/// math.isfinite(v) for an int or float.
[[nodiscard]] bool IsFinitePython(PythonNumber value) noexcept
{
    return math::IsFinite(value.ToFloat());
}

[[nodiscard]] PythonNumber GetAbsolute(PythonNumber value) noexcept
{
    if (value.IsFloat == true)
    {
        return MakeNumber(math::Abs(value.Float) + 0.0);
    }
    return value.Integer.IsNegative() == true ? SubtractPython(MakeNumber(int64{0}), value) : value;
}

[[nodiscard]] bool IsAuthoredNumber(const JsonTree& tree, JsonIndex node, PythonNumber& outValue) noexcept
{
    const JsonKind kind = tree.GetKind(node);
    return (kind == JsonKind::Integer || kind == JsonKind::Float) && GetPythonNumber(tree, node, outValue) == true &&
           IsFinitePython(outValue) == true &&
           IsLessOrEqualPython(GetAbsolute(outValue), MakeNumber(MAX_AUTHORED_MAGNITUDE)) == true;
}

/// _numbers(values, count): count finite ints/floats (not bools) of magnitude <= 1e12.
[[nodiscard]] bool AreAuthoredNumbers(const JsonTree& tree, JsonIndex node, usize count) noexcept
{
    if (node == NO_JSON_NODE || tree.GetKind(node) != JsonKind::Array || tree.GetCount(node) != count)
    {
        return false;
    }
    for (usize i = 0; i < count; ++i)
    {
        PythonNumber value;
        if (IsAuthoredNumber(tree, tree.GetItem(node, i), value) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] PythonNumber GetNumberItem(const JsonTree& tree, JsonIndex array, usize index) noexcept
{
    PythonNumber value;
    (void)GetPythonNumber(tree, tree.GetItem(array, index), value);
    return value;
}

[[nodiscard]] PythonNumber GetNumberMember(const JsonTree& tree, JsonIndex object, std::string_view key) noexcept
{
    PythonNumber value;
    (void)GetPythonNumber(tree, tree.GetMember(object, key), value);
    return value;
}

/// Path.suffix.
[[nodiscard]] std::string_view GetSuffix(std::string_view path) noexcept
{
    const std::string_view name = GetBaseName(path);
    const usize dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 == name.size())
    {
        return {};
    }
    return name.substr(dot);
}

[[nodiscard]] bool IsUuidString(const JsonTree& tree, JsonIndex node) noexcept
{
    Uuid value;
    return tree.GetKind(node) == JsonKind::String && ParseUuid(tree.GetText(node), value) == true;
}

[[nodiscard]] bool IsValidName(const JsonTree& tree, JsonIndex node) noexcept
{
    if (tree.GetKind(node) != JsonKind::String)
    {
        return false;
    }
    const usize length = CountCodePoints(tree.GetText(node));
    return length >= 1 && length <= MAX_NAME_CODE_POINTS;
}

/// Read three authored numbers in [minimum, maximum] from an array member. Invalid members return false and preserve
/// outValues.
[[nodiscard]] bool ReadRgbChannels(const JsonTree& tree,
                                   JsonIndex node,
                                   float64 minimum,
                                   float64 maximum,
                                   foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS>& outValues) noexcept
{
    if (tree.GetKind(node) != JsonKind::Array || tree.GetCount(node) != format::MATERIAL_RGB_CHANNELS)
    {
        return false;
    }
    foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS> values{};
    for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
    {
        PythonNumber number;
        if (IsAuthoredNumber(tree, tree.GetItem(node, channel), number) == false || number.ToFloat() < minimum ||
            number.ToFloat() > maximum)
        {
            return false;
        }
        values[channel] = static_cast<float32>(number.ToFloat());
    }
    outValues = values;
    return true;
}

/// A coating instance: the coat of a coated-diffuse or coated-conductor material, and a coated conductor's
/// conductor. A zero alpha denotes the source material with no slot override.
struct CoatingOverride final
{
    float32 Alpha = 0;
    float32 Eta = 0;
    float32 Thickness = 0;
    /// Whether the instance also holds the conductor beneath the coat: a coated conductor's instance.
    bool HasConductor = false;
    /// Conductor GGX alpha of a coated-conductor instance.
    float32 ConductorAlpha = 0;
    /// Conductor complex index relative to the outside, of a coated-conductor instance.
    foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS> ConductorEta{};
    foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS> ConductorK{};

    [[nodiscard]] bool operator==(const CoatingOverride&) const noexcept = default;
};

/// Read a coated conductor's conductor members: a GGX alpha in [MIN_MATERIAL_ALPHA, 1], positive RGB indices and
/// nonnegative RGB extinction, each at most MAX_MATERIAL_OPTICAL_CONSTANT. Shared by created materials and coating
/// instances; the names match the World document's.
[[nodiscard]] bool ReadConductorMembers(const JsonTree& tree,
                                        JsonIndex alphaNode,
                                        JsonIndex etaNode,
                                        JsonIndex kNode,
                                        CoatingOverride& inoutCoating) noexcept
{
    const float64 maximumOptical = static_cast<float64>(format::MAX_MATERIAL_OPTICAL_CONSTANT);
    PythonNumber alpha;
    foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS> eta{};
    foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS> extinction{};
    if (IsAuthoredNumber(tree, alphaNode, alpha) == false ||
        alpha.ToFloat() < static_cast<float64>(format::MIN_MATERIAL_ALPHA) || alpha.ToFloat() > 1 ||
        ReadRgbChannels(tree, etaNode, 0, maximumOptical, eta) == false ||
        ReadRgbChannels(tree, kNode, 0, maximumOptical, extinction) == false)
    {
        return false;
    }
    for (const float32 channel : eta)
    {
        if (channel <= 0)
        {
            return false;
        }
    }
    inoutCoating.HasConductor = true;
    inoutCoating.ConductorAlpha = static_cast<float32>(alpha.ToFloat());
    inoutCoating.ConductorEta = eta;
    inoutCoating.ConductorK = extinction;
    return true;
}

/// Read a coating instance: {alpha, eta, thickness} for a coated diffuse, plus {conductor_alpha, conductor_eta,
/// conductor_k} for a coated conductor. A missing node is no override.
[[nodiscard]] bool ReadCoatingOverride(const JsonTree& tree, JsonIndex node, CoatingOverride& outCoating) noexcept
{
    if (node == NO_JSON_NODE)
    {
        outCoating = {};
        return true;
    }
    static constexpr std::string_view KEYS[] = {"alpha", "eta", "thickness"};
    static constexpr std::string_view CONDUCTOR_KEYS[] =
        {"alpha", "eta", "thickness", "conductor_alpha", "conductor_eta", "conductor_k"};
    const bool hasConductor = tree.GetMember(node, "conductor_alpha") != NO_JSON_NODE;
    PythonNumber alpha;
    PythonNumber eta;
    PythonNumber thickness;
    if ((hasConductor == true ? tree.HasExactKeys(node, CONDUCTOR_KEYS) : tree.HasExactKeys(node, KEYS)) == false ||
        IsAuthoredNumber(tree, tree.GetMember(node, "alpha"), alpha) == false ||
        IsAuthoredNumber(tree, tree.GetMember(node, "eta"), eta) == false ||
        IsAuthoredNumber(tree, tree.GetMember(node, "thickness"), thickness) == false)
    {
        return false;
    }
    CoatingOverride coating;
    coating.Alpha = static_cast<float32>(alpha.ToFloat());
    coating.Eta = static_cast<float32>(eta.ToFloat());
    coating.Thickness = static_cast<float32>(thickness.ToFloat());
    if (coating.Alpha < format::LUDUS_COATING_MIN_ALPHA || coating.Alpha > 1 || coating.Eta < 1 ||
        coating.Eta > format::MAX_MATERIAL_OPTICAL_CONSTANT || coating.Thickness < 0 ||
        coating.Thickness > format::MAX_MATERIAL_OPTICAL_CONSTANT ||
        (hasConductor == true && ReadConductorMembers(tree,
                                                      tree.GetMember(node, "conductor_alpha"),
                                                      tree.GetMember(node, "conductor_eta"),
                                                      tree.GetMember(node, "conductor_k"),
                                                      coating) == false))
    {
        return false;
    }
    outCoating = coating;
    return true;
}

/// Report whether a coating instance equals a coated record's own parameters, so it overrides nothing.
[[nodiscard]] bool IsCoatingOfRecord(const CoatingOverride& coating,
                                     const format::MaterialScattering& scattering) noexcept
{
    if (coating.HasConductor == false)
    {
        return coating.Alpha == scattering.AlphaU && coating.Alpha == scattering.AlphaV &&
               coating.Eta == scattering.CoatingEta && coating.Thickness == scattering.CoatingThickness;
    }
    for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
    {
        if (coating.ConductorEta[channel] != scattering.Eta[channel] ||
            coating.ConductorK[channel] != scattering.K[channel])
        {
            return false;
        }
    }
    return coating.Alpha == scattering.AlphaU && coating.ConductorAlpha == scattering.AlphaV &&
           coating.Eta == scattering.CoatingEta && coating.Thickness == scattering.CoatingThickness;
}

/// A World slot's hair-card override: the strand controls and an optional mask cutoff. An unassigned override
/// leaves the slot's resolved material unchanged.
struct HairCardOverride final
{
    bool IsAssigned = false;
    format::HairCardParameters Parameters{};
    bool HasCutoff = false;
    float32 Cutoff = 0;

    [[nodiscard]] bool operator==(const HairCardOverride& other) const noexcept
    {
        return IsAssigned == other.IsAssigned &&
               Parameters.StrandDirectionDegrees == other.Parameters.StrandDirectionDegrees &&
               Parameters.PrimaryShiftDegrees == other.Parameters.PrimaryShiftDegrees &&
               Parameters.SecondaryShiftDegrees == other.Parameters.SecondaryShiftDegrees &&
               Parameters.PrimaryWeight == other.Parameters.PrimaryWeight &&
               Parameters.SecondaryWeight == other.Parameters.SecondaryWeight && HasCutoff == other.HasCutoff &&
               Cutoff == other.Cutoff;
    }
};

/// One strand control of a level object's "hair_card" member and the parameter it sets.
struct HairCardKey final
{
    std::string_view Key;
    float32 format::HairCardParameters::* Member = nullptr;
};
/// Number of strand controls a "hair_card" member must carry.
constexpr usize HAIR_CARD_CONTROL_COUNT = 5;
/// Strand controls of a level object's "hair_card" member; the names match the scene source format's.
constexpr foundation::StaticArray<HairCardKey, HAIR_CARD_CONTROL_COUNT> HAIR_CARD_KEYS{{
    {"strand_direction_degrees", &format::HairCardParameters::StrandDirectionDegrees},
    {"primary_shift_degrees", &format::HairCardParameters::PrimaryShiftDegrees},
    {"secondary_shift_degrees", &format::HairCardParameters::SecondaryShiftDegrees},
    {"primary_weight", &format::HairCardParameters::PrimaryWeight},
    {"secondary_weight", &format::HairCardParameters::SecondaryWeight},
}};
/// Optional mask cutoff of a level object's "hair_card" member.
constexpr std::string_view HAIR_CARD_CUTOFF_KEY = "alpha_cutoff";

/// Read a level object's "hair_card" member: every strand control and an optional cutoff in [0, 1]. A missing member
/// leaves the slot unassigned. Invalid members return false and preserve outHair.
[[nodiscard]] bool ReadHairCardOverride(const JsonTree& tree, JsonIndex node, HairCardOverride& outHair) noexcept
{
    if (node == NO_JSON_NODE)
    {
        outHair = {};
        return true;
    }
    const JsonIndex cutoff = tree.GetMember(node, HAIR_CARD_CUTOFF_KEY);
    if (tree.GetKind(node) != JsonKind::Object ||
        tree.GetCount(node) != HAIR_CARD_CONTROL_COUNT + (cutoff == NO_JSON_NODE ? usize{0} : usize{1}))
    {
        return false;
    }
    HairCardOverride hair;
    hair.IsAssigned = true;
    for (const HairCardKey& control : HAIR_CARD_KEYS)
    {
        PythonNumber number;
        if (IsAuthoredNumber(tree, tree.GetMember(node, control.Key), number) == false)
        {
            return false;
        }
        hair.Parameters.*control.Member = static_cast<float32>(number.ToFloat());
    }
    if (cutoff != NO_JSON_NODE)
    {
        PythonNumber number;
        if (IsAuthoredNumber(tree, cutoff, number) == false || number.ToFloat() < 0 || number.ToFloat() > 1)
        {
            return false;
        }
        hair.HasCutoff = true;
        hair.Cutoff = static_cast<float32>(number.ToFloat());
    }
    if (format::IsHairCardParametersValid(hair.Parameters) == false)
    {
        return false;
    }
    outHair = hair;
    return true;
}

/// A World slot's skin override: its linear RGB scattering distance in metres, and an optional base colour and
/// roughness that replace the inherited material's. An unassigned override leaves the slot's resolved material
/// unchanged.
struct SkinOverride final
{
    bool IsAssigned = false;
    foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS> Distance{};
    bool HasBaseColor = false;
    foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS> BaseColor{};
    bool HasRoughness = false;
    float32 Roughness = 0;

    [[nodiscard]] bool operator==(const SkinOverride& other) const noexcept
    {
        for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
        {
            if (Distance[channel] != other.Distance[channel] || BaseColor[channel] != other.BaseColor[channel])
            {
                return false;
            }
        }
        return IsAssigned == other.IsAssigned && HasBaseColor == other.HasBaseColor &&
               HasRoughness == other.HasRoughness && Roughness == other.Roughness;
    }
};
/// Members of a level object's "skin" object; the names match the scene source format's.
constexpr std::string_view SKIN_DISTANCE_KEY = "scattering_distance";
constexpr std::string_view SKIN_BASE_COLOR_KEY = "base_color";
constexpr std::string_view SKIN_ROUGHNESS_KEY = "roughness";

/// Read a level object's "skin" member: a scattering distance of three numbers in [0, MAX_SKIN_SCATTERING_DISTANCE]
/// metres, and optionally a linear RGB base colour in [0, 1] and a roughness in [MIN_AUTHORED_ROUGHNESS, 1]. A
/// missing member leaves the slot unassigned. Invalid members return false and preserve outSkin.
[[nodiscard]] bool ReadSkinOverride(const JsonTree& tree, JsonIndex node, SkinOverride& outSkin) noexcept
{
    if (node == NO_JSON_NODE)
    {
        outSkin = {};
        return true;
    }
    const JsonIndex baseColor = tree.GetMember(node, SKIN_BASE_COLOR_KEY);
    const JsonIndex roughness = tree.GetMember(node, SKIN_ROUGHNESS_KEY);
    const usize memberCount =
        1 + (baseColor == NO_JSON_NODE ? usize{0} : usize{1}) + (roughness == NO_JSON_NODE ? usize{0} : usize{1});
    if (tree.GetKind(node) != JsonKind::Object || tree.GetCount(node) != memberCount)
    {
        return false;
    }
    SkinOverride skin;
    skin.IsAssigned = true;
    if (ReadRgbChannels(tree,
                        tree.GetMember(node, SKIN_DISTANCE_KEY),
                        0,
                        static_cast<float64>(format::MAX_SKIN_SCATTERING_DISTANCE),
                        skin.Distance) == false)
    {
        return false;
    }
    if (baseColor != NO_JSON_NODE)
    {
        if (ReadRgbChannels(tree, baseColor, 0, 1, skin.BaseColor) == false)
        {
            return false;
        }
        skin.HasBaseColor = true;
    }
    if (roughness != NO_JSON_NODE)
    {
        PythonNumber number;
        if (IsAuthoredNumber(tree, roughness, number) == false || number.ToFloat() < format::MIN_AUTHORED_ROUGHNESS ||
            number.ToFloat() > 1)
        {
            return false;
        }
        skin.HasRoughness = true;
        skin.Roughness = static_cast<float32>(number.ToFloat());
    }
    outSkin = skin;
    return true;
}

struct EyeOverride final
{
    bool IsAssigned = false;
    format::EyeParameters Parameters{};

    [[nodiscard]] bool operator==(const EyeOverride& other) const noexcept = default;
};

[[nodiscard]] bool ReadEyeOverride(const JsonTree& tree, JsonIndex node, EyeOverride& outEye) noexcept
{
    if (node == NO_JSON_NODE)
    {
        outEye = {};
        return true;
    }
    if (tree.GetKind(node) != JsonKind::Object || tree.GetCount(node) != format::EYE_FIELD_COUNT)
    {
        return false;
    }
    EyeOverride eye;
    eye.IsAssigned = true;
    for (const format::EyeField& field : format::EYE_FIELDS)
    {
        PythonNumber number;
        if (IsAuthoredNumber(tree, tree.GetMember(node, field.Key), number) == false ||
            (number.ToFloat() >= 0 && number.ToFloat() <= static_cast<float64>(format::MAX_CORNEA_INDEX)) == false)
        {
            return false;
        }
        const float32 scalar = static_cast<float32>(number.ToFloat());
        if (scalar < field.Minimum || scalar > field.Maximum)
        {
            return false;
        }
        eye.Parameters.*field.Member = scalar;
    }
    if (format::IsEyeParametersValid(eye.Parameters) == false)
    {
        return false;
    }
    outEye = eye;
    return true;
}

constexpr const char* INVALID_EYE_PARAMETERS =
    "Invalid eye. Set a cornea index from 1 to 2, iris depth from 0 to 0.5 globe radii, wetness from 0 to 1 "
    "and a limbus at least 0.01 globe radii beyond the iris. Reset the eye or use the inherited material.";

/// A level's created material for one resolved material resource ID (the level's "material_definitions" table):
/// a typed model and its values that replace the imported scattering, base colour, metallic and roughness. The
/// imported textures, emission, alpha mode and name are kept. An unassigned definition leaves the material unchanged.
struct MaterialDefinition final
{
    bool IsAssigned = false;
    format::MaterialModel Model = format::MaterialModel::Diffuse;
    foundation::StaticArray<float32, format::MATERIAL_RGB_CHANNELS> BaseColor{};
    float32 Metallic = 0;
    float32 Roughness = 1;
    /// Coat GGX alpha of a coated-diffuse definition; other models keep the MaterialScattering default.
    float32 CoatingAlpha = 1;
    /// Coat index of refraction of a coated-diffuse definition.
    float32 CoatingEta = format::DEFAULT_COATING_ETA;
    /// Coat optical thickness of a coated-diffuse definition.
    float32 CoatingThickness = format::DEFAULT_COATING_THICKNESS;
    /// The conductor beneath the coat of a coated-conductor definition (ConductorAlpha, ConductorEta, ConductorK);
    /// its coat members are unused.
    CoatingOverride Conductor;
};
/// Members of a "material_definitions" entry; the names match the World document's.
constexpr std::string_view DEFINITION_MODEL_KEY = "model";
constexpr std::string_view DEFINITION_BASE_COLOR_KEY = "base_color";
constexpr std::string_view DEFINITION_METALLIC_KEY = "metallic";
constexpr std::string_view DEFINITION_ROUGHNESS_KEY = "roughness";
/// Coat controls of a coated-diffuse definition; the names match the World document's coat fields.
constexpr std::string_view DEFINITION_COATING_ALPHA_KEY = "coating_alpha";
constexpr std::string_view DEFINITION_COATING_ETA_KEY = "coating_eta";
constexpr std::string_view DEFINITION_COATING_THICKNESS_KEY = "coating_thickness";
/// "model" values of a "material_definitions" entry.
constexpr std::string_view DEFINITION_DIFFUSE_MODEL = "diffuse";
constexpr std::string_view DEFINITION_METALLIC_ROUGHNESS_MODEL = "metallic_roughness";
/// "model" of a coated-diffuse definition: a dielectric coat over a diffuse substrate (its base colour).
constexpr std::string_view DEFINITION_COATED_DIFFUSE_MODEL = "coated_diffuse";
/// "model" of a coated-conductor definition: a dielectric coat over a rough conductor. Its base colour is the raster
/// approximation's metal colour.
constexpr std::string_view DEFINITION_COATED_CONDUCTOR_MODEL = "coated_conductor";
/// Conductor members of a coated-conductor definition; the names match the World document's conductor fields.
constexpr std::string_view DEFINITION_CONDUCTOR_ALPHA_KEY = "conductor_alpha";
constexpr std::string_view DEFINITION_CONDUCTOR_ETA_KEY = "conductor_eta";
constexpr std::string_view DEFINITION_CONDUCTOR_K_KEY = "conductor_k";
/// Members of a coated-conductor definition: its model, base colour, the three coat controls and the conductor's
/// alpha, index and extinction.
constexpr usize COATED_CONDUCTOR_DEFINITION_MEMBERS = 8;
/// Members of a metallic-roughness definition: its model, base colour, metallic and roughness.
constexpr usize METALLIC_ROUGHNESS_DEFINITION_MEMBERS = 4;
/// Members of a diffuse definition: its model and base colour.
constexpr usize DIFFUSE_DEFINITION_MEMBERS = 2;
/// Members of a coated-diffuse definition: its model, base colour and the three coat controls.
constexpr usize COATED_DIFFUSE_DEFINITION_MEMBERS = 5;

/// Read one "material_definitions" entry. A diffuse entry holds exactly its model and a linear RGB base colour in
/// [0, 1]; a metallic-roughness entry also holds a metallic in [0, 1] and a roughness in [MIN_AUTHORED_ROUGHNESS, 1];
/// a coated-diffuse entry holds its model, a linear RGB substrate base colour in [0, 1] and the three coat controls
/// (coat GGX alpha in [LUDUS_COATING_MIN_ALPHA, 1], coat index of refraction in [1, MAX_MATERIAL_OPTICAL_CONSTANT]
/// and coat optical thickness in [0, MAX_MATERIAL_OPTICAL_CONSTANT]). A missing node leaves the definition
/// unassigned. Invalid entries return false and preserve outDefinition.
[[nodiscard]] bool
ReadMaterialDefinition(const JsonTree& tree, JsonIndex node, MaterialDefinition& outDefinition) noexcept
{
    if (node == NO_JSON_NODE)
    {
        outDefinition = {};
        return true;
    }
    if (tree.GetKind(node) != JsonKind::Object)
    {
        return false;
    }
    MaterialDefinition definition;
    definition.IsAssigned = true;
    const JsonIndex model = tree.GetMember(node, DEFINITION_MODEL_KEY);
    usize expectedMembers = 0;
    if (tree.IsString(model, DEFINITION_DIFFUSE_MODEL) == true)
    {
        definition.Model = format::MaterialModel::Diffuse;
        expectedMembers = DIFFUSE_DEFINITION_MEMBERS;
    }
    else if (tree.IsString(model, DEFINITION_METALLIC_ROUGHNESS_MODEL) == true)
    {
        definition.Model = format::MaterialModel::MetallicRoughness;
        expectedMembers = METALLIC_ROUGHNESS_DEFINITION_MEMBERS;
    }
    else if (tree.IsString(model, DEFINITION_COATED_DIFFUSE_MODEL) == true)
    {
        definition.Model = format::MaterialModel::CoatedDiffuse;
        expectedMembers = COATED_DIFFUSE_DEFINITION_MEMBERS;
    }
    else if (tree.IsString(model, DEFINITION_COATED_CONDUCTOR_MODEL) == true)
    {
        definition.Model = format::MaterialModel::CoatedConductor;
        expectedMembers = COATED_CONDUCTOR_DEFINITION_MEMBERS;
    }
    else
    {
        return false;
    }
    if (tree.GetCount(node) != expectedMembers ||
        ReadRgbChannels(tree, tree.GetMember(node, DEFINITION_BASE_COLOR_KEY), 0, 1, definition.BaseColor) == false)
    {
        return false;
    }
    if (definition.Model == format::MaterialModel::MetallicRoughness)
    {
        PythonNumber metallic;
        PythonNumber roughness;
        if (IsAuthoredNumber(tree, tree.GetMember(node, DEFINITION_METALLIC_KEY), metallic) == false ||
            metallic.ToFloat() < 0 || metallic.ToFloat() > 1 ||
            IsAuthoredNumber(tree, tree.GetMember(node, DEFINITION_ROUGHNESS_KEY), roughness) == false ||
            roughness.ToFloat() < format::MIN_AUTHORED_ROUGHNESS || roughness.ToFloat() > 1)
        {
            return false;
        }
        definition.Metallic = static_cast<float32>(metallic.ToFloat());
        definition.Roughness = static_cast<float32>(roughness.ToFloat());
    }
    else if (format::IsCoatedModel(definition.Model) == true)
    {
        PythonNumber alpha;
        PythonNumber eta;
        PythonNumber thickness;
        const float64 minimumAlpha = static_cast<float64>(format::LUDUS_COATING_MIN_ALPHA);
        const float64 maximumOptical = static_cast<float64>(format::MAX_MATERIAL_OPTICAL_CONSTANT);
        if (IsAuthoredNumber(tree, tree.GetMember(node, DEFINITION_COATING_ALPHA_KEY), alpha) == false ||
            alpha.ToFloat() < minimumAlpha || alpha.ToFloat() > 1 ||
            IsAuthoredNumber(tree, tree.GetMember(node, DEFINITION_COATING_ETA_KEY), eta) == false ||
            eta.ToFloat() < 1 || eta.ToFloat() > maximumOptical ||
            IsAuthoredNumber(tree, tree.GetMember(node, DEFINITION_COATING_THICKNESS_KEY), thickness) == false ||
            thickness.ToFloat() < 0 || thickness.ToFloat() > maximumOptical)
        {
            return false;
        }
        definition.CoatingAlpha = static_cast<float32>(alpha.ToFloat());
        definition.CoatingEta = static_cast<float32>(eta.ToFloat());
        definition.CoatingThickness = static_cast<float32>(thickness.ToFloat());
        if (definition.Model == format::MaterialModel::CoatedConductor)
        {
            if (ReadConductorMembers(tree,
                                     tree.GetMember(node, DEFINITION_CONDUCTOR_ALPHA_KEY),
                                     tree.GetMember(node, DEFINITION_CONDUCTOR_ETA_KEY),
                                     tree.GetMember(node, DEFINITION_CONDUCTOR_K_KEY),
                                     definition.Conductor) == false)
            {
                return false;
            }
            // Raster profiles draw metallic paint as its conductor: a metal of the conductor's roughness.
            definition.Metallic = 1;
            definition.Roughness =
                static_cast<float32>(math::Max(math::Sqrt(static_cast<float64>(definition.Conductor.ConductorAlpha)),
                                               format::MIN_AUTHORED_ROUGHNESS));
        }
    }
    outDefinition = definition;
    return true;
}

/// Report whether a slot's project_brdf binding may name a material of this model: a version-1 project BRDF
/// program, or a project-authored closure program such as the Oren-Nayar lobe. Both are project-owned material
/// data that the shared BSDF interpreters evaluate, so a graph renders them with unchanged source.
[[nodiscard]] bool IsProjectMaterialModel(format::MaterialModel model) noexcept
{
    return model == format::MaterialModel::ProjectBrdf || model == format::MaterialModel::Program;
}

[[nodiscard]] bool ReadProjectBrdfBinding(const JsonTree& tree, JsonIndex binding, float32& outRoughness) noexcept
{
    outRoughness = 0;
    if (binding == NO_JSON_NODE)
    {
        return true;
    }
    const JsonIndex material = tree.GetMember(binding, "material");
    const JsonIndex roughness = tree.GetMember(binding, "roughness");
    if (tree.GetKind(binding) != JsonKind::Object || tree.GetCount(binding) != (roughness == NO_JSON_NODE ? 1 : 2) ||
        IsResourceId(tree, material, "material") == false)
    {
        return false;
    }
    if (roughness == NO_JSON_NODE)
    {
        return true;
    }
    PythonNumber number;
    if (IsAuthoredNumber(tree, roughness, number) == false || number.ToFloat() < format::MIN_AUTHORED_ROUGHNESS ||
        number.ToFloat() > 1)
    {
        return false;
    }
    outRoughness = static_cast<float32>(number.ToFloat());
    return true;
}

[[nodiscard]] std::string_view GetObjectId(const JsonTree& tree, JsonIndex objects, usize index) noexcept
{
    return tree.GetText(tree.GetMember(tree.GetItem(objects, index), "id"));
}

[[nodiscard]] std::string_view GetResolvedMaterial(const JsonTree& tree, JsonIndex mappings, JsonIndex object) noexcept
{
    const JsonIndex binding = tree.GetMember(object, "project_brdf");
    if (binding != NO_JSON_NODE)
    {
        return tree.GetText(tree.GetMember(binding, "material"));
    }
    const std::string_view source = tree.GetText(tree.GetMember(object, "material"));
    const JsonIndex replacement = tree.GetMember(mappings, source);
    return replacement == NO_JSON_NODE ? source : tree.GetText(replacement);
}

/// Validate the optional physical settings of a level camera that stores `verticalFov` beside them.
[[nodiscard]] bool ValidatePhysicalCamera(const JsonTree& tree,
                                          JsonIndex physical,
                                          const camera_source::CameraVerticalFov& verticalFov,
                                          Failure& inoutFailure) noexcept
{
    Array<uint8> bytes;
    if (WriteCanonical(tree, physical, bytes, inoutFailure) == false)
    {
        return false;
    }
    gameplay::camera::PhysicalCameraSettings settings;
    camera_source::PhysicalCameraSourceError error;
    if (camera_source::ParsePhysicalCamera({reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()},
                                           verticalFov,
                                           settings,
                                           error) == camera_source::PhysicalCameraSourceStatus::Success)
    {
        return true;
    }
    importers::MessageBuilder message;
    message.Append("Invalid camera.")
        .Append(camera_source::PHYSICAL_CAMERA_MEMBER)
        .Append(error.Member.IsEmpty() == true ? "" : ".")
        .Append(error.Member.GetView())
        .Append(": ")
        .Append(error.Message.GetView());
    return inoutFailure.FailInvalid(message.GetView());
}

/// validate_level(value).
[[nodiscard]] bool ValidateLevelNode(const JsonTree& tree, JsonIndex level, Failure& inoutFailure) noexcept
{
    static constexpr std::string_view LEVEL_KEYS[] =
        {"version", "id", "name", "profile", "objects", "camera", "imports"};
    const JsonIndex mappings = tree.GetMember(level, "material_mappings");
    const JsonIndex sharedCoatings = tree.GetMember(level, "shared_coatings");
    const JsonIndex definitions = tree.GetMember(level, "material_definitions");
    constexpr usize REQUIRED_FIELDS = sizeof(LEVEL_KEYS) / sizeof(LEVEL_KEYS[0]);
    const usize optionalFields = (mappings == NO_JSON_NODE ? usize{0} : usize{1}) +
                                 (sharedCoatings == NO_JSON_NODE ? usize{0} : usize{1}) +
                                 (definitions == NO_JSON_NODE ? usize{0} : usize{1});
    if (tree.GetKind(level) != JsonKind::Object || tree.GetCount(level) != REQUIRED_FIELDS + optionalFields)
    {
        return inoutFailure.FailInvalid("Invalid level fields");
    }
    for (const std::string_view key : LEVEL_KEYS)
    {
        if (tree.GetMember(level, key) == NO_JSON_NODE)
        {
            return inoutFailure.FailInvalid("Missing required level field");
        }
    }
    if (mappings != NO_JSON_NODE)
    {
        if (tree.GetKind(mappings) != JsonKind::Object || tree.GetCount(mappings) > format::IMPORT_LIMITS.Materials)
        {
            return inoutFailure.FailInvalid("Invalid material mapping table");
        }
        for (usize index = 0; index < tree.GetCount(mappings); ++index)
        {
            const std::string_view source = tree.GetKey(mappings, index);
            const JsonIndex target = tree.GetMember(mappings, source);
            if (IsResourceIdText(source, "material") == false || IsResourceId(tree, target, "material") == false ||
                tree.GetMember(mappings, tree.GetText(target)) != NO_JSON_NODE)
            {
                return inoutFailure.FailInvalid("Material mappings require distinct source and replacement IDs, "
                                                "without chained mappings");
            }
        }
    }
    if (sharedCoatings != NO_JSON_NODE)
    {
        if (tree.GetKind(sharedCoatings) != JsonKind::Object ||
            tree.GetCount(sharedCoatings) > format::IMPORT_LIMITS.Materials)
        {
            return inoutFailure.FailInvalid("Invalid shared coating instance table");
        }
        for (usize index = 0; index < tree.GetCount(sharedCoatings); ++index)
        {
            CoatingOverride parameters;
            if (IsResourceIdText(tree.GetKey(sharedCoatings, index), "material") == false ||
                ReadCoatingOverride(tree, tree.GetValue(sharedCoatings, index), parameters) == false)
            {
                return inoutFailure.FailInvalid("A shared coating needs an imported material ID and valid parameters");
            }
        }
    }
    if (definitions != NO_JSON_NODE)
    {
        if (tree.GetKind(definitions) != JsonKind::Object ||
            tree.GetCount(definitions) > format::IMPORT_LIMITS.Materials)
        {
            return inoutFailure.FailInvalid("Invalid created material table");
        }
        for (usize index = 0; index < tree.GetCount(definitions); ++index)
        {
            const std::string_view material = tree.GetKey(definitions, index);
            MaterialDefinition definition;
            if (IsResourceIdText(material, "material") == false ||
                ReadMaterialDefinition(tree, tree.GetValue(definitions, index), definition) == false)
            {
                return inoutFailure.FailInvalid("A created material needs an imported material ID, a diffuse, "
                                                "metallic-roughness, coated-diffuse or coated-conductor model and "
                                                "values in range. Create it again from the import.");
            }
            if (mappings != NO_JSON_NODE && tree.GetMember(mappings, material) != NO_JSON_NODE)
            {
                return inoutFailure.FailInvalid("An imported material is both mapped and replaced by a created "
                                                "material. Keep one repair: undo the mapping or the creation.");
            }
        }
    }
    if (IsNumberEqual(tree, tree.GetMember(level, "version"), 1) == false ||
        tree.IsString(tree.GetMember(level, "profile"), LEVEL_PROFILE) == false ||
        IsValidName(tree, tree.GetMember(level, "name")) == false)
    {
        return inoutFailure.FailInvalid("Unsupported level profile");
    }
    if (IsUuidString(tree, tree.GetMember(level, "id")) == false)
    {
        return inoutFailure.FailInvalid("Invalid persistent level ID");
    }
    const JsonIndex objects = tree.GetMember(level, "objects");
    if (tree.GetKind(objects) != JsonKind::Array || tree.GetCount(objects) > MAX_LEVEL_OBJECTS)
    {
        return inoutFailure.FailInvalid("Level object limit");
    }
    static constexpr std::string_view OBJECT_KEYS[] = {"id", "name", "parent", "mesh", "material", "transform"};
    constexpr usize REQUIRED_OBJECT_FIELDS = sizeof(OBJECT_KEYS) / sizeof(OBJECT_KEYS[0]);
    const usize objectCount = tree.GetCount(objects);
    for (usize i = 0; i < objectCount; ++i)
    {
        const JsonIndex item = tree.GetItem(objects, i);
        const JsonIndex coating = tree.GetMember(item, "coating");
        const JsonIndex binding = tree.GetMember(item, "project_brdf");
        const JsonIndex hairCard = tree.GetMember(item, "hair_card");
        const JsonIndex skinNode = tree.GetMember(item, "skin");
        const JsonIndex eyeNode = tree.GetMember(item, "eye");
        const JsonIndex cliff = tree.GetMember(item, "cliff_repeat_metres");
        if (cliff != NO_JSON_NODE)
        {
            PythonNumber number;
            if (IsAuthoredNumber(tree, cliff, number) == false || number.ToFloat() < 0 ||
                (number.ToFloat() > 0 && (static_cast<float32>(number.ToFloat()) == 0 ||
                                          math::IsFinite(1 / static_cast<float32>(number.ToFloat())) == false)))
            {
                return inoutFailure.FailInvalid("Use a positive cliff repeat in metres or zero for mesh UVs.");
            }
        }
        const JsonIndex emissionMode = tree.GetMember(item, "emission_mode");
        if (emissionMode != NO_JSON_NODE && tree.IsString(emissionMode, "physical") == false &&
            tree.IsString(emissionMode, "display_only") == false)
        {
            return inoutFailure.FailInvalid("Invalid slot emission mode. Choose Physical, Display-only, or Inherited.");
        }
        const JsonIndex sourceNode = tree.GetMember(item, SOURCE_NODE_KEY);
        if (IsSourceNodeValid(tree, sourceNode) == false)
        {
            return inoutFailure.FailInvalid("Invalid source node record. Reimport the source scene, or remove the "
                                            "source_node member to keep the object without it.");
        }
        const usize optionalObjectFields =
            (sourceNode == NO_JSON_NODE ? usize{0} : usize{1}) + (cliff == NO_JSON_NODE ? usize{0} : usize{1}) +
            (coating == NO_JSON_NODE ? usize{0} : usize{1}) + (binding == NO_JSON_NODE ? usize{0} : usize{1}) +
            (hairCard == NO_JSON_NODE ? usize{0} : usize{1}) + (skinNode == NO_JSON_NODE ? usize{0} : usize{1}) +
            (eyeNode == NO_JSON_NODE ? usize{0} : usize{1}) + (emissionMode == NO_JSON_NODE ? usize{0} : usize{1});
        if (tree.GetKind(item) != JsonKind::Object ||
            tree.GetCount(item) != REQUIRED_OBJECT_FIELDS + optionalObjectFields)
        {
            return inoutFailure.FailInvalid("Invalid level object fields");
        }
        for (const std::string_view key : OBJECT_KEYS)
        {
            if (tree.GetMember(item, key) == NO_JSON_NODE)
            {
                return inoutFailure.FailInvalid("Invalid level object fields");
            }
        }
        float32 roughness = 0;
        if (ReadProjectBrdfBinding(tree, binding, roughness) == false)
        {
            return inoutFailure.FailInvalid(
                "Invalid project BRDF binding. Assign a project BRDF and check its roughness.");
        }
        CoatingOverride parameters;
        if (ReadCoatingOverride(tree, coating, parameters) == false)
        {
            return inoutFailure.FailInvalid("Invalid coating override. Set GGX alpha, IOR and optical thickness within "
                                            "the coated-diffuse profile.");
        }
        HairCardOverride hair;
        if (ReadHairCardOverride(tree, hairCard, hair) == false)
        {
            return inoutFailure.FailInvalid("Invalid hair card. Set the strand direction in [-180, 180] degrees, both "
                                            "highlight shifts in [-30, 30] "
                                            "degrees, both weights and any mask cutoff in [0, 1].");
        }
        if (hairCard != NO_JSON_NODE && (coating != NO_JSON_NODE || binding != NO_JSON_NODE))
        {
            return inoutFailure.FailInvalid("A hair card slot cannot also hold a coating or a project BRDF. Remove the "
                                            "hair card or use the inherited material.");
        }
        SkinOverride skin;
        if (ReadSkinOverride(tree, skinNode, skin) == false)
        {
            return inoutFailure.FailInvalid("Invalid skin. Set each scattering distance in [0, 0.1] metres, any base "
                                            "colour channel in [0, 1] and any roughness in [0.045, 1].");
        }
        if (skinNode != NO_JSON_NODE &&
            (coating != NO_JSON_NODE || binding != NO_JSON_NODE || hairCard != NO_JSON_NODE))
        {
            return inoutFailure.FailInvalid("A skin slot cannot also hold a coating, a project BRDF or a hair card. "
                                            "Remove the skin or use the inherited material.");
        }
        EyeOverride eye;
        if (ReadEyeOverride(tree, eyeNode, eye) == false)
        {
            return inoutFailure.FailInvalid(INVALID_EYE_PARAMETERS);
        }
        if (eye.IsAssigned == true &&
            (coating != NO_JSON_NODE || binding != NO_JSON_NODE || hair.IsAssigned == true || skin.IsAssigned == true))
        {
            return inoutFailure.FailInvalid("An eye slot cannot also hold a coating, a project BRDF, hair or skin. "
                                            "Use the inherited material before assigning a different model.");
        }
        if (IsUuidString(tree, tree.GetMember(item, "id")) == false)
        {
            return inoutFailure.FailInvalid("Invalid persistent object ID");
        }
        bool isDuplicate = false;
        for (usize j = 0; j < i; ++j)
        {
            isDuplicate = isDuplicate || GetObjectId(tree, objects, j) == GetObjectId(tree, objects, i);
        }
        if (isDuplicate == true || IsValidName(tree, tree.GetMember(item, "name")) == false)
        {
            return inoutFailure.FailInvalid("Duplicate object ID or invalid name");
        }
        if (tree.GetKind(tree.GetMember(item, "parent")) != JsonKind::String ||
            AreAuthoredNumbers(tree, tree.GetMember(item, "transform"), format::OBJECT_TRANSFORM_COMPONENTS) == false)
        {
            return inoutFailure.FailInvalid("Invalid object hierarchy/transform");
        }
        if (IsResourceId(tree, tree.GetMember(item, "mesh"), "mesh") == false ||
            IsResourceId(tree, tree.GetMember(item, "material"), "material") == false)
        {
            return inoutFailure.FailInvalid("Invalid stable resource ID");
        }
    }
    // Every parent chain must end at "" without revisiting an object.
    for (usize i = 0; i < objectCount; ++i)
    {
        std::string_view identity = GetObjectId(tree, objects, i);
        usize steps = 0;
        while (identity.empty() == false)
        {
            JsonIndex found = NO_JSON_NODE;
            for (usize j = 0; j < objectCount; ++j)
            {
                if (GetObjectId(tree, objects, j) == identity)
                {
                    found = tree.GetItem(objects, j);
                }
            }
            if (found == NO_JSON_NODE || steps++ >= objectCount)
            {
                return inoutFailure.FailInvalid("Missing parent or hierarchy cycle");
            }
            identity = tree.GetText(tree.GetMember(found, "parent"));
        }
    }
    static constexpr std::string_view CAMERA_KEYS[] = {"eye", "target", "up", "fov"};
    const JsonIndex camera = tree.GetMember(level, "camera");
    static constexpr std::string_view PHYSICAL_CAMERA_KEYS[] = {"eye",
                                                                "target",
                                                                "up",
                                                                "fov",
                                                                camera_source::PHYSICAL_CAMERA_MEMBER};
    const JsonIndex physical = tree.GetMember(camera, camera_source::PHYSICAL_CAMERA_MEMBER);
    if ((physical == NO_JSON_NODE ? tree.HasExactKeys(camera, CAMERA_KEYS)
                                  : tree.HasExactKeys(camera, PHYSICAL_CAMERA_KEYS)) == false)
    {
        return inoutFailure.FailInvalid("Invalid camera fields");
    }
    const JsonIndex eye = tree.GetMember(camera, "eye");
    const JsonIndex target = tree.GetMember(camera, "target");
    const JsonIndex up = tree.GetMember(camera, "up");
    PythonNumber fov;
    if (AreAuthoredNumbers(tree, eye, 3) == false || AreAuthoredNumbers(tree, target, 3) == false ||
        AreAuthoredNumbers(tree, up, 3) == false ||
        IsAuthoredNumber(tree, tree.GetMember(camera, "fov"), fov) == false ||
        IsLessPython(MakeNumber(int64{0}), fov) == false || IsLessPython(fov, MakeNumber(std::numbers::pi)) == false)
    {
        return inoutFailure.FailInvalid("Invalid camera");
    }
    const camera_source::CameraVerticalFov verticalFov
    {
        .Role = camera_source::VerticalFovRole::Derived,
        .Radians = static_cast<float32>(fov.ToFloat()),
    };
    if (physical != NO_JSON_NODE && ValidatePhysicalCamera(tree, physical, verticalFov, inoutFailure) == false)
    {
        return false;
    }
    const JsonIndex imports = tree.GetMember(level, "imports");
    bool areImportsValid =
        tree.GetKind(imports) == JsonKind::Array && tree.GetCount(imports) <= format::MAX_LEVEL_IMPORTS;
    for (usize i = 0; areImportsValid == true && i < tree.GetCount(imports); ++i)
    {
        areImportsValid = IsResourceId(tree, tree.GetItem(imports, i), "scene");
    }
    if (areImportsValid == false)
    {
        return inoutFailure.FailInvalid("Invalid import provenance");
    }
    PythonNumber forward[3];
    PythonNumber upward[3];
    for (usize i = 0; i < 3; ++i)
    {
        forward[i] = SubtractPython(GetNumberItem(tree, target, i), GetNumberItem(tree, eye, i));
        upward[i] = GetNumberItem(tree, up, i);
    }
    const PythonNumber cross[3] = {
        SubtractPython(MultiplyPython(forward[1], upward[2]), MultiplyPython(forward[2], upward[1])),
        SubtractPython(MultiplyPython(forward[2], upward[0]), MultiplyPython(forward[0], upward[2])),
        SubtractPython(MultiplyPython(forward[0], upward[1]), MultiplyPython(forward[1], upward[0]))};
    PythonSum forwardLength;
    PythonSum crossLength;
    for (usize i = 0; i < 3; ++i)
    {
        forwardLength.Add(MultiplyPython(forward[i], forward[i]));
    }
    for (usize i = 0; i < 3; ++i)
    {
        crossLength.Add(MultiplyPython(cross[i], cross[i]));
    }
    if (IsLessOrEqualPython(forwardLength.GetResult(), MakeNumber(MIN_DIRECTION_SQUARED)) == true ||
        IsLessOrEqualPython(crossLength.GetResult(), MakeNumber(MIN_DIRECTION_SQUARED)) == true)
    {
        return inoutFailure.FailInvalid("Degenerate authored camera");
    }
    return true;
}

/// closure(root, level, current); currentOrNull selects a candidate catalog.
[[nodiscard]] bool ComputeClosure(std::string_view root,
                                  const JsonTree& levelTree,
                                  JsonIndex level,
                                  const Document* currentOrNull,
                                  Document& outClosure,
                                  Failure& inoutFailure) noexcept
{
    LockScope lock;
    if (lock.Enter(root, LockMode::Shared, inoutFailure) == false ||
        ValidateLevelNode(levelTree, level, inoutFailure) == false)
    {
        return false;
    }
    Document published;
    const Document* catalog = currentOrNull;
    if (catalog == nullptr)
    {
        if (ReadCatalogDocument(root, published, inoutFailure) == false)
        {
            return false;
        }
        catalog = &published;
    }
    const JsonIndex resources = catalog->Tree.GetMember(catalog->Root, "resources");
    if (resources == NO_JSON_NODE || catalog->Tree.GetKind(resources) != JsonKind::Object)
    {
        return inoutFailure.FailInvalid("Unsupported scene catalog");
    }
    ClosureBuilder builder(root, catalog->Tree, resources, inoutFailure);
    const JsonIndex mappings = levelTree.GetMember(level, "material_mappings");
    const JsonIndex objects = levelTree.GetMember(level, "objects");
    // A slot's project material comes from a provider scene that the project imported. Check every binding before
    // visiting dependencies, so a provider whose catalog record is gone is named with its slot and repair rather than
    // reported as a bare missing resource of another object that still uses it.
    for (usize i = 0; i < levelTree.GetCount(objects); ++i)
    {
        const JsonIndex item = levelTree.GetItem(objects, i);
        const JsonIndex binding = levelTree.GetMember(item, "project_brdf");
        if (binding == NO_JSON_NODE)
        {
            continue;
        }
        const std::string_view provider = levelTree.GetText(levelTree.GetMember(binding, "material"));
        const std::string_view slot = levelTree.GetText(levelTree.GetMember(item, "name"));
        if (catalog->Tree.GetMember(resources, provider) == NO_JSON_NODE)
        {
            return inoutFailure.Fail(AssetErrorCode::InvalidScene,
                                     {"The project material ",
                                      provider,
                                      " on '",
                                      slot,
                                      "' is not in the project catalog. ",
                                      "Import its provider scene and Assign Project BRDF again, ",
                                      "or choose Use Inherited Material."});
        }
    }
    for (usize i = 0; i < levelTree.GetCount(objects); ++i)
    {
        const JsonIndex item = levelTree.GetItem(objects, i);
        if (builder.Visit(levelTree.GetText(levelTree.GetMember(item, "mesh")), 0) == false ||
            builder.Visit(levelTree.GetText(levelTree.GetMember(item, "material")), 0) == false ||
            builder.Visit(GetResolvedMaterial(levelTree, mappings, item), 0) == false)
        {
            return false;
        }
    }
    const JsonIndex imports = levelTree.GetMember(level, "imports");
    for (usize i = 0; i < levelTree.GetCount(imports); ++i)
    {
        if (builder.Visit(levelTree.GetText(levelTree.GetItem(imports, i)), 0) == false)
        {
            return false;
        }
    }
    return builder.Finish(outClosure);
}

// ---------------------------------------------------------------------------
// Bundle validation (split_bundle).

[[nodiscard]] uint32 DecodeUint32(const uint8* bytes) noexcept
{
    return static_cast<uint32>(bytes[0]) | (static_cast<uint32>(bytes[1]) << 8) |
           (static_cast<uint32>(bytes[2]) << 16) | (static_cast<uint32>(bytes[3]) << 24);
}

/// struct.unpack("<f") widened to float64.
[[nodiscard]] float64 DecodeFloat(const uint8* bytes) noexcept
{
    return static_cast<float64>(std::bit_cast<float32>(DecodeUint32(bytes)));
}

/// The reference's Reader: bounded takes and finite-checked fields.
class BundleReader final
{
public:
    explicit BundleReader(std::span<const uint8> data) noexcept : mData(data) {}

    [[nodiscard]] bool Take(usize count, std::span<const uint8>& outBytes, Failure& inoutFailure) noexcept
    {
        if (count > mData.size() - mOffset)
        {
            return inoutFailure.FailInvalid("Truncated cooked scene");
        }
        outBytes = mData.subspan(mOffset, count);
        mOffset += count;
        return true;
    }

    /// fields(): count little-endian uint32 values.
    [[nodiscard]] bool ReadIntegers(std::span<uint32> outValues, Failure& inoutFailure) noexcept
    {
        std::span<const uint8> bytes;
        if (Take(outValues.size() * 4, bytes, inoutFailure) == false)
        {
            return false;
        }
        for (usize i = 0; i < outValues.size(); ++i)
        {
            outValues[i] = DecodeUint32(bytes.data() + i * 4);
        }
        return true;
    }

    /// fields(): count float32 values; any nonfinite value fails.
    [[nodiscard]] bool ReadFloats(std::span<float64> outValues, Failure& inoutFailure) noexcept
    {
        std::span<const uint8> bytes;
        if (Take(outValues.size() * 4, bytes, inoutFailure) == false)
        {
            return false;
        }
        bool areFinite = true;
        for (usize i = 0; i < outValues.size(); ++i)
        {
            outValues[i] = DecodeFloat(bytes.data() + i * 4);
            areFinite = areFinite && math::IsFinite(outValues[i]);
        }
        return areFinite == true ? true : inoutFailure.FailInvalid("Nonfinite cooked scene value");
    }

    [[nodiscard]] usize GetOffset() const noexcept
    {
        return mOffset;
    }

private:
    std::span<const uint8> mData;
    usize mOffset = 0;
};

constexpr usize SOURCE_ID_WORDS = 2;
constexpr usize RGB_COMPONENTS = 3;

[[nodiscard]] bool ReadSourceId(const JsonTree& tree, JsonIndex node, uint64& outId) noexcept
{
    if (node == NO_JSON_NODE || tree.GetKind(node) != JsonKind::Array || tree.GetCount(node) != SOURCE_ID_WORDS)
    {
        return false;
    }
    foundation::StaticArray<uint32, SOURCE_ID_WORDS> words{};
    for (usize i = 0; i < words.GetSize(); ++i)
    {
        const JsonNode& value = tree.GetNode(tree.GetItem(node, i));
        if (value.Kind != JsonKind::Integer || value.Integer < 0 || static_cast<uint64>(value.Integer) > ~uint32{0})
        {
            return false;
        }
        words[i] = static_cast<uint32>(value.Integer);
    }
    outId = uint64{words[0]} | (uint64{words[1]} << 32);
    return true;
}

[[nodiscard]] JsonIndex AddSourceId(JsonTree& inoutTree, uint64 id) noexcept
{
    const JsonIndex result = inoutTree.AddArray();
    inoutTree.Append(result, inoutTree.AddInteger(static_cast<uint32>(id)));
    inoutTree.Append(result, inoutTree.AddInteger(static_cast<uint32>(id >> 32)));
    return result;
}

void AppendSourceId(ByteWriter& inoutWriter, uint64 id) noexcept
{
    inoutWriter.AppendUint32(static_cast<uint32>(id));
    inoutWriter.AppendUint32(static_cast<uint32>(id >> 32));
}

[[nodiscard]] bool MakeScopedSourceId(std::string_view scope, uint64 source, uint64& outId) noexcept
{
    Array<uint8> bytes;
    ByteWriter writer(bytes);
    writer.Append(scope);
    AppendSourceId(writer, source);
    if (writer.IsOk() == false)
    {
        return false;
    }
    const Digest digest = Hash(GetSpan(bytes));
    outId = uint64{DecodeUint32(digest.Data)} | (uint64{DecodeUint32(digest.Data + sizeof(uint32))} << 32);
    // Zero is reserved. Assembly separately rejects any collision in the complete lists.
    if (outId == 0)
    {
        outId = 1;
    }
    return true;
}

/// Validate a lighting payload: the records a bundle of `version` stores after its objects.
[[nodiscard]] bool ValidateLightingPayload(std::span<const uint8> bytes, uint32 version, Failure& inoutFailure) noexcept
{
    BundleReader reader(bytes);
    constexpr usize HEADER_INTEGERS = 4;
    constexpr usize LIGHT_INTEGERS = 4;
    constexpr usize LIGHT_FLOATS = 12;
    // LightRecord::Flags among the integers, and LightRecord::PositionWorld after the three intensity values.
    constexpr usize LIGHT_FLAGS_INTEGER = 3;
    constexpr usize LIGHT_POSITION_FLOAT = 3;
    foundation::StaticArray<uint32, HEADER_INTEGERS> header{};
    foundation::StaticArray<float64, RGB_COMPONENTS> environment{};
    if (reader.ReadIntegers({header.GetData(), header.GetSize()}, inoutFailure) == false ||
        reader.ReadFloats({environment.GetData(), environment.GetSize()}, inoutFailure) == false ||
        header[0] != format::LIGHTING_PROFILE_REC709_PHOTOMETRIC || header[1] > format::MAX_LIGHTS ||
        header[2] > format::MAX_ENVIRONMENT_DIMENSION || header[3] > format::MAX_ENVIRONMENT_DIMENSION ||
        ((header[2] == 0) != (header[3] == 0)))
    {
        return inoutFailure.FailInvalid("Invalid authored lighting profile or dimensions");
    }
    const usize pixels = usize{header[2]} * header[3];
    if (reader.GetOffset() + usize{header[1]} * sizeof(format::LightRecord) +
            pixels * format::ENVIRONMENT_TEXEL_BYTES !=
        bytes.size())
    {
        return inoutFailure.FailInvalid("Invalid authored lighting payload length");
    }
    for (const float64 value : environment)
    {
        if (value < 0 || value > static_cast<float64>(format::MAX_EMISSION))
        {
            return inoutFailure.FailInvalid("Invalid authored environment energy");
        }
    }
    foundation::StaticArray<uint64, format::MAX_LIGHTS> ids{};
    for (usize i = 0; i < header[1]; ++i)
    {
        foundation::StaticArray<uint32, LIGHT_INTEGERS> integers{};
        foundation::StaticArray<float64, LIGHT_FLOATS> values{};
        if (reader.ReadIntegers({integers.GetData(), integers.GetSize()}, inoutFailure) == false ||
            reader.ReadFloats({values.GetData(), values.GetSize()}, inoutFailure) == false)
        {
            return false;
        }
        const uint64 id = uint64{integers[0]} | (uint64{integers[1]} << 32);
        if (id == 0 || integers[2] > format::LIGHT_SPOT ||
            format::AreLightFlagsValid(version, integers[2], integers[LIGHT_FLAGS_INTEGER]) == false || values[0] < 0 ||
            values[1] < 0 || values[2] < 0 || values[0] > static_cast<float64>(format::MAX_LIGHT_INTENSITY) ||
            values[1] > static_cast<float64>(format::MAX_LIGHT_INTENSITY) ||
            values[2] > static_cast<float64>(format::MAX_LIGHT_INTENSITY) ||
            (values[6] == 0 && values[7] == 0 && values[8] == 0) || values[9] < .01 || values[9] > 1000000 ||
            values[10] <= -1 || values[10] > 1 || values[11] <= -1 || values[11] >= values[10])
        {
            return inoutFailure.FailInvalid("Invalid authored analytic light");
        }
        // The position of a light with an angular size holds its radius (format::LIGHT_ANGULAR_RADIUS).
        if ((integers[LIGHT_FLAGS_INTEGER] & format::LIGHT_ANGULAR_RADIUS) != 0 &&
            (values[LIGHT_POSITION_FLOAT] <= 0 ||
             values[LIGHT_POSITION_FLOAT] > static_cast<float64>(format::MAX_LIGHT_ANGULAR_RADIUS_RADIANS) ||
             values[LIGHT_POSITION_FLOAT + 1] != 0 || values[LIGHT_POSITION_FLOAT + 2] != 0))
        {
            return inoutFailure.FailInvalid("Invalid angular radius of an authored directional light");
        }
        for (usize j = 0; j < i; ++j)
        {
            if (ids[j] == id)
            {
                return inoutFailure.FailInvalid("Duplicate authored light identity");
            }
        }
        ids[i] = id;
    }
    for (usize i = 0; i < pixels; ++i)
    {
        foundation::StaticArray<float64, RGB_COMPONENTS> pixel{};
        if (reader.ReadFloats({pixel.GetData(), pixel.GetSize()}, inoutFailure) == false)
        {
            return false;
        }
        for (const float64 value : pixel)
        {
            if (value < 0 || value > static_cast<float64>(format::MAX_EMISSION))
            {
                return inoutFailure.FailInvalid("Invalid HDR environment texel");
            }
        }
    }
    return true;
}

struct SourceMaterialRecord final
{
    uint32 Identity = 0;
    std::string_view Name;
    math::Vector3 Reflectance{1, 1, 1};
    format::MaterialScattering Scattering;
    /// Closure program of a Program material; zero otherwise.
    format::MaterialProgram Program{};
};
/// Optional member of a material description's "source_material": the GetConductorSpectrumName of a rough conductor's
/// measured index spectrum. Absent for ConductorSpectrum::None.
constexpr std::string_view SOURCE_INDEX_SPECTRUM_KEY = "index_spectrum";
/// Hex digits of one program record in a material description's "program" member.
constexpr usize MATERIAL_PROGRAM_HEX_DIGITS = 2 * format::MATERIAL_PROGRAM_BYTES;
/// Bits of one hex digit.
constexpr uint32 HEX_DIGIT_BITS = 4;
/// Report whether a version 7 or later material record carries typed source parameters: the V7 extension, and the
/// LUSCN v11 program record after it for a Program material or the v19 conductor spectrum record after it for a
/// rough conductor.
[[nodiscard]] bool IsTypedMaterialRecord(std::span<const uint8> bytes) noexcept
{
    return bytes.size() == MATERIAL_RECORD_V6_BYTES + format::MATERIAL_EXTENSION_V7_BYTES ||
           bytes.size() ==
               MATERIAL_RECORD_V6_BYTES + format::MATERIAL_EXTENSION_V7_BYTES + format::MATERIAL_PROGRAM_BYTES ||
           bytes.size() ==
               MATERIAL_RECORD_V6_BYTES + format::MATERIAL_EXTENSION_V7_BYTES + format::CONDUCTOR_SPECTRUM_RECORD_BYTES;
}
[[nodiscard]] bool DecodeSourceMaterial(foundation::BorrowedView<const uint8> bytes,
                                        SourceMaterialRecord& outRecord,
                                        Failure& inoutFailure) noexcept
{
    if (bytes.IsValid() == false ||
        (bytes.GetSize() != format::MATERIAL_EXTENSION_V7_BYTES &&
         bytes.GetSize() != format::MATERIAL_EXTENSION_V7_BYTES + format::MATERIAL_PROGRAM_BYTES &&
         bytes.GetSize() != format::MATERIAL_EXTENSION_V7_BYTES + format::CONDUCTOR_SPECTRUM_RECORD_BYTES))
    {
        return inoutFailure.FailInvalid("truncated source material");
    }
    outRecord.Identity = DecodeUint32(bytes.GetDataOrNull());
    const uint32 nameBytes = DecodeUint32(bytes.GetDataOrNull() + offsetof(format::MaterialExtensionV7, NameBytes));
    if (nameBytes > format::MAX_MATERIAL_NAME_BYTES)
    {
        return inoutFailure.FailInvalid("invalid material name length");
    }
    const uint8* name = bytes.GetDataOrNull() + offsetof(format::MaterialExtensionV7, Name);
    outRecord.Name = {reinterpret_cast<const char*>(name), nameBytes};
    foundation::parsing::ParseError utf8;
    if (foundation::parsing::ValidateUtf8(outRecord.Name, utf8) != foundation::parsing::ParseStatus::Ok)
    {
        return inoutFailure.FailInvalid("invalid source material UTF-8");
    }
    for (usize byte = nameBytes; byte < format::MAX_MATERIAL_NAME_BYTES; ++byte)
    {
        if (name[byte] != 0)
        {
            return inoutFailure.FailInvalid("invalid source material name padding");
        }
    }
    const uint32 model = DecodeUint32(bytes.GetDataOrNull() + offsetof(format::MaterialExtensionV7, Model));
    outRecord.Scattering.Model = static_cast<format::MaterialModel>(model);
    const uint8* floats = bytes.GetDataOrNull() + offsetof(format::MaterialExtensionV7, Reflectance);
    usize offset = 0;
    const auto read = [&floats, &offset]() noexcept {
        const float32 value = static_cast<float32>(DecodeFloat(floats + offset));
        offset += sizeof(float32);
        return value;
    };
    outRecord.Reflectance = {read(), read(), read()};
    for (float32& value : outRecord.Scattering.Eta)
    {
        value = read();
    }
    for (float32& value : outRecord.Scattering.K)
    {
        value = read();
    }
    outRecord.Scattering.AlphaU = read();
    outRecord.Scattering.AlphaV = read();
    outRecord.Scattering.CoatingEta = read();
    outRecord.Scattering.CoatingThickness = read();
    // A record cut from a version 19 bundle keeps its rough conductor's spectrum record (HasConductorSpectrumRecord).
    const bool hasSpectrum =
        format::HasRoughConductorLobe(outRecord.Scattering.Model) == true &&
        bytes.GetSize() == format::MATERIAL_EXTENSION_V7_BYTES + format::CONDUCTOR_SPECTRUM_RECORD_BYTES;
    if (hasSpectrum == true)
    {
        const uint32 tag = DecodeUint32(bytes.GetDataOrNull() + format::MATERIAL_EXTENSION_V7_BYTES);
        if (format::IsConductorSpectrumTagValid(tag) == false)
        {
            return inoutFailure.FailInvalid("unknown conductor index spectrum; recook the material's scene source");
        }
        outRecord.Scattering.IndexSpectrum = static_cast<format::ConductorSpectrum>(tag);
    }
    if (format::IsStoredMaterialScatteringValid(outRecord.Scattering) == false ||
        math::IsFinite(outRecord.Reflectance) == false || outRecord.Reflectance.X < 0 || outRecord.Reflectance.X > 1 ||
        outRecord.Reflectance.Y < 0 || outRecord.Reflectance.Y > 1 || outRecord.Reflectance.Z < 0 ||
        outRecord.Reflectance.Z > 1)
    {
        return inoutFailure.FailInvalid("invalid source material parameters");
    }
    const bool isProgram = outRecord.Scattering.Model == format::MaterialModel::Program;
    if (bytes.GetSize() != format::MATERIAL_EXTENSION_V7_BYTES +
                               (isProgram == true ? format::MATERIAL_PROGRAM_BYTES : 0) +
                               (hasSpectrum == true ? format::CONDUCTOR_SPECTRUM_RECORD_BYTES : 0))
    {
        return inoutFailure.FailInvalid("a closure-program material record must be followed by its program alone");
    }
    if (isProgram == true && format::DecodeMaterialProgram({bytes.GetDataOrNull() + format::MATERIAL_EXTENSION_V7_BYTES,
                                                            format::MATERIAL_PROGRAM_BYTES},
                                                           outRecord.Program) == false)
    {
        return inoutFailure.FailInvalid("invalid closure program; recook the material's scene source");
    }
    return true;
}
JsonIndex AddSourceMaterial(JsonTree& inoutTree, const SourceMaterialRecord& record) noexcept
{
    const JsonIndex result = inoutTree.AddObject();
    inoutTree.SetMember(result, "identity", inoutTree.AddInteger(record.Identity));
    inoutTree.SetMember(result, "name", inoutTree.AddString(record.Name));
    inoutTree.SetMember(result, "model", inoutTree.AddInteger(static_cast<uint32>(record.Scattering.Model)));
    const JsonIndex reflectance = inoutTree.AddArray();
    for (const float32 value : {record.Reflectance.X, record.Reflectance.Y, record.Reflectance.Z})
    {
        inoutTree.Append(reflectance, inoutTree.AddFloat(static_cast<float64>(value)));
    }
    inoutTree.SetMember(result, "reflectance", reflectance);
    const JsonIndex eta = inoutTree.AddArray();
    const JsonIndex extinction = inoutTree.AddArray();
    for (const float32 value : record.Scattering.Eta)
    {
        inoutTree.Append(eta, inoutTree.AddFloat(static_cast<float64>(value)));
    }
    for (const float32 value : record.Scattering.K)
    {
        inoutTree.Append(extinction, inoutTree.AddFloat(static_cast<float64>(value)));
    }
    inoutTree.SetMember(result, "eta", eta);
    inoutTree.SetMember(result, "k", extinction);
    inoutTree.SetMember(result, "alpha_u", inoutTree.AddFloat(static_cast<float64>(record.Scattering.AlphaU)));
    inoutTree.SetMember(result, "alpha_v", inoutTree.AddFloat(static_cast<float64>(record.Scattering.AlphaV)));
    inoutTree.SetMember(result, "coating_eta", inoutTree.AddFloat(static_cast<float64>(record.Scattering.CoatingEta)));
    inoutTree.SetMember(result,
                        "coating_thickness",
                        inoutTree.AddFloat(static_cast<float64>(record.Scattering.CoatingThickness)));
    if (record.Scattering.IndexSpectrum != format::ConductorSpectrum::None)
    {
        inoutTree.SetMember(result,
                            SOURCE_INDEX_SPECTRUM_KEY,
                            inoutTree.AddString(format::GetConductorSpectrumName(record.Scattering.IndexSpectrum)));
    }
    if (record.Scattering.Model == format::MaterialModel::Program)
    {
        // The exact record bytes keep the description canonical and decode through the shared validator.
        format::MaterialProgramBytes bytes{};
        format::EncodeMaterialProgram(record.Program, bytes);
        constexpr std::string_view HEX = "0123456789abcdef";
        StaticArray<char, MATERIAL_PROGRAM_HEX_DIGITS> digits{};
        for (usize byte = 0; byte < bytes.GetSize(); ++byte)
        {
            digits[2 * byte] = HEX[bytes[byte] >> HEX_DIGIT_BITS];
            digits[2 * byte + 1] = HEX[bytes[byte] & ((1U << HEX_DIGIT_BITS) - 1)];
        }
        inoutTree.SetMember(result, "program", inoutTree.AddString({digits.GetData(), digits.GetSize()}));
    }
    return result;
}
/// Decode a material description's lowercase hex program record.
[[nodiscard]] bool ReadSourceMaterialProgram(std::string_view text, format::MaterialProgram& outProgram) noexcept
{
    if (text.size() != MATERIAL_PROGRAM_HEX_DIGITS)
    {
        return false;
    }
    format::MaterialProgramBytes bytes{};
    for (usize byte = 0; byte < bytes.GetSize(); ++byte)
    {
        uint32 value = 0;
        for (usize digit = 0; digit < 2; ++digit)
        {
            const char character = text[2 * byte + digit];
            constexpr uint32 DECIMAL_DIGITS = 10;
            const bool isDecimal = character >= '0' && character <= '9';
            const bool isLetter = character >= 'a' && character <= 'f';
            if (isDecimal == false && isLetter == false)
            {
                return false;
            }
            value =
                (value << HEX_DIGIT_BITS) | (isDecimal == true ? static_cast<uint32>(character - '0')
                                                               : DECIMAL_DIGITS + static_cast<uint32>(character - 'a'));
        }
        bytes[byte] = static_cast<uint8>(value);
    }
    return format::DecodeMaterialProgram({bytes.GetData(), bytes.GetSize()}, outProgram);
}
[[nodiscard]] bool ReadSourceMaterial(const JsonTree& tree,
                                      JsonIndex source,
                                      SourceMaterialRecord& outRecord,
                                      Failure& inoutFailure) noexcept
{
    static constexpr std::string_view KEYS[] = {"identity",
                                                "name",
                                                "model",
                                                "reflectance",
                                                "eta",
                                                "k",
                                                "alpha_u",
                                                "alpha_v",
                                                "coating_eta",
                                                "coating_thickness"};
    static constexpr std::string_view PROGRAM_KEYS[] = {"identity",
                                                        "name",
                                                        "model",
                                                        "reflectance",
                                                        "eta",
                                                        "k",
                                                        "alpha_u",
                                                        "alpha_v",
                                                        "coating_eta",
                                                        "coating_thickness",
                                                        "program"};
    static constexpr std::string_view SPECTRUM_KEYS[] = {"identity",
                                                         "name",
                                                         "model",
                                                         "reflectance",
                                                         "eta",
                                                         "k",
                                                         "alpha_u",
                                                         "alpha_v",
                                                         "coating_eta",
                                                         "coating_thickness",
                                                         SOURCE_INDEX_SPECTRUM_KEY};
    const JsonIndex program = tree.GetMember(source, "program");
    const JsonIndex spectrum = tree.GetMember(source, SOURCE_INDEX_SPECTRUM_KEY);
    const bool hasExactKeys = program != NO_JSON_NODE    ? tree.HasExactKeys(source, PROGRAM_KEYS)
                              : spectrum != NO_JSON_NODE ? tree.HasExactKeys(source, SPECTRUM_KEYS)
                                                         : tree.HasExactKeys(source, KEYS);
    if (hasExactKeys == false)
    {
        return inoutFailure.FailInvalid("invalid source material fields");
    }
    if (spectrum != NO_JSON_NODE &&
        (tree.GetKind(spectrum) != JsonKind::String ||
         format::TryFindConductorSpectrum(tree.GetText(spectrum), outRecord.Scattering.IndexSpectrum) == false ||
         outRecord.Scattering.IndexSpectrum == format::ConductorSpectrum::None))
    {
        return inoutFailure.FailInvalid(
            "invalid source material index spectrum: name silver, aluminium, gold or copper, or omit it");
    }
    const JsonNode& identity = tree.GetNode(tree.GetMember(source, "identity"));
    const JsonNode& model = tree.GetNode(tree.GetMember(source, "model"));
    const JsonIndex name = tree.GetMember(source, "name");
    constexpr uint32 MAXIMUM_SOURCE_IDENTITY = ~uint32{0};
    if (identity.Kind != JsonKind::Integer || identity.Integer < 0 ||
        identity.Integer > static_cast<int64>(MAXIMUM_SOURCE_IDENTITY) || model.Kind != JsonKind::Integer ||
        model.Integer < 0 || model.Integer > static_cast<int64>(format::LAST_MATERIAL_MODEL) ||
        tree.GetKind(name) != JsonKind::String || tree.GetText(name).size() > format::MAX_MATERIAL_NAME_BYTES)
    {
        return inoutFailure.FailInvalid("invalid source material identity or model");
    }
    outRecord.Identity = static_cast<uint32>(identity.Integer);
    outRecord.Name = tree.GetText(name);
    outRecord.Scattering.Model = static_cast<format::MaterialModel>(model.Integer);
    for (const std::string_view key : {"reflectance", "eta", "k"})
    {
        const JsonIndex values = tree.GetMember(source, key);
        if (AreAuthoredNumbers(tree, values, format::MATERIAL_RGB_CHANNELS) == false)
        {
            return inoutFailure.FailInvalid("invalid source material RGB parameters");
        }
        for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
        {
            const float32 value = static_cast<float32>(GetNumberItem(tree, values, channel).ToFloat());
            if (key == "eta")
            {
                outRecord.Scattering.Eta[channel] = value;
            }
            else if (key == "k")
            {
                outRecord.Scattering.K[channel] = value;
            }
            else if (channel == 0)
            {
                outRecord.Reflectance.X = value;
            }
            else if (channel == 1)
            {
                outRecord.Reflectance.Y = value;
            }
            else
            {
                outRecord.Reflectance.Z = value;
            }
        }
    }
    const auto readScalar = [&tree, source](std::string_view key, float32& outValue) noexcept {
        PythonNumber number;
        if (IsAuthoredNumber(tree, tree.GetMember(source, key), number) == false)
        {
            return false;
        }
        outValue = static_cast<float32>(number.ToFloat());
        return true;
    };
    if (readScalar("alpha_u", outRecord.Scattering.AlphaU) == false ||
        readScalar("alpha_v", outRecord.Scattering.AlphaV) == false ||
        readScalar("coating_eta", outRecord.Scattering.CoatingEta) == false ||
        readScalar("coating_thickness", outRecord.Scattering.CoatingThickness) == false ||
        format::IsStoredMaterialScatteringValid(outRecord.Scattering) == false ||
        math::IsFinite(outRecord.Reflectance) == false || outRecord.Reflectance.X < 0 || outRecord.Reflectance.X > 1 ||
        outRecord.Reflectance.Y < 0 || outRecord.Reflectance.Y > 1 || outRecord.Reflectance.Z < 0 ||
        outRecord.Reflectance.Z > 1)
    {
        return inoutFailure.FailInvalid("invalid source material optical parameters");
    }
    const bool isProgram = outRecord.Scattering.Model == format::MaterialModel::Program;
    if (isProgram != (program != NO_JSON_NODE) ||
        (isProgram == true && (tree.GetKind(program) != JsonKind::String ||
                               ReadSourceMaterialProgram(tree.GetText(program), outRecord.Program) == false)))
    {
        return inoutFailure.FailInvalid(
            "invalid closure program in the material description; reimport the material's scene source");
    }
    return true;
}
void AppendSourceMaterial(ByteWriter& inoutWriter, const SourceMaterialRecord& record, uint32 version) noexcept
{
    inoutWriter.AppendUint32(record.Identity);
    inoutWriter.AppendUint32(static_cast<uint32>(record.Name.size()));
    inoutWriter.Append(record.Name);
    for (usize byte = record.Name.size(); byte < format::MAX_MATERIAL_NAME_BYTES; ++byte)
    {
        inoutWriter.Append(char{0});
    }
    inoutWriter.AppendUint32(static_cast<uint32>(record.Scattering.Model));
    for (const float32 value : {record.Reflectance.X, record.Reflectance.Y, record.Reflectance.Z})
    {
        inoutWriter.AppendFloat32(static_cast<float64>(value));
    }
    for (const float32 value : record.Scattering.Eta)
    {
        inoutWriter.AppendFloat32(static_cast<float64>(value));
    }
    for (const float32 value : record.Scattering.K)
    {
        inoutWriter.AppendFloat32(static_cast<float64>(value));
    }
    inoutWriter.AppendFloat32(static_cast<float64>(record.Scattering.AlphaU));
    inoutWriter.AppendFloat32(static_cast<float64>(record.Scattering.AlphaV));
    inoutWriter.AppendFloat32(static_cast<float64>(record.Scattering.CoatingEta));
    inoutWriter.AppendFloat32(static_cast<float64>(record.Scattering.CoatingThickness));
    if (record.Scattering.Model == format::MaterialModel::Program)
    {
        format::MaterialProgramBytes bytes{};
        format::EncodeMaterialProgram(record.Program, bytes);
        inoutWriter.AppendBytes({bytes.GetData(), bytes.GetSize()});
    }
    if (format::HasConductorSpectrumRecord(version, record.Scattering.Model) == true)
    {
        inoutWriter.AppendUint32(static_cast<uint32>(record.Scattering.IndexSpectrum));
    }
}
struct BundleMaterial final
{
    std::span<const uint8> Bytes;
    uint32 Texture = 0;
    /// Version 6 surface and emission map indices, or NO_TEXTURE.
    uint32 SurfaceTexture = format::NO_TEXTURE;
    uint32 EmissionTexture = format::NO_TEXTURE;
};

struct BundleObject final
{
    uint32 Mesh = 0;
    uint32 Material = 0;
    float64 Transform[format::OBJECT_TRANSFORM_COMPONENTS]{};
    uint64 SourceId = 0;
};

struct BundleParts final
{
    uint32 Version = format::VERSION_1;
    foundation::BorrowedView<const uint8> Lighting;
    Array<std::span<const uint8>> Textures;
    Array<BundleMaterial> Materials;
    Array<std::span<const uint8>> Meshes;
    Array<BundleObject> Objects;
    float64 Camera[CAMERA_FLOATS]{};
};

[[nodiscard]] bool ReadTextures(BundleReader& inoutReader,
                                std::span<const uint8> data,
                                uint32 textureCount,
                                const format::BundleLimits& limits,
                                BundleParts& outParts,
                                Failure& inoutFailure) noexcept
{
    usize textureBytes = 0;
    for (uint32 i = 0; i < textureCount; ++i)
    {
        const usize start = inoutReader.GetOffset();
        std::span<const uint8> header;
        if (inoutReader.Take(12, header, inoutFailure) == false)
        {
            return false;
        }
        const uint32 width = DecodeUint32(header.data());
        const uint32 height = DecodeUint32(header.data() + 4);
        const uint32 count = DecodeUint32(header.data() + 8);
        textureBytes += count;
        if (width == 0 || width > format::MAX_TEXTURE_DIMENSION || height == 0 ||
            height > format::MAX_TEXTURE_DIMENSION ||
            uint64{count} != uint64{width} * uint64{height} * format::TEXEL_BYTES ||
            count > format::MAX_TEXTURE_BYTES || textureBytes > limits.TotalTextureBytes)
        {
            return inoutFailure.FailInvalid("Cooked texture budget");
        }
        std::span<const uint8> texels;
        if (inoutReader.Take(count, texels, inoutFailure) == false)
        {
            return false;
        }
        if (outParts.Textures.TryAdd(data.subspan(start, inoutReader.GetOffset() - start)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    return true;
}

[[nodiscard]] bool ReadMaterials(BundleReader& inoutReader,
                                 std::span<const uint8> data,
                                 // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                                 uint32 version,
                                 uint32 materialCount,
                                 uint32 textureCount,
                                 BundleParts& outParts,
                                 Failure& inoutFailure) noexcept
{
    for (uint32 i = 0; i < materialCount; ++i)
    {
        const usize start = inoutReader.GetOffset();
        uint32 texture[1]{};
        if (inoutReader.ReadIntegers(texture, inoutFailure) == false)
        {
            return false;
        }
        uint32 address[1] = {(0 < texture[0] && texture[0] < textureCount) ? format::ADDRESS_REPEAT
                                                                           : format::ADDRESS_CLAMP};
        float64 values[5]{};
        if ((version != format::VERSION_1 && inoutReader.ReadIntegers(address, inoutFailure) == false) ||
            inoutReader.ReadFloats(values, inoutFailure) == false)
        {
            return false;
        }
        if (address[0] > format::ADDRESS_REPEAT)
        {
            return inoutFailure.FailInvalid("Invalid cooked sampler address");
        }
        const float64 metallic = values[0];
        const float64 roughness = values[1];
        const float64 emissionMinimum = math::Min(values[2], math::Min(values[3], values[4]));
        const float64 emissionMaximum = math::Max(values[2], math::Max(values[3], values[4]));
        if ((texture[0] != format::NO_TEXTURE && texture[0] >= textureCount) ||
            (0 <= metallic && metallic <= 1) == false ||
            (MIN_ROUGHNESS_REFERENCE <= roughness && roughness <= 1) == false || emissionMinimum < 0 ||
            emissionMaximum > MAX_EMISSION_REFERENCE || math::IsFinite(values[2]) == false ||
            math::IsFinite(values[3]) == false || math::IsFinite(values[4]) == false)
        {
            return inoutFailure.FailInvalid("Invalid cooked material");
        }
        uint32 surfaceTexture = format::NO_TEXTURE;
        uint32 emissionTexture = format::NO_TEXTURE;
        if (format::HasLightingRecords(version) == true)
        {
            std::span<const uint8> extra;
            if (inoutReader.Take(MATERIAL_RECORD_V3_BYTES - MATERIAL_RECORD_V2_BYTES, extra, inoutFailure) == false)
            {
                return false;
            }
            const uint32 flags = DecodeUint32(extra.data());
            const uint64 sourceId =
                uint64{DecodeUint32(extra.data() + 4)} | (uint64{DecodeUint32(extra.data() + 8)} << 32);
            const float64 power = DecodeFloat(extra.data() + 12);
            // Version 5 stores the alpha mode in the version 3 reserved word, then the
            // cutoff and a new reserved word; version 6 replaces that word by its maps.
            const bool hasSurfaceMaps = format::HasSurfaceMaps(version);
            std::span<const uint8> alpha;
            if (format::HasMaterialAlpha(version) == true &&
                inoutReader.Take((hasSurfaceMaps == true ? MATERIAL_RECORD_V6_BYTES : MATERIAL_RECORD_V5_BYTES) -
                                     MATERIAL_RECORD_V3_BYTES,
                                 alpha,
                                 inoutFailure) == false)
            {
                return false;
            }
            const uint8* reservedOrNull = alpha.empty() == true     ? extra.data() + MATERIAL_V3_RESERVED_OFFSET
                                          : hasSurfaceMaps == false ? alpha.data() + sizeof(float32)
                                                                    : nullptr;
            if (format::AreMaterialEmissionFlagsValid(version, flags, sourceId, emissionMaximum > 0) == false ||
                (reservedOrNull != nullptr && DecodeUint32(reservedOrNull) != 0) || math::IsFinite(power) == false ||
                power < 0 || power > static_cast<float64>(format::MAX_LIGHT_INTENSITY) ||
                ((flags & format::EMISSION_HAS_POWER) == 0 && power != 0))
            {
                return inoutFailure.FailInvalid("Invalid authored emitter flags, identity or power");
            }
            if (alpha.empty() == false)
            {
                const uint32 mode = DecodeUint32(extra.data() + MATERIAL_V3_RESERVED_OFFSET);
                const float64 cutoff = DecodeFloat(alpha.data());
                if (mode > format::ALPHA_MASKED || math::IsFinite(cutoff) == false || cutoff < 0 || cutoff > 1 ||
                    (mode == format::ALPHA_OPAQUE && cutoff != 0))
                {
                    return inoutFailure.FailInvalid("Invalid cooked material alpha");
                }
            }
            if (hasSurfaceMaps == true)
            {
                surfaceTexture = DecodeUint32(alpha.data() + MATERIAL_V6_SURFACE_OFFSET);
                emissionTexture = DecodeUint32(alpha.data() + MATERIAL_V6_EMISSION_OFFSET);
                const float64 normalScale = DecodeFloat(alpha.data() + MATERIAL_V6_NORMAL_SCALE_OFFSET);
                if ((surfaceTexture != format::NO_TEXTURE && surfaceTexture >= textureCount) ||
                    (emissionTexture != format::NO_TEXTURE && emissionTexture >= textureCount) ||
                    math::IsFinite(normalScale) == false || normalScale < 0 ||
                    normalScale > static_cast<float64>(format::MAX_NORMAL_SCALE) ||
                    (surfaceTexture == format::NO_TEXTURE && normalScale != 0))
                {
                    return inoutFailure.FailInvalid("Invalid cooked material maps");
                }
            }
        }
        if (version >= format::VERSION_7)
        {
            const usize extensionStart = inoutReader.GetOffset();
            std::span<const uint8> extension;
            SourceMaterialRecord source;
            if (inoutReader.Take(format::MATERIAL_EXTENSION_V7_BYTES, extension, inoutFailure) == false)
            {
                return false;
            }
            const format::MaterialModel model = static_cast<format::MaterialModel>(
                DecodeUint32(extension.data() + offsetof(format::MaterialExtensionV7, Model)));
            const bool isProgram = model == format::MaterialModel::Program;
            std::span<const uint8> program;
            if (isProgram == true && inoutReader.Take(format::MATERIAL_PROGRAM_BYTES, program, inoutFailure) == false)
            {
                return false;
            }
            std::span<const uint8> spectrum;
            if (format::HasConductorSpectrumRecord(version, model) == true &&
                inoutReader.Take(format::CONDUCTOR_SPECTRUM_RECORD_BYTES, spectrum, inoutFailure) == false)
            {
                return false;
            }
            if (DecodeSourceMaterial({data.data() + extensionStart, inoutReader.GetOffset() - extensionStart},
                                     source,
                                     inoutFailure) == false)
            {
                return false;
            }
            if (version < format::GetMaterialScatteringBundleVersion(source.Scattering))
            {
                return inoutFailure.FailInvalid("Material model requires a newer LUSCN version");
            }
        }
        BundleMaterial material;
        material.Bytes = data.subspan(start, inoutReader.GetOffset() - start);
        // The repeat belongs to the assembled slot, outside the reusable source material.
        if (version >= format::VERSION_20)
        {
            std::span<const uint8> repeat;
            if (inoutReader.Take(format::CLIFF_REPEAT_BYTES, repeat, inoutFailure) == false)
            {
                return false;
            }
            const float64 width = DecodeFloat(repeat.data());
            if (math::IsFinite(width) == false || width < 0)
            {
                return inoutFailure.FailInvalid("Use a positive cliff repeat in metres or zero for mesh UVs.");
            }
        }
        if (format::HasTerrainLayerMaps(version) == true)
        {
            uint32 layerMaps[format::TERRAIN_LAYER_MAP_COUNT]{};
            if (inoutReader.ReadIntegers(layerMaps, inoutFailure) == false)
            {
                return false;
            }
            // Only the World composer writes layered terrain, so a cooked asset bundle never holds one.
            for (const uint32 layerMap : layerMaps)
            {
                if (layerMap != format::NO_TEXTURE)
                {
                    return inoutFailure.FailInvalid(
                        "Layered terrain belongs to a composed World. Import its source scene and add the Terrain in "
                        "the World Editor.");
                }
            }
        }
        material.Texture = texture[0];
        material.SurfaceTexture = surfaceTexture;
        material.EmissionTexture = emissionTexture;
        if (outParts.Materials.TryAdd(material) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    return true;
}

/// A version 6 vertex tangent: handedness +1/-1 with a finite direction whose part
/// perpendicular to the vertex normal exceeds MIN_TANGENT_PERPENDICULAR, or all zero.
[[nodiscard]] bool IsValidTangent(const uint8* vertex) noexcept
{
    const auto decodeVector = [vertex](usize offset) {
        return math::Vector3d{DecodeFloat(vertex + offset),
                              DecodeFloat(vertex + offset + sizeof(float32)),
                              DecodeFloat(vertex + offset + 2 * sizeof(float32))};
    };
    const math::Vector3d normal = decodeVector(offsetof(format::VertexRecordV6, Normal));
    const math::Vector3d direction = decodeVector(offsetof(format::VertexRecordV6, Tangent));
    const float64 handedness = DecodeFloat(vertex + offsetof(format::VertexRecordV6, Tangent) +
                                           (format::TANGENT_COMPONENTS - 1) * sizeof(float32));
    if (math::IsFinite(direction) == false || math::IsFinite(handedness) == false)
    {
        return false;
    }
    if (handedness == 0)
    {
        return direction.X == 0 && direction.Y == 0 && direction.Z == 0;
    }
    const float64 normalLength = math::Length(normal);
    if ((handedness == 1 || handedness == -1) == false || normalLength <= 0)
    {
        return false;
    }
    const math::Vector3d unitNormal = normal * (1.0 / normalLength);
    return math::Length(direction - unitNormal * math::Dot(unitNormal, direction)) >
           static_cast<float64>(format::MIN_TANGENT_PERPENDICULAR);
}

[[nodiscard]] bool ReadMeshes(BundleReader& inoutReader,
                              std::span<const uint8> data,
                              uint32 meshCount,
                              const format::BundleLimits& limits,
                              BundleParts& outParts,
                              Failure& inoutFailure) noexcept
{
    const uint32 version = outParts.Version;
    const usize vertexBytes = format::GetVertexRecordBytes(version);
    usize vertices = 0;
    usize indices = 0;
    for (uint32 i = 0; i < meshCount; ++i)
    {
        const usize start = inoutReader.GetOffset();
        uint32 counts[2]{};
        if (inoutReader.ReadIntegers(counts, inoutFailure) == false)
        {
            return false;
        }
        const uint32 vertexCount = counts[0];
        const uint32 indexCount = counts[1];
        vertices += vertexCount;
        indices += indexCount;
        if (vertexCount == 0 || vertexCount > limits.Vertices || vertices > limits.Vertices || indexCount == 0 ||
            indexCount > limits.TotalIndices || indexCount % format::TRIANGLE_CORNERS != 0 ||
            (format::HasImplicitBakeCoordinates(version) == true && indices > limits.TotalIndices) ||
            (format::HasImplicitBakeCoordinates(version) == false && indexCount > format::MAX_INDICES))
        {
            return inoutFailure.FailInvalid("Cooked geometry budget");
        }
        std::span<const uint8> vertexData;
        if (inoutReader.Take(usize{vertexCount} * vertexBytes, vertexData, inoutFailure) == false)
        {
            return false;
        }
        for (uint32 vertex = 0; vertex < vertexCount; ++vertex)
        {
            const uint8* base = vertexData.data() + usize{vertex} * vertexBytes;
            bool isValid = true;
            PythonSum length;
            for (usize component = 0; component < format::VERTEX_COMPONENTS; ++component)
            {
                const float64 value = DecodeFloat(base + component * 4);
                isValid = isValid && math::IsFinite(value);
                if (component >= 3 && component < 6)
                {
                    length.Add(MakeNumber(value * value));
                }
            }
            if (format::HasStoredBakeCoordinates(version) == true)
            {
                const float64 u = DecodeFloat(base + sizeof(format::VertexRecord));
                const float64 v = DecodeFloat(base + sizeof(format::VertexRecord) + sizeof(float32));
                isValid = isValid == true && math::IsFinite(u) == true && math::IsFinite(v) == true && u >= 0 &&
                          u <= 1 && v >= 0 && v <= 1;
            }
            if (format::HasSurfaceMaps(version) == true)
            {
                isValid = isValid == true && IsValidTangent(base) == true;
            }
            if (isValid == false || length.GetResult().Float <= MIN_DIRECTION_SQUARED)
            {
                return inoutFailure.FailInvalid("Invalid cooked vertex");
            }
        }
        std::span<const uint8> indexData;
        if (inoutReader.Take(usize{indexCount} * 4, indexData, inoutFailure) == false)
        {
            return false;
        }
        for (uint32 index = 0; index < indexCount; ++index)
        {
            if (DecodeUint32(indexData.data() + usize{index} * 4) >= vertexCount)
            {
                return inoutFailure.FailInvalid("Cooked index outside mesh");
            }
        }
        if (outParts.Meshes.TryAdd(data.subspan(start, inoutReader.GetOffset() - start)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    return true;
}

/// split_bundle(data): validate the complete binary profile before any publication.
[[nodiscard]] bool SplitBundle(std::span<const uint8> data,
                               const format::BundleLimits& importLimits,
                               BundleParts& outParts,
                               Failure& inoutFailure) noexcept
{
    if (data.size() > importLimits.BundleBytes)
    {
        return inoutFailure.FailInvalid("Cooked scene byte limit");
    }
    BundleReader reader(data);
    std::span<const uint8> magic;
    if (reader.Take(format::MAGIC.size(), magic, inoutFailure) == false)
    {
        return false;
    }
    if (std::memcmp(magic.data(), format::MAGIC.data(), format::MAGIC.size()) != 0)
    {
        return inoutFailure.FailInvalid("Unsupported cooked scene magic");
    }
    uint32 header[5]{};
    if (reader.ReadIntegers(header, inoutFailure) == false || reader.ReadFloats(outParts.Camera, inoutFailure) == false)
    {
        return false;
    }
    const uint32 version = header[0];
    outParts.Version = version;
    const uint32 meshCount = header[1];
    const uint32 materialCount = header[2];
    const uint32 textureCount = header[3];
    const uint32 objectCount = header[4];
    if (format::IsSupportedVersion(version) == false)
    {
        return inoutFailure.FailInvalid("Unsupported cooked scene version");
    }
    if (format::HasAnalyticSurfaces(version) == true)
    {
        // Only a composed World fills these tables; the content closure has no artifact for a surface without a mesh.
        const usize trailerBytes = GetEmptySceneTrailerBytes(version);
        if (data.size() < trailerBytes)
        {
            return inoutFailure.FailInvalid("Cooked scene ends before its trailing tables");
        }
        for (const uint8 byte : data.last(trailerBytes))
        {
            if (byte != 0)
            {
                return inoutFailure.FailInvalid(
                    "Cooked scene has analytic surfaces or foliage: author them in the World instead");
            }
        }
    }
    const format::BundleLimits& limits =
        version >= format::VERSION_5 ? importLimits : format::RESIDENT_REFERENCE_LIMITS;
    if (data.size() > limits.BundleBytes || meshCount < 1 || meshCount > limits.Meshes || materialCount < 1 ||
        materialCount > limits.Materials || textureCount > limits.Textures || objectCount < 1 ||
        objectCount > limits.Objects)
    {
        return inoutFailure.FailInvalid(version == format::VERSION_5
                                            ? "Cooked scene exceeds the import profile"
                                            : "Cooked scene exceeds resident reference profile");
    }
    const float64 fov = outParts.Camera[CAMERA_FLOATS - 1];
    if ((0 < fov && fov < std::numbers::pi) == false)
    {
        return inoutFailure.FailInvalid("Invalid camera field of view");
    }
    if (ReadTextures(reader, data, textureCount, limits, outParts, inoutFailure) == false ||
        ReadMaterials(reader, data, version, materialCount, textureCount, outParts, inoutFailure) == false ||
        ReadMeshes(reader, data, meshCount, limits, outParts, inoutFailure) == false)
    {
        return false;
    }
    // A version 6 surface map is linear data; no material may sample it as colour.
    for (const BundleMaterial& surface : outParts.Materials)
    {
        for (const BundleMaterial& colour : outParts.Materials)
        {
            if (surface.SurfaceTexture != format::NO_TEXTURE &&
                (colour.Texture == surface.SurfaceTexture || colour.EmissionTexture == surface.SurfaceTexture))
            {
                return inoutFailure.FailInvalid("Cooked surface map also sampled as colour");
            }
        }
    }
    for (uint32 i = 0; i < objectCount; ++i)
    {
        BundleObject object;
        uint32 bindings[2]{};
        if (reader.ReadIntegers(bindings, inoutFailure) == false ||
            reader.ReadFloats(object.Transform, inoutFailure) == false)
        {
            return false;
        }
        if (format::HasLightingRecords(version) == true)
        {
            std::span<const uint8> source;
            if (reader.Take(sizeof(uint64), source, inoutFailure) == false ||
                (DecodeUint32(source.data()) == 0 && DecodeUint32(source.data() + 4) == 0))
            {
                return inoutFailure.FailInvalid("Invalid placed source identity");
            }
        }
        if (format::HasLightingRecords(version) == true)
        {
            const uint8* identity = data.data() + reader.GetOffset() - sizeof(uint64);
            object.SourceId = uint64{DecodeUint32(identity)} | (uint64{DecodeUint32(identity + sizeof(uint32))} << 32);
            for (const BundleObject& previous : outParts.Objects)
            {
                if (previous.SourceId == object.SourceId)
                {
                    return inoutFailure.FailInvalid("Duplicate placed source identity");
                }
            }
        }
        object.Mesh = bindings[0];
        object.Material = bindings[1];
        if (object.Mesh >= meshCount || object.Material >= materialCount)
        {
            return inoutFailure.FailInvalid("Cooked object binding");
        }
        if (outParts.Objects.TryAdd(object) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    if (format::HasLightingRecords(version) == true)
    {
        const usize start = reader.GetOffset();
        const usize trailerBytes = GetEmptySceneTrailerBytes(version);
        if (data.size() - start < trailerBytes)
        {
            return inoutFailure.FailInvalid("Cooked scene ends before its trailing tables");
        }
        const std::span<const uint8> lighting = data.subspan(start, data.size() - start - trailerBytes);
        if (ValidateLightingPayload(lighting, version, inoutFailure) == false)
        {
            return false;
        }
        outParts.Lighting = {lighting.data(), lighting.size()};
        std::span<const uint8> consumed;
        if (reader.Take(lighting.size() + trailerBytes, consumed, inoutFailure) == false)
        {
            return false;
        }
    }
    if (reader.GetOffset() != data.size())
    {
        return inoutFailure.FailInvalid("Trailing cooked scene bytes");
    }
    return true;
}

// ---------------------------------------------------------------------------
// Assembly and dumps.

/// Insert into a sorted list of unique strings (sorted({...})).
[[nodiscard]] bool AddSortedUnique(Array<std::string_view>& inoutValues, std::string_view value) noexcept
{
    usize at = 0;
    while (at < inoutValues.GetSize() && inoutValues[at] < value)
    {
        ++at;
    }
    if (at < inoutValues.GetSize() && inoutValues[at] == value)
    {
        return true;
    }
    if (inoutValues.TryAdd(value) == false)
    {
        return false;
    }
    for (usize i = inoutValues.GetSize() - 1; i > at; --i)
    {
        inoutValues[i] = inoutValues[i - 1];
    }
    inoutValues[at] = value;
    return true;
}

/// list.index(value) for a value known to be present.
[[nodiscard]] uint32 FindIndex(const Array<std::string_view>& values, std::string_view value) noexcept
{
    for (usize i = 0; i < values.GetSize(); ++i)
    {
        if (values[i] == value)
        {
            return static_cast<uint32>(i);
        }
    }
    return static_cast<uint32>(values.GetSize());
}

/// A twelve-number object transform (column-major basis, then position).
struct Transform final
{
    PythonNumber Values[format::OBJECT_TRANSFORM_COMPONENTS];
};

/// world(item): compose parent transforms with the reference's sum() order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void ComposeWorld(const JsonTree& tree, JsonIndex objects, JsonIndex item, Transform& outWorld, usize depth) noexcept
{
    const JsonIndex local = tree.GetMember(item, "transform");
    const std::string_view parent = tree.GetText(tree.GetMember(item, "parent"));
    if (parent.empty() == true || depth > MAX_LEVEL_OBJECTS)
    {
        for (usize i = 0; i < format::OBJECT_TRANSFORM_COMPONENTS; ++i)
        {
            outWorld.Values[i] = GetNumberItem(tree, local, i);
        }
        return;
    }
    // objects = {o["id"]: o}: the last object with an ID wins.
    JsonIndex parentItem = item;
    for (usize i = 0; i < tree.GetCount(objects); ++i)
    {
        if (GetObjectId(tree, objects, i) == parent)
        {
            parentItem = tree.GetItem(objects, i);
        }
    }
    Transform parentWorld;
    ComposeWorld(tree, objects, parentItem, parentWorld, depth + 1);
    for (usize column = 0; column < 3; ++column)
    {
        for (usize row = 0; row < 3; ++row)
        {
            PythonSum sum;
            for (usize k = 0; k < 3; ++k)
            {
                sum.Add(MultiplyPython(parentWorld.Values[k * 3 + row], GetNumberItem(tree, local, column * 3 + k)));
            }
            outWorld.Values[column * 3 + row] = sum.GetResult();
        }
    }
    for (usize row = 0; row < 3; ++row)
    {
        PythonSum sum;
        for (usize k = 0; k < 3; ++k)
        {
            sum.Add(MultiplyPython(parentWorld.Values[k * 3 + row], GetNumberItem(tree, local, 9 + k)));
        }
        outWorld.Values[9 + row] = AddPython(parentWorld.Values[9 + row], sum.GetResult());
    }
}

/// Append a texture a material description depends on: the base texture, then the
/// version 6 surface and emission maps, each once. Empty identities are skipped.
[[nodiscard]] bool AddMaterialDependency(Array<std::string_view>& inoutDependencies, std::string_view texture) noexcept
{
    if (texture.empty() == true)
    {
        return true;
    }
    for (const std::string_view dependency : inoutDependencies)
    {
        if (dependency == texture)
        {
            return true;
        }
    }
    return inoutDependencies.TryAdd(texture);
}

/// assemble()'s per-material description checks.
[[nodiscard]] bool IsValidMaterialDescription(const Document& description,
                                              const JsonTree& closureTree,
                                              JsonIndex record,
                                              Failure& inoutFailure) noexcept
{
    const JsonTree& tree = description.Tree;
    const JsonIndex root = description.Root;
    static constexpr std::string_view KEYS[] = {"texture", "metallic", "roughness", "emission", "address"};
    static constexpr std::string_view LIGHTING_KEYS[] = {"texture",
                                                         "metallic",
                                                         "roughness",
                                                         "emission",
                                                         "address",
                                                         "emission_flags",
                                                         "area_source_id",
                                                         "emission_power"};
    static constexpr std::string_view ALPHA_KEYS[] = {"texture",
                                                      "metallic",
                                                      "roughness",
                                                      "emission",
                                                      "address",
                                                      "emission_flags",
                                                      "area_source_id",
                                                      "emission_power",
                                                      "alpha_mode",
                                                      "alpha_cutoff"};
    static constexpr std::string_view SURFACE_KEYS[] = {"texture",
                                                        "metallic",
                                                        "roughness",
                                                        "emission",
                                                        "address",
                                                        "emission_flags",
                                                        "area_source_id",
                                                        "emission_power",
                                                        "alpha_mode",
                                                        "alpha_cutoff",
                                                        "surface_texture",
                                                        "emission_texture",
                                                        "normal_scale"};
    const bool hasLighting = tree.GetMember(root, "emission_flags") != NO_JSON_NODE;
    const bool hasAlpha = tree.GetMember(root, "alpha_mode") != NO_JSON_NODE;
    const bool hasSurfaceMaps = tree.GetMember(root, "surface_texture") != NO_JSON_NODE;
    static constexpr std::string_view SOURCE_KEYS[] = {"texture",
                                                       "metallic",
                                                       "roughness",
                                                       "emission",
                                                       "address",
                                                       "emission_flags",
                                                       "area_source_id",
                                                       "emission_power",
                                                       "alpha_mode",
                                                       "alpha_cutoff",
                                                       "surface_texture",
                                                       "emission_texture",
                                                       "normal_scale",
                                                       "source_material"};
    const bool hasSourceMaterial = tree.GetMember(root, "source_material") != NO_JSON_NODE;
    const bool hasExactKeys = hasSourceMaterial == true ? tree.HasExactKeys(root, SOURCE_KEYS)
                              : hasSurfaceMaps == true  ? tree.HasExactKeys(root, SURFACE_KEYS)
                              : hasAlpha == true        ? tree.HasExactKeys(root, ALPHA_KEYS)
                              : hasLighting == true     ? tree.HasExactKeys(root, LIGHTING_KEYS)
                                                        : tree.HasExactKeys(root, KEYS);
    if (hasExactKeys == false)
    {
        return inoutFailure.FailInvalid("Invalid cooked material fields");
    }
    if (hasSourceMaterial == true)
    {
        SourceMaterialRecord source;
        if (ReadSourceMaterial(tree, tree.GetMember(root, "source_material"), source, inoutFailure) == false)
        {
            return false;
        }
    }
    if (hasAlpha == true)
    {
        const JsonIndex mode = tree.GetMember(root, "alpha_mode");
        const bool isMasked = tree.IsString(mode, "masked");
        PythonNumber cutoff;
        if ((isMasked == false && tree.IsString(mode, "opaque") == false) ||
            IsAuthoredNumber(tree, tree.GetMember(root, "alpha_cutoff"), cutoff) == false ||
            IsLessPython(cutoff, MakeNumber(int64{0})) == true || IsLessPython(MakeNumber(int64{1}), cutoff) == true ||
            (isMasked == false && cutoff.ToFloat() != 0))
        {
            return inoutFailure.FailInvalid("Invalid cooked material alpha");
        }
    }
    if (hasLighting == true)
    {
        uint64 sourceId = 0;
        const JsonNode& flags = tree.GetNode(tree.GetMember(root, "emission_flags"));
        PythonNumber power;
        if (flags.Kind != JsonKind::Integer || flags.Integer < 0 ||
            (static_cast<uint64>(flags.Integer) & ~uint64{format::EMISSION_FLAGS}) != 0 ||
            ReadSourceId(tree, tree.GetMember(root, "area_source_id"), sourceId) == false ||
            IsAuthoredNumber(tree, tree.GetMember(root, "emission_power"), power) == false || power.ToFloat() < 0 ||
            power.ToFloat() > static_cast<float64>(format::MAX_LIGHT_INTENSITY) ||
            ((flags.Integer & format::EMISSION_HAS_POWER) == 0 && power.ToFloat() != 0))
        {
            return inoutFailure.FailInvalid("Invalid material emitter metadata");
        }
        const JsonIndex emissionValues = tree.GetMember(root, "emission");
        bool hasEmission = false;
        if (AreAuthoredNumbers(tree, emissionValues, RGB_COMPONENTS) == true)
        {
            for (usize channel = 0; channel < RGB_COMPONENTS; ++channel)
            {
                hasEmission = hasEmission == true || GetNumberItem(tree, emissionValues, channel).ToFloat() > 0;
            }
        }
        if (format::AreMaterialEmissionFlagsValid(format::VERSION_18,
                                                  static_cast<uint32>(flags.Integer),
                                                  sourceId,
                                                  hasEmission) == false)
        {
            return inoutFailure.FailInvalid("Invalid material emission mode or emitter identity");
        }
    }
    const JsonIndex address = tree.GetMember(root, "address");
    if (tree.IsString(address, "clamp") == false && tree.IsString(address, "repeat") == false)
    {
        return inoutFailure.FailInvalid("Invalid cooked sampler address");
    }
    const JsonIndex texture = tree.GetMember(root, "texture");
    if (tree.GetKind(texture) != JsonKind::String ||
        (tree.GetText(texture).empty() == false && IsResourceId(tree, texture, "texture") == false))
    {
        return inoutFailure.FailInvalid("Cooked material dependency mismatch");
    }
    Array<std::string_view> dependencies;
    if (AddMaterialDependency(dependencies, tree.GetText(texture)) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    if (hasSurfaceMaps == true)
    {
        PythonNumber normalScale;
        const JsonIndex surface = tree.GetMember(root, "surface_texture");
        const JsonIndex emissionMap = tree.GetMember(root, "emission_texture");
        for (const JsonIndex map : {surface, emissionMap})
        {
            if (tree.GetKind(map) != JsonKind::String ||
                (tree.GetText(map).empty() == false && IsResourceId(tree, map, "texture") == false))
            {
                return inoutFailure.FailInvalid("Cooked material dependency mismatch");
            }
        }
        if (IsAuthoredNumber(tree, tree.GetMember(root, "normal_scale"), normalScale) == false ||
            normalScale.ToFloat() < 0 || normalScale.ToFloat() > static_cast<float64>(format::MAX_NORMAL_SCALE) ||
            (tree.GetText(surface).empty() == true && normalScale.ToFloat() != 0) ||
            (tree.GetText(surface).empty() == false &&
             (tree.GetText(surface) == tree.GetText(texture) || tree.GetText(surface) == tree.GetText(emissionMap))))
        {
            return inoutFailure.FailInvalid("Invalid cooked material maps");
        }
        if (AddMaterialDependency(dependencies, tree.GetText(surface)) == false ||
            AddMaterialDependency(dependencies, tree.GetText(emissionMap)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    JsonTree expected;
    const JsonIndex expectedList = expected.AddArray();
    for (const std::string_view dependency : dependencies)
    {
        expected.Append(expectedList, expected.AddString(dependency));
    }
    if (expected.IsOk() == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    if (AreJsonEqual(closureTree, closureTree.GetMember(record, "dependencies"), expected, expectedList) == false)
    {
        return inoutFailure.FailInvalid("Cooked material dependency mismatch");
    }
    PythonNumber metallic;
    PythonNumber roughness;
    const JsonIndex emission = tree.GetMember(root, "emission");
    bool isValid = IsAuthoredNumber(tree, tree.GetMember(root, "metallic"), metallic) == true &&
                   IsAuthoredNumber(tree, tree.GetMember(root, "roughness"), roughness) == true &&
                   AreAuthoredNumbers(tree, emission, 3) == true;
    if (isValid == true)
    {
        isValid = IsLessOrEqualPython(MakeNumber(int64{0}), metallic) == true &&
                  IsLessOrEqualPython(metallic, MakeNumber(int64{1})) == true &&
                  IsLessOrEqualPython(MakeNumber(MIN_ROUGHNESS_REFERENCE), roughness) == true &&
                  IsLessOrEqualPython(roughness, MakeNumber(int64{1})) == true;
        for (usize i = 0; i < 3 && isValid == true; ++i)
        {
            const PythonNumber value = GetNumberItem(tree, emission, i);
            isValid = IsLessPython(value, MakeNumber(int64{0})) == false &&
                      IsLessPython(MakeNumber(MAX_EMISSION_REFERENCE), value) == false;
        }
    }
    return isValid == true ? true : inoutFailure.FailInvalid("Invalid cooked material values");
}

/// Read one closure artifact's bytes.
[[nodiscard]] bool ReadArtifact(std::string_view root,
                                const Document& closure,
                                std::string_view identity,
                                usize maximum,
                                Array<uint8>& outData,
                                Failure& inoutFailure) noexcept
{
    const JsonIndex record = closure.Tree.GetMember(closure.Root, identity);
    String path;
    return ResolveInside(root, closure.Tree.GetText(closure.Tree.GetMember(record, "path")), path, inoutFailure) ==
               true &&
           ReadBytes(path.GetView(), maximum, outData, inoutFailure) == true;
}

/// Read the first outPrefix.size() bytes of one closure artifact; outCount is smaller for a shorter file.
/// Lets assembly size a mesh from its record header without reading its vertices and indices twice.
[[nodiscard]] bool ReadArtifactPrefix(std::string_view root,
                                      const Document& closure,
                                      std::string_view identity,
                                      std::span<uint8> outPrefix,
                                      usize& outCount,
                                      Failure& inoutFailure) noexcept
{
    const JsonIndex record = closure.Tree.GetMember(closure.Root, identity);
    String path;
    if (ResolveInside(root, closure.Tree.GetText(closure.Tree.GetMember(record, "path")), path, inoutFailure) == false)
    {
        return false;
    }
    SequentialFile file;
    Status status = file.Open(path.GetView());
    outCount = 0;
    while (status == Status::Ok && outCount < outPrefix.size())
    {
        usize count = 0;
        status = file.Read(outPrefix.subspan(outCount), count);
        if (status == Status::Ok && count == 0)
        {
            break;
        }
        outCount += count;
    }
    switch (status)
    {
        case Status::Ok:
            return true;
        case Status::NotFound:
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt,
                                     {"No such file or directory: '", path.GetView(), "'"});
        case Status::Unsupported:
            return inoutFailure.FailStatus(status, "Read", path.GetView());
        default:
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, {"Cannot read '", path.GetView(), "'"});
    }
}

struct LightingPart final
{
    Array<uint8> Bytes;
    std::string_view Identity;
};

/// Catalog part layout, recorded by its build target.
enum class PartLayout : uint8
{
    /// Version 1/2 records: VertexRecord meshes without lighting fields.
    Legacy,
    /// Version 3 records: VertexRecordV3 meshes with stored bake coordinates.
    StoredBakeCoordinates,
    /// Version 4 and 5 records: indexed VertexRecord meshes with implicit bake charts.
    Indexed,
    /// Version 6 records: indexed VertexRecordV6 meshes with tangents.
    Tangents,
};

[[nodiscard]] PartLayout GetPartLayout(const Document& closure, std::string_view identity) noexcept
{
    const JsonIndex record = closure.Tree.GetMember(closure.Root, identity);
    const JsonIndex build = closure.Tree.GetMember(record, "build");
    if (build == NO_JSON_NODE)
    {
        return PartLayout::Legacy;
    }
    const JsonIndex target = closure.Tree.GetMember(build, "target");
    if (closure.Tree.IsString(target, LIGHTING_BUILD_TARGET) == true)
    {
        return PartLayout::StoredBakeCoordinates;
    }
    if (closure.Tree.IsString(target, SURFACE_MAP_BUILD_TARGET) == true)
    {
        return PartLayout::Tangents;
    }
    return closure.Tree.IsString(target, INDEXED_LIGHTING_BUILD_TARGET) == true ||
                   closure.Tree.IsString(target, IMPORT_PROFILE_BUILD_TARGET) == true
               ? PartLayout::Indexed
               : PartLayout::Legacy;
}

/// True for parts split from a version 5 or 6 bundle, which assemble within the import profile.
[[nodiscard]] bool IsImportProfileBuild(const Document& closure, std::string_view identity) noexcept
{
    const JsonIndex record = closure.Tree.GetMember(closure.Root, identity);
    const JsonIndex build = closure.Tree.GetMember(record, "build");
    const JsonIndex target = build != NO_JSON_NODE ? closure.Tree.GetMember(build, "target") : NO_JSON_NODE;
    return build != NO_JSON_NODE && (closure.Tree.IsString(target, IMPORT_PROFILE_BUILD_TARGET) == true ||
                                     closure.Tree.IsString(target, SURFACE_MAP_BUILD_TARGET) == true);
}

/// True for parts that carry version 3 lighting fields (versions 3 to 5).
[[nodiscard]] bool IsLightingBuild(const Document& closure, std::string_view identity) noexcept
{
    return GetPartLayout(closure, identity) != PartLayout::Legacy;
}

// Scope equivalence groups by the owning imported scene, not by material index:
// multiple materials can belong to one authored area emitter.
[[nodiscard]] std::string_view GetMaterialScope(const Document& closure, std::string_view material) noexcept
{
    const JsonTree& tree = closure.Tree;
    for (usize i = 0; i < tree.GetCount(closure.Root); ++i)
    {
        const JsonIndex record = tree.GetValue(closure.Root, i);
        if (tree.IsString(tree.GetMember(record, "kind"), "scene") == true)
        {
            const JsonIndex dependencies = tree.GetMember(record, "dependencies");
            for (usize j = 0; j < tree.GetCount(dependencies); ++j)
            {
                if (tree.IsString(tree.GetItem(dependencies, j), material) == true)
                {
                    return tree.GetKey(closure.Root, i);
                }
            }
        }
    }
    return material;
}

[[nodiscard]] bool
AssembleLighting(std::string_view root, const Document& closure, Array<uint8>& outBytes, Failure& inoutFailure) noexcept
{
    Array<LightingPart> parts;
    uint32 lightCount = 0;
    uint32 width = 0;
    uint32 height = 0;
    for (usize i = 0; i < closure.Tree.GetCount(closure.Root); ++i)
    {
        const JsonIndex record = closure.Tree.GetValue(closure.Root, i);
        if (closure.Tree.IsString(closure.Tree.GetMember(record, "kind"), "lighting") == false)
        {
            continue;
        }
        LightingPart part;
        part.Identity = closure.Tree.GetKey(closure.Root, i);
        if (ReadArtifact(root, closure, part.Identity, MAX_ASSET_BYTES, part.Bytes, inoutFailure) == false ||
            ValidateLightingPayload(GetSpan(part.Bytes), format::VERSION_27, inoutFailure) == false)
        {
            return false;
        }
        const uint8* bytes = part.Bytes.GetData();
        const uint32 count = DecodeUint32(bytes + sizeof(uint32));
        if (count > format::MAX_LIGHTS - lightCount)
        {
            return inoutFailure.FailInvalid("Combined authored analytic light capacity exceeded");
        }
        lightCount += count;
        const uint32 partWidth = DecodeUint32(bytes + SOURCE_ID_WORDS * sizeof(uint32));
        const uint32 partHeight = DecodeUint32(bytes + RGB_COMPONENTS * sizeof(uint32));
        if (partWidth != 0)
        {
            if (width != 0 && (width != partWidth || height != partHeight))
            {
                return inoutFailure.FailInvalid(
                    "Authored environment maps require matching dimensions for exact summation");
            }
            width = partWidth;
            height = partHeight;
        }
        if (parts.TryAdd(static_cast<LightingPart&&>(part)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    if (parts.IsEmpty() == true)
    {
        return true;
    }
    const usize pixels = usize{width} * height;
    const usize total = sizeof(format::LightingRecord) + usize{lightCount} * sizeof(format::LightRecord) +
                        pixels * format::ENVIRONMENT_TEXEL_BYTES;
    if (total > MAX_ASSET_BYTES)
    {
        return inoutFailure.FailInvalid("Combined authored lighting byte capacity exceeded");
    }
    if (outBytes.TryEnsureCapacity(total) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    foundation::StaticArray<float64, RGB_COMPONENTS> constant{};
    for (const LightingPart& part : parts)
    {
        for (usize channel = 0; channel < RGB_COMPONENTS; ++channel)
        {
            constant[channel] += DecodeFloat(part.Bytes.GetData() + sizeof(uint32) * 4 + channel * sizeof(float32));
            if (constant[channel] > static_cast<float64>(format::MAX_EMISSION))
            {
                return inoutFailure.FailInvalid("Combined authored environment energy exceeded");
            }
        }
    }
    ByteWriter writer(outBytes);
    writer.AppendUint32(format::LIGHTING_PROFILE_REC709_PHOTOMETRIC);
    writer.AppendUint32(lightCount);
    writer.AppendUint32(width);
    writer.AppendUint32(height);
    for (const float64 value : constant)
    {
        writer.AppendFloat32(value);
    }
    foundation::StaticArray<uint64, format::MAX_LIGHTS> ids{};
    usize idCount = 0;
    for (const LightingPart& part : parts)
    {
        const uint32 count = DecodeUint32(part.Bytes.GetData() + sizeof(uint32));
        for (usize i = 0; i < count; ++i)
        {
            const uint8* light =
                part.Bytes.GetData() + sizeof(format::LightingRecord) + i * sizeof(format::LightRecord);
            const uint64 source = uint64{DecodeUint32(light)} | (uint64{DecodeUint32(light + sizeof(uint32))} << 32);
            uint64 scoped = 0;
            if (MakeScopedSourceId(part.Identity, source, scoped) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
            for (usize j = 0; j < idCount; ++j)
            {
                if (ids[j] == scoped)
                {
                    return inoutFailure.FailInvalid("Scoped authored light identity collision");
                }
            }
            ids[idCount++] = scoped;
            AppendSourceId(writer, scoped);
            writer.AppendBytes({light + sizeof(uint64), sizeof(format::LightRecord) - sizeof(uint64)});
        }
    }
    if (parts.GetSize() == 1)
    {
        const LightingPart& part = parts[0];
        const usize offset = sizeof(format::LightingRecord) + usize{lightCount} * sizeof(format::LightRecord);
        writer.AppendBytes(GetSpan(part.Bytes).subspan(offset));
        return writer.IsOk() == true ? true : inoutFailure.FailOutOfMemory();
    }
    for (usize pixel = 0; pixel < pixels; ++pixel)
    {
        for (usize channel = 0; channel < RGB_COMPONENTS; ++channel)
        {
            float64 sum = 0;
            for (const LightingPart& part : parts)
            {
                const uint8* bytes = part.Bytes.GetData();
                const float64 scale = DecodeFloat(bytes + sizeof(uint32) * 4 + channel * sizeof(float32));
                if (DecodeUint32(bytes + SOURCE_ID_WORDS * sizeof(uint32)) == 0)
                {
                    sum += scale;
                }
                else
                {
                    const usize offset = sizeof(format::LightingRecord) +
                                         usize{DecodeUint32(bytes + sizeof(uint32))} * sizeof(format::LightRecord) +
                                         pixel * format::ENVIRONMENT_TEXEL_BYTES + channel * sizeof(float32);
                    sum += scale * DecodeFloat(bytes + offset);
                }
            }
            const float64 normalized = constant[channel] == 0 ? 0 : sum / constant[channel];
            if (math::IsFinite(normalized) == false || normalized > static_cast<float64>(format::MAX_EMISSION))
            {
                return inoutFailure.FailInvalid("Combined authored HDR environment energy exceeded");
            }
            writer.AppendFloat32(normalized);
        }
    }
    return writer.IsOk() == true ? true : inoutFailure.FailOutOfMemory();
}

/// True when an assembled lighting payload holds a light with an angular size, which LUSCN stores from version 27.
[[nodiscard]] bool HasAngularLight(const Array<uint8>& lighting) noexcept
{
    const uint32 count = lighting.IsEmpty() == true ? 0 : DecodeUint32(lighting.GetData() + sizeof(uint32));
    for (usize i = 0; i < count; ++i)
    {
        const usize record = sizeof(format::LightingRecord) + i * sizeof(format::LightRecord);
        const uint32 flags = DecodeUint32(lighting.GetData() + record + offsetof(format::LightRecord, Flags));
        if ((flags & format::LIGHT_ANGULAR_RADIUS) != 0)
        {
            return true;
        }
    }
    return false;
}

/// Replace a source record's scattering and reflectance with a created material. The reflectance scales the base
/// colour map like an imported material's; the record's metallic and roughness are the definition's. An unassigned
/// definition changes nothing.
void ApplyMaterialDefinition(const MaterialDefinition& definition, SourceMaterialRecord& inoutSource) noexcept
{
    if (definition.IsAssigned == false)
    {
        return;
    }
    inoutSource.Scattering = {};
    inoutSource.Scattering.Model = definition.Model;
    if (definition.Model == format::MaterialModel::CoatedDiffuse)
    {
        // The substrate is the definition's base colour; the coat controls seed the typed coat parameters, which a
        // slot or shared coating instance then overrides through the same path as an imported coated-diffuse material.
        inoutSource.Scattering.AlphaU = definition.CoatingAlpha;
        inoutSource.Scattering.AlphaV = definition.CoatingAlpha;
        inoutSource.Scattering.CoatingEta = definition.CoatingEta;
        inoutSource.Scattering.CoatingThickness = definition.CoatingThickness;
    }
    if (definition.Model == format::MaterialModel::CoatedConductor)
    {
        // The coat fills the coated-diffuse fields and the conductor the conductor fields: AlphaU is the coat's
        // alpha and AlphaV the conductor's. A slot or shared coating instance then overrides both layers.
        inoutSource.Scattering.AlphaU = definition.CoatingAlpha;
        inoutSource.Scattering.AlphaV = definition.Conductor.ConductorAlpha;
        inoutSource.Scattering.CoatingEta = definition.CoatingEta;
        inoutSource.Scattering.CoatingThickness = definition.CoatingThickness;
        inoutSource.Scattering.Eta = definition.Conductor.ConductorEta;
        inoutSource.Scattering.K = definition.Conductor.ConductorK;
    }
    inoutSource.Program = {};
    inoutSource.Reflectance = {definition.BaseColor[0], definition.BaseColor[1], definition.BaseColor[2]};
}

struct MaterialVariant final
{
    usize SourceIndex = 0;
    CoatingOverride Coating;
    float32 ProjectRoughness = 0;
    HairCardOverride HairCard;
    SkinOverride Skin;
    EyeOverride Eye;
    /// The level's created material for the source material, shared by all of its variants.
    MaterialDefinition Definition;
    float32 CliffRepeatMetres = 0;
    bool IsEmissionDisplayOnly = false;
};

/// Preserve source material ordering and share records for identical slot overrides.
[[nodiscard]] bool CollectMaterialVariants(const JsonTree& tree,
                                           JsonIndex level,
                                           const Array<std::string_view>& materials,
                                           const Array<Document>& descriptions,
                                           Array<MaterialVariant>& outVariants,
                                           Array<uint32>& outObjectMaterials,
                                           Failure& inoutFailure) noexcept
{
    const JsonIndex objects = tree.GetMember(level, "objects");
    const JsonIndex sharedCoatings = tree.GetMember(level, "shared_coatings");
    const JsonIndex mappings = tree.GetMember(level, "material_mappings");
    const JsonIndex definitions = tree.GetMember(level, "material_definitions");
    const usize objectCount = tree.GetCount(objects);
    Array<uint32> sourceIndices;
    if (sourceIndices.TryResize(objectCount) == false || outObjectMaterials.TryResize(objectCount) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    for (usize objectIndex = 0; objectIndex < objectCount; ++objectIndex)
    {
        const JsonIndex object = tree.GetItem(objects, objectIndex);
        sourceIndices[objectIndex] = FindIndex(materials, GetResolvedMaterial(tree, mappings, object));
    }
    for (usize sourceIndex = 0; sourceIndex < materials.GetSize(); ++sourceIndex)
    {
        const usize firstVariant = outVariants.GetSize();
        const JsonIndex shared = tree.GetMember(sharedCoatings, materials[sourceIndex]);
        const Document& description = descriptions[sourceIndex];
        const JsonIndex sourceNode = description.Tree.GetMember(description.Root, "source_material");
        const JsonIndex emissionFlags = description.Tree.GetMember(description.Root, "emission_flags");
        const bool isInheritedDisplayOnly =
            emissionFlags != NO_JSON_NODE &&
            (description.Tree.GetNode(emissionFlags).Integer & format::EMISSION_DISPLAY_ONLY) != 0;
        const float32 defaultRoughness =
            static_cast<float32>(GetNumberMember(description.Tree, description.Root, "roughness").ToFloat());
        SourceMaterialRecord source;
        if (sourceNode != NO_JSON_NODE &&
            ReadSourceMaterial(description.Tree, sourceNode, source, inoutFailure) == false)
        {
            return false;
        }
        MaterialDefinition definition;
        if (ReadMaterialDefinition(tree, tree.GetMember(definitions, materials[sourceIndex]), definition) == false)
        {
            return inoutFailure.FailInvalid("Invalid created material. Create it again from the import.");
        }
        // Coating admission below checks the created model, not the replaced one.
        ApplyMaterialDefinition(definition, source);
        for (usize objectIndex = 0; objectIndex < objectCount; ++objectIndex)
        {
            if (sourceIndices[objectIndex] != sourceIndex)
            {
                continue;
            }
            const JsonIndex object = tree.GetItem(objects, objectIndex);
            const JsonIndex cliff = tree.GetMember(object, "cliff_repeat_metres");
            const float32 cliffRepeatMetres =
                cliff == NO_JSON_NODE
                    ? 0
                    : static_cast<float32>(GetNumberMember(tree, object, "cliff_repeat_metres").ToFloat());
            const JsonIndex emissionMode = tree.GetMember(object, "emission_mode");
            const bool isEmissionDisplayOnly =
                emissionMode == NO_JSON_NODE ? isInheritedDisplayOnly : tree.IsString(emissionMode, "display_only");
            CoatingOverride coating;
            const JsonIndex binding = tree.GetMember(object, "project_brdf");
            float32 roughness = 0;
            if (ReadProjectBrdfBinding(tree, binding, roughness) == false)
            {
                return inoutFailure.FailInvalid(
                    "Invalid project BRDF binding. Assign a project BRDF and check its roughness.");
            }
            if (binding != NO_JSON_NODE && IsProjectMaterialModel(source.Scattering.Model) == false)
            {
                const std::string_view slot = tree.GetText(tree.GetMember(object, "name"));
                return inoutFailure.Fail(AssetErrorCode::InvalidScene,
                                         {"The project material '",
                                          source.Name,
                                          "' assigned to '",
                                          slot,
                                          "' is no longer a project BRDF or closure program. ",
                                          "Choose Assign Project BRDF with a project material, ",
                                          "or choose Use Inherited Material on the slot."});
            }
            if (roughness == defaultRoughness)
            {
                roughness = 0;
            }
            HairCardOverride hair;
            if (ReadHairCardOverride(tree, tree.GetMember(object, "hair_card"), hair) == false)
            {
                return inoutFailure.FailInvalid("Invalid hair card. Reset its strand controls or use the inherited "
                                                "material.");
            }
            const bool isMasked =
                description.Tree.IsString(description.Tree.GetMember(description.Root, "alpha_mode"), "masked");
            if (hair.HasCutoff == true && isMasked == false)
            {
                return inoutFailure.FailInvalid(
                    "A hair card's mask cutoff needs a masked material. Remove the cutoff, or reimport the card with a "
                    "base texture whose alpha masks it.");
            }
            SkinOverride skin;
            if (ReadSkinOverride(tree, tree.GetMember(object, "skin"), skin) == false)
            {
                return inoutFailure.FailInvalid("Invalid skin. Reset its scattering distance, base colour and "
                                                "roughness, or use the inherited material.");
            }
            EyeOverride eye;
            if (ReadEyeOverride(tree, tree.GetMember(object, "eye"), eye) == false)
            {
                return inoutFailure.FailInvalid(INVALID_EYE_PARAMETERS);
            }
            const JsonIndex alphaMode = description.Tree.GetMember(description.Root, "alpha_mode");
            if (eye.IsAssigned == true && alphaMode != NO_JSON_NODE &&
                description.Tree.IsString(alphaMode, "opaque") == false)
            {
                return inoutFailure.FailInvalid(
                    "An eye needs an opaque eyeball slot. Reimport the eyeball with OPAQUE alpha mode, "
                    "or use the inherited material.");
            }
            // A typed slot override replaces the inherited reflection model and its coating.
            const JsonIndex local = tree.GetMember(object, "coating");
            const JsonIndex instance =
                binding != NO_JSON_NODE || hair.IsAssigned == true || skin.IsAssigned == true || eye.IsAssigned == true
                    ? NO_JSON_NODE
                    : (local != NO_JSON_NODE ? local : shared);
            if (ReadCoatingOverride(tree, instance, coating) == false)
            {
                return inoutFailure.FailInvalid("Invalid coating instance");
            }
            if (coating.Alpha > 0 && format::IsCoatedModel(source.Scattering.Model) == false)
            {
                return inoutFailure.FailInvalid("A coating instance requires a coated-diffuse or coated-conductor "
                                                "material. Reset its coating or restore its source material.");
            }
            if (coating.Alpha > 0 &&
                coating.HasConductor != (source.Scattering.Model == format::MaterialModel::CoatedConductor))
            {
                return inoutFailure.FailInvalid(
                    coating.HasConductor == true
                        ? "A coating instance with a conductor requires a coated-conductor material. Use Inherited "
                          "Coating, or reset the coating to its alpha, IOR and optical thickness."
                        : "A coated conductor's coating instance needs its conductor alpha, IOR and extinction. Use "
                          "Inherited Coating, or apply the coating again from the Material document.");
            }
            if (coating.Alpha > 0 && IsCoatingOfRecord(coating, source.Scattering) == true)
            {
                coating = {};
            }
            usize variantIndex = firstVariant;
            while (variantIndex < outVariants.GetSize() &&
                   (outVariants[variantIndex].Coating != coating ||
                    outVariants[variantIndex].ProjectRoughness != roughness ||
                    outVariants[variantIndex].HairCard != hair || outVariants[variantIndex].Skin != skin ||
                    outVariants[variantIndex].Eye != eye ||
                    outVariants[variantIndex].CliffRepeatMetres != cliffRepeatMetres ||
                    outVariants[variantIndex].IsEmissionDisplayOnly != isEmissionDisplayOnly))
            {
                ++variantIndex;
            }
            if (variantIndex == outVariants.GetSize())
            {
                if (variantIndex == format::IMPORT_LIMITS.Materials)
                {
                    return inoutFailure.FailInvalid("Scene material capacity exceeded. Reset a slot override or reuse "
                                                    "existing material parameters.");
                }
                if (outVariants.TryAdd(MaterialVariant{sourceIndex,
                                                       coating,
                                                       roughness,
                                                       hair,
                                                       skin,
                                                       eye,
                                                       definition,
                                                       cliffRepeatMetres,
                                                       isEmissionDisplayOnly}) == false)
                {
                    return inoutFailure.FailOutOfMemory();
                }
            }
            outObjectMaterials[objectIndex] = static_cast<uint32>(variantIndex);
        }
    }
    return true;
}

/// assemble(root, level, current) after its closure(root, level, current).
/// @pre The caller holds a shared scene lock spanning ComputeClosure and this call, so both
/// read one catalog and artifact snapshot. The closure has already verified every artifact.
[[nodiscard]] bool AssembleClosureBundle(std::string_view root,
                                         const JsonTree& levelTree,
                                         JsonIndex level,
                                         const Document& closure,
                                         Array<uint8>& outBundle,
                                         Failure& inoutFailure) noexcept
{
    outBundle.Clear();
    const JsonIndex mappings = levelTree.GetMember(level, "material_mappings");
    const JsonIndex objects = levelTree.GetMember(level, "objects");
    const usize objectCount = levelTree.GetCount(objects);
    Array<std::string_view> meshes;
    Array<std::string_view> materials;
    for (usize i = 0; i < objectCount; ++i)
    {
        const JsonIndex item = levelTree.GetItem(objects, i);
        if (AddSortedUnique(meshes, levelTree.GetText(levelTree.GetMember(item, "mesh"))) == false ||
            AddSortedUnique(materials, GetResolvedMaterial(levelTree, mappings, item)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    if (meshes.IsEmpty() == true)
    {
        return true;
    }
    Array<Document> descriptions;
    if (descriptions.TryResize(materials.GetSize()) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    for (usize i = 0; i < materials.GetSize(); ++i)
    {
        Array<uint8> data;
        if (ReadArtifact(root, closure, materials[i], MAX_METADATA_BYTES, data, inoutFailure) == false ||
            ParseDocument(GetSpan(data), AssetErrorCode::AssetCorrupt, descriptions[i], inoutFailure) == false)
        {
            return false;
        }
    }
    Array<std::string_view> textures;
    for (usize i = 0; i < materials.GetSize(); ++i)
    {
        const JsonIndex record = closure.Tree.GetMember(closure.Root, materials[i]);
        if (IsValidMaterialDescription(descriptions[i], closure.Tree, record, inoutFailure) == false)
        {
            return false;
        }
    }
    Array<MaterialVariant> variants;
    Array<uint32> objectMaterials;
    if (CollectMaterialVariants(levelTree, level, materials, descriptions, variants, objectMaterials, inoutFailure) ==
        false)
    {
        return false;
    }
    for (const Document& description : descriptions)
    {
        for (const std::string_view key : {"texture", "surface_texture", "emission_texture"})
        {
            const JsonIndex member = description.Tree.GetMember(description.Root, key);
            const std::string_view texture = member != NO_JSON_NODE ? description.Tree.GetText(member) : "";
            if (texture.empty() == false && AddSortedUnique(textures, texture) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
        }
    }
    Array<uint8> lighting;
    if (AssembleLighting(root, closure, lighting, inoutFailure) == false)
    {
        return false;
    }
    // Version 6 assembles tangent-framed mesh parts or materials with surface/emission
    // maps; older mesh parts then gain absent (zero) tangents.
    bool isVersion7 = HasAngularLight(lighting);
    uint32 typedVersion = isVersion7 == true ? format::VERSION_27 : format::VERSION_7;
    for (const Document& description : descriptions)
    {
        const JsonIndex source = description.Tree.GetMember(description.Root, "source_material");
        isVersion7 = isVersion7 == true || source != NO_JSON_NODE;
        if (source != NO_JSON_NODE)
        {
            const JsonIndex model = description.Tree.GetMember(source, "model");
            const JsonNode& value = description.Tree.GetNode(model);
            if (value.Kind == JsonKind::Integer && value.Integer >= 0 &&
                value.Integer <= static_cast<int64>(format::LAST_MATERIAL_MODEL))
            {
                typedVersion =
                    math::Max(typedVersion,
                              format::GetMaterialModelBundleVersion(static_cast<format::MaterialModel>(value.Integer)));
            }
            // A measured conductor index spectrum is stored from LUSCN v19 (ConductorSpectrumRecord).
            if (description.Tree.GetMember(source, SOURCE_INDEX_SPECTRUM_KEY) != NO_JSON_NODE)
            {
                typedVersion = math::Max(typedVersion, format::VERSION_19);
            }
        }
    }
    for (const MaterialVariant& variant : variants)
    {
        if (variant.CliffRepeatMetres > 0)
        {
            isVersion7 = true;
            typedVersion = math::Max(typedVersion, format::VERSION_20);
        }
        if (variant.IsEmissionDisplayOnly == true)
        {
            isVersion7 = true;
            typedVersion = math::Max(typedVersion, format::VERSION_18);
        }
        if (variant.Definition.IsAssigned == true)
        {
            // A created material stores its model and base colour in the typed record of LUSCN v7, and a model
            // added later (such as a coated conductor, v15) in the version that admits it.
            isVersion7 = true;
            typedVersion = math::Max(typedVersion, format::GetMaterialModelBundleVersion(variant.Definition.Model));
        }
        if (variant.HairCard.IsAssigned == true)
        {
            // A World hair card stores its strand controls in the typed record of LUSCN v13.
            isVersion7 = true;
            typedVersion =
                math::Max(typedVersion, format::GetMaterialModelBundleVersion(format::MaterialModel::HairCard));
        }
        if (variant.Skin.IsAssigned == true)
        {
            // A World skin slot stores its scattering distance in the typed record of LUSCN v14.
            isVersion7 = true;
            typedVersion = math::Max(typedVersion, format::GetMaterialModelBundleVersion(format::MaterialModel::Skin));
        }
        if (variant.Eye.IsAssigned == true)
        {
            isVersion7 = true;
            typedVersion = math::Max(typedVersion, format::GetMaterialModelBundleVersion(format::MaterialModel::Eye));
        }
    }
    bool isVersion6 = isVersion7;
    for (const std::string_view identity : meshes)
    {
        isVersion6 = isVersion6 == true || GetPartLayout(closure, identity) == PartLayout::Tangents;
    }
    for (const Document& description : descriptions)
    {
        isVersion6 =
            isVersion6 == true || description.Tree.GetMember(description.Root, "surface_texture") != NO_JSON_NODE;
    }
    // Version 5 assembles parts split from a version 5 bundle, alpha-masked materials,
    // or more meshes, materials, textures or objects than the resident reference
    // profile admits. It implies the version 4 indexed meshes and lighting records.
    bool isVersion5 = isVersion6 == true || meshes.GetSize() > format::RESIDENT_REFERENCE_LIMITS.Meshes ||
                      variants.GetSize() > format::RESIDENT_REFERENCE_LIMITS.Materials ||
                      textures.GetSize() > format::RESIDENT_REFERENCE_LIMITS.Textures ||
                      objectCount > format::RESIDENT_REFERENCE_LIMITS.Objects;
    for (const std::string_view identity : meshes)
    {
        isVersion5 = isVersion5 == true || IsImportProfileBuild(closure, identity) == true;
    }
    for (const Document& description : descriptions)
    {
        isVersion5 = isVersion5 == true || description.Tree.GetMember(description.Root, "alpha_mode") != NO_JSON_NODE;
    }
    const format::BundleLimits& limits = format::GetBundleLimits(isVersion6 == true   ? format::VERSION_6
                                                                 : isVersion5 == true ? format::VERSION_5
                                                                                      : format::VERSION_4);
    if (meshes.GetSize() > limits.Meshes || variants.GetSize() > limits.Materials ||
        textures.GetSize() > limits.Textures || objectCount > limits.Objects)
    {
        return inoutFailure.FailInvalid(
            "Scene exceeds 256 meshes/materials/textures or 1024 objects; no partial viewport publication");
    }
    bool isVersion3 = isVersion5 == true || lighting.IsEmpty() == false;
    // Any indexed (version 4) mesh selects version 4: version 3 meshes then drop
    // their stored bake coordinates, which version 4 consumers derive instead.
    bool isVersion4 = isVersion5;
    for (const std::string_view identity : meshes)
    {
        isVersion3 = isVersion3 == true || IsLightingBuild(closure, identity) == true;
        isVersion4 = isVersion4 == true || GetPartLayout(closure, identity) == PartLayout::Indexed ||
                     GetPartLayout(closure, identity) == PartLayout::Tangents;
    }
    for (const Document& description : descriptions)
    {
        isVersion3 =
            isVersion3 == true || description.Tree.GetMember(description.Root, "emission_flags") != NO_JSON_NODE;
    }
    uint64 bundleBytes =
        sizeof(format::Header) +
        variants.GetSize() * (isVersion7 == true
                                  ? sizeof(format::MaterialRecordV6) + format::MATERIAL_EXTENSION_V7_BYTES
                              : isVersion6 == true ? sizeof(format::MaterialRecordV6)
                              : isVersion5 == true ? sizeof(format::MaterialRecordV5)
                              : isVersion3 == true ? sizeof(format::MaterialRecordV3)
                                                   : sizeof(format::MaterialRecordV2)) +
        objectCount * (isVersion3 == true ? sizeof(format::ObjectRecordV3) : sizeof(format::ObjectRecord)) +
        lighting.GetSize();
    for (const MaterialVariant& variant : variants)
    {
        const Document& description = descriptions[variant.SourceIndex];
        const JsonIndex source = description.Tree.GetMember(description.Root, "source_material");
        if (source != NO_JSON_NODE && description.Tree.GetMember(source, "program") != NO_JSON_NODE)
        {
            bundleBytes += format::MATERIAL_PROGRAM_BYTES;
        }
        if (typedVersion >= format::VERSION_20)
        {
            bundleBytes += format::CLIFF_REPEAT_BYTES;
        }
        bundleBytes += GetTerrainLayerBytes(typedVersion);
        // A version 19 bundle stores a ConductorSpectrumRecord after every rough conductor. Material definitions and
        // coating overrides can change a variant's model, so count each variant as an upper bound.
        if (isVersion7 == true && typedVersion >= format::VERSION_19)
        {
            bundleBytes += format::CONDUCTOR_SPECTRUM_RECORD_BYTES;
        }
    }
    bundleBytes += GetEmptySceneTrailerBytes(typedVersion);
    if (isVersion3 == true && lighting.IsEmpty() == true)
    {
        bundleBytes += sizeof(format::LightingRecord);
    }
    uint64 textureBytes = 0;
    for (const std::string_view identity : textures)
    {
        const JsonIndex record = closure.Tree.GetMember(closure.Root, identity);
        const uint64 bytes = static_cast<uint64>(GetNumberMember(closure.Tree, record, "bytes").ToFloat());
        if (bytes < sizeof(format::TextureRecord))
        {
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, {"Invalid texture artifact: ", identity});
        }
        bundleBytes += bytes;
        textureBytes += bytes - sizeof(format::TextureRecord);
    }
    if (textureBytes > limits.TotalTextureBytes)
    {
        return inoutFailure.FailWorldByteLimit("World textures", textureBytes, limits.TotalTextureBytes);
    }
    uint64 indexTotal = 0;
    for (const std::string_view identity : meshes)
    {
        const JsonIndex record = closure.Tree.GetMember(closure.Root, identity);
        bundleBytes += static_cast<uint64>(GetNumberMember(closure.Tree, record, "bytes").ToFloat());
        const PartLayout layout = GetPartLayout(closure, identity);
        const bool isAddingBakeCoordinates = isVersion4 == false && isVersion3 == true && layout == PartLayout::Legacy;
        const bool isDroppingBakeCoordinates = isVersion4 == true && layout == PartLayout::StoredBakeCoordinates;
        if (isAddingBakeCoordinates == true || isDroppingBakeCoordinates == true || isVersion4 == true)
        {
            // Only the record header is needed here; the writer below reads the whole part once.
            foundation::StaticArray<uint8, sizeof(format::MeshRecord)> header{};
            usize headerBytes = 0;
            if (ReadArtifactPrefix(root,
                                   closure,
                                   identity,
                                   std::span<uint8>(header.GetData(), header.GetSize()),
                                   headerBytes,
                                   inoutFailure) == false)
            {
                return false;
            }
            const bool hasHeader = headerBytes == sizeof(format::MeshRecord);
            const uint32 vertices = hasHeader == true ? DecodeUint32(header.GetData()) : 0;
            const uint32 indices = hasHeader == true ? DecodeUint32(header.GetData() + sizeof(uint32)) : 0;
            if (vertices == 0 || vertices > limits.Vertices)
            {
                return inoutFailure.FailInvalid("Invalid mesh conversion vertex count");
            }
            const uint64 bakeBytes = uint64{vertices} * (sizeof(format::VertexRecordV3) - sizeof(format::VertexRecord));
            if (isVersion6 == true && layout != PartLayout::Tangents)
            {
                bundleBytes += uint64{vertices} * (sizeof(format::VertexRecordV6) - sizeof(format::VertexRecord));
            }
            if (isAddingBakeCoordinates == true)
            {
                bundleBytes += bakeBytes;
            }
            if (isDroppingBakeCoordinates == true)
            {
                bundleBytes -= bakeBytes;
            }
            indexTotal += indices;
        }
    }
    if (isVersion4 == true && indexTotal > limits.TotalIndices)
    {
        return inoutFailure.FailInvalid("Assembled scene index capacity exceeded");
    }
    if (bundleBytes > limits.BundleBytes)
    {
        return inoutFailure.FailWorldByteLimit("Assembled World", bundleBytes, limits.BundleBytes);
    }
    // bundleBytes is the assembled size (exact apart from the conductor spectrum upper bound): reserve it so appending
    // hundreds of megabytes of texels and vertices never reallocates and copies the partial bundle.
    if (outBundle.TryEnsureCapacity(static_cast<usize>(bundleBytes)) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    ByteWriter writer(outBundle);
    writer.Append(format::MAGIC);
    const uint32 version = isVersion7 == true   ? typedVersion
                           : isVersion6 == true ? format::VERSION_6
                           : isVersion5 == true ? format::VERSION_5
                           : isVersion4 == true ? format::VERSION_4
                           : isVersion3 == true ? format::VERSION_3
                                                : format::VERSION_2;
    writer.AppendUint32(version);
    writer.AppendUint32(static_cast<uint32>(meshes.GetSize()));
    writer.AppendUint32(static_cast<uint32>(variants.GetSize()));
    writer.AppendUint32(static_cast<uint32>(textures.GetSize()));
    writer.AppendUint32(static_cast<uint32>(objectCount));
    const JsonIndex camera = levelTree.GetMember(level, "camera");
    for (const std::string_view field : {"eye", "target", "up"})
    {
        const JsonIndex values = levelTree.GetMember(camera, field);
        for (usize i = 0; i < 3; ++i)
        {
            writer.AppendFloat32(GetNumberItem(levelTree, values, i).ToFloat());
        }
    }
    writer.AppendFloat32(GetNumberMember(levelTree, camera, "fov").ToFloat());
    for (const std::string_view identity : textures)
    {
        Array<uint8> data;
        if (ReadArtifact(root, closure, identity, MAX_ASSET_BYTES, data, inoutFailure) == false)
        {
            return false;
        }
        writer.AppendBytes(GetSpan(data));
    }
    for (const MaterialVariant& variant : variants)
    {
        const usize materialIndex = variant.SourceIndex;
        const Document& description = descriptions[materialIndex];
        const JsonTree& tree = description.Tree;
        const std::string_view texture = tree.GetText(tree.GetMember(description.Root, "texture"));
        SourceMaterialRecord source;
        const JsonIndex sourceNode = tree.GetMember(description.Root, "source_material");
        if (sourceNode != NO_JSON_NODE)
        {
            if (ReadSourceMaterial(tree, sourceNode, source, inoutFailure) == false)
            {
                return false;
            }
        }
        else if (texture.empty() == true)
        {
            source.Reflectance = {};
        }
        const MaterialDefinition& definition = variant.Definition;
        ApplyMaterialDefinition(definition, source);
        const float64 metallic = definition.IsAssigned == true
                                     ? static_cast<float64>(definition.Metallic)
                                     : GetNumberMember(tree, description.Root, "metallic").ToFloat();
        float64 roughness = definition.IsAssigned == true
                                ? static_cast<float64>(definition.Roughness)
                                : GetNumberMember(tree, description.Root, "roughness").ToFloat();
        if (variant.ProjectRoughness > 0)
        {
            roughness = static_cast<float64>(variant.ProjectRoughness);
        }
        const CoatingOverride& coating = variant.Coating;
        if (coating.Alpha > 0 && coating.HasConductor == true)
        {
            // A coated conductor's raster approximation is its conductor, so the roughness follows the conductor.
            if (coating.ConductorAlpha != source.Scattering.AlphaV)
            {
                roughness = math::Max(math::Sqrt(static_cast<float64>(coating.ConductorAlpha)),
                                      static_cast<float64>(format::MIN_ROUGHNESS));
            }
            source.Scattering.AlphaU = coating.Alpha;
            source.Scattering.AlphaV = coating.ConductorAlpha;
            source.Scattering.CoatingEta = coating.Eta;
            source.Scattering.CoatingThickness = coating.Thickness;
            source.Scattering.Eta = coating.ConductorEta;
            source.Scattering.K = coating.ConductorK;
        }
        else if (coating.Alpha > 0)
        {
            if (coating.Alpha != source.Scattering.AlphaU || coating.Alpha != source.Scattering.AlphaV)
            {
                roughness = math::Max(math::Sqrt(static_cast<float64>(coating.Alpha)),
                                      static_cast<float64>(format::MIN_ROUGHNESS));
            }
            source.Scattering.AlphaU = coating.Alpha;
            source.Scattering.AlphaV = coating.Alpha;
            source.Scattering.CoatingEta = coating.Eta;
            source.Scattering.CoatingThickness = coating.Thickness;
        }
        const HairCardOverride& hair = variant.HairCard;
        if (hair.IsAssigned == true)
        {
            // Hair reflects as a dielectric fibre; its base colour, roughness, textures and mask are kept.
            source.Scattering = format::MakeHairCardScattering(hair.Parameters);
        }
        const SkinOverride& skin = variant.Skin;
        if (skin.IsAssigned == true)
        {
            // Skin reflects as a dielectric; its base colour, roughness, emission and textures are kept. The
            // inherited material's metallic stays authored there for Use Inherited Material to restore.
            source.Scattering = {};
            source.Scattering.Model = format::MaterialModel::Skin;
            source.Scattering.K = {{skin.Distance[0], skin.Distance[1], skin.Distance[2]}};
            // An authored base colour scales the base colour map like the source material's reflectance.
            if (skin.HasBaseColor == true)
            {
                source.Reflectance = {skin.BaseColor[0], skin.BaseColor[1], skin.BaseColor[2]};
            }
            if (skin.HasRoughness == true)
            {
                roughness = static_cast<float64>(skin.Roughness);
            }
        }
        if (variant.Eye.IsAssigned == true)
        {
            source.Scattering = format::MakeEyeScattering(variant.Eye.Parameters);
        }
        const bool isDielectricOverride =
            hair.IsAssigned == true || skin.IsAssigned == true || variant.Eye.IsAssigned == true;
        const bool isRepeat = tree.IsString(tree.GetMember(description.Root, "address"), "repeat");
        writer.AppendUint32(texture.empty() == true ? format::NO_TEXTURE : FindIndex(textures, texture));
        writer.AppendUint32(isRepeat == true ? format::ADDRESS_REPEAT : format::ADDRESS_CLAMP);
        writer.AppendFloat32(isDielectricOverride == true ? 0.0 : metallic);
        writer.AppendFloat32(roughness);
        const JsonIndex emission = tree.GetMember(description.Root, "emission");
        for (usize channel = 0; channel < 3; ++channel)
        {
            writer.AppendFloat32(GetNumberItem(tree, emission, channel).ToFloat());
        }
        if (isVersion3 == true)
        {
            const bool hasLighting = tree.GetMember(description.Root, "emission_flags") != NO_JSON_NODE;
            uint64 sourceId = 0;
            uint32 flags = format::EMISSION_TWO_SIDED;
            float64 power = 0;
            if (hasLighting == true)
            {
                flags = static_cast<uint32>(tree.GetNode(tree.GetMember(description.Root, "emission_flags")).Integer);
                power = GetNumberMember(tree, description.Root, "emission_power").ToFloat();
                if (ReadSourceId(tree, tree.GetMember(description.Root, "area_source_id"), sourceId) == false)
                {
                    return inoutFailure.FailInvalid("Invalid emitter identity");
                }
            }
            if (variant.IsEmissionDisplayOnly == true)
            {
                flags = (flags & format::EMISSION_TWO_SIDED) | format::EMISSION_DISPLAY_ONLY;
                sourceId = 0;
                power = 0;
            }
            else
            {
                flags &= ~format::EMISSION_DISPLAY_ONLY;
            }
            bool isEmissive = sourceId != 0;
            for (usize channel = 0; channel < RGB_COMPONENTS; ++channel)
            {
                isEmissive = isEmissive == true || GetNumberItem(tree, emission, channel).ToFloat() > 0;
            }
            if (variant.IsEmissionDisplayOnly == false && isEmissive == true &&
                MakeScopedSourceId(hasLighting == true ? GetMaterialScope(closure, materials[materialIndex])
                                                       : materials[materialIndex],
                                   sourceId,
                                   sourceId) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
            writer.AppendUint32(flags);
            AppendSourceId(writer, sourceId);
            writer.AppendFloat32(power);
            if (isVersion5 == true)
            {
                const JsonIndex mode = tree.GetMember(description.Root, "alpha_mode");
                const bool isMasked = tree.IsString(mode, "masked");
                writer.AppendUint32(isMasked == true ? format::ALPHA_MASKED : format::ALPHA_OPAQUE);
                float64 cutoff = 0.0;
                if (isMasked == true)
                {
                    // Only masked materials store a cutoff; a hair card may override it.
                    cutoff = hair.HasCutoff == true ? static_cast<float64>(hair.Cutoff)
                                                    : GetNumberMember(tree, description.Root, "alpha_cutoff").ToFloat();
                }
                writer.AppendFloat32(cutoff);
            }
            if (isVersion6 == true)
            {
                const auto findMap = [&](std::string_view key) {
                    const JsonIndex member = tree.GetMember(description.Root, key);
                    const std::string_view map = member != NO_JSON_NODE ? tree.GetText(member) : "";
                    return map.empty() == true ? format::NO_TEXTURE : FindIndex(textures, map);
                };
                const bool hasScale = tree.GetMember(description.Root, "normal_scale") != NO_JSON_NODE;
                const uint32 surface = findMap("surface_texture");
                const uint32 emissionMap = findMap("emission_texture");
                if (variant.CliffRepeatMetres > 0 &&
                    (source.Scattering.Model != format::MaterialModel::MetallicRoughness || isRepeat == false ||
                     tree.IsString(tree.GetMember(description.Root, "alpha_mode"), "masked") == true ||
                     surface == format::NO_TEXTURE || emissionMap != format::NO_TEXTURE))
                {
                    return inoutFailure.FailInvalid(
                        "Set Cliff repeat to zero or use an opaque repeating metallic-roughness "
                        "material with a surface map and no emission map.");
                }
                writer.AppendUint32(surface);
                writer.AppendUint32(emissionMap);
                writer.AppendFloat32(
                    hasScale == true ? GetNumberMember(tree, description.Root, "normal_scale").ToFloat() : 0.0);
            }
            else
            {
                writer.AppendUint32(0);
            }
        }
        if (isVersion7 == true)
        {
            AppendSourceMaterial(writer, source, version);
            if (version >= format::VERSION_20)
            {
                writer.AppendFloat32(static_cast<float64>(variant.CliffRepeatMetres));
            }
            AppendAbsentTerrainLayers(version, writer);
        }
    }
    for (const std::string_view identity : meshes)
    {
        Array<uint8> data;
        if (ReadArtifact(root, closure, identity, MAX_ASSET_BYTES, data, inoutFailure) == false)
        {
            return false;
        }
        const PartLayout layout = GetPartLayout(closure, identity);
        if (isVersion6 == true && layout != PartLayout::Tangents)
        {
            // Older parts gain absent tangents; version 3 parts drop their stored bake coordinates.
            const usize sourceBytes = layout == PartLayout::StoredBakeCoordinates ? sizeof(format::VertexRecordV3)
                                                                                  : sizeof(format::VertexRecord);
            const uint32 vertexCount = data.GetSize() >= sizeof(format::MeshRecord) ? DecodeUint32(data.GetData()) : 0;
            const uint32 indexCount =
                data.GetSize() >= sizeof(format::MeshRecord) ? DecodeUint32(data.GetData() + sizeof(uint32)) : 0;
            const usize expected =
                sizeof(format::MeshRecord) + usize{vertexCount} * sourceBytes + usize{indexCount} * sizeof(uint32);
            if (data.GetSize() != expected || vertexCount > limits.Vertices)
            {
                return inoutFailure.FailInvalid("Invalid tangent mesh conversion length");
            }
            constexpr uint8 ABSENT_TANGENT[sizeof(format::VertexRecordV6) - sizeof(format::VertexRecord)]{};
            writer.AppendBytes({data.GetData(), sizeof(format::MeshRecord)});
            for (usize vertex = 0; vertex < vertexCount; ++vertex)
            {
                writer.AppendBytes(
                    {data.GetData() + sizeof(format::MeshRecord) + vertex * sourceBytes, sizeof(format::VertexRecord)});
                writer.AppendBytes({ABSENT_TANGENT, sizeof(ABSENT_TANGENT)});
            }
            writer.AppendBytes({data.GetData() + sizeof(format::MeshRecord) + usize{vertexCount} * sourceBytes,
                                usize{indexCount} * sizeof(uint32)});
        }
        else if (format::HasImplicitBakeCoordinates(version) == true && layout == PartLayout::StoredBakeCoordinates)
        {
            const uint32 vertexCount = data.GetSize() >= sizeof(format::MeshRecord) ? DecodeUint32(data.GetData()) : 0;
            const uint32 indexCount =
                data.GetSize() >= sizeof(format::MeshRecord) ? DecodeUint32(data.GetData() + sizeof(uint32)) : 0;
            const usize expected = sizeof(format::MeshRecord) + usize{vertexCount} * sizeof(format::VertexRecordV3) +
                                   usize{indexCount} * sizeof(uint32);
            if (data.GetSize() != expected || vertexCount > limits.Vertices)
            {
                return inoutFailure.FailInvalid("Invalid version 3 mesh conversion length");
            }
            writer.AppendBytes({data.GetData(), sizeof(format::MeshRecord)});
            for (usize vertex = 0; vertex < vertexCount; ++vertex)
            {
                writer.AppendBytes(
                    {data.GetData() + sizeof(format::MeshRecord) + vertex * sizeof(format::VertexRecordV3),
                     sizeof(format::VertexRecord)});
            }
            writer.AppendBytes(
                {data.GetData() + sizeof(format::MeshRecord) + usize{vertexCount} * sizeof(format::VertexRecordV3),
                 usize{indexCount} * sizeof(uint32)});
        }
        else if (version == format::VERSION_3 && layout == PartLayout::Legacy)
        {
            const uint32 vertexCount = data.GetSize() >= sizeof(format::MeshRecord) ? DecodeUint32(data.GetData()) : 0;
            const uint32 indexCount =
                data.GetSize() >= sizeof(format::MeshRecord) ? DecodeUint32(data.GetData() + sizeof(uint32)) : 0;
            const usize expected = sizeof(format::MeshRecord) + usize{vertexCount} * sizeof(format::VertexRecord) +
                                   usize{indexCount} * sizeof(uint32);
            if (data.GetSize() != expected || vertexCount > limits.Vertices)
            {
                return inoutFailure.FailInvalid("Invalid legacy mesh conversion length");
            }
            writer.AppendBytes({data.GetData(), sizeof(format::MeshRecord)});
            for (usize vertex = 0; vertex < vertexCount; ++vertex)
            {
                writer.AppendBytes({data.GetData() + sizeof(format::MeshRecord) + vertex * sizeof(format::VertexRecord),
                                    sizeof(format::VertexRecord)});
                writer.AppendFloat32(0);
                writer.AppendFloat32(0);
            }
            writer.AppendBytes(
                {data.GetData() + sizeof(format::MeshRecord) + usize{vertexCount} * sizeof(format::VertexRecord),
                 usize{indexCount} * sizeof(uint32)});
        }
        else
        {
            writer.AppendBytes(GetSpan(data));
        }
    }
    Array<uint64> objectIds;
    if (objectIds.TryResize(objectCount) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    for (usize i = 0; i < objectCount; ++i)
    {
        const JsonIndex item = levelTree.GetItem(objects, i);
        Transform world;
        ComposeWorld(levelTree, objects, item, world, 0);
        for (const PythonNumber& value : world.Values)
        {
            if (IsFinitePython(value) == false ||
                IsLessOrEqualPython(GetAbsolute(value), MakeNumber(MAX_WORLD_MAGNITUDE)) == false)
            {
                return inoutFailure.FailInvalid("World transform outside float32 range");
            }
        }
        writer.AppendUint32(FindIndex(meshes, levelTree.GetText(levelTree.GetMember(item, "mesh"))));
        writer.AppendUint32(objectMaterials[i]);
        for (const PythonNumber& value : world.Values)
        {
            writer.AppendFloat32(value.ToFloat());
        }
        if (isVersion3 == true)
        {
            uint64 sourceId = 0;
            if (MakeScopedSourceId(levelTree.GetText(levelTree.GetMember(item, "id")), 0, sourceId) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
            for (usize j = 0; j < i; ++j)
            {
                if (objectIds[j] == sourceId)
                {
                    return inoutFailure.FailInvalid("Placed source identity collision");
                }
            }
            objectIds[i] = sourceId;
            AppendSourceId(writer, sourceId);
        }
    }
    if (isVersion3 == true)
    {
        if (lighting.IsEmpty() == true)
        {
            writer.AppendUint32(format::LIGHTING_PROFILE_REC709_PHOTOMETRIC);
            writer.AppendUint32(0);
            writer.AppendUint32(0);
            writer.AppendUint32(0);
            for (usize channel = 0; channel < RGB_COMPONENTS; ++channel)
            {
                writer.AppendFloat32(0);
            }
        }
        else
        {
            writer.AppendBytes(GetSpan(lighting));
        }
        AppendEmptySceneTrailers(version, writer);
    }
    if (writer.HasOverflowed() == true)
    {
        return inoutFailure.FailInvalid("float too large to pack with f format");
    }
    if (writer.IsOk() == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    BundleParts parts;
    return SplitBundle(GetSpan(outBundle), format::ASSEMBLED_IMPORT_LIMITS, parts, inoutFailure);
}

/// assemble(root, level, current).
[[nodiscard]] bool AssembleBundle(std::string_view root,
                                  const JsonTree& levelTree,
                                  JsonIndex level,
                                  const Document* currentOrNull,
                                  Array<uint8>& outBundle,
                                  Failure& inoutFailure) noexcept
{
    LockScope lock;
    Document closure;
    return lock.Enter(root, LockMode::Shared, inoutFailure) == true &&
           ComputeClosure(root, levelTree, level, currentOrNull, closure, inoutFailure) == true &&
           AssembleClosureBundle(root, levelTree, level, closure, outBundle, inoutFailure) == true;
}

/// dump(root, level, current).
[[nodiscard]] bool DumpDocument(std::string_view root,
                                const JsonTree& levelTree,
                                JsonIndex level,
                                const Document* currentOrNull,
                                Document& outDump,
                                Failure& inoutFailure) noexcept
{
    LockScope lock;
    Document closure;
    if (lock.Enter(root, LockMode::Shared, inoutFailure) == false ||
        ComputeClosure(root, levelTree, level, currentOrNull, closure, inoutFailure) == false)
    {
        return false;
    }
    JsonTree& tree = outDump.Tree;
    outDump.Root = tree.AddObject();
    tree.SetMember(outDump.Root, "version", tree.AddInteger(1));
    tree.SetMember(outDump.Root, "profile", tree.AddString(LEVEL_PROFILE));
    tree.SetMember(outDump.Root, "level", tree.CopyFrom(levelTree, level));
    tree.SetMember(outDump.Root, "resources", tree.CopyFrom(closure.Tree, closure.Root));
    PythonSum total;
    for (usize i = 0; i < closure.Tree.GetCount(closure.Root); ++i)
    {
        total.Add(GetNumberMember(closure.Tree, closure.Tree.GetValue(closure.Root, i), "bytes"));
    }
    tree.SetMember(outDump.Root, "resident_bytes", AddPythonNumber(tree, total.GetResult()));
    return tree.IsOk() == true ? true : inoutFailure.FailOutOfMemory();
}

// ---------------------------------------------------------------------------
// Import.

/// A fresh logical identity: the caller's replay sequence verbatim, otherwise
/// FoundationIdentity's UUIDv4 from the caller's entropy. SceneCook acquires no
/// entropy itself; outValue is unchanged on failure.
[[nodiscard]] bool NextUuid(const AssetOptions& options, Uuid& outValue, Failure& inoutFailure) noexcept
{
    if (options.UuidsOrNull != nullptr && options.UuidsOrNull->Generate != nullptr)
    {
        options.UuidsOrNull->Generate(options.UuidsOrNull->ContextOrNull, outValue.Bytes);
        return true;
    }
    const foundation::identity::EntropySource unavailable;
    const foundation::identity::EntropySource& entropy =
        options.EntropyOrNull != nullptr ? *options.EntropyOrNull : unavailable;
    return foundation::identity::TryGenerateUuidV4(entropy, outValue) == foundation::identity::UuidStatus::Success
               ? true
               : inoutFailure.Fail(AssetErrorCode::MissingTools, "No entropy source for UUIDs");
}

/// prefix + str(uuid).
[[nodiscard]] bool FormatUuid(const Uuid& value, std::string_view prefix, String& outText) noexcept
{
    Array<uint8> bytes;
    ByteWriter writer(bytes);
    writer.Append(prefix);
    AppendUuid(writer, value);
    return writer.IsOk() == true && outText.TryAssign(GetView(bytes)) == foundation::StringStatus::Ok;
}

/// The reference profile's entry file; it keeps the directory as its origin.
constexpr std::string_view REFERENCE_ENTRY = "scene-v4.pbrt";

/// str(Path(source).resolve()), or the caller's provenance override. A best-effort
/// entry other than the reference scene-v4.pbrt appends "/<entry>", so two entry files
/// in one directory keep separate logical identities on reimport.
[[nodiscard]] bool
ResolveOrigin(std::string_view source, const AssetOptions& options, String& outOrigin, Failure& inoutFailure) noexcept
{
    if (options.SourceOrigin.empty() == false)
    {
        return outOrigin.TryAssign(options.SourceOrigin) == foundation::StringStatus::Ok
                   ? true
                   : inoutFailure.FailOutOfMemory();
    }
    if (ResolveNative(source, outOrigin, inoutFailure) == false)
    {
        return false;
    }
    const std::string_view entry = options.SourceEntry;
    if (entry.empty() == true || entry == REFERENCE_ENTRY)
    {
        return true;
    }
    const std::string_view parts[] = {std::string_view("/"), entry};
    return outOrigin.TryAppendMany(parts) == foundation::StringStatus::Ok ? true : inoutFailure.FailOutOfMemory();
}

/// scene_cook.asset_path(source, name).
[[nodiscard]] bool
ResolveSourceInput(std::string_view source, std::string_view name, String& outPath, Failure& inoutFailure) noexcept
{
    if (IsEscapingPath(name) == true)
    {
        return inoutFailure.Fail(AssetErrorCode::UnsupportedScene, "asset path escapes source directory");
    }
    String resolvedSource;
    String joined;
    if (ResolveNative(source, resolvedSource, inoutFailure) == false)
    {
        return false;
    }
    if (Concatenate(joined, {source, "/", name}) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    if (ResolveNative(joined.GetView(), outPath, inoutFailure) == false)
    {
        return false;
    }
    if (IsBelow(outPath.GetView(), resolvedSource.GetView()) == false)
    {
        return inoutFailure.Fail(AssetErrorCode::UnsupportedScene, "asset symlink escapes source directory");
    }
    return true;
}

/// AreSourceInputsUnchanged on the calling thread: resolve and hash each input in turn.
[[nodiscard]] bool AreSourceInputsUnchangedSerially(std::string_view source,
                                                    const JsonTree& tree,
                                                    JsonIndex inputs,
                                                    std::string_view message,
                                                    Failure& inoutFailure) noexcept
{
    for (usize i = 0; i < tree.GetCount(inputs); ++i)
    {
        String path;
        HexDigest digest;
        if (ResolveSourceInput(source, tree.GetKey(inputs, i), path, inoutFailure) == false ||
            HashSourceInput(path.GetView(), digest, inoutFailure) == false)
        {
            return false;
        }
        if (tree.IsString(tree.GetValue(inputs, i), digest.View()) == false)
        {
            return inoutFailure.Fail(AssetErrorCode::Conflict, message);
        }
    }
    return true;
}

/// Recheck every manifest input digest against the source directory.
///
/// With workers in @p jobsOrNull the owner resolves the inputs, then HashFiles reads
/// them on this thread and hashes them in jobs. The first failure in input order is
/// reported (a resolution failure only after the inputs before it are checked), so the
/// result and message are the serial path's for every worker count.
[[nodiscard]] bool AreSourceInputsUnchanged(std::string_view source,
                                            const JsonTree& tree,
                                            JsonIndex inputs,
                                            std::string_view message,
                                            foundation::threading::JobSystem* jobsOrNull,
                                            Failure& inoutFailure) noexcept
{
    if (inputs == NO_JSON_NODE || tree.GetKind(inputs) != JsonKind::Object)
    {
        return inoutFailure.FailInvalid("Invalid manifest inputs");
    }
    const usize count = tree.GetCount(inputs);
    Array<String> paths;
    Array<std::string_view> views;
    Array<Digest> digests;
    if (jobsOrNull == nullptr || jobsOrNull->GetWorkerCount() == 0 || paths.TryResize(count) == false ||
        views.TryResize(count) == false || digests.TryResize(count) == false)
    {
        return AreSourceInputsUnchangedSerially(source, tree, inputs, message, inoutFailure);
    }
    // Resolve up to the first failure, which is held back until the inputs before it are checked.
    AssetError resolveError;
    Failure resolveFailure(resolveError);
    usize resolved = 0;
    while (resolved < count &&
           ResolveSourceInput(source, tree.GetKey(inputs, resolved), paths[resolved], resolveFailure) == true)
    {
        views[resolved] = paths[resolved].GetView();
        ++resolved;
    }
    usize hashed = 0;
    const Status status = HashFiles(jobsOrNull,
                                    std::span<const std::string_view>(views.GetData(), resolved),
                                    FILE_HASH_BATCH_BYTES,
                                    std::span<Digest>(digests.GetData(), resolved),
                                    hashed);
    for (usize i = 0; i < hashed; ++i)
    {
        HexDigest digest;
        FormatHexDigest(digests[i], digest);
        if (tree.IsString(tree.GetValue(inputs, i), digest.View()) == false)
        {
            return inoutFailure.Fail(AssetErrorCode::Conflict, message);
        }
    }
    if (status != Status::Ok)
    {
        return FailSourceInputHash(status, views[hashed], inoutFailure);
    }
    if (resolved < count)
    {
        return inoutFailure.Fail(resolveError.Code, resolveError.Message.View());
    }
    return true;
}

/// The shared build record of one import.
struct BuildRecord final
{
    JsonTree Tree;
    JsonIndex Root = NO_JSON_NODE;
};

/// _put(root, resources, kind, data, dependencies, build, identity).
[[nodiscard]] bool StoreArtifact(std::string_view root,
                                 Document& inoutCatalog,
                                 std::string_view kind,
                                 std::span<const uint8> data,
                                 std::span<const std::string_view> dependencies,
                                 const BuildRecord& build,
                                 std::string_view identity,
                                 Failure& inoutFailure) noexcept
{
    JsonTree& tree = inoutCatalog.Tree;
    const JsonIndex resources = tree.GetMember(inoutCatalog.Root, "resources");
    HexDigest contentHash;
    ComputeHexDigest(data, contentHash);
    const JsonIndex dependencyList = tree.AddArray();
    const JsonIndex dependencyKeys = tree.AddObject();
    for (const std::string_view child : dependencies)
    {
        tree.Append(dependencyList, tree.AddString(child));
        const JsonIndex childKey = tree.CopyFrom(tree, tree.GetMember(tree.GetMember(resources, child), "key"));
        tree.SetMember(dependencyKeys, child, childKey);
    }
    const JsonIndex buildCopy = tree.CopyFrom(build.Tree, build.Root);
    if (tree.IsOk() == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    HexDigest key;
    String relative;
    String path;
    if (ComputeArtifactKey(kind,
                           contentHash.View(),
                           tree,
                           dependencyList,
                           dependencyKeys,
                           buildCopy,
                           key,
                           inoutFailure) == false)
    {
        return false;
    }
    if (Concatenate(relative, {OBJECTS_PATH, key.View(), ".bin"}) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    if (ResolveInside(root, relative.GetView(), path, inoutFailure) == false)
    {
        return false;
    }
    if (DoesPathExist(path.GetView()) == true)
    {
        Array<uint8> existing;
        if (ReadBytes(path.GetView(), MAX_ASSET_BYTES, existing, inoutFailure) == false)
        {
            return false;
        }
        HexDigest existingHash;
        ComputeHexDigest(GetSpan(existing), existingHash);
        if (existingHash.View() != contentHash.View())
        {
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, "An existing immutable artifact is corrupt");
        }
    }
    else if (PublishBytes(path.GetView(), data, PublishMode::Immutable, nullptr, inoutFailure) == false)
    {
        return false;
    }
    // A logical UUID remains stable across explicitly committed artifact revisions.
    const JsonIndex record = tree.AddObject();
    tree.SetMember(record, "kind", tree.AddString(kind));
    tree.SetMember(record, "key", tree.AddString(key.View()));
    tree.SetMember(record, "sha256", tree.AddString(contentHash.View()));
    tree.SetMember(record, "bytes", tree.AddInteger(static_cast<int64>(data.size())));
    tree.SetMember(record, "path", tree.AddString(relative.GetView()));
    tree.SetMember(record, "dependencies", dependencyList);
    tree.SetMember(record, "dependency_keys", dependencyKeys);
    tree.SetMember(record, "build", buildCopy);
    tree.SetMember(resources, identity, record);
    return tree.IsOk() == true ? true : inoutFailure.FailOutOfMemory();
}

/// {"eye", "target", "up", "fov"} from the bundle camera floats, and the "physical" settings that the import report of
/// manifest carries because a bundle does not store them.
[[nodiscard]] JsonIndex
AddCamera(JsonTree& inoutTree, const float64 (&camera)[CAMERA_FLOATS], const Document& manifest) noexcept
{
    const JsonIndex result = inoutTree.AddObject();
    const std::string_view fields[3] = {"eye", "target", "up"};
    for (usize field = 0; field < 3; ++field)
    {
        const JsonIndex values = inoutTree.AddArray();
        for (usize i = 0; i < 3; ++i)
        {
            inoutTree.Append(values, inoutTree.AddFloat(camera[field * 3 + i]));
        }
        inoutTree.SetMember(result, fields[field], values);
    }
    inoutTree.SetMember(result, "fov", inoutTree.AddFloat(camera[CAMERA_FLOATS - 1]));
    const JsonIndex report = manifest.Tree.GetMember(manifest.Root, "import_report");
    const JsonIndex reportCamera = report == NO_JSON_NODE ? NO_JSON_NODE : manifest.Tree.GetMember(report, "camera");
    const JsonIndex physical = reportCamera == NO_JSON_NODE
                                   ? NO_JSON_NODE
                                   : manifest.Tree.GetMember(reportCamera, camera_source::PHYSICAL_CAMERA_MEMBER);
    if (physical != NO_JSON_NODE)
    {
        inoutTree.SetMember(result, camera_source::PHYSICAL_CAMERA_MEMBER, inoutTree.CopyFrom(manifest.Tree, physical));
    }
    return result;
}

[[nodiscard]] JsonIndex AddTransform(JsonTree& inoutTree,
                                     const float64 (&transform)[format::OBJECT_TRANSFORM_COMPONENTS]) noexcept
{
    const JsonIndex values = inoutTree.AddArray();
    for (const float64 value : transform)
    {
        inoutTree.Append(values, inoutTree.AddFloat(value));
    }
    return values;
}

[[nodiscard]] bool MapCookFailure(const CookError& error, Failure& inoutFailure) noexcept
{
    switch (error.Result)
    {
        case Status::Cancelled:
            return inoutFailure.Fail(AssetErrorCode::InstallCancelled, error.Message.View());
        case Status::Conflict:
            return inoutFailure.Fail(AssetErrorCode::Conflict, error.Message.View());
        case Status::OutOfMemory:
            return inoutFailure.FailOutOfMemory();
        default:
            return inoutFailure.Fail(AssetErrorCode::UnsupportedScene, error.Message.View());
    }
}

/// digest(read(catalog)) if the catalog exists.
[[nodiscard]] bool ReadPublishedCatalogDigest(std::string_view root,
                                              bool& outHasCatalog,
                                              Digest& outDigest,
                                              Failure& inoutFailure) noexcept
{
    String path;
    if (ResolveInside(root, CATALOG_PATH, path, inoutFailure) == false)
    {
        return false;
    }
    outHasCatalog = DoesPathExist(path.GetView());
    if (outHasCatalog == false)
    {
        return true;
    }
    Array<uint8> data;
    if (ReadBytes(path.GetView(), MAX_CATALOG_BYTES, data, inoutFailure) == false)
    {
        return false;
    }
    outDigest = Hash(GetSpan(data));
    return true;
}

/// Candidate produced by prepare_import, still in document form.
struct PreparedImport final
{
    Document Level;
    Document Catalog;
    /// What the import does with each entity (WriteSourcePlan); no root unless the source is glTF.
    Document Plan;
    bool HasPublishedCatalog = false;
    Digest PublishedCatalog;
    SceneImportCacheReport CacheReport;
};

/// The catalog scene record of a previous import with the same source origin: its resource ID and
/// record, or an empty ID and NO_JSON_NODE when there is none.
[[nodiscard]] bool FindPreviousSceneRecord(std::string_view root,
                                           const Document& catalog,
                                           std::string_view origin,
                                           std::string_view& outIdentity,
                                           JsonIndex& outRecord,
                                           Failure& inoutFailure) noexcept
{
    outIdentity = {};
    outRecord = NO_JSON_NODE;
    const JsonTree& tree = catalog.Tree;
    const JsonIndex resources = tree.GetMember(catalog.Root, "resources");
    for (usize i = 0; i < tree.GetCount(resources); ++i)
    {
        const std::string_view identity = tree.GetKey(resources, i);
        const JsonIndex record = tree.GetValue(resources, i);
        if (tree.IsString(tree.GetMember(record, "kind"), "scene") == false ||
            IsResourceIdText(identity, "scene") == false)
        {
            continue;
        }
        const JsonIndex path = tree.GetMember(record, "path");
        String native;
        Document previous;
        if (path == NO_JSON_NODE || tree.GetKind(path) != JsonKind::String)
        {
            return inoutFailure.FailInvalid("Invalid artifact path");
        }
        if (ResolveInside(root, tree.GetText(path), native, inoutFailure) == false ||
            LoadDocument(native.GetView(), MAX_METADATA_BYTES, previous, inoutFailure) == false)
        {
            return false;
        }
        if (previous.Tree.IsString(previous.Tree.GetMember(previous.Root, "source_origin"), origin) == true)
        {
            outIdentity = identity;
            outRecord = record;
            return true;
        }
    }
    return true;
}

/// The namespace of a previous import with the same source origin, if any.
[[nodiscard]] bool FindPreviousNamespace(std::string_view root,
                                         const Document& catalog,
                                         std::string_view origin,
                                         Uuid& inoutSpace,
                                         Failure& inoutFailure) noexcept
{
    std::string_view identity;
    JsonIndex record = NO_JSON_NODE;
    if (FindPreviousSceneRecord(root, catalog, origin, identity, record, inoutFailure) == false)
    {
        return false;
    }
    if (record != NO_JSON_NODE)
    {
        (void)ParseUuid(identity.substr(identity.find('/') + 1), inoutSpace);
    }
    return true;
}

/// Build-settings member that records an import's canonical options (StoredImportOptions).
constexpr std::string_view IMPORT_OPTIONS_KEY = "import_options";
/// Import-options member holding AssetOptions::EnvironmentFile; absent for source lighting.
constexpr std::string_view ENVIRONMENT_OPTION_KEY = "environment_file";
/// Import-options member, always true, of an import with AssetOptions::ShouldSeparateSun; absent otherwise.
constexpr std::string_view SEPARATE_SUN_OPTION_KEY = "separate_environment_sun";
/// Response member describing what a glTF import does with each entity.
constexpr std::string_view IMPORT_PLAN_KEY = "import_plan";

/// The canonical import options of `options`: {"environment_file": name} with a chosen
/// environment, {} for source lighting, each with "separate_environment_sun" when selected. Check inoutTree.IsOk() for
/// allocation failure.
[[nodiscard]] JsonIndex AddImportOptions(JsonTree& inoutTree, const AssetOptions& options) noexcept
{
    const JsonIndex importOptions = inoutTree.AddObject();
    if (options.EnvironmentFile.empty() == false)
    {
        inoutTree.SetMember(importOptions, ENVIRONMENT_OPTION_KEY, inoutTree.AddString(options.EnvironmentFile));
    }
    if (options.ShouldSeparateSun == true)
    {
        inoutTree.SetMember(importOptions, SEPARATE_SUN_OPTION_KEY, inoutTree.AddBoolean(true));
    }
    return importOptions;
}

/// The import options one catalog scene record's build settings carry.
struct RecordedImportOptions
{
    /// The options object: NO_JSON_NODE when the record predates recorded options or used the
    /// frozen profile, which takes none.
    JsonIndex Options = NO_JSON_NODE;
    /// The record used the frozen reference profile.
    bool IsFrozenProfile = false;
};

/// Finds and validates the recorded import options of one catalog scene record.
[[nodiscard]] bool FindRecordedImportOptions(const JsonTree& catalog,
                                             JsonIndex record,
                                             RecordedImportOptions& outRecorded,
                                             Failure& inoutFailure) noexcept
{
    const JsonIndex build = catalog.GetMember(record, "build");
    outRecorded.IsFrozenProfile = catalog.IsString(catalog.GetMember(build, "importer"), IMPORTER_NAME);
    outRecorded.Options = catalog.GetMember(catalog.GetMember(build, "settings"), IMPORT_OPTIONS_KEY);
    if (outRecorded.Options == NO_JSON_NODE)
    {
        return true;
    }
    const JsonIndex environment = catalog.GetMember(outRecorded.Options, ENVIRONMENT_OPTION_KEY);
    const JsonIndex separateSun = catalog.GetMember(outRecorded.Options, SEPARATE_SUN_OPTION_KEY);
    if (catalog.GetKind(outRecorded.Options) != JsonKind::Object ||
        (separateSun != NO_JSON_NODE && catalog.GetKind(separateSun) != JsonKind::Boolean) ||
        (environment != NO_JSON_NODE && catalog.GetKind(environment) != JsonKind::String))
    {
        return inoutFailure.FailInvalid("Invalid recorded import options");
    }
    return true;
}

/// kind + "/" + str(uuid5(namespace, kind + "/" + str(part))).
[[nodiscard]] bool MakeLogicalId(const Uuid& space, std::string_view kind, usize part, String& outIdentity) noexcept
{
    Array<uint8> name;
    ByteWriter writer(name);
    writer.Append(kind);
    writer.Append('/');
    const usize prefixSize = name.GetSize();
    AppendInteger(writer, static_cast<int64>(part));
    Uuid value;
    return writer.IsOk() == true && MakeNameUuid(space, GetView(name), value) == true &&
           FormatUuid(value, GetView(name).substr(0, prefixSize), outIdentity) == true;
}

/// The material description of one bundle material record.
[[nodiscard]] bool WriteMaterialDescription(const BundleMaterial& material,
                                            const Array<String>& textures,
                                            Array<uint8>& outBytes,
                                            Failure& inoutFailure) noexcept
{
    // Version 1 records (24 bytes) imply the sampler address; version 2 records
    // (pbrt-best-effort-v1) carry it explicitly after the texture index.
    const bool isVersion7 = IsTypedMaterialRecord(material.Bytes);
    const bool isVersion6 = material.Bytes.size() == MATERIAL_RECORD_V6_BYTES || isVersion7 == true;
    const bool isVersion5 = material.Bytes.size() == MATERIAL_RECORD_V5_BYTES || isVersion6 == true;
    const bool isVersion3 = material.Bytes.size() == MATERIAL_RECORD_V3_BYTES || isVersion5 == true;
    const bool isVersion2 = material.Bytes.size() == MATERIAL_RECORD_V2_BYTES || isVersion3 == true;
    if (material.Bytes.size() != MATERIAL_RECORD_BYTES && isVersion2 == false)
    {
        return inoutFailure.Fail(AssetErrorCode::UnsupportedScene, "unpack requires a buffer of 24 bytes");
    }
    const uint32 texture = material.Texture;
    const bool hasTexture = texture != format::NO_TEXTURE;
    const bool isRepeat = isVersion2 == true ? DecodeUint32(material.Bytes.data() + 4) == format::ADDRESS_REPEAT
                                             : 0 < texture && texture < textures.GetSize();
    const uint8* values = material.Bytes.data() + (isVersion2 == true ? 8 : 4);
    JsonTree tree;
    const JsonIndex root = tree.AddObject();
    tree.SetMember(root, "texture", tree.AddString(hasTexture == true ? textures[texture].GetView() : ""));
    tree.SetMember(root, "metallic", tree.AddFloat(DecodeFloat(values)));
    tree.SetMember(root, "roughness", tree.AddFloat(DecodeFloat(values + 4)));
    const JsonIndex emission = tree.AddArray();
    for (usize channel = 0; channel < 3; ++channel)
    {
        tree.Append(emission, tree.AddFloat(DecodeFloat(values + 8 + channel * 4)));
    }
    tree.SetMember(root, "emission", emission);
    tree.SetMember(root, "address", tree.AddString(isRepeat == true ? "repeat" : "clamp"));
    if (isVersion3 == true)
    {
        const uint8* extra = material.Bytes.data() + MATERIAL_RECORD_V2_BYTES;
        tree.SetMember(root, "emission_flags", tree.AddInteger(DecodeUint32(extra)));
        const uint64 sourceId = uint64{DecodeUint32(extra + sizeof(uint32))} |
                                (uint64{DecodeUint32(extra + SOURCE_ID_WORDS * sizeof(uint32))} << 32);
        tree.SetMember(root, "area_source_id", AddSourceId(tree, sourceId));
        tree.SetMember(root, "emission_power", tree.AddFloat(DecodeFloat(extra + sizeof(uint32) + sizeof(uint64))));
    }
    if (isVersion5 == true)
    {
        const uint8* alpha = material.Bytes.data() + offsetof(format::MaterialRecordV5, AlphaMode);
        tree.SetMember(root,
                       "alpha_mode",
                       tree.AddString(DecodeUint32(alpha) == format::ALPHA_MASKED ? "masked" : "opaque"));
        tree.SetMember(root, "alpha_cutoff", tree.AddFloat(DecodeFloat(alpha + sizeof(uint32))));
    }
    if (isVersion6 == true)
    {
        const uint32 surface = material.SurfaceTexture;
        const uint32 emissionMap = material.EmissionTexture;
        tree.SetMember(root,
                       "surface_texture",
                       tree.AddString(surface != format::NO_TEXTURE ? textures[surface].GetView() : ""));
        tree.SetMember(root,
                       "emission_texture",
                       tree.AddString(emissionMap != format::NO_TEXTURE ? textures[emissionMap].GetView() : ""));
        tree.SetMember(
            root,
            "normal_scale",
            tree.AddFloat(DecodeFloat(material.Bytes.data() + offsetof(format::MaterialRecordV6, NormalScale))));
    }
    if (isVersion7 == true)
    {
        SourceMaterialRecord source;
        if (DecodeSourceMaterial(
                {material.Bytes.data() + MATERIAL_RECORD_V6_BYTES, material.Bytes.size() - MATERIAL_RECORD_V6_BYTES},
                source,
                inoutFailure) == false)
        {
            return false;
        }
        tree.SetMember(root, "source_material", AddSourceMaterial(tree, source));
    }
    return WriteCanonical(tree, root, outBytes, inoutFailure);
}

/// Store every bundle part and the scene manifest; returns the logical IDs.
struct StoredParts final
{
    Array<String> Textures;
    Array<String> Materials;
    Array<String> Meshes;
    String License;
    String Scene;
    String Lighting;
};

/// Resource IDs of the bundle's materials: by source name for typed records, by index otherwise.
[[nodiscard]] bool MakeMaterialIds(const BundleParts& parts,
                                   const Uuid& space,
                                   Array<String>& outIdentities,
                                   Failure& inoutFailure) noexcept
{
    for (usize i = 0; i < parts.Materials.GetSize(); ++i)
    {
        String identity;
        bool hasSourceIdentity = false;
        if (IsTypedMaterialRecord(parts.Materials[i].Bytes) == true)
        {
            SourceMaterialRecord source;
            if (DecodeSourceMaterial({parts.Materials[i].Bytes.data() + MATERIAL_RECORD_V6_BYTES,
                                      parts.Materials[i].Bytes.size() - MATERIAL_RECORD_V6_BYTES},
                                     source,
                                     inoutFailure) == false)
            {
                return false;
            }
            const uint8* emitterBytes =
                parts.Materials[i].Bytes.data() + offsetof(format::MaterialRecordV6, AreaSourceId);
            const uint64 emitterIdentity =
                uint64{DecodeUint32(emitterBytes)} | (uint64{DecodeUint32(emitterBytes + sizeof(uint32))} << 32);
            if (MakeSourceMaterialId(space, source.Name, source.Identity, emitterIdentity, identity) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
            hasSourceIdentity = true;
        }
        if (hasSourceIdentity == false && MakeLogicalId(space, "material", i, identity) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
        if (outIdentities.TryAdd(std::move(identity)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    return true;
}

/// Keep a material that this import no longer contains usable by the entities that still refer to it.
///
/// Texture IDs count from zero in every import, so storing the new textures would leave the older material bound
/// to other images, which the closure check rejects. Its textures therefore move to IDs of their content first.
[[nodiscard]] bool RetainMaterial(std::string_view root,
                                  std::string_view material,
                                  const Uuid& space,
                                  Document& inoutCatalog,
                                  Failure& inoutFailure) noexcept
{
    JsonTree& tree = inoutCatalog.Tree;
    const JsonIndex resources = tree.GetMember(inoutCatalog.Root, "resources");
    const JsonIndex record = tree.GetMember(resources, material);
    BuildRecord build;
    build.Root = build.Tree.CopyFrom(tree, tree.GetMember(record, "build"));
    String path;
    Document description;
    if (ResolveInside(root, tree.GetText(tree.GetMember(record, "path")), path, inoutFailure) == false ||
        LoadDocument(path.GetView(), MAX_METADATA_BYTES, description, inoutFailure) == false)
    {
        return false;
    }
    Array<String> retained;
    static constexpr std::string_view TEXTURE_MEMBERS[] = {"texture", "surface_texture", "emission_texture"};
    for (const std::string_view member : TEXTURE_MEMBERS)
    {
        const JsonIndex value = description.Tree.GetMember(description.Root, member);
        if (value == NO_JSON_NODE || description.Tree.GetText(value).empty() == true)
        {
            continue;
        }
        const JsonIndex texture = tree.GetMember(resources, description.Tree.GetText(value));
        if (texture == NO_JSON_NODE)
        {
            return true; // Already unusable; the closure check names the missing texture where it is used.
        }
        String name;
        Uuid uuid;
        String identity;
        if (Concatenate(name, {"texture/retained/", tree.GetText(tree.GetMember(texture, "key"))}) == false ||
            MakeNameUuid(space, name.GetView(), uuid) == false || FormatUuid(uuid, "texture/", identity) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
        // An artifact key does not cover the resource ID, so the same record is valid under the new one.
        tree.SetMember(resources, identity.GetView(), tree.CopyFrom(tree, texture));
        description.Tree.SetMember(description.Root, member, description.Tree.AddString(identity.GetView()));
        if (retained.TryAdd(std::move(identity)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    Array<std::string_view> dependencies;
    for (const String& identity : retained)
    {
        if (AddMaterialDependency(dependencies, identity.GetView()) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    Array<uint8> bytes;
    return WriteCanonical(description.Tree, description.Root, bytes, inoutFailure) == true &&
           StoreArtifact(root,
                         inoutCatalog,
                         "material",
                         GetSpan(bytes),
                         {dependencies.GetData(), dependencies.GetSize()},
                         build,
                         material,
                         inoutFailure) == true;
}

/// Retain every stored material that depends on one of textures and is not in materials.
[[nodiscard]] bool RetainDroppedMaterials(std::string_view root,
                                          const Array<String>& textures,
                                          const Array<String>& materials,
                                          const Uuid& space,
                                          Document& inoutCatalog,
                                          Failure& inoutFailure) noexcept
{
    const auto contains = [](const Array<String>& identities, std::string_view identity) noexcept -> bool {
        for (const String& candidate : identities)
        {
            if (candidate.GetView() == identity)
            {
                return true;
            }
        }
        return false;
    };
    Array<String> dropped;
    const JsonTree& tree = inoutCatalog.Tree;
    const JsonIndex resources = tree.GetMember(inoutCatalog.Root, "resources");
    for (usize i = 0; i < tree.GetCount(resources); ++i)
    {
        const std::string_view identity = tree.GetKey(resources, i);
        const JsonIndex record = tree.GetValue(resources, i);
        const JsonIndex dependencies = tree.GetMember(record, "dependencies");
        if (tree.IsString(tree.GetMember(record, "kind"), "material") == false || dependencies == NO_JSON_NODE ||
            contains(materials, identity) == true)
        {
            continue;
        }
        bool isAffected = false;
        for (usize j = 0; j < tree.GetCount(dependencies); ++j)
        {
            isAffected = isAffected == true || contains(textures, tree.GetText(tree.GetItem(dependencies, j))) == true;
        }
        String copy;
        if (isAffected == true &&
            (copy.TryAssign(identity) != foundation::StringStatus::Ok || dropped.TryAdd(std::move(copy)) == false))
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    for (const String& identity : dropped)
    {
        if (RetainMaterial(root, identity.GetView(), space, inoutCatalog, inoutFailure) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool StoreParts(std::string_view root,
                              const BundleParts& parts,
                              const CookResult& cooked,
                              Document& inoutManifest,
                              std::string_view origin,
                              const Uuid& space,
                              const Array<ImportedObject>& objects,
                              const BuildRecord& build,
                              Document& inoutCatalog,
                              StoredParts& outStored,
                              Failure& inoutFailure) noexcept
{
    for (usize i = 0; i < parts.Textures.GetSize(); ++i)
    {
        String identity;
        if (MakeLogicalId(space, "texture", i, identity) == false ||
            outStored.Textures.TryAdd(std::move(identity)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    if (MakeMaterialIds(parts, space, outStored.Materials, inoutFailure) == false ||
        RetainDroppedMaterials(root, outStored.Textures, outStored.Materials, space, inoutCatalog, inoutFailure) ==
            false)
    {
        return false;
    }
    for (usize i = 0; i < parts.Textures.GetSize(); ++i)
    {
        if (StoreArtifact(root,
                          inoutCatalog,
                          "texture",
                          parts.Textures[i],
                          {},
                          build,
                          outStored.Textures[i].GetView(),
                          inoutFailure) == false)
        {
            return false;
        }
    }
    for (usize i = 0; i < parts.Materials.GetSize(); ++i)
    {
        const uint32 texture = parts.Materials[i].Texture;
        Array<uint8> bytes;
        const std::string_view identity = outStored.Materials[i].GetView();
        if (WriteMaterialDescription(parts.Materials[i], outStored.Textures, bytes, inoutFailure) == false)
        {
            return false;
        }
        const auto getTexture = [&outStored](uint32 index) {
            return index != format::NO_TEXTURE ? outStored.Textures[index].GetView() : std::string_view();
        };
        Array<std::string_view> dependencies;
        if (AddMaterialDependency(dependencies, getTexture(texture)) == false ||
            AddMaterialDependency(dependencies, getTexture(parts.Materials[i].SurfaceTexture)) == false ||
            AddMaterialDependency(dependencies, getTexture(parts.Materials[i].EmissionTexture)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
        if (StoreArtifact(root,
                          inoutCatalog,
                          "material",
                          GetSpan(bytes),
                          {dependencies.GetData(), dependencies.GetSize()},
                          build,
                          identity,
                          inoutFailure) == false)
        {
            return false;
        }
    }
    for (usize i = 0; i < parts.Meshes.GetSize(); ++i)
    {
        String identity;
        const bool hasTypedSourceGroups =
            build.Tree.IsString(build.Tree.GetMember(build.Root, "importer"), MATERIAL_PROFILE);
        if (hasTypedSourceGroups == true)
        {
            // The source-preserving profile owns one room mesh per source material,
            // followed by its shared rectangle and disk. Names keep room resources
            // stable when source definitions are reordered or another material is added.
            constexpr usize SHARED_EMITTER_MESHES = 2;
            Array<uint8> name;
            ByteWriter writer(name);
            if (i + SHARED_EMITTER_MESHES >= parts.Meshes.GetSize())
            {
                writer.Append(i + 1 == parts.Meshes.GetSize() ? "mesh/shared-disk" : "mesh/shared-rectangle");
            }
            else
            {
                bool hasMaterial = false;
                for (const BundleObject& object : parts.Objects)
                {
                    if (object.Mesh != i)
                    {
                        continue;
                    }
                    SourceMaterialRecord source;
                    const BundleMaterial& material = parts.Materials[object.Material];
                    if (DecodeSourceMaterial({material.Bytes.data() + MATERIAL_RECORD_V6_BYTES,
                                              material.Bytes.size() - MATERIAL_RECORD_V6_BYTES},
                                             source,
                                             inoutFailure) == false)
                    {
                        return false;
                    }
                    writer.Append(source.Name.empty() == false ? "mesh/material/named/" : "mesh/material/inline/");
                    if (source.Name.empty() == false)
                    {
                        writer.Append(source.Name);
                    }
                    else
                    {
                        AppendInteger(writer, source.Identity);
                    }
                    hasMaterial = true;
                    break;
                }
                if (hasMaterial == false)
                {
                    return inoutFailure.FailInvalid("typed room mesh has no source material");
                }
            }
            Uuid value;
            if (writer.IsOk() == false || MakeNameUuid(space, GetView(name), value) == false ||
                FormatUuid(value, "mesh/", identity) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
        }
        else if (objects.IsEmpty() == false)
        {
            // A glTF bundle holds one mesh per object. Its ID follows the source node, so nodes that are added,
            // removed or reordered leave the meshes of the other entities in place.
            if (MakeSourceMeshId(space, objects[i].Key.GetView(), identity) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
        }
        else if (MakeLogicalId(space, "mesh", i, identity) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
        if (StoreArtifact(root, inoutCatalog, "mesh", parts.Meshes[i], {}, build, identity.GetView(), inoutFailure) ==
            false)
        {
            return false;
        }
        if (outStored.Meshes.TryAdd(std::move(identity)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    if (cooked.License.GetSize() > MAX_METADATA_BYTES)
    {
        return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, "source file byte limit");
    }
    if (MakeLogicalId(space, "license", 0, outStored.License) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    if (StoreArtifact(root,
                      inoutCatalog,
                      "license",
                      GetSpan(cooked.License),
                      {},
                      build,
                      outStored.License.GetView(),
                      inoutFailure) == false)
    {
        return false;
    }
    if (format::HasLightingRecords(parts.Version) == true)
    {
        if (MakeLogicalId(space, "lighting", 0, outStored.Lighting) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
        if (StoreArtifact(root,
                          inoutCatalog,
                          "lighting",
                          {parts.Lighting.GetDataOrNull(), parts.Lighting.GetSize()},
                          {},
                          build,
                          outStored.Lighting.GetView(),
                          inoutFailure) == false)
        {
            return false;
        }
    }
    JsonTree& manifest = inoutManifest.Tree;
    // Optional source provenance; geometry and lighting reopen from the closure.
    manifest.SetMember(inoutManifest.Root, "source_origin", manifest.AddString(origin));
    const JsonIndex templateRoot = manifest.AddObject();
    const JsonIndex templateObjects = manifest.AddArray();
    for (const BundleObject& object : parts.Objects)
    {
        const JsonIndex item = manifest.AddObject();
        manifest.SetMember(item, "mesh", manifest.AddString(outStored.Meshes[object.Mesh].GetView()));
        manifest.SetMember(item, "material", manifest.AddString(outStored.Materials[object.Material].GetView()));
        manifest.SetMember(item, "transform", AddTransform(manifest, object.Transform));
        manifest.Append(templateObjects, item);
    }
    manifest.SetMember(templateRoot, "objects", templateObjects);
    manifest.SetMember(templateRoot, "camera", AddCamera(manifest, parts.Camera, inoutManifest));
    manifest.SetMember(inoutManifest.Root, "template", templateRoot);
    if (format::HasLightingRecords(parts.Version) == true)
    {
        manifest.SetMember(inoutManifest.Root, "lighting", manifest.AddString(outStored.Lighting.GetView()));
    }
    Array<uint8> manifestBytes;
    if (WriteCanonical(manifest, inoutManifest.Root, manifestBytes, inoutFailure) == false)
    {
        return false;
    }
    // sorted(set(meshes + materials + [license_id])).
    Array<std::string_view> sceneDependencies;
    bool isOk = AddSortedUnique(sceneDependencies, outStored.License.GetView());
    if (format::HasLightingRecords(parts.Version) == true)
    {
        isOk = isOk == true && AddSortedUnique(sceneDependencies, outStored.Lighting.GetView()) == true;
    }
    for (const String& identity : outStored.Meshes)
    {
        isOk = isOk && AddSortedUnique(sceneDependencies, identity.GetView());
    }
    for (const String& identity : outStored.Materials)
    {
        isOk = isOk && AddSortedUnique(sceneDependencies, identity.GetView());
    }
    if (isOk == false || FormatUuid(space, "scene/", outStored.Scene) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    return StoreArtifact(root,
                         inoutCatalog,
                         "scene",
                         GetSpan(manifestBytes),
                         std::span<const std::string_view>(sceneDependencies.GetData(), sceneDependencies.GetSize()),
                         build,
                         outStored.Scene.GetView(),
                         inoutFailure);
}

/// Source material name of each bundle material, empty where the bundle carries none. The cooked scene keeps no
/// mesh or node names, so the material's own name is the one source name an imported object can borrow.
[[nodiscard]] bool
GetSourceMaterialNames(const BundleParts& parts, Array<std::string_view>& outNames, Failure& inoutFailure) noexcept
{
    for (const BundleMaterial& material : parts.Materials)
    {
        std::string_view name;
        if (IsTypedMaterialRecord(material.Bytes) == true)
        {
            SourceMaterialRecord source;
            if (DecodeSourceMaterial({material.Bytes.data() + MATERIAL_RECORD_V6_BYTES,
                                      material.Bytes.size() - MATERIAL_RECORD_V6_BYTES},
                                     source,
                                     inoutFailure) == false)
            {
                return false;
            }
            name = source.Name;
        }
        if (outNames.TryAdd(name) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    return true;
}

/// Resource IDs of a glTF import's objects, from its stored parts.
[[nodiscard]] bool CollectSourceResources(const BundleParts& parts,
                                          const StoredParts& stored,
                                          Array<SourceResources>& outResources,
                                          Failure& inoutFailure) noexcept
{
    for (const BundleObject& object : parts.Objects)
    {
        SourceResources* resourcesOrNull = outResources.TryAddInPlace();
        if (resourcesOrNull == nullptr ||
            resourcesOrNull->Mesh.TryAssign(stored.Meshes[object.Mesh].GetView()) != foundation::StringStatus::Ok ||
            resourcesOrNull->Material.TryAssign(stored.Materials[object.Material].GetView()) !=
                foundation::StringStatus::Ok)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    return true;
}

/// Record the scene in the level's imports once.
[[nodiscard]] bool AddImportRecord(JsonTree& inoutTree, JsonIndex level, std::string_view scene) noexcept
{
    const JsonIndex imports = inoutTree.GetMember(level, "imports");
    for (usize i = 0; i < inoutTree.GetCount(imports); ++i)
    {
        if (inoutTree.IsString(inoutTree.GetItem(imports, i), scene) == true)
        {
            return inoutTree.IsOk();
        }
    }
    inoutTree.Append(imports, inoutTree.AddString(scene));
    return inoutTree.IsOk();
}

/// Merge a glTF import by source identity: refresh the entities it matches, add the rest and leave entities whose
/// node is gone. outPlan describes the result; see EditorSceneResult::Response.
[[nodiscard]] bool MergeSourceObjects(const BundleParts& parts,
                                      const StoredParts& stored,
                                      const Document& manifest,
                                      const Array<ImportedObject>& objects,
                                      const Document* hiddenOrNull,
                                      const AssetOptions& options,
                                      Document& inoutLevel,
                                      Document& outPlan,
                                      Failure& inoutFailure) noexcept
{
    const SourceEntities entities{ .Level = inoutLevel, .HiddenOrNull = hiddenOrNull };
    const std::string_view importId = stored.Scene.GetView();
    Array<SourceResources> resources;
    Array<SourcePlanEntry> entries;
    Array<String> identities;
    if (CollectSourceResources(parts, stored, resources, inoutFailure) == false ||
        PlanSourceEntities(entities, importId, objects, resources, entries, inoutFailure) == false)
    {
        return false;
    }
    for (const SourcePlanEntry& entry : entries)
    {
        String identity;
        Uuid uuid;
        if (entry.Action == SourceAction::Add && (NextUuid(options, uuid, inoutFailure) == false))
        {
            return false;
        }
        if ((entry.Action == SourceAction::Add && FormatUuid(uuid, "", identity) == false) ||
            identities.TryAdd(std::move(identity)) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    // The plan reads the entities' earlier source records, so write it before the level changes.
    if (WriteSourcePlan(entities,
                        importId,
                        objects,
                        resources,
                        entries,
                        identities,
                        outPlan.Tree,
                        outPlan.Root,
                        inoutFailure) == false)
    {
        return false;
    }
    JsonTree& tree = inoutLevel.Tree;
    const JsonIndex levelObjects = tree.GetMember(inoutLevel.Root, "objects");
    const bool isFirstImport =
        tree.GetCount(tree.GetMember(inoutLevel.Root, "imports")) == 0 && tree.GetCount(levelObjects) == 0;
    for (usize i = 0; i < entries.GetSize(); ++i)
    {
        const SourcePlanEntry& entry = entries[i];
        if (entry.Action == SourceAction::Missing || entry.IsHidden == true)
        {
            continue;
        }
        const ImportedObject& object = objects[entry.Object];
        JsonIndex item = entry.Entity;
        JsonIndex previous = NO_JSON_NODE;
        if (entry.Action == SourceAction::Update)
        {
            previous = tree.GetMember(item, SOURCE_NODE_KEY);
        }
        else
        {
            String name;
            if (MakeSourceEntityName(object, entry.Object + 1, name) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
            item = tree.AddObject();
            tree.SetMember(item, "id", tree.AddString(identities[i].GetView()));
            tree.SetMember(item, "name", tree.AddString(name.GetView()));
            tree.SetMember(item, "parent", tree.AddString(""));
            tree.SetMember(item, "transform", AddTransform(tree, parts.Objects[entry.Object].Transform));
            tree.Append(levelObjects, item);
        }
        tree.SetMember(item, "mesh", tree.AddString(resources[entry.Object].Mesh.GetView()));
        tree.SetMember(item, "material", tree.AddString(resources[entry.Object].Material.GetView()));
        tree.SetMember(item, SOURCE_NODE_KEY, AddSourceNode(tree, importId, object, tree, previous));
    }
    if (isFirstImport == true)
    {
        tree.SetMember(inoutLevel.Root, "camera", AddCamera(tree, parts.Camera, manifest));
    }
    return AddImportRecord(tree, inoutLevel.Root, importId) == true ? true : inoutFailure.FailOutOfMemory();
}

/// Append the imported objects and provenance, using the source camera for the first import.
[[nodiscard]] bool MergeCandidate(const BundleParts& parts,
                                  const StoredParts& stored,
                                  const Document& manifest,
                                  const AssetOptions& options,
                                  Document& inoutLevel,
                                  Failure& inoutFailure) noexcept
{
    JsonTree& tree = inoutLevel.Tree;
    const JsonIndex objects = tree.GetMember(inoutLevel.Root, "objects");
    const JsonIndex imports = tree.GetMember(inoutLevel.Root, "imports");
    const bool isFirstImport = tree.GetCount(imports) == 0 && tree.GetCount(objects) == 0;
    Array<std::string_view> materialNames;
    if (GetSourceMaterialNames(parts, materialNames, inoutFailure) == false)
    {
        return false;
    }
    for (usize i = 0; i < parts.Objects.GetSize(); ++i)
    {
        const BundleObject& object = parts.Objects[i];
        Uuid identity;
        String identityText;
        if (NextUuid(options, identity, inoutFailure) == false)
        {
            return false;
        }
        Array<uint8> name;
        ByteWriter nameWriter(name);
        // The object is named for its source material when the import kept one, and for its place otherwise.
        const std::string_view sourceName =
            object.Material < materialNames.GetSize() ? materialNames[object.Material] : std::string_view{};
        if (sourceName.empty() == false && CountCodePoints(sourceName) <= MAX_NAME_CODE_POINTS)
        {
            nameWriter.Append(sourceName);
        }
        else
        {
            nameWriter.Append("Imported object ");
            AppendInteger(nameWriter, static_cast<int64>(i) + 1);
        }
        if (FormatUuid(identity, "", identityText) == false || nameWriter.IsOk() == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
        const JsonIndex item = tree.AddObject();
        tree.SetMember(item, "id", tree.AddString(identityText.GetView()));
        tree.SetMember(item, "name", tree.AddString(GetView(name)));
        tree.SetMember(item, "parent", tree.AddString(""));
        tree.SetMember(item, "mesh", tree.AddString(stored.Meshes[object.Mesh].GetView()));
        tree.SetMember(item, "material", tree.AddString(stored.Materials[object.Material].GetView()));
        tree.SetMember(item, "transform", AddTransform(tree, object.Transform));
        tree.Append(objects, item);
    }
    if (isFirstImport == true)
    {
        tree.SetMember(inoutLevel.Root, "camera", AddCamera(tree, parts.Camera, manifest));
    }
    return AddImportRecord(tree, inoutLevel.Root, stored.Scene.GetView()) == true ? true
                                                                                  : inoutFailure.FailOutOfMemory();
}

/// Licence text recorded when a best-effort source directory has none.
constexpr std::string_view MISSING_LICENSE_TEXT = "No LICENSE.txt or LICENSE.md was found beside the imported scene.\n";
/// Introduces a creator credit that the source embeds, ahead of MISSING_LICENSE_TEXT.
constexpr std::string_view EMBEDDED_CREDIT_LABEL = "Credit embedded in the imported scene: ";
/// Manifest author of a source without an embedded credit.
constexpr std::string_view UNNAMED_AUTHOR = "See retained LICENSE.txt";

/// Write the licence record of a source directory without a licence file: the credit its scene embeds, if any, and
/// the missing file. The credit names a creator but grants no licence, so both are stated.
[[nodiscard]] bool TryMakeMissingLicense(std::string_view credit, Array<uint8>& outLicense) noexcept
{
    outLicense.Clear();
    ByteWriter writer(outLicense);
    if (credit.empty() == false)
    {
        writer.Append(EMBEDDED_CREDIT_LABEL);
        writer.Append(credit);
        writer.Append("\n");
    }
    writer.Append(MISSING_LICENSE_TEXT);
    return writer.IsOk();
}

/// Cooked outputs of one import and the profile that produced them.
using RoutedCook = CachedSceneCook;

/// Add "CODE: message" for every warning diagnostic of a best-effort report.
[[nodiscard]] JsonIndex AddReportApproximations(JsonTree& inoutTree, const Document& report) noexcept
{
    const JsonIndex approximations = inoutTree.AddArray();
    const JsonTree& source = report.Tree;
    const JsonIndex diagnostics = source.GetMember(report.Root, "diagnostics");
    for (usize i = 0; diagnostics != NO_JSON_NODE && i < source.GetCount(diagnostics); ++i)
    {
        const JsonIndex item = source.GetItem(diagnostics, i);
        const JsonIndex code = source.GetMember(item, "code");
        const JsonIndex message = source.GetMember(item, "message");
        if (source.IsString(source.GetMember(item, "severity"), "warning") == false || code == NO_JSON_NODE ||
            message == NO_JSON_NODE)
        {
            continue;
        }
        String text;
        if (Concatenate(text, {source.GetText(code), ": ", source.GetText(message)}) == false)
        {
            return NO_JSON_NODE;
        }
        inoutTree.Append(approximations, inoutTree.AddString(text.GetView()));
    }
    return approximations;
}

/// Human-readable source format recorded in a best-effort manifest.
[[nodiscard]] std::string_view DescribeSourceFormat(SceneSourceFormat format) noexcept
{
    switch (format)
    {
        case SceneSourceFormat::Gltf:
            return "glTF 2.0 (best effort)";
        case SceneSourceFormat::Obj:
            return "Wavefront OBJ (best effort)";
        case SceneSourceFormat::LudusScene:
            return "Ludus scene source";
        case SceneSourceFormat::Voxel:
            return "Voxel asset (chunk meshes)";
        case SceneSourceFormat::Pbrt:
        case SceneSourceFormat::Unknown:
            break;
    }
    return "PBRT v4 (best effort)";
}

/// Cook source/entry with the best-effort importer its content selects (pbrt-v4,
/// glTF/GLB or OBJ) into reference-shaped outputs: the manifest carries the input
/// digests, approximations and the full import report.
[[nodiscard]] bool CookBestEffortSource(std::string_view source,
                                        std::string_view entry,
                                        bool isDryRun,
                                        const Array<std::string_view>& separateNodeKeys,
                                        const AssetOptions& options,
                                        RoutedCook& inoutCook,
                                        Failure& inoutFailure) noexcept
{
    if (entry.empty() == true || entry.find('/') != std::string_view::npos ||
        entry.find('\\') != std::string_view::npos || entry == "." || entry == "..")
    {
        return inoutFailure.Fail(AssetErrorCode::UnsupportedScene,
                                 "scene entry must be a file name in the source directory");
    }
    String entryPath;
    if (Concatenate(entryPath, {source, "/", entry}) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    BestEffortOptions importOptions;
    importOptions.IsDryRun = isDryRun;
    importOptions.JobsOrNull = options.JobsOrNull;
    importOptions.EnvironmentFile = options.EnvironmentFile;
    importOptions.ShouldSeparateSun = options.ShouldSeparateSun;
    importOptions.ShouldDeferApertures = options.ShouldDeferApertures;
    importOptions.SeparateNodeKeys = {separateNodeKeys.GetData(), separateNodeKeys.GetSize()};
    BestEffortResult imported;
    CookError cookError;
    if (ImportSceneBestEffort(entryPath.GetView(), importOptions, imported, cookError, options.CancelOrNull) == false)
    {
        return MapCookFailure(cookError, inoutFailure);
    }
    inoutCook.Profile = imported.Profile;
    Document report;
    if (ParseDocument(GetSpan(imported.Report), AssetErrorCode::UnsupportedScene, report, inoutFailure) == false)
    {
        return false;
    }
    JsonTree tree;
    const JsonIndex root = tree.AddObject();
    tree.SetMember(root, "version", tree.AddInteger(1));
    tree.SetMember(root, "source", tree.AddString(entry));
    const std::string_view credit = imported.Copyright.GetView();
    tree.SetMember(root, "author", tree.AddString(credit.empty() == true ? UNNAMED_AUTHOR : credit));
    tree.SetMember(root, "license", tree.AddString("See retained LICENSE.txt"));
    tree.SetMember(root, "source_format", tree.AddString(DescribeSourceFormat(imported.Format)));
    tree.SetMember(root, "importer", tree.AddString(imported.Profile));
    const JsonIndex inputs = tree.AddObject();
    // Digests come from the importer's own reads, so they describe exactly the
    // bytes that produced the bundle even if a source changes mid-import.
    for (usize i = 0; i < imported.Inputs.GetSize(); ++i)
    {
        HexDigest digest;
        FormatHexDigest(imported.InputDigests[i], digest);
        tree.SetMember(inputs, imported.Inputs[i].GetView(), tree.AddString(digest.View()));
    }
    tree.SetMember(root, "inputs", inputs);
    if (options.EnvironmentFile.empty() == false)
    {
        tree.SetMember(root, "environment_file", tree.AddString(options.EnvironmentFile));
    }
    if (options.ShouldSeparateSun == true)
    {
        tree.SetMember(root, SEPARATE_SUN_OPTION_KEY, tree.AddBoolean(true));
    }
    HexDigest bundleDigest;
    ComputeHexDigest(GetSpan(imported.Bundle), bundleDigest);
    tree.SetMember(root, "bundle_sha256", tree.AddString(bundleDigest.View()));
    const JsonIndex approximations = AddReportApproximations(tree, report);
    if (approximations == NO_JSON_NODE)
    {
        return inoutFailure.FailOutOfMemory();
    }
    tree.SetMember(root, "approximations", approximations);
    tree.SetMember(root, "import_report", tree.CopyFrom(report.Tree, report.Root));
    if (tree.IsOk() == false || WriteCanonical(tree, root, inoutCook.Cooked.Manifest, inoutFailure) == false)
    {
        return tree.IsOk() == false ? inoutFailure.FailOutOfMemory() : false;
    }
    inoutCook.Cooked.Bundle = std::move(imported.Bundle);
    inoutCook.Cooked.License = std::move(imported.License);
    if (inoutCook.Cooked.License.IsEmpty() == true && TryMakeMissingLicense(credit, inoutCook.Cooked.License) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    inoutCook.Report = std::move(imported.Report);
    inoutCook.Objects = std::move(imported.Objects);
    inoutCook.MissingInputs = std::move(imported.MissingInputs);
    return true;
}

/// Pick the importer for a source directory (see AssetOptions::SourceEntry) and cook it.
[[nodiscard]] bool CookRoutedSource(std::string_view source,
                                    const AssetOptions& options,
                                    bool isDryRun,
                                    const Array<std::string_view>& separateNodeKeys,
                                    RoutedCook& outCook,
                                    Failure& inoutFailure) noexcept
{
    const std::string_view entry = options.SourceEntry;
    if (options.EnvironmentFile.empty() == false &&
        (options.CookOrNull != nullptr || entry.empty() == true || entry == REFERENCE_ENTRY))
    {
        return inoutFailure.Fail(AssetErrorCode::UnsupportedScene,
                                 "Explicit environments require a best-effort scene entry");
    }
    if (options.ShouldSeparateSun == true && (options.CookOrNull != nullptr || entry.empty() == true))
    {
        return inoutFailure.Fail(AssetErrorCode::UnsupportedScene,
                                 "Separating the environment's sun requires a scene entry: choose the scene file "
                                 "instead of its folder");
    }
    // The frozen profile stores no analytic light, so a separated Sun takes the best-effort route at once.
    const bool isFrozenCandidate = entry.empty() == true || entry == REFERENCE_ENTRY;
    if (options.CookOrNull != nullptr || (isFrozenCandidate == true && options.ShouldSeparateSun == false))
    {
        CookError cookError;
        const bool isCooked = options.CookOrNull != nullptr
                                  ? options.CookOrNull(source, outCook.Cooked, cookError, options.CancelOrNull)
                              : options.ShouldPreserveReferenceMaterials == true
                                  ? CookMaterials(source, outCook.Cooked, cookError, options.CancelOrNull)
                                  : Cook(source, outCook.Cooked, cookError, options.CancelOrNull);
        if (isCooked == true)
        {
            outCook.Profile = (options.CookOrNull == nullptr && options.ShouldPreserveReferenceMaterials == true)
                                  ? MATERIAL_PROFILE
                                  : IMPORTER_NAME;
            return true;
        }
        // Only a profile rejection of scene-v4.pbrt falls back; cancellation, I/O
        // failures and an explicit reference request keep their error.
        if (options.CookOrNull != nullptr || entry.empty() == true || cookError.Result != Status::Invalid)
        {
            return MapCookFailure(cookError, inoutFailure);
        }
        if (outCook.ReferenceRejection.TryAssign(cookError.Message.View()) != foundation::StringStatus::Ok)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    return CookBestEffortSource(source, entry, isDryRun, separateNodeKeys, options, outCook, inoutFailure);
}

/// Approval token: hash canonical inputs, followed by the canonical selected
/// environment string and the separated-Sun option when present. Source-only imports retain their legacy token.
[[nodiscard]] bool
ComputeSourceDigest(const JsonTree& manifest, JsonIndex root, HexDigest& outHex, Failure& inoutFailure) noexcept
{
    const JsonIndex inputs = manifest.GetMember(root, "inputs");
    Array<uint8> bytes;
    if (inputs == NO_JSON_NODE || manifest.GetKind(inputs) != JsonKind::Object)
    {
        return inoutFailure.FailInvalid("Invalid manifest inputs");
    }
    if (WriteCanonical(manifest, inputs, bytes, inoutFailure) == false)
    {
        return false;
    }
    const JsonIndex environment = manifest.GetMember(root, "environment_file");
    if (environment != NO_JSON_NODE)
    {
        Array<uint8> environmentBytes;
        if (WriteCanonical(manifest, environment, environmentBytes, inoutFailure) == false)
        {
            return false;
        }
        ByteWriter writer(bytes);
        writer.AppendBytes(GetSpan(environmentBytes));
        if (writer.IsOk() == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    if (manifest.GetMember(root, SEPARATE_SUN_OPTION_KEY) != NO_JSON_NODE)
    {
        ByteWriter writer(bytes);
        writer.Append(SEPARATE_SUN_OPTION_KEY);
        if (writer.IsOk() == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    ComputeHexDigest(GetSpan(bytes), outHex);
    return true;
}

/// The namespace of an earlier import of source and the node keys that the level's entities record for it.
/// outHasNamespace is false, with no keys, when the project has no such import.
[[nodiscard]] bool FindSourceNamespace(std::string_view root,
                                       std::string_view source,
                                       const SourceEntities& entities,
                                       const AssetOptions& options,
                                       bool& outHasNamespace,
                                       Uuid& outSpace,
                                       Array<std::string_view>& outKeys,
                                       Failure& inoutFailure) noexcept
{
    LockScope reader;
    Document catalog;
    String origin;
    std::string_view identity;
    JsonIndex record = NO_JSON_NODE;
    if (reader.Enter(root, LockMode::Shared, inoutFailure) == false ||
        ReadCatalogDocument(root, catalog, inoutFailure) == false ||
        ResolveOrigin(source, options, origin, inoutFailure) == false ||
        FindPreviousSceneRecord(root, catalog, origin.GetView(), identity, record, inoutFailure) == false)
    {
        return false;
    }
    outHasNamespace = record != NO_JSON_NODE && ParseUuid(identity.substr(identity.find('/') + 1), outSpace) == true;
    return outHasNamespace == false || CollectSourceKeys(entities, identity, outKeys, inoutFailure) == true;
}

[[nodiscard]] bool PrepareImportDocuments(std::string_view root,
                                          std::string_view source,
                                          const Document& level,
                                          const Document* hiddenOrNull,
                                          const AssetOptions& options,
                                          PreparedImport& outPrepared,
                                          Failure& inoutFailure) noexcept
{
    if (ValidateLevelNode(level.Tree, level.Root, inoutFailure) == false)
    {
        return false;
    }
    if (IsCancelled(options) == true)
    {
        return inoutFailure.Fail(AssetErrorCode::InstallCancelled, "Scene import cancelled");
    }
    const SourceEntities entities{ .Level = level, .HiddenOrNull = hiddenOrNull };
    Array<std::string_view> separateNodeKeys;
    bool hasNamespace = false;
    Uuid previousSpace;
    String resolvedOrigin;
    RoutedCook routed;
    routed.Profile = IMPORTER_NAME;
    if (FindSourceNamespace(root,
                            source,
                            entities,
                            options,
                            hasNamespace,
                            previousSpace,
                            separateNodeKeys,
                            inoutFailure) == false ||
        ResolveOrigin(source, options, resolvedOrigin, inoutFailure) == false)
    {
        return false;
    }
    SceneImportCacheRequest cacheRequest;
    cacheRequest.ProjectRoot = root;
    cacheRequest.SourceDirectory = source;
    cacheRequest.SourceOrigin = resolvedOrigin.GetView();
    cacheRequest.OptionsOrNull = &options;
    cacheRequest.SeparateNodeKeys = {separateNodeKeys.GetData(), separateNodeKeys.GetSize()};
    cacheRequest.TargetProfile = SURFACE_MAP_BUILD_TARGET;
    const bool isCacheHit =
        LookupSceneImportCache(cacheRequest, &AreSourceInputsUnchanged, routed, outPrepared.CacheReport);
    if (IsCancelled(options) == true)
    {
        return inoutFailure.Fail(AssetErrorCode::InstallCancelled, "Scene import cancelled");
    }
    if (isCacheHit == false &&
        CookRoutedSource(source, options, false, separateNodeKeys, routed, inoutFailure) == false)
    {
        return false;
    }
    const CookResult& cooked = routed.Cooked;
    BundleParts parts;
    Document manifest;
    if (SplitBundle(GetSpan(cooked.Bundle), format::IMPORT_LIMITS, parts, inoutFailure) == false ||
        ParseDocument(GetSpan(cooked.Manifest), AssetErrorCode::UnsupportedScene, manifest, inoutFailure) == false)
    {
        return false;
    }
    if (options.ExpectedSourceDigest.empty() == false)
    {
        HexDigest current;
        if (ComputeSourceDigest(manifest.Tree, manifest.Root, current, inoutFailure) == false)
        {
            return false;
        }
        if (current.View() != options.ExpectedSourceDigest)
        {
            return inoutFailure.Fail(AssetErrorCode::Conflict,
                                     "Source changed since the import preview; preview it again");
        }
    }
    // Source read consistency is checked before the catalog commit point. A cache hit already hashed
    // every recorded source input during lookup and re-verifies them again below before publication.
    if (isCacheHit == false && AreSourceInputsUnchanged(source,
                                                        manifest.Tree,
                                                        manifest.Tree.GetMember(manifest.Root, "inputs"),
                                                        "Source changed during conversion",
                                                        options.JobsOrNull,
                                                        inoutFailure) == false)
    {
        return false;
    }
    BuildRecord build;
    JsonTree& buildTree = build.Tree;
    build.Root = buildTree.AddObject();
    buildTree.SetMember(build.Root, "importer", buildTree.AddString(routed.Profile));
    if (routed.Profile == IMPORTER_NAME)
    {
        buildTree.SetMember(build.Root, "importer_sha256", buildTree.AddString(IMPORTER_SHA256));
    }
    buildTree.SetMember(build.Root, "publisher_sha256", buildTree.AddString(PUBLISHER_SHA256));
    // The build record feeds every artifact key of the import, so it must identify the exact
    // source set. The frozen reference profile keeps its full input map, so its keys stay
    // equal to the Phase 0 goldens. Other profiles record the digest of the canonical map:
    // the scene manifest keeps the map itself, and repeating it in each record grew the
    // catalog with resources x source files (Bistro alone would exceed MAX_CATALOG_BYTES).
    const JsonIndex inputs = manifest.Tree.GetMember(manifest.Root, "inputs");
    if (routed.Profile == IMPORTER_NAME)
    {
        buildTree.SetMember(build.Root, "source_inputs", buildTree.CopyFrom(manifest.Tree, inputs));
    }
    else
    {
        Array<uint8> inputBytes;
        if (WriteCanonical(manifest.Tree, inputs, inputBytes, inoutFailure) == false)
        {
            return false;
        }
        HexDigest inputDigest;
        ComputeHexDigest(GetSpan(inputBytes), inputDigest);
        buildTree.SetMember(build.Root, "source_inputs_sha256", buildTree.AddString(inputDigest.View()));
    }
    const JsonIndex settings = buildTree.AddObject();
    buildTree.SetMember(settings, "profile", buildTree.AddString(LEVEL_PROFILE));
    // Recorded options make a reimport reproducible and enter every artifact key of the import.
    // The frozen reference profile takes no options and keeps its Phase 0 golden keys.
    if (routed.Profile != IMPORTER_NAME)
    {
        buildTree.SetMember(settings, IMPORT_OPTIONS_KEY, AddImportOptions(buildTree, options));
    }
    buildTree.SetMember(build.Root, "settings", settings);
    buildTree.SetMember(
        build.Root,
        "schema",
        buildTree.AddInteger(routed.Profile == IMPORTER_NAME ? INPUT_MAP_BUILD_SCHEMA : INPUT_DIGEST_BUILD_SCHEMA));
    buildTree.SetMember(build.Root,
                        "target",
                        buildTree.AddString(parts.Version >= format::VERSION_6   ? SURFACE_MAP_BUILD_TARGET
                                            : parts.Version == format::VERSION_5 ? IMPORT_PROFILE_BUILD_TARGET
                                            : parts.Version == format::VERSION_4 ? INDEXED_LIGHTING_BUILD_TARGET
                                            : parts.Version == format::VERSION_3 ? LIGHTING_BUILD_TARGET
                                                                                 : BUILD_TARGET));
    if (buildTree.IsOk() == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    // candidate = json.loads(canonical(level)).
    Array<uint8> levelBytes;
    if (WriteCanonical(level.Tree, level.Root, levelBytes, inoutFailure) == false ||
        ParseDocument(GetSpan(levelBytes), AssetErrorCode::InvalidScene, outPrepared.Level, inoutFailure) == false)
    {
        return false;
    }
    LockScope writer;
    Document& current = outPrepared.Catalog;
    if (writer.Enter(root, LockMode::Exclusive, inoutFailure) == false ||
        ReadCatalogDocument(root, current, inoutFailure) == false ||
        ReadPublishedCatalogDigest(root, outPrepared.HasPublishedCatalog, outPrepared.PublishedCatalog, inoutFailure) ==
            false)
    {
        return false;
    }
    Uuid space;
    String origin;
    StoredParts stored;
    if (NextUuid(options, space, inoutFailure) == false ||
        ResolveOrigin(source, options, origin, inoutFailure) == false ||
        FindPreviousNamespace(root, current, origin.GetView(), space, inoutFailure) == false ||
        StoreParts(root,
                   parts,
                   cooked,
                   manifest,
                   origin.GetView(),
                   space,
                   routed.Objects,
                   build,
                   current,
                   stored,
                   inoutFailure) == false)
    {
        return false;
    }
    const bool isMerged = routed.Objects.IsEmpty() == true
                              ? MergeCandidate(parts, stored, manifest, options, outPrepared.Level, inoutFailure)
                              : MergeSourceObjects(parts,
                                                   stored,
                                                   manifest,
                                                   routed.Objects,
                                                   hiddenOrNull,
                                                   options,
                                                   outPrepared.Level,
                                                   outPrepared.Plan,
                                                   inoutFailure);
    if (isMerged == false)
    {
        return false;
    }
    Document closure;
    Array<uint8> bundle;
    // Validate render admission as well as durable byte integrity.
    if (ComputeClosure(root, outPrepared.Level.Tree, outPrepared.Level.Root, &current, closure, inoutFailure) ==
            false ||
        AssembleBundle(root, outPrepared.Level.Tree, outPrepared.Level.Root, &current, bundle, inoutFailure) == false)
    {
        return false;
    }
    if (IsCancelled(options) == true)
    {
        return inoutFailure.Fail(AssetErrorCode::InstallCancelled, "Scene import cancelled");
    }
    if (current.Tree.GetCount(current.Tree.GetMember(current.Root, "resources")) > MAX_CATALOG_RESOURCES)
    {
        return inoutFailure.FailInvalid("Project catalog resource limit");
    }
    Array<uint8> catalogBytes;
    if (WriteCanonical(current.Tree, current.Root, catalogBytes, inoutFailure) == false)
    {
        return false;
    }
    if (catalogBytes.GetSize() > MAX_CATALOG_BYTES)
    {
        return inoutFailure.FailInvalid("Project catalog exceeds 64 MiB (MAX_CATALOG_BYTES)");
    }
    if (AreSourceInputsUnchanged(source,
                                 manifest.Tree,
                                 manifest.Tree.GetMember(manifest.Root, "inputs"),
                                 "Source changed before catalog publication",
                                 options.JobsOrNull,
                                 inoutFailure) == false)
    {
        return false;
    }
    if (IsCancelled(options) == true)
    {
        return inoutFailure.Fail(AssetErrorCode::InstallCancelled, "Scene import cancelled");
    }
    if (isCacheHit == false)
    {
        cacheRequest.ManifestOrNull = &manifest;
        StoreSceneImportCache(cacheRequest, routed, outPrepared.CacheReport);
    }
    if (options.CacheReportOrNull != nullptr)
    {
        *options.CacheReportOrNull = outPrepared.CacheReport;
    }
    return true;
}

/// _validate_import, under an already held writer lock; returns canonical catalog bytes.
[[nodiscard]] bool ValidateImport(std::string_view root,
                                  const Document& level,
                                  const Document& catalog,
                                  const Digest* publishedOrNull,
                                  std::string_view source,
                                  const AssetOptions& options,
                                  Array<uint8>& outCatalog,
                                  Failure& inoutFailure) noexcept
{
    bool hasCatalog = false;
    Digest actual;
    if (ReadPublishedCatalogDigest(root, hasCatalog, actual, inoutFailure) == false)
    {
        return false;
    }
    const bool isUnchanged =
        hasCatalog == (publishedOrNull != nullptr) && (hasCatalog == false || (actual == *publishedOrNull) == true);
    if (isUnchanged == false)
    {
        return inoutFailure.Fail(AssetErrorCode::Conflict,
                                 "Project asset catalog changed while preparing the candidate");
    }
    Document closure;
    Array<uint8> bundle;
    String origin;
    if (ComputeClosure(root, level.Tree, level.Root, &catalog, closure, inoutFailure) == false ||
        AssembleBundle(root, level.Tree, level.Root, &catalog, bundle, inoutFailure) == false ||
        ResolveOrigin(source, options, origin, inoutFailure) == false)
    {
        return false;
    }
    const JsonTree& catalogTree = catalog.Tree;
    const JsonIndex resources = catalogTree.GetMember(catalog.Root, "resources");
    const JsonIndex imports = level.Tree.GetMember(level.Root, "imports");
    for (usize i = 0; i < level.Tree.GetCount(imports); ++i)
    {
        const JsonIndex record = catalogTree.GetMember(resources, level.Tree.GetText(level.Tree.GetItem(imports, i)));
        const JsonIndex path = catalogTree.GetMember(record, "path");
        String native;
        Document manifest;
        if (path == NO_JSON_NODE || catalogTree.GetKind(path) != JsonKind::String)
        {
            return inoutFailure.FailInvalid("Missing imported scene record");
        }
        if (ResolveInside(root, catalogTree.GetText(path), native, inoutFailure) == false ||
            LoadDocument(native.GetView(), MAX_METADATA_BYTES, manifest, inoutFailure) == false)
        {
            return false;
        }
        const bool isSameOrigin =
            manifest.Tree.IsString(manifest.Tree.GetMember(manifest.Root, "source_origin"), origin.GetView());
        if (isSameOrigin == true && AreSourceInputsUnchanged(source,
                                                             manifest.Tree,
                                                             manifest.Tree.GetMember(manifest.Root, "inputs"),
                                                             "Source changed before catalog publication",
                                                             options.JobsOrNull,
                                                             inoutFailure) == false)
        {
            return false;
        }
    }
    if (WriteCanonical(catalogTree, catalog.Root, outCatalog, inoutFailure) == false)
    {
        return false;
    }
    if (outCatalog.GetSize() > MAX_CATALOG_BYTES)
    {
        return inoutFailure.FailInvalid("Project catalog exceeds 64 MiB (MAX_CATALOG_BYTES)");
    }
    if (IsCancelled(options) == true)
    {
        return inoutFailure.Fail(AssetErrorCode::InstallCancelled, "Scene import cancelled");
    }
    return true;
}

/// commit_import.
[[nodiscard]] bool CommitImportDocuments(std::string_view root,
                                         const Document& level,
                                         const Document& catalog,
                                         const Digest* publishedOrNull,
                                         std::string_view source,
                                         const AssetOptions& options,
                                         Failure& inoutFailure) noexcept
{
    LockScope writer;
    Array<uint8> data;
    String path;
    return writer.Enter(root, LockMode::Exclusive, inoutFailure) == true &&
           ValidateImport(root, level, catalog, publishedOrNull, source, options, data, inoutFailure) == true &&
           ResolveInside(root, CATALOG_PATH, path, inoutFailure) == true &&
           PublishBytes(path.GetView(), GetSpan(data), PublishMode::Replace, options.CancelOrNull, inoutFailure) ==
               true;
}

// ---------------------------------------------------------------------------
// Saved levels and releases.

/// open_level(root, relative).
[[nodiscard]] bool
OpenLevelDocument(std::string_view root, std::string_view relative, Document& outLevel, Failure& inoutFailure) noexcept
{
    LockScope lock;
    String path;
    Document closure;
    Array<uint8> bundle;
    return lock.Enter(root, LockMode::Shared, inoutFailure) == true &&
           ResolveInside(root, relative, path, inoutFailure) == true &&
           LoadDocument(path.GetView(), MAX_METADATA_BYTES, outLevel, inoutFailure) == true &&
           ValidateLevelNode(outLevel.Tree, outLevel.Root, inoutFailure) == true &&
           ComputeClosure(root, outLevel.Tree, outLevel.Root, nullptr, closure, inoutFailure) == true &&
           AssembleBundle(root, outLevel.Tree, outLevel.Root, nullptr, bundle, inoutFailure) == true;
}

[[nodiscard]] bool EncodeSavedLevel(const Document& level, Array<uint8>& outSaved, Failure& inoutFailure) noexcept
{
    if (WriteCanonical(level.Tree, level.Root, outSaved, inoutFailure) == false)
    {
        return false;
    }
    if (outSaved.GetSize() > MAX_METADATA_BYTES)
    {
        return inoutFailure.FailInvalid("Level document byte limit");
    }
    return true;
}

/// save_level(root, relative, level, expected).
[[nodiscard]] bool SaveLevelDocument(std::string_view root,
                                     std::string_view relative,
                                     const Document& level,
                                     const Array<uint8>* expectedOrNull,
                                     Array<uint8>& outSaved,
                                     Failure& inoutFailure) noexcept
{
    String path;
    if (ResolveInside(root, relative, path, inoutFailure) == false)
    {
        return false;
    }
    if (GetSuffix(path.GetView()) != ".lulevel")
    {
        return inoutFailure.FailInvalid("Levels use the .lulevel extension");
    }
    LockScope writer;
    Document closure;
    Array<uint8> bundle;
    if (writer.Enter(root, LockMode::Exclusive, inoutFailure) == false ||
        ComputeClosure(root, level.Tree, level.Root, nullptr, closure, inoutFailure) == false ||
        AssembleBundle(root, level.Tree, level.Root, nullptr, bundle, inoutFailure) == false)
    {
        return false;
    }
    const bool hasPrevious = DoesPathExist(path.GetView());
    Array<uint8> previous;
    if (hasPrevious == true && ReadBytes(path.GetView(), MAX_METADATA_BYTES, previous, inoutFailure) == false)
    {
        return false;
    }
    const bool isExpected = hasPrevious == (expectedOrNull != nullptr) &&
                            (hasPrevious == false || AreBytesEqual(GetSpan(previous), GetSpan(*expectedOrNull)));
    if (isExpected == false)
    {
        return inoutFailure.Fail(AssetErrorCode::Conflict, "Saved level changed on disk");
    }
    if (EncodeSavedLevel(level, outSaved, inoutFailure) == false)
    {
        return false;
    }
    return PublishBytes(path.GetView(), GetSpan(outSaved), PublishMode::Replace, nullptr, inoutFailure);
}

/// Restore the catalog and level after a failed paired replacement.
[[nodiscard]] bool RollBackImport(std::string_view catalogPath,
                                  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                                  std::string_view levelPath,
                                  std::string_view catalogStage,
                                  std::string_view levelStage,
                                  bool hasOldCatalog,
                                  bool isCatalogReplaced,
                                  bool isLevelReplaced) noexcept
{
    String backup;
    if (isLevelReplaced == true && (Concatenate(backup, {levelStage, "/previous-level"}) == false ||
                                    RenamePath(backup.GetView(), levelPath) != Status::Ok))
    {
        return false;
    }
    if (isCatalogReplaced == true)
    {
        if (hasOldCatalog == false)
        {
            if (RemoveFile(catalogPath) != Status::Ok)
            {
                return false;
            }
        }
        else if (Concatenate(backup, {catalogStage, "/previous-catalog"}) == false ||
                 RenamePath(backup.GetView(), catalogPath) != Status::Ok)
        {
            return false;
        }
    }
    return SyncDirectory(GetParent(catalogPath)) == Status::Ok && SyncDirectory(GetParent(levelPath)) == Status::Ok;
}

/// Bytes of a saved level that must not change during import_saved_level.
class LevelGuard final
{
public:
    LevelGuard(std::string_view path, const Array<uint8>& previous, Failure& inoutFailure) noexcept
        : mPath(path), mPrevious(previous), mFailure(inoutFailure)
    {
    }

    [[nodiscard]] bool IsUnchanged(std::string_view message) noexcept
    {
        Array<uint8> current;
        if (ReadBytes(mPath, MAX_METADATA_BYTES, current, mFailure) == false)
        {
            return false;
        }
        return AreBytesEqual(GetSpan(current), GetSpan(mPrevious)) == true
                   ? true
                   : mFailure.Fail(AssetErrorCode::Conflict, message);
    }

private:
    std::string_view mPath;
    const Array<uint8>& mPrevious;
    Failure& mFailure;
};

/// Stage the four files of a paired publication and swap them in, rolling back on failure.
[[nodiscard]] bool PublishPair(std::string_view catalogPath,
                               std::string_view levelPath,
                               const Array<uint8>& catalogData,
                               const Array<uint8>& levelData,
                               const Array<uint8>& previousLevel,
                               LevelGuard& inoutGuard,
                               Failure& inoutFailure) noexcept
{
    const bool hasOldCatalog = DoesPathExist(catalogPath);
    Array<uint8> oldCatalog;
    if (hasOldCatalog == true && ReadBytes(catalogPath, MAX_CATALOG_BYTES, oldCatalog, inoutFailure) == false)
    {
        return false;
    }
    String catalogStage;
    String levelStage;
    Status status = MakeTemporaryDirectory(GetParent(catalogPath), ".scene-import-", catalogStage);
    if (status != Status::Ok)
    {
        return inoutFailure.FailStatus(status, "Staging", GetParent(catalogPath));
    }
    String staged;
    const auto stage = [&](const String& directory, std::string_view name, const Array<uint8>& data) noexcept {
        return Concatenate(staged, {directory.GetView(), "/", name}) == true &&
               PublishBytes(staged.GetView(), GetSpan(data), PublishMode::Replace, nullptr, inoutFailure) == true;
    };
    // Each stage is on its destination filesystem; an unwritable level
    // directory fails before the published catalog is changed.
    status = MakeTemporaryDirectory(GetParent(levelPath), ".scene-import-", levelStage);
    bool isOk = status == Status::Ok ? true : inoutFailure.FailStatus(status, "Staging", GetParent(levelPath));
    isOk = isOk == true && stage(catalogStage, "next-catalog", catalogData) == true &&
           (hasOldCatalog == false || stage(catalogStage, "previous-catalog", oldCatalog) == true) &&
           stage(levelStage, "next-level", levelData) == true &&
           stage(levelStage, "previous-level", previousLevel) == true;
    bool isRetained = false;
    if (isOk == true)
    {
        bool isCatalogReplaced = false;
        bool isLevelReplaced = false;
        String next;
        isOk = inoutGuard.IsUnchanged("Saved level changed before import publication");
        if (isOk == true)
        {
            isCatalogReplaced = Concatenate(next, {catalogStage.GetView(), "/next-catalog"}) == true &&
                                RenamePath(next.GetView(), catalogPath) == Status::Ok;
            isOk =
                isCatalogReplaced == true ? true : inoutFailure.FailStatus(Status::IoError, "Replacing", catalogPath);
        }
        isOk = isOk == true && inoutGuard.IsUnchanged("Saved level changed before import publication") == true;
        if (isOk == true)
        {
            isLevelReplaced = Concatenate(next, {levelStage.GetView(), "/next-level"}) == true &&
                              RenamePath(next.GetView(), levelPath) == Status::Ok;
            isOk = isLevelReplaced == true ? true : inoutFailure.FailStatus(Status::IoError, "Replacing", levelPath);
        }
        if (isOk == true &&
            (SyncDirectory(GetParent(catalogPath)) != Status::Ok || SyncDirectory(GetParent(levelPath)) != Status::Ok))
        {
            isOk = inoutFailure.FailStatus(Status::IoError, "Synchronizing", GetParent(levelPath));
        }
        if (isOk == false && RollBackImport(catalogPath,
                                            levelPath,
                                            catalogStage.GetView(),
                                            levelStage.GetView(),
                                            hasOldCatalog,
                                            isCatalogReplaced,
                                            isLevelReplaced) == false)
        {
            isRetained = true;
            (void)inoutFailure.Replace(AssetErrorCode::RecoveryRequired,
                                       {"Import rollback failed; recovery files retained in ",
                                        catalogStage.GetView(),
                                        " and ",
                                        levelStage.GetView()});
        }
    }
    if (isRetained == false)
    {
        (void)RemoveTree(catalogStage.GetView());
        if (levelStage.IsEmpty() == false)
        {
            (void)RemoveTree(levelStage.GetView());
        }
    }
    return isOk;
}

/// import_saved_level(root, relative, source).
[[nodiscard]] bool ImportSavedLevelDocument(std::string_view root,
                                            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                                            std::string_view relative,
                                            std::string_view source,
                                            const AssetOptions& options,
                                            Array<uint8>& outLevel,
                                            Failure& inoutFailure) noexcept
{
    String path;
    if (ResolveInside(root, relative, path, inoutFailure) == false)
    {
        return false;
    }
    if (GetSuffix(path.GetView()) != ".lulevel")
    {
        return inoutFailure.FailInvalid("Levels use the .lulevel extension");
    }
    Array<uint8> previous;
    Document level;
    LevelGuard guard(path.GetView(), previous, inoutFailure);
    {
        LockScope reader;
        if (reader.Enter(root, LockMode::Shared, inoutFailure) == false ||
            ReadBytes(path.GetView(), MAX_METADATA_BYTES, previous, inoutFailure) == false ||
            OpenLevelDocument(root, relative, level, inoutFailure) == false ||
            guard.IsUnchanged("Saved level changed while reading") == false)
        {
            return false;
        }
    }
    PreparedImport prepared;
    if (PrepareImportDocuments(root, source, level, nullptr, options, prepared, inoutFailure) == false)
    {
        return false;
    }
    // The paired publication itself is not cancellable.
    AssetOptions commitOptions = options;
    commitOptions.CancelOrNull = nullptr;
    LockScope writer;
    Array<uint8> catalogData;
    Array<uint8> levelData;
    String catalogPath;
    const Digest* publishedOrNull = prepared.HasPublishedCatalog == true ? &prepared.PublishedCatalog : nullptr;
    if (writer.Enter(root, LockMode::Exclusive, inoutFailure) == false ||
        ValidateImport(root,
                       prepared.Level,
                       prepared.Catalog,
                       publishedOrNull,
                       source,
                       commitOptions,
                       catalogData,
                       inoutFailure) == false ||
        guard.IsUnchanged("Saved level changed during import") == false ||
        WriteCanonical(prepared.Level.Tree, prepared.Level.Root, levelData, inoutFailure) == false)
    {
        return false;
    }
    if (levelData.GetSize() > MAX_METADATA_BYTES)
    {
        return inoutFailure.FailInvalid("Level document byte limit");
    }
    if (ResolveInside(root, CATALOG_PATH, catalogPath, inoutFailure) == false ||
        PublishPair(catalogPath.GetView(), path.GetView(), catalogData, levelData, previous, guard, inoutFailure) ==
            false)
    {
        return false;
    }
    outLevel = static_cast<Array<uint8>&&>(levelData);
    return true;
}

/// Copy one closure artifact into the release stage.
[[nodiscard]] bool StageRelease(std::string_view stage,
                                std::string_view relative,
                                std::span<const uint8> data,
                                Failure& inoutFailure) noexcept
{
    String path;
    return ResolveInside(stage, relative, path, inoutFailure) == true &&
           PublishBytes(path.GetView(), data, PublishMode::Replace, nullptr, inoutFailure) == true;
}

/// Write the release files below stage.
[[nodiscard]] bool WriteReleaseStage(std::string_view root,
                                     std::string_view stage,
                                     const Document& level,
                                     const Document& closure,
                                     Failure& inoutFailure) noexcept
{
    const JsonTree& resources = closure.Tree;
    for (usize i = 0; i < resources.GetCount(closure.Root); ++i)
    {
        const std::string_view relative =
            resources.GetText(resources.GetMember(resources.GetValue(closure.Root, i), "path"));
        String source;
        Array<uint8> data;
        if (ResolveInside(root, relative, source, inoutFailure) == false ||
            ReadBytes(source.GetView(), MAX_ASSET_BYTES, data, inoutFailure) == false ||
            StageRelease(stage, relative, GetSpan(data), inoutFailure) == false)
        {
            return false;
        }
    }
    JsonTree catalog;
    const JsonIndex catalogRoot = catalog.AddObject();
    catalog.SetMember(catalogRoot, "version", catalog.AddInteger(1));
    catalog.SetMember(catalogRoot, "resources", catalog.CopyFrom(resources, closure.Root));
    Array<uint8> bytes;
    if (WriteCanonical(catalog, catalogRoot, bytes, inoutFailure) == false ||
        StageRelease(stage, CATALOG_PATH, GetSpan(bytes), inoutFailure) == false ||
        StageRelease(stage, LOCK_PATH, {}, inoutFailure) == false ||
        WriteCanonical(level.Tree, level.Root, bytes, inoutFailure) == false ||
        StageRelease(stage, "scenes/main.lulevel", GetSpan(bytes), inoutFailure) == false ||
        AssembleBundle(root, level.Tree, level.Root, nullptr, bytes, inoutFailure) == false ||
        StageRelease(stage, "scene.luscn", GetSpan(bytes), inoutFailure) == false)
    {
        return false;
    }
    Document dump;
    return DumpDocument(stage, level.Tree, level.Root, nullptr, dump, inoutFailure) == true &&
           WriteCanonical(dump.Tree, dump.Root, bytes, inoutFailure) == true &&
           StageRelease(stage, "scene-release.json", GetSpan(bytes), inoutFailure) == true;
}

/// publish(root, level, destination).
[[nodiscard]] bool PublishRelease(std::string_view root,
                                  const Document& level,
                                  std::string_view requestedDestination,
                                  Document& outDump,
                                  Failure& inoutFailure) noexcept
{
    // Strip trailing separators so the staging parent is never the destination itself.
    std::string_view destination = requestedDestination;
    while (destination.size() > 1 && (destination.back() == '/' || destination.back() == '\\'))
    {
        destination.remove_suffix(1);
    }
    LockScope reader;
    if (reader.Enter(root, LockMode::Shared, inoutFailure) == false)
    {
        return false;
    }
    if (DoesPathExist(destination) == true)
    {
        return inoutFailure.Fail(AssetErrorCode::DestinationExists, "Release destination already exists");
    }
    Document closure;
    if (ComputeClosure(root, level.Tree, level.Root, nullptr, closure, inoutFailure) == false)
    {
        return false;
    }
    const std::string_view parent = GetParent(destination);
    Status status = MakeDirectories(parent);
    if (status != Status::Ok)
    {
        return inoutFailure.FailStatus(status, "Creating", parent);
    }
    String temporary;
    String stage;
    status = MakeTemporaryDirectory(parent, ".scene-release-", temporary);
    if (status != Status::Ok)
    {
        return inoutFailure.FailStatus(status, "Staging", parent);
    }
    bool isOk = Concatenate(stage, {temporary.GetView(), "/project"}) == true ? true : inoutFailure.FailOutOfMemory();
    if (isOk == true)
    {
        status = MakeDirectory(stage.GetView());
        isOk = status == Status::Ok ? true : inoutFailure.FailStatus(status, "Creating", stage.GetView());
    }
    isOk = isOk == true && WriteReleaseStage(root, stage.GetView(), level, closure, inoutFailure) == true;
    if (isOk == true)
    {
        status = RenamePath(stage.GetView(), destination);
        isOk = status == Status::Ok ? true : inoutFailure.FailStatus(status, "Renaming", destination);
    }
    (void)RemoveTree(temporary.GetView());
    return isOk == true && DumpDocument(destination, level.Tree, level.Root, nullptr, outDump, inoutFailure) == true;
}

// ---------------------------------------------------------------------------
// Public entry helpers.

[[nodiscard]] bool ParseInput(std::span<const uint8> bytes, Document& outDocument, Failure& inoutFailure) noexcept
{
    return ParseDocument(bytes, AssetErrorCode::InvalidScene, outDocument, inoutFailure);
}

/// Parse an optional candidate catalog; empty bytes select the published catalog.
[[nodiscard]] bool ParseOptionalCatalog(std::span<const uint8> bytes,
                                        Document& outCatalog,
                                        const Document*& outCatalogOrNull,
                                        Failure& inoutFailure) noexcept
{
    outCatalogOrNull = nullptr;
    if (bytes.empty() == true)
    {
        return true;
    }
    if (ParseInput(bytes, outCatalog, inoutFailure) == false)
    {
        return false;
    }
    const JsonTree& tree = outCatalog.Tree;
    if (tree.GetKind(outCatalog.Root) != JsonKind::Object ||
        tree.GetMember(outCatalog.Root, "resources") == NO_JSON_NODE ||
        tree.GetKind(tree.GetMember(outCatalog.Root, "resources")) != JsonKind::Object)
    {
        return inoutFailure.FailInvalid("Unsupported scene catalog");
    }
    outCatalogOrNull = &outCatalog;
    return true;
}

[[nodiscard]] bool
WriteLayout(const Document& document, DumpLayout layout, Array<uint8>& outBytes, Failure& inoutFailure) noexcept
{
    if (layout == DumpLayout::Canonical)
    {
        return WriteCanonical(document.Tree, document.Root, outBytes, inoutFailure);
    }
    outBytes.Clear();
    ByteWriter writer(outBytes);
    JsonStyle style;
    style.ItemSeparator = ", ";
    style.KeySeparator = ": ";
    style.Indent = layout == DumpLayout::Indented ? 2 : 0;
    if (WriteJson(document.Tree, document.Root, style, writer) == false)
    {
        return writer.IsOk() == true ? inoutFailure.FailInvalid("Out of range float values are not JSON compliant")
                                     : inoutFailure.FailOutOfMemory();
    }
    writer.Append('\n');
    return writer.IsOk() == true ? true : inoutFailure.FailOutOfMemory();
}
} // namespace

std::string_view GetAssetErrorCodeName(AssetErrorCode code) noexcept
{
    switch (code)
    {
        case AssetErrorCode::InvalidScene:
            return "InvalidScene";
        case AssetErrorCode::AssetCorrupt:
            return "AssetCorrupt";
        case AssetErrorCode::InstallCancelled:
            return "InstallCancelled";
        case AssetErrorCode::Conflict:
            return "Conflict";
        case AssetErrorCode::Busy:
            return "Busy";
        case AssetErrorCode::MissingTools:
            return "MissingTools";
        case AssetErrorCode::UnsupportedScene:
            return "UnsupportedScene";
        case AssetErrorCode::StorageFailure:
            return "StorageFailure";
        case AssetErrorCode::RecoveryRequired:
            return "RecoveryRequired";
        case AssetErrorCode::DestinationExists:
            return "DestinationExists";
        case AssetErrorCode::OutOfMemory:
            return "OutOfMemory";
    }
    return "InvalidScene";
}

bool CreateLevel(std::string_view name,
                 const AssetOptions& options,
                 foundation::Array<uint8>& outLevel,
                 AssetError& outError) noexcept
{
    Failure failure(outError);
    Uuid identity;
    String identityText;
    if (NextUuid(options, identity, failure) == false)
    {
        return false;
    }
    if (FormatUuid(identity, "", identityText) == false)
    {
        return failure.FailOutOfMemory();
    }
    JsonTree tree;
    const JsonIndex root = tree.AddObject();
    tree.SetMember(root, "version", tree.AddInteger(1));
    tree.SetMember(root, "id", tree.AddString(identityText.GetView()));
    tree.SetMember(root, "name", tree.AddString(name));
    tree.SetMember(root, "profile", tree.AddString(LEVEL_PROFILE));
    tree.SetMember(root, "objects", tree.AddArray());
    const JsonIndex camera = tree.AddObject();
    const int64 defaults[3][3] = {{0, 0, 3}, {0, 0, 0}, {0, 1, 0}};
    const std::string_view fields[3] = {"eye", "target", "up"};
    for (usize field = 0; field < 3; ++field)
    {
        const JsonIndex values = tree.AddArray();
        for (const int64 value : defaults[field])
        {
            tree.Append(values, tree.AddInteger(value));
        }
        tree.SetMember(camera, fields[field], values);
    }
    tree.SetMember(camera, "fov", tree.AddFloat(std::numbers::pi / 3));
    tree.SetMember(root, "camera", camera);
    tree.SetMember(root, "imports", tree.AddArray());
    return WriteCanonical(tree, root, outLevel, failure);
}

bool ValidateLevel(std::span<const uint8> level, AssetError& outError) noexcept
{
    Failure failure(outError);
    Document document;
    return ParseInput(level, document, failure) == true &&
           ValidateLevelNode(document.Tree, document.Root, failure) == true;
}

bool ComposeLevelTransforms(std::span<const uint8> level,
                            foundation::Array<float32>& outTransforms,
                            AssetError& outError) noexcept
{
    Failure failure(outError);
    Document document;
    if (ParseInput(level, document, failure) == false ||
        ValidateLevelNode(document.Tree, document.Root, failure) == false)
    {
        return false;
    }
    const JsonIndex objects = document.Tree.GetMember(document.Root, "objects");
    const usize objectCount = document.Tree.GetCount(objects);
    Array<float32> transforms;
    if (transforms.TryResize(objectCount * format::OBJECT_TRANSFORM_COMPONENTS) == false)
    {
        return failure.FailOutOfMemory();
    }
    // The same composition, range check and narrowing as AssembleClosureBundle's object records.
    for (usize i = 0; i < objectCount; ++i)
    {
        Transform world;
        ComposeWorld(document.Tree, objects, document.Tree.GetItem(objects, i), world, 0);
        for (usize component = 0; component < format::OBJECT_TRANSFORM_COMPONENTS; ++component)
        {
            const PythonNumber& value = world.Values[component];
            if (IsFinitePython(value) == false ||
                IsLessOrEqualPython(GetAbsolute(value), MakeNumber(MAX_WORLD_MAGNITUDE)) == false)
            {
                return failure.FailInvalid("World transform outside float32 range");
            }
            transforms[i * format::OBJECT_TRANSFORM_COMPONENTS + component] = static_cast<float32>(value.ToFloat());
        }
    }
    outTransforms = static_cast<Array<float32>&&>(transforms);
    return true;
}

bool ReadCatalog(std::string_view root, foundation::Array<uint8>& outCatalog, AssetError& outError) noexcept
{
    Failure failure(outError);
    Document catalog;
    return ReadCatalogDocument(root, catalog, failure) == true &&
           WriteCanonical(catalog.Tree, catalog.Root, outCatalog, failure) == true;
}

bool ReadStoredImportOptions(std::string_view root,
                             std::string_view source,
                             const AssetOptions& options,
                             StoredImportOptions& outStored,
                             AssetError& outError) noexcept
{
    Failure failure(outError);
    // Hold the shared lock across the catalog and manifest reads so a writer cannot replace them between.
    LockScope reader;
    Document catalog;
    String origin;
    std::string_view identity;
    JsonIndex record = NO_JSON_NODE;
    if (reader.Enter(root, LockMode::Shared, failure) == false ||
        ReadCatalogDocument(root, catalog, failure) == false ||
        ResolveOrigin(source, options, origin, failure) == false ||
        FindPreviousSceneRecord(root, catalog, origin.GetView(), identity, record, failure) == false)
    {
        return false;
    }
    StoredImportOptions stored;
    if (record == NO_JSON_NODE)
    {
        outStored = std::move(stored);
        return true;
    }
    RecordedImportOptions recorded;
    if (FindRecordedImportOptions(catalog.Tree, record, recorded, failure) == false)
    {
        return false;
    }
    const JsonIndex environment = catalog.Tree.GetMember(recorded.Options, ENVIRONMENT_OPTION_KEY);
    stored.State = recorded.Options != NO_JSON_NODE || recorded.IsFrozenProfile == true
                       ? StoredImportOptionsState::Recorded
                       : StoredImportOptionsState::NotRecorded;
    if (stored.ImportId.TryAssign(identity) != foundation::StringStatus::Ok ||
        (environment != NO_JSON_NODE &&
         stored.EnvironmentFile.TryAssign(catalog.Tree.GetText(environment)) != foundation::StringStatus::Ok))
    {
        return failure.FailOutOfMemory();
    }
    const JsonIndex separateSun = catalog.Tree.GetMember(recorded.Options, SEPARATE_SUN_OPTION_KEY);
    stored.ShouldSeparateSun = separateSun != NO_JSON_NODE && catalog.Tree.GetNode(separateSun).IsTrue == true;
    if (stored.EnvironmentFile.IsEmpty() == false)
    {
        // A missing, escaping or unresolvable image all mean the stored choice cannot be reused.
        AssetError ignored;
        Failure probe(ignored);
        String resolved;
        stored.IsEnvironmentFound =
            ResolveSourceInput(source, stored.EnvironmentFile.GetView(), resolved, probe) == true &&
            DoesPathExist(resolved.GetView()) == true;
    }
    outStored = std::move(stored);
    return true;
}

bool PrepareImport(std::string_view root,
                   std::string_view source,
                   std::span<const uint8> level,
                   const AssetOptions& options,
                   ImportCandidate& outCandidate,
                   AssetError& outError) noexcept
{
    Failure failure(outError);
    Document document;
    PreparedImport prepared;
    if (ParseInput(level, document, failure) == false ||
        PrepareImportDocuments(root, source, document, nullptr, options, prepared, failure) == false ||
        WriteCanonical(prepared.Level.Tree, prepared.Level.Root, outCandidate.Level, failure) == false ||
        WriteCanonical(prepared.Catalog.Tree, prepared.Catalog.Root, outCandidate.Catalog, failure) == false)
    {
        return false;
    }
    outCandidate.HasPublishedCatalog = prepared.HasPublishedCatalog;
    outCandidate.PublishedCatalog = prepared.PublishedCatalog;
    return true;
}

bool CommitImport(std::string_view root,
                  std::span<const uint8> level,
                  std::span<const uint8> catalog,
                  const Digest* publishedOrNull,
                  std::string_view source,
                  const AssetOptions& options,
                  AssetError& outError) noexcept
{
    Failure failure(outError);
    Document levelDocument;
    Document catalogDocument;
    const Document* catalogOrNull = nullptr;
    if (catalog.empty() == true)
    {
        return failure.FailInvalid("Unsupported scene catalog");
    }
    return ParseInput(level, levelDocument, failure) == true &&
           ParseOptionalCatalog(catalog, catalogDocument, catalogOrNull, failure) == true &&
           CommitImportDocuments(root, levelDocument, catalogDocument, publishedOrNull, source, options, failure) ==
               true;
}

bool ImportScene(std::string_view root,
                 std::string_view source,
                 std::span<const uint8> level,
                 const AssetOptions& options,
                 foundation::Array<uint8>& outLevel,
                 AssetError& outError) noexcept
{
    Failure failure(outError);
    Document document;
    PreparedImport prepared;
    const Digest* publishedOrNull = nullptr;
    if (ParseInput(level, document, failure) == false ||
        PrepareImportDocuments(root, source, document, nullptr, options, prepared, failure) == false)
    {
        return false;
    }
    publishedOrNull = prepared.HasPublishedCatalog == true ? &prepared.PublishedCatalog : nullptr;
    return CommitImportDocuments(root, prepared.Level, prepared.Catalog, publishedOrNull, source, options, failure) ==
               true &&
           WriteCanonical(prepared.Level.Tree, prepared.Level.Root, outLevel, failure) == true;
}

bool ImportSavedLevel(std::string_view root,
                      std::string_view relative,
                      std::string_view source,
                      const AssetOptions& options,
                      foundation::Array<uint8>& outLevel,
                      AssetError& outError) noexcept
{
    Failure failure(outError);
    return ImportSavedLevelDocument(root, relative, source, options, outLevel, failure);
}

bool SaveLevel(std::string_view root,
               std::string_view relative,
               std::span<const uint8> level,
               const foundation::Array<uint8>* expectedOrNull,
               foundation::Array<uint8>& outSaved,
               AssetError& outError) noexcept
{
    Failure failure(outError);
    Document document;
    return ParseInput(level, document, failure) == true &&
           SaveLevelDocument(root, relative, document, expectedOrNull, outSaved, failure) == true;
}

bool OpenLevel(std::string_view root,
               std::string_view relative,
               foundation::Array<uint8>& outLevel,
               AssetError& outError) noexcept
{
    Failure failure(outError);
    Document document;
    return OpenLevelDocument(root, relative, document, failure) == true &&
           WriteCanonical(document.Tree, document.Root, outLevel, failure) == true;
}

bool AssembleLevel(std::string_view root,
                   std::span<const uint8> level,
                   std::span<const uint8> catalog,
                   foundation::Array<uint8>& outBundle,
                   AssetError& outError) noexcept
{
    Failure failure(outError);
    Document document;
    Document catalogDocument;
    const Document* catalogOrNull = nullptr;
    return ParseInput(level, document, failure) == true &&
           ParseOptionalCatalog(catalog, catalogDocument, catalogOrNull, failure) == true &&
           AssembleBundle(root, document.Tree, document.Root, catalogOrNull, outBundle, failure) == true;
}

bool DumpLevel(std::string_view root,
               std::span<const uint8> level,
               std::span<const uint8> catalog,
               DumpLayout layout,
               foundation::Array<uint8>& outDump,
               AssetError& outError) noexcept
{
    Failure failure(outError);
    Document document;
    Document catalogDocument;
    Document dump;
    const Document* catalogOrNull = nullptr;
    return ParseInput(level, document, failure) == true &&
           ParseOptionalCatalog(catalog, catalogDocument, catalogOrNull, failure) == true &&
           DumpDocument(root, document.Tree, document.Root, catalogOrNull, dump, failure) == true &&
           WriteLayout(dump, layout, outDump, failure) == true;
}

bool PublishLevel(std::string_view root,
                  std::span<const uint8> level,
                  std::string_view destination,
                  DumpLayout layout,
                  foundation::Array<uint8>& outDump,
                  AssetError& outError) noexcept
{
    Failure failure(outError);
    Document document;
    Document dump;
    return ParseInput(level, document, failure) == true &&
           PublishRelease(root, document, destination, dump, failure) == true &&
           WriteLayout(dump, layout, outDump, failure) == true;
}

bool WriteFileAtomically(std::string_view path, std::span<const uint8> data, AssetError& outError) noexcept
{
    Failure failure(outError);
    return PublishBytes(path, data, PublishMode::Replace, nullptr, failure);
}
namespace
{
void ReportStage(const EditorSceneRequest& request, std::string_view stage) noexcept
{
    const EditorSceneProgress* progressOrNull = request.ProgressOrNull;
    if (progressOrNull != nullptr && progressOrNull->Report != nullptr)
    {
        progressOrNull->Report(progressOrNull->ContextOrNull, stage);
    }
}

[[nodiscard]] bool ParseHexDigest(std::string_view text, Digest& outDigest) noexcept
{
    if (text.size() != HEX_DIGEST_BYTES)
    {
        return false;
    }
    for (usize i = 0; i < sizeof(outDigest.Data); ++i)
    {
        uint8 value = 0;
        for (usize half = 0; half < 2; ++half)
        {
            const char item = text[i * 2 + half];
            uint8 nibble = 0;
            if (item >= '0' && item <= '9')
            {
                nibble = static_cast<uint8>(item - '0');
            }
            else if (item >= 'a' && item <= 'f')
            {
                nibble = static_cast<uint8>(item - 'a' + 10);
            }
            else
            {
                return false;
            }
            value = static_cast<uint8>((value << 4) | nibble);
        }
        outDigest.Data[i] = value;
    }
    return true;
}

[[nodiscard]] bool VerifyPlayableImport(std::string_view projectRoot,
                                        const Document& manifest,
                                        std::string_view importId,
                                        const AssetOptions& options,
                                        Failure& inoutFailure) noexcept
{
    const JsonIndex originNode = manifest.Tree.GetMember(manifest.Root, "source_origin");
    std::string_view origin = originNode == NO_JSON_NODE ? std::string_view{} : manifest.Tree.GetText(originNode);
    const JsonIndex inputs = manifest.Tree.GetMember(manifest.Root, "inputs");
    if (origin.empty() == true || inputs == NO_JSON_NODE || manifest.Tree.GetKind(inputs) != JsonKind::Object ||
        manifest.Tree.GetCount(inputs) == 0)
    {
        return inoutFailure.Fail(AssetErrorCode::InvalidScene,
                                 {"Reimport ", importId, " from its local source to record the input identities."});
    }
    String projectOrigin;
    if (GetRootLength(origin) == 0)
    {
        if (ResolveInside(projectRoot, origin, projectOrigin, inoutFailure) == false)
        {
            inoutFailure.Replace(AssetErrorCode::Conflict,
                                 {"Restore or reimport ", importId, " from a source inside the project: ", origin});
            return false;
        }
        origin = projectOrigin.GetView();
    }
    if (DoesPathExist(origin) == false)
    {
        return inoutFailure.Fail(AssetErrorCode::Conflict, {"Restore or reimport ", importId, " from ", origin});
    }
    String directory;
    const std::string_view source =
        ResolveDirectory(origin, directory) == Status::Ok ? directory.GetView() : GetParent(origin);
    for (usize index = 0; index < manifest.Tree.GetCount(inputs); ++index)
    {
        if (IsCancelled(options) == true)
        {
            return inoutFailure.Fail(AssetErrorCode::InstallCancelled, "World preparation cancelled");
        }
        String inputPath;
        HexDigest digest;
        const std::string_view name = manifest.Tree.GetKey(inputs, index);
        if (ResolveSourceInput(source, name, inputPath, inoutFailure) == false)
        {
            return false;
        }
        if (HashSourceInput(inputPath.GetView(), digest, inoutFailure) == false ||
            manifest.Tree.IsString(manifest.Tree.GetValue(inputs, index), digest.View()) == false)
        {
            inoutFailure.Replace(AssetErrorCode::Conflict,
                                 {"Restore or reimport the missing or changed source ", name, " for ", importId});
            return false;
        }
    }
    return true;
}

/// Sorted, de-duplicated manifest approximations of every imported scene.
[[nodiscard]] bool CollectWarnings(std::string_view root,
                                   const Document& level,
                                   const Document& catalog,
                                   const EditorSceneRequest& request,
                                   const AssetOptions& options,
                                   JsonTree& inoutTree,
                                   JsonIndex& outWarnings,
                                   Failure& inoutFailure) noexcept
{
    Array<String> texts;
    const JsonIndex resources = catalog.Tree.GetMember(catalog.Root, "resources");
    const JsonIndex imports = level.Tree.GetMember(level.Root, "imports");
    for (usize i = 0; i < level.Tree.GetCount(imports); ++i)
    {
        const JsonIndex record = catalog.Tree.GetMember(resources, level.Tree.GetText(level.Tree.GetItem(imports, i)));
        const JsonIndex path = record == NO_JSON_NODE ? NO_JSON_NODE : catalog.Tree.GetMember(record, "path");
        if (path == NO_JSON_NODE || catalog.Tree.GetKind(path) != JsonKind::String)
        {
            return inoutFailure.FailInvalid("Missing imported scene record");
        }
        String native;
        Document manifest;
        if (ResolveInside(root, catalog.Tree.GetText(path), native, inoutFailure) == false ||
            LoadDocument(native.GetView(), MAX_METADATA_BYTES, manifest, inoutFailure) == false)
        {
            return false;
        }
        if (request.ShouldVerifySourceInputs == true &&
            VerifyPlayableImport(root,
                                 manifest,
                                 level.Tree.GetText(level.Tree.GetItem(imports, i)),
                                 options,
                                 inoutFailure) == false)
        {
            return false;
        }
        const JsonIndex approximations = manifest.Tree.GetKind(manifest.Root) == JsonKind::Object
                                             ? manifest.Tree.GetMember(manifest.Root, "approximations")
                                             : NO_JSON_NODE;
        if (approximations == NO_JSON_NODE)
        {
            continue;
        }
        if (manifest.Tree.GetKind(approximations) != JsonKind::Array)
        {
            return inoutFailure.FailInvalid("Unsupported scene manifest approximations");
        }
        for (usize item = 0; item < manifest.Tree.GetCount(approximations); ++item)
        {
            const JsonIndex warning = manifest.Tree.GetItem(approximations, item);
            if (manifest.Tree.GetKind(warning) != JsonKind::String)
            {
                return inoutFailure.FailInvalid("Unsupported scene manifest approximations");
            }
            String text;
            if (text.TryAppend(manifest.Tree.GetText(warning)) != foundation::StringStatus::Ok ||
                texts.TryAdd(std::move(text)) == false)
            {
                return inoutFailure.FailOutOfMemory();
            }
        }
    }
    // sorted(set(...)): byte order of UTF-8 equals code point order.
    for (usize i = 1; i < texts.GetSize(); ++i)
    {
        for (usize j = i; j > 0 && texts[j].GetView() < texts[j - 1].GetView(); --j)
        {
            String swap = std::move(texts[j]);
            texts[j] = std::move(texts[j - 1]);
            texts[j - 1] = std::move(swap);
        }
    }
    outWarnings = inoutTree.AddArray();
    for (usize i = 0; i < texts.GetSize(); ++i)
    {
        if (i == 0 || texts[i].GetView() != texts[i - 1].GetView())
        {
            inoutTree.Append(outWarnings, inoutTree.AddString(texts[i].GetView()));
        }
    }
    return inoutTree.IsOk() == true ? true : inoutFailure.FailOutOfMemory();
}

[[nodiscard]] bool ReadDiskDigest(std::string_view root,
                                  std::string_view relative,
                                  bool& outDoesExist,
                                  Array<uint8>& outBytes,
                                  Failure& inoutFailure) noexcept
{
    String path;
    if (ResolveInside(root, relative, path, inoutFailure) == false)
    {
        return false;
    }
    outDoesExist = DoesPathExist(path.GetView());
    outBytes.Clear();
    return outDoesExist == false || ReadBytes(path.GetView(), MAX_METADATA_BYTES, outBytes, inoutFailure) == true;
}

/// The request's hidden objects; outHidden stays empty when it has none.
[[nodiscard]] bool
ReadRequestHiddenObjects(const EditorSceneRequest& request, Document& outHidden, Failure& inoutFailure) noexcept
{
    return request.HiddenObjects.IsEmpty() == true ||
           ReadHiddenObjects(request.HiddenObjects, outHidden, inoutFailure) == true;
}

/// Add the plan a glTF import would follow to a preview response.
[[nodiscard]] bool AddPreviewPlan(const SourceEntities& entities,
                                  const Array<ImportedObject>& objects,
                                  bool hasNamespace,
                                  const Uuid& space,
                                  JsonTree& inoutTree,
                                  JsonIndex response,
                                  Failure& inoutFailure) noexcept
{
    // A first import has no namespace yet; nothing in the level can match the empty one.
    String importId;
    Array<SourceResources> resources;
    if (FormatUuid(space, "scene/", importId) == false || resources.TryResize(objects.GetSize()) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    for (usize i = 0; hasNamespace == true && i < objects.GetSize(); ++i)
    {
        const ImportedObject& object = objects[i];
        if (MakeSourceMeshId(space, object.Key.GetView(), resources[i].Mesh) == false ||
            MakeSourceMaterialId(space,
                                 object.MaterialName.GetView(),
                                 object.MaterialIdentity,
                                 object.EmitterIdentity,
                                 resources[i].Material) == false)
        {
            return inoutFailure.FailOutOfMemory();
        }
    }
    Array<SourcePlanEntry> entries;
    JsonIndex plan = NO_JSON_NODE;
    if (PlanSourceEntities(entities, importId.GetView(), objects, resources, entries, inoutFailure) == false ||
        WriteSourcePlan(entities, importId.GetView(), objects, resources, entries, {}, inoutTree, plan, inoutFailure) ==
            false)
    {
        return false;
    }
    inoutTree.SetMember(response, IMPORT_PLAN_KEY, plan);
    return true;
}

/// PreviewImport: cook as a dry run and describe the result without touching the project.
[[nodiscard]] bool PreviewImportDocuments(const EditorSceneRequest& request,
                                          const AssetOptions& options,
                                          EditorSceneResult& outResult,
                                          Failure& inoutFailure) noexcept
{
    ReportStage(request, "preview");
    // Matching needs the project's catalog and a level; without them the import would add every object.
    const bool canMatch = request.Root.empty() == false && request.Level.empty() == false;
    Document level;
    Document hidden;
    if (canMatch == true && (ParseInput(request.Level, level, inoutFailure) == false ||
                             ValidateLevelNode(level.Tree, level.Root, inoutFailure) == false ||
                             ReadRequestHiddenObjects(request, hidden, inoutFailure) == false))
    {
        return false;
    }
    if (canMatch == false)
    {
        level.Root = level.Tree.AddObject();
        level.Tree.SetMember(level.Root, "objects", level.Tree.AddArray());
    }
    const SourceEntities entities{ .Level = level, .HiddenOrNull = hidden.Root == NO_JSON_NODE ? nullptr : &hidden };
    Array<std::string_view> separateNodeKeys;
    bool hasNamespace = false;
    Uuid space;
    RoutedCook routed;
    if ((canMatch == true && FindSourceNamespace(request.Root,
                                                 request.Source,
                                                 entities,
                                                 options,
                                                 hasNamespace,
                                                 space,
                                                 separateNodeKeys,
                                                 inoutFailure) == false) ||
        CookRoutedSource(request.Source, options, true, separateNodeKeys, routed, inoutFailure) == false)
    {
        return false;
    }
    // The reference profile has no dry run; its manifest is its report.
    const Array<uint8>& reportBytes = routed.Report.IsEmpty() == true ? routed.Cooked.Manifest : routed.Report;
    Document report;
    Document manifest;
    HexDigest sourceDigest;
    if (ParseDocument(GetSpan(reportBytes), AssetErrorCode::UnsupportedScene, report, inoutFailure) == false ||
        ParseDocument(GetSpan(routed.Cooked.Manifest), AssetErrorCode::UnsupportedScene, manifest, inoutFailure) ==
            false ||
        ComputeSourceDigest(manifest.Tree, manifest.Root, sourceDigest, inoutFailure) == false)
    {
        return false;
    }
    JsonTree tree;
    const JsonIndex response = tree.AddObject();
    tree.SetMember(response, "schema", tree.AddInteger(1));
    tree.SetMember(response, "ok", tree.AddBoolean(true));
    tree.SetMember(response, "profile", tree.AddString(routed.Profile));
    tree.SetMember(response, "report", tree.CopyFrom(report.Tree, report.Root));
    tree.SetMember(response, "source_digest", tree.AddString(sourceDigest.View()));
    if (routed.Profile != IMPORTER_NAME)
    {
        tree.SetMember(response, IMPORT_OPTIONS_KEY, AddImportOptions(tree, options));
    }
    if (routed.ReferenceRejection.IsEmpty() == false)
    {
        tree.SetMember(response, "reference_rejection", tree.AddString(routed.ReferenceRejection.GetView()));
    }
    if (routed.Objects.IsEmpty() == false &&
        AddPreviewPlan(entities, routed.Objects, hasNamespace, space, tree, response, inoutFailure) == false)
    {
        return false;
    }
    if (tree.IsOk() == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    ReportStage(request, "done");
    outResult.Scene.Clear();
    outResult.Catalog.Clear();
    return WriteCanonical(tree, response, outResult.Response, inoutFailure);
}

/// Stored best-effort import reports of the level's imported scenes, keyed by
/// import id; NO_JSON_NODE when none of them carries one (reference imports).
/// outSources maps every import id to its source origin, importer and recorded
/// import options (null when the import predates them), for reimport.
[[nodiscard]] bool CollectImportReports(std::string_view root,
                                        const Document& level,
                                        const Document& catalog,
                                        JsonTree& inoutTree,
                                        JsonIndex& outReports,
                                        JsonIndex& outSources,
                                        Failure& inoutFailure) noexcept
{
    outReports = NO_JSON_NODE;
    outSources = NO_JSON_NODE;
    const JsonIndex resources = catalog.Tree.GetMember(catalog.Root, "resources");
    const JsonIndex imports = level.Tree.GetMember(level.Root, "imports");
    for (usize i = 0; i < level.Tree.GetCount(imports); ++i)
    {
        const std::string_view identity = level.Tree.GetText(level.Tree.GetItem(imports, i));
        const JsonIndex record = catalog.Tree.GetMember(resources, identity);
        const JsonIndex path = record == NO_JSON_NODE ? NO_JSON_NODE : catalog.Tree.GetMember(record, "path");
        if (path == NO_JSON_NODE || catalog.Tree.GetKind(path) != JsonKind::String)
        {
            return inoutFailure.FailInvalid("Missing imported scene record");
        }
        String native;
        Document manifest;
        if (ResolveInside(root, catalog.Tree.GetText(path), native, inoutFailure) == false ||
            LoadDocument(native.GetView(), MAX_METADATA_BYTES, manifest, inoutFailure) == false)
        {
            return false;
        }
        RecordedImportOptions recorded;
        if (FindRecordedImportOptions(catalog.Tree, record, recorded, inoutFailure) == false)
        {
            return false;
        }
        // The frozen profile takes no options; leaving it out keeps the recorded reference responses.
        if (recorded.IsFrozenProfile == true)
        {
            continue;
        }
        if (outSources == NO_JSON_NODE)
        {
            outSources = inoutTree.AddObject();
        }
        const JsonIndex source = inoutTree.AddObject();
        const JsonIndex origin = manifest.Tree.GetMember(manifest.Root, "source_origin");
        const JsonIndex importer = catalog.Tree.GetMember(catalog.Tree.GetMember(record, "build"), "importer");
        inoutTree.SetMember(source,
                            "source_origin",
                            origin == NO_JSON_NODE ? inoutTree.AddNull() : inoutTree.CopyFrom(manifest.Tree, origin));
        inoutTree.SetMember(source,
                            "importer",
                            importer == NO_JSON_NODE ? inoutTree.AddNull()
                                                     : inoutTree.CopyFrom(catalog.Tree, importer));
        inoutTree.SetMember(source,
                            IMPORT_OPTIONS_KEY,
                            recorded.Options != NO_JSON_NODE ? inoutTree.CopyFrom(catalog.Tree, recorded.Options)
                                                             : inoutTree.AddNull());
        inoutTree.SetMember(outSources, identity, source);
        const JsonIndex report = manifest.Tree.GetKind(manifest.Root) == JsonKind::Object
                                     ? manifest.Tree.GetMember(manifest.Root, "import_report")
                                     : NO_JSON_NODE;
        if (report == NO_JSON_NODE)
        {
            continue;
        }
        if (outReports == NO_JSON_NODE)
        {
            outReports = inoutTree.AddObject();
        }
        inoutTree.SetMember(outReports, identity, inoutTree.CopyFrom(manifest.Tree, report));
    }
    return inoutTree.IsOk() == true ? true : inoutFailure.FailOutOfMemory();
}

/// @param importPlan Plan of a glTF Import, or an empty document.
// Prepare even the fallible response encoding before a writer can replace either file.
// The caller keeps the same project lock through validation, publication and readback.
[[nodiscard]] bool PrepareEditorResponse(const EditorSceneRequest& request,
                                         const AssetOptions& options,
                                         const Document& level,
                                         const Document& catalog,
                                         const Digest* expectedCatalogOrNull,
                                         const Document& importPlan,
                                         const Array<uint8>& disk,
                                         const SceneImportCacheReport* cacheReportOrNull,
                                         EditorSceneResult& outResult,
                                         Failure& inoutFailure) noexcept
{
    const std::string_view root = request.Root;
    const EditorSceneOperation operation = request.Operation;
    const bool isCommit = operation == EditorSceneOperation::CommitImport;
    Document closure;
    if (ComputeClosure(root, level.Tree, level.Root, &catalog, closure, inoutFailure) == false ||
        (isCommit == false &&
         AssembleClosureBundle(root, level.Tree, level.Root, closure, outResult.Scene, inoutFailure) == false))
    {
        return false;
    }
    JsonTree tree;
    const JsonIndex response = tree.AddObject();
    tree.SetMember(response, "schema", tree.AddInteger(1));
    tree.SetMember(response, "ok", tree.AddBoolean(true));
    tree.SetMember(response, "level", tree.CopyFrom(level.Tree, level.Root));
    tree.SetMember(response, "committed", tree.AddBoolean(isCommit));
    const JsonIndex artifacts = tree.AddObject();
    PythonSum total;
    for (usize i = 0; i < closure.Tree.GetCount(closure.Root); ++i)
    {
        const JsonIndex record = closure.Tree.GetValue(closure.Root, i);
        tree.SetMember(artifacts,
                       closure.Tree.GetKey(closure.Root, i),
                       tree.CopyFrom(closure.Tree, closure.Tree.GetMember(record, "key")));
        total.Add(GetNumberMember(closure.Tree, record, "bytes"));
    }
    tree.SetMember(response, "artifacts", artifacts);
    if (expectedCatalogOrNull != nullptr)
    {
        HexDigest text;
        FormatHexDigest(*expectedCatalogOrNull, text);
        tree.SetMember(response, "catalog_expected", tree.AddString(text.View()));
    }
    else
    {
        tree.SetMember(response, "catalog_expected", tree.AddNull());
    }
    tree.SetMember(response, "resident_bytes", AddPythonNumber(tree, total.GetResult()));
    JsonIndex warnings = NO_JSON_NODE;
    if (CollectWarnings(root, level, catalog, request, options, tree, warnings, inoutFailure) == false)
    {
        return false;
    }
    tree.SetMember(response, "warnings", warnings);
    JsonIndex importReports = NO_JSON_NODE;
    JsonIndex importSources = NO_JSON_NODE;
    if (CollectImportReports(root, level, catalog, tree, importReports, importSources, inoutFailure) == false)
    {
        return false;
    }
    if (importReports != NO_JSON_NODE)
    {
        tree.SetMember(response, "import_reports", importReports);
    }
    if (importSources != NO_JSON_NODE)
    {
        tree.SetMember(response, "import_sources", importSources);
    }
    if (importPlan.Root != NO_JSON_NODE)
    {
        tree.SetMember(response, IMPORT_PLAN_KEY, tree.CopyFrom(importPlan.Tree, importPlan.Root));
    }
    // Keep the frozen reference profile's Phase 0 golden response byte-identical.
    if (operation == EditorSceneOperation::Import && cacheReportOrNull != nullptr &&
        cacheReportOrNull->Outcome != SceneImportCacheOutcome::Disabled &&
        options.ShouldPreserveReferenceMaterials == true &&
        AddSceneImportCacheReportJson(tree, response, "import_cache", *cacheReportOrNull) == false)
    {
        return inoutFailure.FailOutOfMemory();
    }
    if (operation == EditorSceneOperation::Open)
    {
        bool doesExist = false;
        Array<uint8> now;
        if (ReadDiskDigest(root, request.Path, doesExist, now, inoutFailure) == false)
        {
            return false;
        }
        if (doesExist == false || AreBytesEqual(GetSpan(now), GetSpan(disk)) == false)
        {
            return inoutFailure.Fail(AssetErrorCode::Conflict, "Saved level changed while preparing the response");
        }
    }
    if (operation == EditorSceneOperation::Open || operation == EditorSceneOperation::Save)
    {
        HexDigest digest;
        ComputeHexDigest(GetSpan(disk), digest);
        tree.SetMember(response, "disk", tree.AddString(digest.View()));
    }
    return WriteCanonical(tree, response, outResult.Response, inoutFailure);
}

[[nodiscard]] bool CheckEditorPublication(const EditorSceneRequest& request,
                                          EditorSceneReceipt& inoutReceipt,
                                          Failure& inoutFailure) noexcept
{
    const bool isSave = request.Operation == EditorSceneOperation::Save;
    if (inoutReceipt.Publication == EditorScenePublication::None ||
        (isSave == false && request.Operation != EditorSceneOperation::CommitImport))
    {
        return inoutFailure.FailInvalid("Expected a published Save or CommitImport revision");
    }
    const std::string_view relative = isSave == true ? request.Path : CATALOG_PATH;
    LockScope reader;
    String path;
    if (inoutReceipt.Publication != EditorScenePublication::SyncPending)
    {
        inoutReceipt.Publication = EditorScenePublication::Unverified;
    }
    if (reader.Enter(request.Root, LockMode::Shared, inoutFailure) == false ||
        ResolveInside(request.Root, relative, path, inoutFailure) == false)
    {
        return inoutFailure.Replace(
            AssetErrorCode::RecoveryRequired,
            {"Published ", relative, " but cannot lock or resolve it. Restore access and verify before retrying."});
    }
    if (inoutReceipt.Publication == EditorScenePublication::SyncPending)
    {
        if (SyncDirectory(GetParent(path.GetView())) != Status::Ok)
        {
            return inoutFailure.Fail(
                AssetErrorCode::RecoveryRequired,
                {"Replaced ", relative, " but directory sync failed. Check storage and verify again."});
        }
        inoutReceipt.Publication = EditorScenePublication::Unverified;
    }
    Array<uint8> bytes;
    if (ReadBytes(path.GetView(), isSave == true ? MAX_METADATA_BYTES : MAX_CATALOG_BYTES, bytes, inoutFailure) ==
        false)
    {
        return inoutFailure.Replace(
            AssetErrorCode::RecoveryRequired,
            {"Published ", relative, " but readback failed. Restore access and reopen before retrying."});
    }
    if (Hash(GetSpan(bytes)) != inoutReceipt.Revision)
    {
        return inoutFailure.Fail(
            AssetErrorCode::RecoveryRequired,
            {"Published ", relative, " but its contents changed. Compare the draft with disk before retrying."});
    }
    inoutReceipt.Publication = EditorScenePublication::Verified;
    return true;
}

[[nodiscard]] bool OperateEditorSceneDocuments(const EditorSceneRequest& request,
                                               const AssetOptions& options,
                                               EditorSceneResult& outResult,
                                               EditorSceneReceipt& outReceipt,
                                               Failure& inoutFailure) noexcept
{
    const std::string_view root = request.Root;
    const EditorSceneOperation operation = request.Operation;
    if (operation == EditorSceneOperation::PreviewImport)
    {
        return PreviewImportDocuments(request, options, outResult, inoutFailure);
    }
    Document level;
    Document current;
    Document importPlan;
    SceneImportCacheReport cacheReport;
    const Document* currentOrNull = nullptr;
    const bool isCommit = operation == EditorSceneOperation::CommitImport;
    const bool isSave = operation == EditorSceneOperation::Save;
    Digest published;
    bool hasExpectedCatalog = false;
    Digest expectedCatalog;
    Array<uint8> disk;
    ReportStage(request, "validate");
    if (operation == EditorSceneOperation::Open)
    {
        bool doesExist = false;
        if (ReadDiskDigest(root, request.Path, doesExist, disk, inoutFailure) == false)
        {
            return false;
        }
        if (doesExist == false)
        {
            return inoutFailure.Fail(AssetErrorCode::AssetCorrupt, "No such file or directory");
        }
        if (OpenLevelDocument(root, request.Path, level, inoutFailure) == false)
        {
            return false;
        }
    }
    else
    {
        if (ParseInput(request.Level, level, inoutFailure) == false ||
            ValidateLevelNode(level.Tree, level.Root, inoutFailure) == false)
        {
            return false;
        }
        if (operation == EditorSceneOperation::Import)
        {
            ReportStage(request, "import");
            PreparedImport prepared;
            Document hidden;
            if (ReadRequestHiddenObjects(request, hidden, inoutFailure) == false ||
                PrepareImportDocuments(root,
                                       request.Source,
                                       level,
                                       hidden.Root == NO_JSON_NODE ? nullptr : &hidden,
                                       options,
                                       prepared,
                                       inoutFailure) == false ||
                WriteCanonical(prepared.Catalog.Tree, prepared.Catalog.Root, outResult.Catalog, inoutFailure) == false)
            {
                return false;
            }
            level = std::move(prepared.Level);
            current = std::move(prepared.Catalog);
            importPlan = std::move(prepared.Plan);
            cacheReport = prepared.CacheReport;
            currentOrNull = &current;
            hasExpectedCatalog = prepared.HasPublishedCatalog;
            expectedCatalog = prepared.PublishedCatalog;
        }
        else if (isCommit == true)
        {
            ReportStage(request, "commit");
            if (request.HasExpected == true && ParseHexDigest(request.Expected, published) == false)
            {
                return inoutFailure.FailInvalid("Unsupported editor scene protocol");
            }
            if (request.Catalog.empty() == true ||
                ParseOptionalCatalog(request.Catalog, current, currentOrNull, inoutFailure) == false)
            {
                return request.Catalog.empty() == true ? inoutFailure.FailInvalid("Unsupported scene catalog") : false;
            }
        }
        else if (isSave == true)
        {
            ReportStage(request, "save");
            if (EncodeSavedLevel(level, disk, inoutFailure) == false)
            {
                return false;
            }
        }
    }
    if (IsCancelled(options) == true)
    {
        return inoutFailure.Fail(AssetErrorCode::InstallCancelled, "Scene operation cancelled");
    }
    const bool isWriter = isSave == true || isCommit == true;
    if (isCommit == false)
    {
        ReportStage(request, "assemble");
    }
    LockScope lock;
    if (lock.Enter(root, isWriter == true ? LockMode::Exclusive : LockMode::Shared, inoutFailure) == false)
    {
        return false;
    }
    if (currentOrNull == nullptr)
    {
        if (ReadCatalogDocument(root, current, inoutFailure) == false)
        {
            return false;
        }
        currentOrNull = &current;
    }
    if (PrepareEditorResponse(request,
                              options,
                              level,
                              *currentOrNull,
                              hasExpectedCatalog == true ? &expectedCatalog : nullptr,
                              importPlan,
                              disk,
                              operation == EditorSceneOperation::Import ? &cacheReport : nullptr,
                              outResult,
                              inoutFailure) == false)
    {
        return false;
    }
    if (isWriter == true)
    {
        String path;
        if (ResolveInside(root, isSave == true ? request.Path : CATALOG_PATH, path, inoutFailure) == false)
        {
            return false;
        }
        if (isSave == true)
        {
            if (GetSuffix(path.GetView()) != ".lulevel")
            {
                return inoutFailure.FailInvalid("Levels use the .lulevel extension");
            }
            bool doesExist = false;
            Array<uint8> previous;
            if (ReadDiskDigest(root, request.Path, doesExist, previous, inoutFailure) == false)
            {
                return false;
            }
            HexDigest actual;
            ComputeHexDigest(GetSpan(previous), actual);
            if (doesExist != request.HasExpected || (doesExist == true && actual.View() != request.Expected))
            {
                return inoutFailure.Fail(
                    AssetErrorCode::Conflict,
                    "Saved level changed on disk. Compare the draft with the saved level before retrying.");
            }
        }
        else if (ValidateImport(root,
                                level,
                                current,
                                request.HasExpected == true ? &published : nullptr,
                                request.Source,
                                options,
                                disk,
                                inoutFailure) == false)
        {
            return false;
        }
        if (PublishBytes(path.GetView(),
                         GetSpan(disk),
                         PublishMode::Replace,
                         options.CancelOrNull,
                         inoutFailure,
                         &outReceipt) == false)
        {
            return false;
        }
        ReportStage(request, "published");
        if (CheckEditorPublication(request, outReceipt, inoutFailure) == false)
        {
            return false;
        }
    }
    ReportStage(request, "done");
    return true;
}
} // namespace

bool VerifyEditorScenePublication(const EditorSceneRequest& request,
                                  EditorSceneReceipt& inoutReceipt,
                                  AssetError& outError) noexcept
{
    Failure failure(outError);
    return CheckEditorPublication(request, inoutReceipt, failure);
}

bool OperateEditorScene(const EditorSceneRequest& request,
                        const AssetOptions& options,
                        EditorSceneResult& outResult,
                        AssetError& outError,
                        EditorSceneReceipt* outReceiptOrNull) noexcept
{
    Failure failure(outError);
    EditorSceneReceipt receipt;
    // Stage into a local result so a failure leaves the caller's previous result untouched.
    EditorSceneResult staged;
    const bool isComplete = OperateEditorSceneDocuments(request, options, staged, receipt, failure);
    if (outReceiptOrNull != nullptr)
    {
        *outReceiptOrNull = receipt;
    }
    if (isComplete == false)
    {
        return false;
    }
    outResult = std::move(staged);
    return true;
}
} // namespace ludus::content::scene_cook
