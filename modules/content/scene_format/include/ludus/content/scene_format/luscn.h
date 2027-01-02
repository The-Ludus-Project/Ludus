#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/scene_format/limits.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/content/scene_format/planar_mask.h>

#include <cstddef>
#include <string_view>
#include <type_traits>

/// @file
/// LUSCN cooked scene interchange format (Ludus::SceneFormat).
///
/// This header is the single contract between producers of cooked scenes
/// (Ludus::SceneCook, the Editor World composer) and consumers
/// (Ludus::Resources SceneDefinition::Decode and the renderer that installs it).
/// It is owned by neither side: tools and runtime both depend on it, and it
/// depends on nothing but FoundationBase.
///
/// A bundle is little-endian and tightly packed, in this order:
/// Header; Header::TextureCount x (TextureRecord + RGBA8 bytes);
/// Header::MaterialCount x versioned MaterialRecord;
/// Header::MeshCount x (MeshRecord + MeshRecord::VertexCount x VertexRecord +
/// MeshRecord::IndexCount x uint32); Header::ObjectCount x versioned ObjectRecord.
/// Version 3 uses VertexRecordV3 and ends with LightingRecord, analytic lights
/// and its optional float32 RGB environment payload. Version 4 keeps every
/// version 3 record except the vertices, which are VertexRecord again: bake
/// chart coordinates are implicit (see TryGetBakeChartUv), so meshes stay
/// indexed instead of storing one vertex per triangle corner. Version 5 keeps
/// every version 4 record except the materials, which are MaterialRecordV5 with
/// an alpha mode and cutoff, and admits the larger import profile (IMPORT_LIMITS)
/// instead of the resident reference profile (see GetBundleLimits). Version 6
/// keeps the version 5 records except the materials (MaterialRecordV6 adds a
/// linear surface map, an emission map and a normal-map strength) and the
/// vertices (VertexRecordV6 adds a tangent frame), within the same import profile.
/// Version 7 appends MaterialExtensionV7 after each MaterialRecordV6 to preserve
/// source names, reflectance and typed optical parameters; other v6 records remain unchanged.
/// Version 18 admits display-only material emission in the same layout.
/// Version 19 appends a ConductorSpectrumRecord after the extension of every material whose model has a
/// rough conductor lobe (HasConductorSpectrumRecord), and only there.
/// Version 21 ends with an AnalyticSurfaceTableRecord and its AnalyticSurfaceRecords, after the environment payload.
/// Version 23 admits half-planes there. Version 27 admits an angular size on directional lights.
/// Versions 8 to 10 and 12 to 17 admit further material models in the same layout. Version 11 appends a
/// MaterialProgram record (material_program.h) after the extension of every material whose
/// model is MaterialModel::Program, and only there.
///
/// The record structs document the exact wire layout and are checked with
/// static_asserts; serialise them field by field in little-endian order rather
/// than copying the structs, so host endianness and padding never leak into files.
namespace ludus::content::scene_format
{
using foundation::core::float32;
using foundation::core::uint32;
using foundation::core::uint64;
using foundation::core::usize;

/// Eight-byte file magic, including the trailing NUL.
inline constexpr std::string_view MAGIC{"LUSCN01\0", 8};
/// Version 1: materials without an address mode (MaterialRecordV1).
inline constexpr uint32 VERSION_1 = 1;
/// Version 2: materials carry an explicit address mode (MaterialRecordV2).
inline constexpr uint32 VERSION_2 = 2;
/// Version 3: sided emission, source IDs, bake coordinates and authored lighting.
inline constexpr uint32 VERSION_3 = 3;
/// Version 4: version 3 records with indexed VertexRecord meshes. Bake chart
/// coordinates are not stored; consumers derive them per triangle corner.
inline constexpr uint32 VERSION_4 = 4;
/// Version 5: version 4 records with alpha-masked materials (MaterialRecordV5) and
/// the import profile's admission limits.
inline constexpr uint32 VERSION_5 = 5;
/// Version 6: version 5 records with surface/emission maps (MaterialRecordV6) and
/// per-vertex tangents (VertexRecordV6).
inline constexpr uint32 VERSION_6 = 6;
/// Version 7: version 6 plus counted source names, source identities, reflectance
/// factors and typed optical parameters (MaterialExtensionV7 after each v6 material).
inline constexpr uint32 VERSION_7 = 7;
/// Version 8 admits the diffuse/conductor Mix tag in the unchanged version-7 record layout.
inline constexpr uint32 VERSION_8 = 8;
/// Version 9 admits the unresolved import marker in the unchanged version-7 record layout.
inline constexpr uint32 VERSION_9 = 9;
/// Version 10 admits project BRDF programs using the version-7 record layout.
inline constexpr uint32 VERSION_10 = 10;
/// Version 11 admits closure programs: a MaterialProgram record follows each program material's extension.
inline constexpr uint32 VERSION_11 = 11;
/// Version 12 admits medium interfaces (MaterialModel::MediumInterface) using the version-7 record layout.
inline constexpr uint32 VERSION_12 = 12;
/// Version 13 admits hair cards (MaterialModel::HairCard) using the version-7 record layout.
inline constexpr uint32 VERSION_13 = 13;
/// Version 14 admits skin (MaterialModel::Skin) using the version-7 record layout.
inline constexpr uint32 VERSION_14 = 14;
/// Version 15 admits coated conductors (MaterialModel::CoatedConductor) using the version-7 record layout.
inline constexpr uint32 VERSION_15 = 15;
/// Version 16 admits the raster Eye material using the version-7 record layout.
inline constexpr uint32 VERSION_16 = 16;
/// Version 17 admits AnisotropicMetal using the version-7 record layout.
inline constexpr uint32 VERSION_17 = 17;
/// Version 18 admits display-only emission with no emitter identity or power.
inline constexpr uint32 VERSION_18 = 18;
/// Version 19 stores a conductor's measured index spectrum (ConductorSpectrumRecord after its extension).
inline constexpr uint32 VERSION_19 = 19;
/// Version 20 appends a float32 cliff repeat in metres after each material's optional program or spectrum.
/// Zero uses mesh UVs. Positive widths require an opaque repeating raster material with a packed surface map.
inline constexpr uint32 VERSION_20 = 20;
/// Serialized width of the version 20 projection field.
inline constexpr usize CLIFF_REPEAT_BYTES = sizeof(float32);
/// Version 21 appends analytic spheres and unbounded planes (AnalyticSurfaceTableRecord) after the lighting trailer.
inline constexpr uint32 VERSION_21 = 21;
/// Version 22 appends a TerrainLayerMapsRecord after each material's cliff repeat.
inline constexpr uint32 VERSION_22 = 22;
/// Texture indices in a TerrainLayerMapsRecord.
inline constexpr usize TERRAIN_LAYER_MAP_COUNT = 3;
/// Version 23 admits analytic half-planes (ANALYTIC_HALF_PLANE) in the version 21 trailer.
inline constexpr uint32 VERSION_23 = 23;
/// Version 24 appends cooked foliage (FoliageTableRecord) after the version 21 trailer.
inline constexpr uint32 VERSION_24 = 24;
/// Version 25 admits planar masks (ANALYTIC_PLANAR_MASK) in the version 21 trailer. A PlanarMaskRecord for each of
/// them, in surface order, follows the analytic surfaces and precedes the version 24 foliage, which may be empty.
inline constexpr uint32 VERSION_25 = 25;
/// A mask with zero openings stores an occupancy bit, segment count and four float32 coordinates per segment
/// (BeginU, BeginV, EndU, EndV) instead of interval flags and ends. Other mask records retain their v25 layout.
inline constexpr uint32 VERSION_26 = 26;
/// Version 27 admits directional lights with a finite angular size (LIGHT_ANGULAR_RADIUS) in the same layout.
inline constexpr uint32 VERSION_27 = 27;
/// Earliest typed bundle version that can store a validated material model.
[[nodiscard]] constexpr uint32 GetMaterialModelBundleVersion(MaterialModel model) noexcept
{
    return model == MaterialModel::AnisotropicMetal      ? VERSION_17
           : model == MaterialModel::Eye                 ? VERSION_16
           : model == MaterialModel::CoatedConductor     ? VERSION_15
           : model == MaterialModel::Skin                ? VERSION_14
           : model == MaterialModel::HairCard            ? VERSION_13
           : model == MaterialModel::MediumInterface     ? VERSION_12
           : model == MaterialModel::Program             ? VERSION_11
           : model == MaterialModel::ProjectBrdf         ? VERSION_10
           : model == MaterialModel::Unresolved          ? VERSION_9
           : model == MaterialModel::DiffuseConductorMix ? VERSION_8
                                                         : VERSION_7;
}
/// Earliest typed bundle version that can store a validated material scattering: its model's version
/// (GetMaterialModelBundleVersion), or VERSION_19 when it names a measured IndexSpectrum.
[[nodiscard]] constexpr uint32 GetMaterialScatteringBundleVersion(const MaterialScattering& scattering) noexcept
{
    const uint32 modelVersion = GetMaterialModelBundleVersion(scattering.Model);
    return scattering.IndexSpectrum != ConductorSpectrum::None && modelVersion < VERSION_19 ? VERSION_19 : modelVersion;
}
/// True when a material of `model` in a bundle of `version` is followed by a ConductorSpectrumRecord: version 19
/// and later, for Conductor and DiffuseConductorMix (HasRoughConductorLobe).
[[nodiscard]] constexpr bool HasConductorSpectrumRecord(uint32 version, MaterialModel model) noexcept
{
    return version >= VERSION_19 && HasRoughConductorLobe(model) == true;
}
/// Exact serialized width of a ConductorSpectrumRecord.
inline constexpr usize CONDUCTOR_SPECTRUM_RECORD_BYTES = sizeof(uint32);
/// Version 19 record after a rough conductor's extension.
struct ConductorSpectrumRecord final
{
    uint32 IndexSpectrum; ///< ConductorSpectrum tag, at most LAST_CONDUCTOR_SPECTRUM; None for an RGB-authored index.
};
static_assert(sizeof(ConductorSpectrumRecord) == CONDUCTOR_SPECTRUM_RECORD_BYTES);
/// Exact serialized material extension width, derived from its field schema.
inline constexpr usize MATERIAL_EXTENSION_V7_BYTES =
    3 * sizeof(uint32) + MAX_MATERIAL_NAME_BYTES +
    (MATERIAL_RGB_CHANNELS + MATERIAL_SCATTERING_FLOATS) * sizeof(float32);
/// Version 7 extension field order, serialized individually without host padding.
struct MaterialExtensionV7 final
{
    uint32 SourceIdentity;              ///< Source command index plus one, zero for non-source-authored materials.
    uint32 NameBytes;                   ///< Counted UTF-8 bytes, at most MAX_MATERIAL_NAME_BYTES.
    char Name[MAX_MATERIAL_NAME_BYTES]; ///< Name bytes followed by zero padding; inline materials may have no name.
    uint32 Model;                       ///< MaterialModel tag.
    float32 Reflectance[MATERIAL_RGB_CHANNELS]; ///< Linear RGB factor multiplying the base texture; [0,1].
    float32 Eta[MATERIAL_RGB_CHANNELS];         ///< Real complex-IOR part.
    float32 K[MATERIAL_RGB_CHANNELS];           ///< Imaginary complex-IOR part.
    float32 AlphaU;                             ///< Resolved GGX alpha, preserving remaproughness=false semantics.
    float32 AlphaV;                             ///< Resolved GGX alpha in the second tangent direction.
    float32 CoatingEta;                         ///< Retained dielectric coating IOR.
    float32 CoatingThickness; ///< Model-specific field, including coating optical thickness or anisotropy rotation in
                              ///< turns.
};
static_assert(sizeof(MaterialExtensionV7) == MATERIAL_EXTENSION_V7_BYTES);
/// Linear Rec.709 RGB photometric proxy; not a spectral PBRT representation.
inline constexpr uint32 LIGHTING_PROFILE_REC709_PHOTOMETRIC = 1;
/// Largest analytic light list; selection must never silently discard sources.
inline constexpr uint32 MAX_LIGHTS = 128;
/// Largest HDR environment dimension; its RGB payload is also bundle-size bounded.
inline constexpr uint32 MAX_ENVIRONMENT_DIMENSION = 4096;
/// Three tightly packed float32 channels per environment texel.
inline constexpr uint32 ENVIRONMENT_TEXEL_BYTES = 3 * sizeof(float32);
/// Material emission is visible on both geometric sides and, in physical mode, transports light on both sides.
inline constexpr uint32 EMISSION_TWO_SIDED = 1;
/// EmissionPower is an unresolved per-instance total luminous flux in lumens.
inline constexpr uint32 EMISSION_HAS_POWER = 2;
/// RGB emission appears in direct raster views and is excluded from light transport.
inline constexpr uint32 EMISSION_DISPLAY_ONLY = 1U << 2;
/// All admitted material emission flags, including the version-18 mode.
inline constexpr uint32 EMISSION_FLAGS = EMISSION_TWO_SIDED | EMISSION_HAS_POWER | EMISSION_DISPLAY_ONLY;

/// Validate emission flags and source identity for a material record of the given version.
/// Nonzero physical emission requires an emitter identity. Display-only records require
/// zero identity and cannot carry the power flag. Callers separately validate the power value.
[[nodiscard]] constexpr bool
AreMaterialEmissionFlagsValid(uint32 version, uint32 flags, uint64 sourceId, bool hasEmission) noexcept
{
    if ((flags & ~EMISSION_FLAGS) != 0)
    {
        return false;
    }
    if ((flags & EMISSION_DISPLAY_ONLY) != 0)
    {
        return version >= VERSION_18 && sourceId == 0 && (flags & EMISSION_HAS_POWER) == 0;
    }
    return hasEmission == false || sourceId != 0;
}
/// Analytic directional illuminance in RGB lux.
inline constexpr uint32 LIGHT_DIRECTIONAL = 0;
/// Analytic point intensity in RGB candela.
inline constexpr uint32 LIGHT_POINT = 1;
/// Analytic spot intensity in RGB candela, with cosine cone falloff.
inline constexpr uint32 LIGHT_SPOT = 2;
/// Enabled authored light. Disabled sources retain identity and authoring values.
inline constexpr uint32 LIGHT_ENABLED = 1;
/// Directional light whose PositionWorld[0] is the angular radius of its disk in radians, in
/// (0, MAX_LIGHT_ANGULAR_RADIUS_RADIANS], with zero in the other two components. Version 27.
inline constexpr uint32 LIGHT_ANGULAR_RADIUS = 2;
/// Every known LightRecord::Flags bit.
inline constexpr uint32 LIGHT_FLAGS = LIGHT_ENABLED | LIGHT_ANGULAR_RADIUS;
/// Largest admitted angular radius of a directional light's disk.
inline constexpr float32 MAX_LIGHT_ANGULAR_RADIUS_RADIANS = 0.5F;
/// LightRecord::SourceId of a Sun that an import separated from its environment ("LUDUSSUN" in ASCII). Source lights
/// count from one, so the identity stays the same when a reimport adds or removes them.
inline constexpr uint64 ENVIRONMENT_SUN_SOURCE_ID = 0x4C5544555353554E;
/// Largest admitted analytic RGB intensity or unresolved luminous flux.
inline constexpr float32 MAX_LIGHT_INTENSITY = 1000000.0F;

/// RGBA8 bytes per texel.
inline constexpr uint32 TEXEL_BYTES = 4;
/// MaterialRecord::Texture value for an untextured surface.
inline constexpr uint32 NO_TEXTURE = ~uint32{0};
/// MaterialRecordV2::AddressMode: clamp texture coordinates at the borders.
inline constexpr uint32 ADDRESS_CLAMP = 0;
/// MaterialRecordV2::AddressMode: repeat texture coordinates.
inline constexpr uint32 ADDRESS_REPEAT = 1;
/// MaterialRecordV5::AlphaMode: ignore texture alpha; the surface is fully covered.
inline constexpr uint32 ALPHA_OPAQUE = 0;
/// MaterialRecordV5::AlphaMode: discard where base texture alpha is below AlphaCutoff.
inline constexpr uint32 ALPHA_MASKED = 1;
/// Smallest admitted material roughness.
inline constexpr foundation::float64 MIN_AUTHORED_ROUGHNESS = .045;
/// Minimum roughness rounded to the cooked binary32 representation.
inline constexpr float32 MIN_ROUGHNESS = static_cast<float32>(MIN_AUTHORED_ROUGHNESS);
/// Largest admitted emission per channel.
inline constexpr float32 MAX_EMISSION = 10000.0F;

/// Bundle header.
struct Header final
{
    char Magic[8];        ///< MAGIC.
    uint32 Version;       ///< VERSION_1 through VERSION_26.
    uint32 MeshCount;     ///< 1..BundleLimits::Meshes of the version.
    uint32 MaterialCount; ///< 1..BundleLimits::Materials of the version.
    uint32 TextureCount;  ///< 0..BundleLimits::Textures of the version.
    uint32 ObjectCount;   ///< 1..BundleLimits::Objects of the version.
    float32 Eye[3];       ///< Camera position in world units.
    float32 Target[3];    ///< Camera look-at target.
    float32 Up[3];        ///< Camera up direction.
    float32 VerticalFov;  ///< Vertical field of view in radians, in (0, pi).
};
/// Per-texture header, followed by ByteCount RGBA8 sRGB bytes (rows top to bottom).
struct TextureRecord final
{
    uint32 Width;     ///< 1..MAX_TEXTURE_DIMENSION.
    uint32 Height;    ///< 1..MAX_TEXTURE_DIMENSION.
    uint32 ByteCount; ///< Width * Height * TEXEL_BYTES.
};
/// Version 22 texture indices of a layered terrain material (terrain_layers.h), after its cliff repeat. All three are
/// NO_TEXTURE for an ordinary material. Otherwise all three name textures, the material is opaque
/// MetallicRoughness without surface map, emission map or cliff repeat, and Texture keeps a base colour in the
/// mesh's own coordinates for consumers that cannot blend layers.
struct TerrainLayerMapsRecord final
{
    uint32 ColorAtlas;   ///< sRGB layer base colours, GetTerrainAtlasHeight rows of LUDUS_TERRAIN_LAYER_ATLAS_WIDTH.
    uint32 SurfaceAtlas; ///< Linear RG tangent normal, B roughness and A metallic in the same slots.
    uint32 Control;      ///< Linear control image that TryReadTerrainControl accepts.
};
/// Version 1 material.
struct MaterialRecordV1 final
{
    uint32 Texture;      ///< Texture index or NO_TEXTURE.
    float32 Metallic;    ///< [0, 1].
    float32 Roughness;   ///< [MIN_ROUGHNESS, 1].
    float32 Emission[3]; ///< Linear RGB radiance, [0, MAX_EMISSION].
};
/// Version 2 material: adds AddressMode after Texture.
struct MaterialRecordV2 final
{
    uint32 Texture;      ///< Texture index or NO_TEXTURE.
    uint32 AddressMode;  ///< ADDRESS_CLAMP or ADDRESS_REPEAT.
    float32 Metallic;    ///< [0, 1].
    float32 Roughness;   ///< [MIN_ROUGHNESS, 1].
    float32 Emission[3]; ///< Linear RGB radiance, [0, MAX_EMISSION].
};
/// Version 3 and 4 material. Power is resolved independently for each placed emitter;
/// otherwise Emission is already resolved RGB luminance in nits (cd/m²).
/// Source IDs identify authored equivalence groups, not individual triangles.
struct MaterialRecordV3 final
{
    uint32 Texture;        ///< Texture index or NO_TEXTURE.
    uint32 AddressMode;    ///< ADDRESS_CLAMP or ADDRESS_REPEAT.
    float32 Metallic;      ///< [0, 1].
    float32 Roughness;     ///< [MIN_ROUGHNESS, 1].
    float32 Emission[3];   ///< Nonnegative linear Rec.709 RGB, at most MAX_EMISSION.
    uint32 EmissionFlags;  ///< EMISSION_TWO_SIDED and/or EMISSION_HAS_POWER.
    uint64 AreaSourceId;   ///< Nonzero for emissive surfaces; zero for nonemitters.
    float32 EmissionPower; ///< Lumens after authoring scale; zero without HAS_POWER.
    uint32 Reserved;       ///< Must be zero.
};
/// Linear RGB channels of an emission value.
inline constexpr usize RGB_CHANNELS = 3;
/// Version 5 material: version 3 terms plus alpha coverage. A masked surface
/// discards fragments whose base texture alpha (straight, unaffected by sRGB
/// decoding) is below AlphaCutoff; an untextured masked surface is fully covered.
/// Coverage applies to both rasterized views and transport rays alike.
struct MaterialRecordV5 final
{
    uint32 Texture;                 ///< Texture index or NO_TEXTURE.
    uint32 AddressMode;             ///< ADDRESS_CLAMP or ADDRESS_REPEAT.
    float32 Metallic;               ///< [0, 1].
    float32 Roughness;              ///< [MIN_ROUGHNESS, 1].
    float32 Emission[RGB_CHANNELS]; ///< Nonnegative linear Rec.709 RGB, at most MAX_EMISSION.
    uint32 EmissionFlags;           ///< EMISSION_TWO_SIDED and/or EMISSION_HAS_POWER.
    uint64 AreaSourceId;            ///< Nonzero for emissive surfaces; zero for nonemitters.
    float32 EmissionPower;          ///< Lumens after authoring scale; zero without HAS_POWER.
    uint32 AlphaMode;               ///< ALPHA_OPAQUE or ALPHA_MASKED.
    float32 AlphaCutoff;            ///< Masked threshold in [0, 1]; zero for ALPHA_OPAQUE.
    uint32 Reserved;                ///< Must be zero.
};
/// Largest MaterialRecordV6::NormalScale, the renderer's tangent-normal strength limit.
inline constexpr float32 MAX_NORMAL_SCALE = 8.0F;
/// Version 6 material: version 5 terms plus texture-modulated surface detail.
/// SurfaceTexture is linear data, never colour: RG encode the tangent-space normal
/// XY as 2 * channel - 1 (positive Z reconstructed, +Y along the vertex bitangent
/// cross(Normal, Tangent.xyz) * Tangent.w), B multiplies Roughness (floored at
/// MIN_ROUGHNESS) and A multiplies Metallic. EmissionTexture is sRGB colour whose
/// RGB multiplies Emission. Both share Texture's coordinates and address mode. A
/// texture referenced as a surface map must not also be a base or emission texture.
struct MaterialRecordV6 final
{
    uint32 Texture;                 ///< sRGB base colour texture index or NO_TEXTURE.
    uint32 AddressMode;             ///< ADDRESS_CLAMP or ADDRESS_REPEAT.
    float32 Metallic;               ///< [0, 1].
    float32 Roughness;              ///< [MIN_ROUGHNESS, 1].
    float32 Emission[RGB_CHANNELS]; ///< Nonnegative linear Rec.709 RGB, at most MAX_EMISSION.
    uint32 EmissionFlags;           ///< Sidedness, power and version-18 display-only mode.
    uint64 AreaSourceId;            ///< Nonzero for physical emitters; zero for display-only emission and nonemitters.
    float32 EmissionPower;          ///< Lumens after authoring scale; zero without HAS_POWER.
    uint32 AlphaMode;               ///< ALPHA_OPAQUE or ALPHA_MASKED.
    float32 AlphaCutoff;            ///< Masked threshold in [0, 1]; zero for ALPHA_OPAQUE.
    uint32 SurfaceTexture;          ///< Linear surface map index or NO_TEXTURE.
    uint32 EmissionTexture;         ///< sRGB emission colour index or NO_TEXTURE.
    float32 NormalScale;            ///< Tangent-normal strength in [0, MAX_NORMAL_SCALE]; zero without a surface map.
};
/// Indices per triangle in a mesh's triangle list; MeshRecord::IndexCount is a multiple.
inline constexpr uint32 TRIANGLE_CORNERS = 3;
/// Per-mesh header, followed by its vertices and uint32 triangle-list indices.
struct MeshRecord final
{
    uint32 VertexCount; ///< Positive; bounded by the version's BundleLimits and encoded payload.
    uint32 IndexCount;  ///< Positive multiple of TRIANGLE_CORNERS; bounded by the version's BundleLimits.
};
/// Interleaved mesh vertex (versions 1, 2, 4 and 5).
struct VertexRecord final
{
    float32 Position[3]; ///< Mesh-local position.
    float32 Normal[3];   ///< Nonzero shading normal.
    float32 Uv[2];       ///< Mip-zero texture coordinate.
};
/// Version 3 vertex with separate finite [0,1] irradiance bake coordinates.
/// Nonoverlapping charts and sufficient gutters are a producer/consumer contract.
struct VertexRecordV3 final
{
    float32 Position[3]; ///< Mesh-local position.
    float32 Normal[3];   ///< Nonzero shading normal.
    float32 Uv[2];       ///< Mip-zero surface texture coordinate.
    float32 BakeUv[2];   ///< Independent normalized bake chart coordinate.
};
/// Components of a position, normal or direction (X, Y, Z).
inline constexpr usize SPATIAL_COMPONENTS = 3;
/// Tangent components of a VertexRecordV6: direction XYZ and handedness W.
inline constexpr usize TANGENT_COMPONENTS = 4;
/// Smallest length of the part of a present VertexRecordV6 tangent perpendicular to the
/// unit vertex normal, so every consumer can build a tangent frame from it.
inline constexpr float32 MIN_TANGENT_PERPENDICULAR = 1e-4F;
/// Version 6 vertex: a VertexRecord plus a mesh-local tangent frame. Tangent.w is
/// +1 or -1 (bitangent = cross(Normal, Tangent.xyz) * w, MikkTSpace/glTF
/// convention) with an XYZ whose component perpendicular to the normalized Normal is
/// longer than MIN_TANGENT_PERPENDICULAR, or 0 with zero XYZ when the vertex has no
/// tangent and consumers derive a frame from texture coordinates.
struct VertexRecordV6 final
{
    float32 Position[SPATIAL_COMPONENTS]; ///< Mesh-local position.
    float32 Normal[SPATIAL_COMPONENTS];   ///< Nonzero shading normal.
    float32 Uv[2];                        ///< Mip-zero texture coordinate.
    float32 Tangent[TANGENT_COMPONENTS];  ///< Tangent XYZ and handedness, or all zero.
};
/// Placed mesh instance.
struct ObjectRecord final
{
    uint32 Mesh;            ///< Index into the meshes.
    uint32 Material;        ///< Index into the materials.
    float32 Linear[9];      ///< Column-major 3x3 linear part (X, Y, Z columns).
    float32 Translation[3]; ///< World translation.
};
/// Version 3 to 6 placed instance, adding a stable nonzero scene-local identity.
struct ObjectRecordV3 final
{
    uint32 Mesh;            ///< Mesh index.
    uint32 Material;        ///< Material index.
    float32 Linear[9];      ///< Mesh-to-world linear columns.
    float32 Translation[3]; ///< World translation.
    uint64 SourceId;        ///< Unique among placed objects; stable across recooking.
};
/// Version 3 to 6 trailer followed by LightCount LightRecords, then optional HDR RGB.
/// Environment pixels are equirectangular, rows north to south, with linear RGB
/// radiance in nits multiplied by EnvironmentRgb. Zero dimensions select the
/// constant EnvironmentRgb radiance; zero RGB means no authored environment.
struct LightingRecord final
{
    uint32 Profile;            ///< LIGHTING_PROFILE_REC709_PHOTOMETRIC.
    uint32 LightCount;         ///< 0..MAX_LIGHTS.
    uint32 EnvironmentWidth;   ///< Both dimensions zero, or 1..MAX_ENVIRONMENT_DIMENSION.
    uint32 EnvironmentHeight;  ///< Same dimension contract as EnvironmentWidth.
    float32 EnvironmentRgb[3]; ///< Nonnegative finite RGB scale or constant nits.
};
/// Version 3 to 6 analytic light. Scene world distances are metres.
/// RGB values are a fixed Rec.709 luminance-normalized proxy, rather than PBRT
/// spectral power. Spot inner cosine is strictly greater than outer cosine.
/// From version 27, a directional light with LIGHT_ANGULAR_RADIUS keeps its radius in PositionWorld[0].
struct LightRecord final
{
    uint64 SourceId;           ///< Stable nonzero identity unique among analytic lights.
    uint32 Kind;               ///< LIGHT_DIRECTIONAL, LIGHT_POINT or LIGHT_SPOT.
    uint32 Flags;              ///< LIGHT_ENABLED and, from version 27, LIGHT_ANGULAR_RADIUS; other bits are invalid.
    float32 IntensityRgb[3];   ///< Nonnegative lux (directional) or candela (point/spot).
    float32 PositionWorld[3];  ///< Position in metres, components [-1e6,1e6]; irrelevant for directional.
    float32 DirectionWorld[3]; ///< Nonzero outgoing direction; normalized by adapter.
    float32 Range;             ///< Attenuation/shadow range in metres, [.01,1e6].
    float32 InnerCos;          ///< (-1,1], inner full-intensity cone cosine.
    float32 OuterCos;          ///< (-1,InnerCos), outer zero-intensity cone cosine.
};
/// Number of float32 components in ObjectRecord::Linear plus Translation.
inline constexpr usize OBJECT_TRANSFORM_COMPONENTS = 12;
/// AnalyticSurfaceRecord::Kind of the unit sphere around the local origin; its outside is the front.
inline constexpr uint32 ANALYTIC_SPHERE = 2;
/// AnalyticSurfaceRecord::Kind of the unbounded local plane z = 0; its +Z side is the front.
inline constexpr uint32 ANALYTIC_PLANE = 3;
/// AnalyticSurfaceRecord::Kind of the half x >= 0 of that plane, whose one edge is the local Y axis. Version 23.
inline constexpr uint32 ANALYTIC_HALF_PLANE = 5;
/// AnalyticSurfaceRecord::Kind of that plane outside the openings of its PlanarMaskRecord. Version 24.
inline constexpr uint32 ANALYTIC_PLANAR_MASK = 7;
/// Number of float32 components in AnalyticSurfaceRecord::Linear, three columns of three.
inline constexpr usize ANALYTIC_LINEAR_COMPONENTS = 9;
/// Number of float32 components in AnalyticSurfaceRecord::Translation.
inline constexpr usize ANALYTIC_TRANSLATION_COMPONENTS = 3;
/// Version 21 trailer, followed by Count AnalyticSurfaceRecords and, from version 24, their PlanarMaskRecords.
struct AnalyticSurfaceTableRecord final
{
    uint32 Count; ///< 0..MAX_ANALYTIC_SURFACES.
};
/// Version 21 analytic surface: exact geometry without a mesh. Planes have no extent, so no bounds include them.
struct AnalyticSurfaceRecord final
{
    uint64 SourceId; ///< Stable nonzero identity unique among analytic surfaces and placed objects.
    uint32 Kind;     ///< An ANALYTIC_* kind that the version admits (IsAnalyticSurfaceKind).
    uint32 Material; ///< Index into the materials.
    /// Invertible local-to-world linear columns; a sphere's radius is its scale.
    float32 Linear[ANALYTIC_LINEAR_COMPONENTS];
    float32 Translation[ANALYTIC_TRANSLATION_COMPONENTS]; ///< World translation in metres.
};
/// Version 25 openings of one planar mask. The decoded PlanarMask must be valid (FindPlanarMaskProblem).
struct PlanarMaskRecord final
{
    uint32 OpeningCount; ///< PlanarMask::OpeningCount.
    uint32 Flags;        ///< PlanarMask::Flags.
    /// Lower and upper end of each opening in local units; zero for an unbounded end and an unused opening.
    float32 Ends[MAX_PLANAR_MASK_BOUNDARIES];
};
/// Number of float32 components in FoliageSetRecord::OriginWorld.
inline constexpr usize FOLIAGE_ORIGIN_COMPONENTS = 3;
/// FoliagePartRecord::Flags bit: camera density may thin these placements. Shadow views keep every caster.
inline constexpr uint32 FOLIAGE_PART_COSMETIC = 1;
/// Version 24 trailer after the analytic surfaces: SetCount sets, each followed by its page bytes, then PartCount
/// FoliagePartRecords.
struct FoliageTableRecord final
{
    uint32 SetCount;  ///< 0..MAX_FOLIAGE_SETS.
    uint32 PartCount; ///< 0..MAX_FOLIAGE_PARTS.
};
/// Version 24 cooked foliage of one terrain, followed by PageBytes bytes of one canonical LUFOL page set
/// (ludus/content/foliage_format/lufol.h). The set names the terrain generation its pages must match.
struct FoliageSetRecord final
{
    uint64 SourceId;                                ///< Stable nonzero identity unique among foliage sets.
    uint64 DomainId;                                ///< Nonzero lattice domain the page set must carry.
    uint64 TerrainRevision;                         ///< Terrain revision the page set must carry.
    float32 SampleMetres;                           ///< Positive horizontal metres per terrain sample.
    float32 OriginWorld[FOLIAGE_ORIGIN_COMPONENTS]; ///< World position of the lattice origin at height zero, metres.
    uint32 PageBytes;                               ///< Bytes of the page set that follows, at least one.
};
/// Serialized bytes of a FoliageSetRecord, without host padding.
inline constexpr usize FOLIAGE_SET_RECORD_BYTES =
    3 * sizeof(uint64) + (1 + FOLIAGE_ORIGIN_COMPONENTS) * sizeof(float32) + sizeof(uint32);
/// 32-bit fields of a FoliagePartRecord after its species key.
inline constexpr usize FOLIAGE_PART_WORD_COUNT = 8;
/// Version 24 mesh part drawn at every placement of one species variant.
struct FoliagePartRecord final
{
    uint64 SpeciesKey; ///< Species key the set's page set lists.
    uint32 Set;        ///< Index into the foliage sets.
    uint32 Variant;    ///< Variant below the species' variant count.
    uint32 Mesh;       ///< Index into the meshes.
    uint32 Material;   ///< Index into the materials.
    uint32 LodMesh;    ///< Coarse mesh index; equals Mesh when LodPixels is zero.
    float32 LodPixels; ///< Projected diameter below which LodMesh replaces Mesh; zero keeps Mesh.
    uint32 Flags;      ///< FOLIAGE_PART_COSMETIC or zero.
    uint32 Reserved;   ///< Zero.
};

/// Fixed triangle chart tile width: a two-texel interior and one-texel gutter.
inline constexpr uint32 BAKE_CHART_TILE_PIXELS = 4;
/// Largest bake atlas width/height; the producer must also budget its payload.
inline constexpr uint32 MAX_BAKE_CHART_DIMENSION = 4096;
/// Allocation-free chart layout shared by tools and runtime baking.
/// Each indexed triangle receives its own tile, so a triangle corner's chart
/// coordinate depends only on its triangle and corner number. Version 3
/// producers duplicate vertices and store the coordinates; version 4 consumers
/// duplicate vertices when they need charts and assign the same coordinates.
/// Different placements need independent irradiance payloads because world
/// transforms and visibility differ.
struct BakeChartLayout final
{
    uint32 Width = 0;         ///< Power-of-two atlas width in texels.
    uint32 Height = 0;        ///< Power-of-two atlas height in texels.
    uint32 TriangleCount = 0; ///< Number of densely packed row-major chart tiles.
};
/// Choose the smallest square power-of-two width and smallest sufficient
/// power-of-two height for a positive triangle count. No allocation occurs.
/// @return False on zero count or capacity overflow, preserving outLayout.
[[nodiscard]] constexpr bool TryMakeBakeChartLayout(uint32 triangleCount, BakeChartLayout& outLayout) noexcept
{
    if (triangleCount == 0)
    {
        return false;
    }
    uint32 width = BAKE_CHART_TILE_PIXELS;
    while (uint64(width / BAKE_CHART_TILE_PIXELS) * (width / BAKE_CHART_TILE_PIXELS) < triangleCount)
    {
        if (width == MAX_BAKE_CHART_DIMENSION)
        {
            return false;
        }
        width *= 2;
    }
    uint32 height = BAKE_CHART_TILE_PIXELS;
    const uint32 columns = width / BAKE_CHART_TILE_PIXELS;
    while (uint64(columns) * (height / BAKE_CHART_TILE_PIXELS) < triangleCount)
    {
        height *= 2;
    }
    outLayout = { .Width = width, .Height = height, .TriangleCount = triangleCount };
    return true;
}
/// Return a triangle corner's normalized atlas coordinate at interior texel
/// centres. Corners 0/1/2 are respectively lower-left/lower-right/upper-left
/// in increasing row coordinates. The fourth interior texel and gutter must
/// receive extrapolated chart irradiance; sample this atlas without mipmaps.
/// @pre layout was returned by TryMakeBakeChartLayout and is unchanged.
/// @return False for an invalid triangle/corner, preserving both outputs.
[[nodiscard]] constexpr bool TryGetBakeChartUv(const BakeChartLayout& layout,
                                               uint32 triangleIndex,
                                               uint32 corner,
                                               float32& outU,
                                               float32& outV) noexcept
{
    if (layout.Width < BAKE_CHART_TILE_PIXELS || layout.Height < BAKE_CHART_TILE_PIXELS ||
        triangleIndex >= layout.TriangleCount || corner >= 3)
    {
        return false;
    }
    const uint32 columns = layout.Width / BAKE_CHART_TILE_PIXELS;
    const uint32 x = (triangleIndex % columns) * BAKE_CHART_TILE_PIXELS;
    const uint32 y = (triangleIndex / columns) * BAKE_CHART_TILE_PIXELS;
    outU = (float32(x) + (corner == 1 ? 2.5F : 1.5F)) / float32(layout.Width);
    outV = (float32(y) + (corner == 2 ? 2.5F : 1.5F)) / float32(layout.Height);
    return true;
}

static_assert(sizeof(float32) == 4 && sizeof(uint32) == 4);
static_assert(std::is_trivially_copyable_v<Header> && std::is_standard_layout_v<Header>);
static_assert(sizeof(Header) == 68 && offsetof(Header, Version) == 8 && offsetof(Header, Eye) == 28 &&
              offsetof(Header, VerticalFov) == 64);
static_assert(sizeof(TextureRecord) == 12);
static_assert(sizeof(MaterialRecordV1) == 24 && offsetof(MaterialRecordV1, Emission) == 12);
static_assert(sizeof(MaterialRecordV2) == 28 && offsetof(MaterialRecordV2, Metallic) == 8);
static_assert(sizeof(MeshRecord) == 8);
static_assert(sizeof(VertexRecord) == 32 && sizeof(VertexRecord) == VERTEX_COMPONENTS * sizeof(float32) &&
              offsetof(VertexRecord, Normal) == 12 && offsetof(VertexRecord, Uv) == 24);
static_assert(sizeof(ObjectRecord) == 56 && offsetof(ObjectRecord, Translation) == 44 &&
              sizeof(ObjectRecord) == 2 * sizeof(uint32) + OBJECT_TRANSFORM_COMPONENTS * sizeof(float32));
static_assert(sizeof(MaterialRecordV3) == 48 && offsetof(MaterialRecordV3, EmissionFlags) == 28 &&
              offsetof(MaterialRecordV3, AreaSourceId) == 32 && offsetof(MaterialRecordV3, EmissionPower) == 40);
// Version 5 keeps the version 3 material and stores AlphaMode in its reserved word,
// followed by AlphaCutoff and a new reserved word.
static_assert(offsetof(MaterialRecordV5, AreaSourceId) == offsetof(MaterialRecordV3, AreaSourceId) &&
              offsetof(MaterialRecordV5, AlphaMode) == offsetof(MaterialRecordV3, Reserved) &&
              offsetof(MaterialRecordV5, AlphaCutoff) == offsetof(MaterialRecordV5, AlphaMode) + sizeof(uint32) &&
              offsetof(MaterialRecordV5, Reserved) == offsetof(MaterialRecordV5, AlphaCutoff) + sizeof(float32) &&
              sizeof(MaterialRecordV5) == sizeof(MaterialRecordV3) + sizeof(float32) + sizeof(uint32));
// Version 6 replaces the version 5 reserved word by the surface map, then adds the
// emission map and normal strength; its vertex appends a tangent to VertexRecord.
static_assert(offsetof(MaterialRecordV6, AlphaCutoff) == offsetof(MaterialRecordV5, AlphaCutoff) &&
              offsetof(MaterialRecordV6, SurfaceTexture) == offsetof(MaterialRecordV5, Reserved) &&
              offsetof(MaterialRecordV6, EmissionTexture) ==
                  offsetof(MaterialRecordV6, SurfaceTexture) + sizeof(uint32) &&
              offsetof(MaterialRecordV6, NormalScale) == offsetof(MaterialRecordV6, EmissionTexture) + sizeof(uint32) &&
              sizeof(MaterialRecordV6) == offsetof(MaterialRecordV6, NormalScale) + sizeof(float32));
static_assert(offsetof(VertexRecordV6, Tangent) == sizeof(VertexRecord) &&
              sizeof(VertexRecordV6) == sizeof(VertexRecord) + TANGENT_COMPONENTS * sizeof(float32));
static_assert(sizeof(VertexRecordV3) == 40 && offsetof(VertexRecordV3, BakeUv) == 32);
static_assert(sizeof(ObjectRecordV3) == 64 && offsetof(ObjectRecordV3, SourceId) == 56);
static_assert(sizeof(LightingRecord) == 28 && offsetof(LightingRecord, EnvironmentRgb) == 16);
static_assert(sizeof(LightRecord) == 64 && offsetof(LightRecord, IntensityRgb) == 16 &&
              offsetof(LightRecord, PositionWorld) == 28 && offsetof(LightRecord, DirectionWorld) == 40 &&
              offsetof(LightRecord, Range) == 52);
static_assert(sizeof(AnalyticSurfaceTableRecord) == sizeof(uint32));
static_assert(offsetof(TerrainLayerMapsRecord, SurfaceAtlas) == sizeof(uint32) &&
              offsetof(TerrainLayerMapsRecord, Control) == 2 * sizeof(uint32) &&
              sizeof(TerrainLayerMapsRecord) == TERRAIN_LAYER_MAP_COUNT * sizeof(uint32));
static_assert(offsetof(AnalyticSurfaceRecord, Kind) == sizeof(uint64) &&
              offsetof(AnalyticSurfaceRecord, Linear) == sizeof(uint64) + 2 * sizeof(uint32) &&
              offsetof(AnalyticSurfaceRecord, Translation) ==
                  offsetof(AnalyticSurfaceRecord, Linear) + sizeof(AnalyticSurfaceRecord::Linear) &&
              sizeof(AnalyticSurfaceRecord) ==
                  offsetof(AnalyticSurfaceRecord, Translation) + sizeof(AnalyticSurfaceRecord::Translation));
static_assert(offsetof(PlanarMaskRecord, Ends) == 2 * sizeof(uint32) &&
              sizeof(PlanarMaskRecord) == offsetof(PlanarMaskRecord, Ends) + sizeof(PlanarMaskRecord::Ends));
static_assert(sizeof(FoliageTableRecord) == 2 * sizeof(uint32));
static_assert(offsetof(FoliageSetRecord, SampleMetres) == sizeof(FoliageSetRecord::SourceId) +
                                                              sizeof(FoliageSetRecord::DomainId) +
                                                              sizeof(FoliageSetRecord::TerrainRevision) &&
              offsetof(FoliageSetRecord, PageBytes) + sizeof(uint32) == FOLIAGE_SET_RECORD_BYTES);
static_assert(offsetof(FoliagePartRecord, Set) == sizeof(uint64) &&
              sizeof(FoliagePartRecord) == sizeof(uint64) + FOLIAGE_PART_WORD_COUNT * sizeof(uint32));
static_assert(MAGIC.size() == sizeof(Header::Magic));

/// True for a version this header describes.
[[nodiscard]] constexpr bool IsSupportedVersion(uint32 version) noexcept
{
    return version >= VERSION_1 && version <= VERSION_27;
}
/// True when the version carries version 3 material emission terms, object source
/// IDs and the lighting trailer (versions 3 through 15).
[[nodiscard]] constexpr bool HasLightingRecords(uint32 version) noexcept
{
    return version >= VERSION_3;
}
/// True when each vertex stores its bake chart coordinate (VertexRecordV3).
[[nodiscard]] constexpr bool HasStoredBakeCoordinates(uint32 version) noexcept
{
    return version == VERSION_3;
}
/// True when each material carries an alpha mode and cutoff (MaterialRecordV5 and V6).
[[nodiscard]] constexpr bool HasMaterialAlpha(uint32 version) noexcept
{
    return version >= VERSION_5;
}
/// True when the combined index count of all meshes is bounded by
/// BundleLimits::TotalIndices: consumers expand implicit bake chart corners
/// (versions 4 to 6), rather than reading stored ones bounded by the vertex limit.
[[nodiscard]] constexpr bool HasImplicitBakeCoordinates(uint32 version) noexcept
{
    return version >= VERSION_4;
}
/// True when materials carry surface and emission maps (MaterialRecordV6) and each
/// vertex stores a tangent (VertexRecordV6).
[[nodiscard]] constexpr bool HasSurfaceMaps(uint32 version) noexcept
{
    return version >= VERSION_6;
}
/// True when each material stores its layered terrain images (TerrainLayerMapsRecord).
[[nodiscard]] constexpr bool HasTerrainLayerMaps(uint32 version) noexcept
{
    return version >= VERSION_22;
}
/// True when the bundle ends with analytic surfaces (AnalyticSurfaceTableRecord).
[[nodiscard]] constexpr bool HasAnalyticSurfaces(uint32 version) noexcept
{
    return version >= VERSION_21;
}
/// True when the bundle ends with cooked foliage (FoliageTableRecord).
[[nodiscard]] constexpr bool HasFoliage(uint32 version) noexcept
{
    return version >= VERSION_24;
}
/// True when LightRecord::Flags of a light kind holds only bits that a bundle version admits.
[[nodiscard]] constexpr bool AreLightFlagsValid(uint32 version, uint32 kind, uint32 flags) noexcept
{
    return (flags & ~LIGHT_FLAGS) == 0 &&
           ((flags & LIGHT_ANGULAR_RADIUS) == 0 || (version >= VERSION_27 && kind == LIGHT_DIRECTIONAL));
}
/// True for an AnalyticSurfaceRecord::Kind that a bundle version admits.
[[nodiscard]] constexpr bool IsAnalyticSurfaceKind(uint32 version, uint32 kind) noexcept
{
    return (HasAnalyticSurfaces(version) == true && (kind == ANALYTIC_SPHERE || kind == ANALYTIC_PLANE)) ||
           (version >= VERSION_23 && kind == ANALYTIC_HALF_PLANE) ||
           (version >= VERSION_25 && kind == ANALYTIC_PLANAR_MASK);
}
/// Decode and assembly ceilings for a supported version. Versions 5-11 admit
/// combined World bundles. A single-source best-effort cook uses IMPORT_LIMITS.
[[nodiscard]] constexpr const BundleLimits& GetBundleLimits(uint32 version) noexcept
{
    return version >= VERSION_5 ? ASSEMBLED_IMPORT_LIMITS : RESIDENT_REFERENCE_LIMITS;
}
/// Bytes of one serialized vertex for a supported version.
[[nodiscard]] constexpr usize GetVertexRecordBytes(uint32 version) noexcept
{
    return HasSurfaceMaps(version) == true             ? sizeof(VertexRecordV6)
           : HasStoredBakeCoordinates(version) == true ? sizeof(VertexRecordV3)
                                                       : sizeof(VertexRecord);
}
} // namespace ludus::content::scene_format
