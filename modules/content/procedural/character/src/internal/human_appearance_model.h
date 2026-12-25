#pragma once

#include "human_face_model.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/character/human_appearance.h>

// Private H3 surface model shared by the parser (human_appearance_model.cpp), the geometry and texture evaluation
// (human_appearance_surface.cpp) and the cook's stages (human_appearance.cpp).
// Contract: docs/architecture/human-character-generation.md#h3-surfaces.

namespace ludus::content::procedural::human
{
/// Parts of `surface-mesh.json`; the eyes are generated from the H2 globes.
inline constexpr usize SKIN_PART = 0;
inline constexpr usize TEETH_PART = 1;
inline constexpr usize GUMS_PART = 2;
inline constexpr usize SURFACE_PART_COUNT = 3;
/// Most family vertices and face features one render vertex blends.
inline constexpr usize MAX_SURFACE_ANCHORS = 4;
/// Colour channels of a cooked texture and of a PPM map.
inline constexpr uint32 COLOR_CHANNELS = 3;
/// Points compared along each seam edge.
inline constexpr usize SEAM_SAMPLES = 5;
/// Largest encoded texel value.
inline constexpr float64 TEXEL_RANGE = 255;

/// A UV pair; V runs down the image.
struct TextureCoordinate final
{
    float64 U = 0;
    float64 V = 0;
};

/// A render vertex: an affine blend of anchors plus an offset in metres. Anchors number the family vertices first,
/// then the face features in HumanFaceFeature order.
struct SurfaceVertex final
{
    TextureCoordinate Uv;
    Vector3d Offset;
    StaticArray<uint32, MAX_SURFACE_ANCHORS> Anchors{};
    StaticArray<float64, MAX_SURFACE_ANCHORS> Weights{};
    uint32 AnchorCount = 0;
};

/// One part of the render surface.
struct SurfacePart final
{
    foundation::Array<SurfaceVertex> Vertices;
    foundation::Array<Triangle> Triangles;
};

/// A declared texture map.
struct SurfaceMap final
{
    ResourceId Id;
    ResourcePath File;
    ResourceId UvRevision;
    bool IsSrgb = false;
    uint32 Size = 0;
    uint32 Channels = 0;
    GenerationDigest Content;
};

/// A skin tone: linear pigmentation and its scattering distance per channel in metres.
struct SurfaceTone final
{
    ResourceId Id;
    Vector3d BaseColor;
    Vector3d ScatteringDistance;
};

/// A local detail: where its mask is one at full strength, the pigmentation is multiplied by the tint.
struct SurfaceDetail final
{
    ResourceId Id;
    uint32 Map = 0;
    Vector3d Tint;
    float64 Maximum = 0;
};

/// An iris choice.
struct SurfaceIris final
{
    ResourceId Id;
    uint32 Map = 0;
};

/// A tooth or gum choice.
struct SurfaceMouthColor final
{
    ResourceId Id;
    Vector3d BaseColor;
    float64 Roughness = 0;
};

/// Declared limits of the UV layout, the textures and the shaped surface.
struct SurfaceTolerances final
{
    float64 MinimumMetresPerUv = 0;
    float64 MaximumMetresPerUv = 0;
    float64 ColorSeam = 0;
    float64 RoughnessSeam = 0;
    float64 NormalSeamDegrees = 0;
    float64 MinimumNormalAlignment = 0;
};

/// A validated `surface.json` with its layout.
struct SurfaceModel final
{
    ResourceId Surface;
    uint64 Revision = 0;
    ResourceId Family;
    uint64 FamilyRevision = 0;
    ResourceId Face;
    uint64 FaceRevision = 0;
    GenerationDigest Topology;
    GenerationDigest Layout;
    GenerationDigest UvContent;
    ResourceId UvRevision;
    ResourceId EyeUvRevision;
    MessageText Attribution;
    MessageText License;
    foundation::Array<SurfaceMap> Maps;
    uint32 RoughnessMap = 0;
    uint32 NormalMap = 0;
    foundation::Array<SurfaceTone> Tones;
    foundation::Array<SurfaceDetail> Details;
    foundation::Array<SurfaceIris> Irises;
    foundation::Array<SurfaceMouthColor> Teeth;
    foundation::Array<SurfaceMouthColor> Gums;
    float64 EyeRoughness = 0;
    HumanEyeOptics Eye;
    SurfaceTolerances Tolerances;
    StaticArray<SurfacePart, SURFACE_PART_COUNT> Parts;
};

/// A parsed appearance recipe: indices into the surface's palettes and detail strengths in `detailOrder`.
struct AppearanceChoices final
{
    uint32 Tone = 0;
    StaticArray<float64, MAX_HUMAN_DETAILS> Strengths{};
    uint32 LeftIris = 0;
    uint32 RightIris = 0;
    uint32 Teeth = 0;
    uint32 Gums = 0;
};

/// The first check a layout, mesh or texture failed.
struct AppearanceFailure final
{
    HumanAppearanceIssue Issue = HumanAppearanceIssue::None;
    uint32 Element = 0;
    uint32 OtherElement = 0;
    float64 Value = 0;
    float64 Limit = 0;
};

/// An orthonormal tangent frame; Tangent follows +U and Bitangent runs up the image.
struct SurfaceFrame final
{
    Vector3d Tangent;
    Vector3d Bitangent;
    Vector3d Normal;
};

/// The two sides of one point on a UV seam.
struct SeamSample final
{
    TextureCoordinate First;
    TextureCoordinate Second;
    SurfaceFrame FirstFrame;
    SurfaceFrame SecondFrame;
    uint32 FirstVertex = 0;
    uint32 SecondVertex = 0;
};

/// A checked UV layout measured on the neutral family.
struct SurfaceLayout final
{
    foundation::Array<SeamSample> Seams;
    float64 MinimumMetresPerUv = 0;
    float64 MaximumMetresPerUv = 0;
};

/// Texels of one map without its header. The view borrows the supplied file.
struct MapTexels final
{
    Input Texels;
    uint32 Size = 0;
    uint32 Channels = 0;
};

// Parsing and canonical encoding (human_appearance_model.cpp).

/// Parse a valid ID; false otherwise.
bool TryReadResourceId(JsonValue value, ResourceId& outId) noexcept;
/// Parse a finite number in [minimum, maximum].
bool TryReadInRange(JsonValue value, float64 minimum, float64 maximum, float64& outValue) noexcept;
/// Parse three numbers in [0, 1].
bool TryReadColor(JsonValue value, Vector3d& outColor) noexcept;
/// Parse bounded readable text.
bool TryReadMessage(JsonValue value, MessageText& outText) noexcept;
/// Whether a file is a plain relative path without parent references, backslashes or a drive.
bool IsPortableFile(std::string_view file) noexcept;
/// Parse a `maps` object.
bool TryReadMaps(JsonValue maps, foundation::Array<SurfaceMap>& outMaps) noexcept;
/// Validate the face inputs, re-evaluate the identity and require it to match the accepted face.
GenerationStatus ReadShapedFace(const HumanFaceInputs& inputs,
                                const HumanFace& face,
                                FaceInputs& outFace,
                                FaceSurface& outShaped,
                                HumanAppearanceReport& outReport) noexcept;

/// Parse `surface.json` without its layout. Fills outReport on a domain failure.
GenerationStatus
TryReadSurfaceManifest(Input surface, SurfaceModel& outModel, HumanAppearanceReport& outReport) noexcept;
/// Parse the surface and its layout and check both against the face they were authored for.
GenerationStatus TryReadSurface(Input surface,
                                const FaceInputs& face,
                                Input layout,
                                SurfaceModel& outModel,
                                HumanAppearanceReport& outReport) noexcept;
/// Parse a recipe against the surface's palettes. Fills outReport on a domain failure.
GenerationStatus TryReadAppearance(Input recipe,
                                   const SurfaceModel& surface,
                                   AppearanceChoices& outChoices,
                                   HumanAppearanceReport& outReport) noexcept;
/// Split a binary PGM or PPM with the declared size and channels into header and texels; false otherwise.
bool TryReadMapTexels(Input file, uint32 size, uint32 channels, MapTexels& outTexels) noexcept;
/// Write a surface part: its vertices and triangles.
void WriteSurfacePart(const SurfacePart& part, GenerationByteWriter& inoutWriter) noexcept;
/// Decode WriteSurfacePart with anchors below anchorLimit; false for malformed bytes.
bool TryReadSurfacePart(GenerationByteReader& inoutReader, usize anchorLimit, SurfacePart& outPart) noexcept;
/// Write a count and positions.
void WritePoints(const foundation::Array<Vector3d>& points, GenerationByteWriter& inoutWriter) noexcept;
/// Decode WritePoints with at most countLimit finite positions.
bool TryReadPoints(GenerationByteReader& inoutReader,
                   usize countLimit,
                   foundation::Array<Vector3d>& outPoints) noexcept;

// Evaluation (human_appearance_surface.cpp).

/// The first vertex with the same binding per vertex, so both sides of a UV seam share one group. False on allocation
/// failure.
bool TryGroupVertices(const SurfacePart& part, foundation::Array<uint32>& outGroups) noexcept;
/// The angle at a corner of a triangle in radians.
float64 ComputeCornerAngle(const foundation::Array<Vector3d>& points, const Triangle& triangle, usize corner) noexcept;
/// The radius of LeftGlobe or RightGlobe as in HumanFaceMeasurements: the mean distance to its canthi.
float64 MeasureGlobeRadius(const foundation::Array<Vector3d>& features, HumanFaceFeature globe) noexcept;

/// Anchor positions in SurfaceVertex::Anchors order: the surface, then the features. False on allocation failure.
bool TryJoinAnchors(const foundation::Array<Vector3d>& points,
                    const foundation::Array<Vector3d>& features,
                    foundation::Array<Vector3d>& outAnchors) noexcept;
/// Blend every vertex of a part; false on allocation failure.
bool TryEvaluatePart(const SurfacePart& part,
                     const foundation::Array<Vector3d>& anchors,
                     foundation::Array<Vector3d>& outPoints) noexcept;
/// Build a part's render mesh with normals that stay smooth across UV seams; false on allocation failure.
bool TryBuildPartMesh(const SurfacePart& part,
                      const foundation::Array<Vector3d>& anchors,
                      HumanSlotMesh& outMesh) noexcept;
/// Build an eyeball around its centre with the front projection of the Eye material model; false on allocation
/// failure.
bool TryBuildGlobeMesh(Vector3d center, float64 radius, HumanSlotMesh& outMesh) noexcept;
/// Build all five slot meshes from evaluated surface positions and features; false on allocation failure.
bool TryBuildSlotMeshes(const StaticArray<SurfacePart, SURFACE_PART_COUNT>& parts,
                        const foundation::Array<Vector3d>& points,
                        const foundation::Array<Vector3d>& features,
                        StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& outMeshes) noexcept;
/// Smallest cosine between the skin's shaped and neutral triangle normals, failing below limit. False on allocation
/// failure.
bool TryCheckOrientation(const SurfacePart& skin,
                         const foundation::Array<Vector3d>& neutralAnchors,
                         const foundation::Array<Vector3d>& shapedAnchors,
                         float64 limit,
                         float64& outAlignment,
                         AppearanceFailure& outFailure) noexcept;
/// Check the skin's UV orientation, overlap and scale and collect its seams. False on allocation failure.
bool TryBuildLayout(const SurfacePart& skin,
                    const foundation::Array<Vector3d>& neutralAnchors,
                    const SurfaceTolerances& tolerances,
                    SurfaceLayout& outLayout,
                    AppearanceFailure& outFailure) noexcept;
/// Largest difference of any channel between the two sides of a seam, in encoded units of the full range.
float64
MeasureColorSeam(const foundation::Array<SeamSample>& seams, const MapTexels& texels, SeamSample& outWorst) noexcept;
/// Largest angle in degrees between the two sides' object-space normals.
float64
MeasureNormalSeam(const foundation::Array<SeamSample>& seams, const MapTexels& texels, SeamSample& outWorst) noexcept;
} // namespace ludus::content::procedural::human
