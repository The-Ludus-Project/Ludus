#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_face.h>
#include <ludus/content/procedural/core/generation_executor.h>

#include <string_view>

namespace ludus::content::procedural
{
/// Input budget for one surface manifest (`surface.json`).
inline constexpr usize MAX_HUMAN_SURFACE_BYTES = usize{16} * 1024;
/// Input budget for the render-surface layout (`surface-mesh.json`).
inline constexpr usize MAX_HUMAN_SURFACE_MESH_BYTES = usize{256} * 1024;
/// Input budget for one appearance recipe.
inline constexpr usize MAX_HUMAN_APPEARANCE_BYTES = usize{4} * 1024;
/// Most vertices in one part of the render surface; UV seams duplicate family vertices.
inline constexpr usize MAX_HUMAN_SURFACE_VERTICES = 4096;
/// Most triangles in one part of the render surface.
inline constexpr usize MAX_HUMAN_SURFACE_TRIANGLES = 4096;
/// Most texture maps one surface manifest declares.
inline constexpr usize MAX_HUMAN_MAPS = 32;
/// Largest width and height of a texture map, in texels.
inline constexpr uint32 MAX_HUMAN_MAP_SIZE = 1024;
/// Most bytes in one texture map file, including its header.
inline constexpr usize MAX_HUMAN_MAP_BYTES = MAX_GENERATION_ASSET_BYTES;
/// Most skin tones in one surface manifest.
inline constexpr usize MAX_HUMAN_TONES = 16;
/// Most local skin details in one surface manifest.
inline constexpr usize MAX_HUMAN_DETAILS = 4;
/// Most iris choices in one surface manifest.
inline constexpr usize MAX_HUMAN_IRISES = 16;
/// Most tooth or gum choices in one surface manifest.
inline constexpr usize MAX_HUMAN_MOUTH_COLORS = 8;
/// Number of material slots; see HumanSlot.
inline constexpr usize HUMAN_SLOT_COUNT = 5;
/// Number of cooked textures; see HumanTexture.
inline constexpr usize HUMAN_TEXTURE_COUNT = 5;

/// @brief Material slots of a generated human. Left and right are the person's.
enum class HumanSlot : uint8
{
    /// Face, body, eyelid and lip surface with the Skin material model.
    Skin,
    /// Left eyeball with the Eye material model.
    LeftEye,
    /// Right eyeball with the Eye material model.
    RightEye,
    /// Both dental arches.
    Teeth,
    /// Gums and the lining of the mouth.
    Gums,
};

/// @brief Textures the appearance cook produces. Rows run from the top of the image, as in glTF.
enum class HumanTexture : uint8
{
    /// Skin pigmentation with the local details applied; sRGB encoded.
    SkinColor,
    /// Skin roughness in green and zero metalness in blue; linear.
    SkinRoughness,
    /// Tangent-space normals with +Y up the image; linear.
    SkinNormal,
    /// Front-projected left iris and sclera; sRGB encoded.
    LeftIris,
    /// Front-projected right iris and sclera; sRGB encoded.
    RightIris,
};

/// @brief The document an appearance failure refers to.
enum class HumanAppearanceDocument : uint8
{
    /// No document: the failure is not tied to one input, or the call succeeded.
    None,
    /// One of the H2 face inputs; HumanAppearanceReport::Face explains it.
    Face,
    /// The surface manifest.
    Surface,
    /// The render-surface layout.
    SurfaceMesh,
    /// The texture map named by HumanAppearanceReport::Map.
    Map,
    /// The appearance recipe.
    Recipe,
};

/// @brief Why an appearance cook rejected its inputs.
enum class HumanAppearanceIssue : uint8
{
    /// Accepted, or the failure is an executor or allocation failure.
    None,
    /// The face inputs are invalid or do not reproduce the accepted identity; see HumanAppearanceReport::Face.
    InvalidFace,
    /// The document is malformed or exceeds a schema limit.
    InvalidDocument,
    /// The surface was authored for another family, face, topology or layout file.
    StaleSurface,
    /// The recipe names a choice the surface does not declare. RepairChoice holds a declared one, or is empty when
    /// removing the detail repairs the recipe.
    UnknownChoice,
    /// A detail strength lies outside its declared range. RepairValue clamps it into the range.
    StrengthOutOfRange,
    /// A map the recipe needs was not supplied.
    MissingMap,
    /// A map's bytes differ from the digest the surface declares.
    ChangedMap,
    /// A map was painted for another UV layout than the slot uses.
    WrongUvRevision,
    /// A map's colour encoding or channel count does not suit its use.
    WrongEncoding,
    /// A map's header, size or texels are invalid.
    InvalidMap,
    /// A skin triangle is mirrored or collapsed in UV space.
    MirroredUv,
    /// Two skin triangles cover the same part of the texture.
    OverlappingUv,
    /// A skin triangle's texture scale lies outside the declared range.
    UvScale,
    /// A texture changes across a UV seam by more than the declared limit.
    UvSeam,
    /// A shaped skin triangle turned away from its neutral side.
    InvertedSurface,
};

/// @brief Explains a rejected appearance and, where one exists, the recipe edit that repairs it.
///
/// Fields an issue does not use stay at their defaults.
struct HumanAppearanceReport final
{
    /// What failed.
    HumanAppearanceIssue Issue = HumanAppearanceIssue::None;
    /// The input the failure was found in.
    HumanAppearanceDocument Document = HumanAppearanceDocument::None;
    /// The slot the failure belongs to; meaningful for recipe, map and surface checks.
    HumanSlot Slot = HumanSlot::Skin;
    /// The recipe choice involved: a tone, detail, iris, tooth or gum ID.
    ResourceId Choice;
    /// The map involved, if any.
    ResourceId Map;
    /// The file the surface declares for Map.
    ResourcePath File;
    /// The UV revision the slot uses, for WrongUvRevision.
    ResourceId ExpectedUvRevision;
    /// The UV revision the map declares, for WrongUvRevision.
    ResourceId FoundUvRevision;
    /// Whether RepairChoice and RepairValue describe a recipe edit that removes this failure.
    bool HasRepair = false;
    /// For an unknown tone, iris, tooth or gum: the declared choice to use instead. Otherwise the detail whose
    /// strength RepairValue replaces.
    ResourceId RepairChoice;
    /// The repaired strength of a detail; zero removes it.
    foundation::float64 RepairValue = 0;
    /// The rejected value: a strength, metres per UV unit, a seam difference or a normal alignment.
    foundation::float64 Value = 0;
    /// The declared limit Value broke, in the same unit.
    foundation::float64 Limit = 0;
    /// The failing skin triangle, or the first vertex of a failing seam edge.
    uint32 Element = 0;
    /// The second triangle or the second vertex of the seam edge.
    uint32 OtherElement = 0;
    /// The H2 explanation of an InvalidFace failure.
    HumanFaceReport Face;
};

/// A supplied texture map: the file name the surface declares and the file's bytes.
struct HumanMapInput final
{
    /// The file exactly as `surface.json` spells it.
    std::string_view File;
    /// Binary PGM or PPM bytes, at most MAX_HUMAN_MAP_BYTES.
    foundation::BorrowedView<const uint8> Bytes;
};

/// @brief Borrowed inputs of one appearance cook. Every view must stay alive and unchanged during the call.
struct HumanAppearanceInputs final
{
    /// The inputs that produced the accepted face.
    HumanFaceInputs Face;
    /// Surface manifest (`surface.json`), at most MAX_HUMAN_SURFACE_BYTES.
    foundation::BorrowedView<const uint8> Surface;
    /// Render-surface layout (`surface-mesh.json`), at most MAX_HUMAN_SURFACE_MESH_BYTES.
    foundation::BorrowedView<const uint8> SurfaceMesh;
    /// The available maps. Only the maps the recipe uses must be present.
    foundation::BorrowedView<const HumanMapInput> Maps;
    /// Appearance recipe, at most MAX_HUMAN_APPEARANCE_BYTES.
    foundation::BorrowedView<const uint8> Appearance;
};

/// Eye material parameters in the units of the Eye material model.
struct HumanEyeOptics final
{
    /// Refractive index of the cornea.
    foundation::float64 CorneaIndex = 0;
    /// Iris radius as a fraction of the globe radius.
    foundation::float64 IrisRadius = 0;
    /// Outer limbus radius as a fraction of the globe radius.
    foundation::float64 LimbusRadius = 0;
    /// Iris depth behind the cornea as a fraction of the globe radius.
    foundation::float64 IrisDepth = 0;
    /// Strength of the tear film between zero and one.
    foundation::float64 Wetness = 0;
};

/// The resolved material and mesh of one slot.
struct HumanSlotAssignment final
{
    /// The recipe choice that filled the slot.
    ResourceId Choice;
    /// Linear Rec.709 base colour factor; one when ColorTexture supplies the colour.
    foundation::math::Vector3d BaseColor;
    /// Perceptual roughness factor; one when RoughnessTexture supplies the roughness.
    foundation::float64 Roughness = 0;
    /// Skin scattering distance per channel in metres; zero in the other slots.
    foundation::math::Vector3d ScatteringDistance;
    /// Vertices in the slot's mesh.
    uint32 VertexCount = 0;
    /// Triangles in the slot's mesh.
    uint32 TriangleCount = 0;
    /// SHA-256 of the slot's mesh.
    GenerationDigest Mesh;
    /// SHA-256 of the colour texels; zero without a colour texture.
    GenerationDigest ColorTexture;
    /// SHA-256 of the roughness texels; zero without a roughness texture.
    GenerationDigest RoughnessTexture;
    /// SHA-256 of the normal texels; zero without a normal texture.
    GenerationDigest NormalTexture;
};

/// A resolved local skin detail.
struct HumanDetailStrength final
{
    /// The detail ID from `detailOrder`.
    ResourceId Detail;
    /// Its strength; zero when the recipe leaves it out.
    foundation::float64 Strength = 0;
};

/// Measured surface results, compared with the surface's declared tolerances.
struct HumanAppearanceQuality final
{
    /// Smallest skin texture scale in metres per UV unit, measured on the neutral family.
    foundation::float64 MinimumMetresPerUv = 0;
    /// Largest skin texture scale in metres per UV unit, measured on the neutral family.
    foundation::float64 MaximumMetresPerUv = 0;
    /// Skin edges whose two sides use different UVs.
    uint32 SeamEdges = 0;
    /// Largest encoded colour difference across a seam, where one is the full channel range.
    foundation::float64 ColorSeam = 0;
    /// Largest roughness difference across a seam.
    foundation::float64 RoughnessSeam = 0;
    /// Largest angle between the two sides' object-space normals at a seam, in degrees.
    foundation::float64 NormalSeamDegrees = 0;
    /// Smallest cosine between a shaped skin triangle normal and its neutral normal.
    foundation::float64 MinimumNormalAlignment = 0;
};

/// @brief The accepted appearance: which choice, mesh and textures each slot received.
///
/// The mesh and texel bytes stay in the coordinator's accepted manifest; read them with TryReadHumanSlotMesh and
/// TryReadHumanTexture.
struct HumanAppearance final
{
    /// Assignments in HumanSlot order.
    foundation::StaticArray<HumanSlotAssignment, HUMAN_SLOT_COUNT> Slots{};
    /// Resolved details in `detailOrder`; entries past DetailCount are empty.
    foundation::StaticArray<HumanDetailStrength, MAX_HUMAN_DETAILS> Details{};
    /// Number of details the surface declares.
    usize DetailCount = 0;
    /// Eye material parameters shared by both eyes.
    HumanEyeOptics Eye;
    /// The skin UV layout every skin map was checked against.
    ResourceId UvRevision;
    /// The eye UV layout both irises were checked against.
    ResourceId EyeUvRevision;
    /// Measured surface results.
    HumanAppearanceQuality Quality;
    /// HumanFace::Positions of the identity the surface was built on.
    GenerationDigest FacePositions;
    /// SHA-256 of the rig inputs: topology, joint guides and face features. Appearance edits never change it.
    GenerationDigest Rig;
    /// Output digest of the geometry stage. Appearance edits never change it.
    GenerationDigest Geometry;
    /// Output digest of the definition stage binding every slot to its mesh, textures and factors.
    GenerationDigest Definition;
};

/// A slot's indexed triangle mesh in metres. Triangles are counter-clockwise seen from outside.
struct HumanSlotMesh final
{
    /// Where the mesh's origin lies in family space: the globe centre for an eye, zero for the other slots.
    foundation::math::Vector3d Origin;
    /// Three floats per vertex, relative to Origin.
    foundation::Array<foundation::float32> Positions;
    /// Three floats per vertex; unit length.
    foundation::Array<foundation::float32> Normals;
    /// Two floats per vertex; V runs down the image.
    foundation::Array<foundation::float32> TextureCoordinates;
    /// Three vertex indices per triangle.
    foundation::Array<uint32> Indices;
};

/// A square, tightly packed RGB texture with eight bits per channel.
struct HumanTextureImage final
{
    /// Width and height in texels.
    uint32 Size = 0;
    /// Whether the texels are sRGB encoded; false means linear data.
    bool IsSrgb = false;
    /// Size * Size * 3 bytes, top row first.
    foundation::Array<uint8> Texels;
};

/// The slot's name in exported glTF files and Worlds: `Skin`, `Eye left`, `Eye right`, `Teeth` or `Gums`.
[[nodiscard]] std::string_view GetHumanSlotName(HumanSlot slot) noexcept;

/// @brief List the map files a surface manifest declares, in manifest order.
///
/// Load the listed files and pass those that exist to TryCookHumanAppearance, which reports a map only when the
/// recipe needs it.
/// @param surface `surface.json`, at most MAX_HUMAN_SURFACE_BYTES.
/// @param outFiles Replaced on Success; unchanged on failure.
/// @param outReport Receives the failure explanation.
/// @return Success; InvalidInput with outReport set; CapacityExceeded; or OutOfMemory.
[[nodiscard]] GenerationStatus TryListHumanMaps(foundation::BorrowedView<const uint8> surface,
                                                foundation::Array<ResourcePath>& outFiles,
                                                HumanAppearanceReport& outReport) noexcept;

/// @brief Resolve an appearance recipe on an accepted face and publish it through the coordinator.
///
/// The cook re-evaluates the face inputs, which must reproduce face.Positions, then validates the surface against the
/// family, face, topology and layout digests and each used map against its UV revision, encoding, size and digest.
/// Independent stages check the UV layout, build the slot meshes, compose the skin colour, copy the roughness, normal
/// and iris textures and bind them into a definition. Pigmentation reaches only the colour and definition stages, so
/// a pigment edit reuses every mesh, the rig inputs and the other textures from the cache. Give the coordinator a
/// cache of at least eight entries and 4 MiB, and use it for one appearance at a time.
/// On Success, outAppearance holds the accepted assignments and outReport is reset. On any failure the accepted
/// generation and outAppearance are unchanged, and outReport explains a domain failure and, where one exists, the
/// recipe repair. See the H3 section of docs/architecture/human-character-generation.md.
/// @param inputs The face, surface, maps and recipe; every view must stay alive and unchanged during the call.
/// @param face The accepted face from TryCookHumanFace for inputs.Face.
/// @param inoutCoordinator A dedicated, single-owner coordinator.
/// @param inoutTrace Receives one record per evaluated stage, also for a failed request.
/// @param outAppearance Receives the accepted assignments on Success.
/// @param outReport Receives the failure explanation.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded for an oversized input;
///         OutOfMemory; or an executor failure.
[[nodiscard]] GenerationStatus TryCookHumanAppearance(const HumanAppearanceInputs& inputs,
                                                      const HumanFace& face,
                                                      GenerationCoordinator& inoutCoordinator,
                                                      GenerationTrace& inoutTrace,
                                                      HumanAppearance& outAppearance,
                                                      HumanAppearanceReport& outReport) noexcept;

/// @brief Copy a slot's mesh out of an accepted appearance.
/// @param accepted The accepted manifest of the coordinator that cooked the appearance.
/// @param slot The slot to read.
/// @param outMesh Replaced on true; unchanged on false.
/// @return False when the manifest holds no valid appearance geometry or an allocation fails.
[[nodiscard]] bool
TryReadHumanSlotMesh(const GenerationManifest& accepted, HumanSlot slot, HumanSlotMesh& outMesh) noexcept;

/// @brief Copy a texture out of an accepted appearance.
/// @param accepted The accepted manifest of the coordinator that cooked the appearance.
/// @param texture The texture to read.
/// @param outImage Replaced on true; unchanged on false.
/// @return False when the manifest holds no such texture or an allocation fails.
[[nodiscard]] bool
TryReadHumanTexture(const GenerationManifest& accepted, HumanTexture texture, HumanTextureImage& outImage) noexcept;

/// @brief Build the slot meshes of a transient expression without publishing anything.
///
/// The pose passes the TryPoseHumanFace checks first. Texture coordinates and vertex order match the accepted
/// meshes, so the accepted textures apply unchanged.
/// @param inputs The inputs that produced face. Maps and Appearance are not read.
/// @param pose `{"schema": 1, "expressions": {...}}`, at most MAX_HUMAN_FACE_POSE_BYTES.
/// @param face The accepted face from TryCookHumanFace for inputs.Face.
/// @param outMeshes Meshes in HumanSlot order; replaced on Success and unchanged on failure.
/// @param outReport Receives the failure explanation.
/// @return Success; InvalidInput or ConstraintFailed with outReport set; CapacityExceeded for an oversized input; or
///         OutOfMemory.
[[nodiscard]] GenerationStatus
TryPoseHumanAppearance(const HumanAppearanceInputs& inputs,
                       foundation::BorrowedView<const uint8> pose,
                       const HumanFace& face,
                       foundation::StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& outMeshes,
                       HumanAppearanceReport& outReport) noexcept;
} // namespace ludus::content::procedural
