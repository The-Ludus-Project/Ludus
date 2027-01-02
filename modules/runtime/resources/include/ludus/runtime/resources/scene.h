#pragma once

#include <ludus/content/content.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/runtime/resources/manager.h>

namespace ludus::resources
{
/// CPU-owned RGBA8 mip zero. Rows are tightly packed, top to bottom.
struct SceneTexture final
{
    uint32 Width = 0;                ///< Positive width, at most 4096 texels.
    uint32 Height = 0;               ///< Positive height, at most 4096 texels.
    foundation::Array<uint8> Pixels; ///< Exactly Width*Height*4 bytes; at most 16 MiB.
    /// Linear data (a v6 SceneMaterial::SurfaceTexture); false for sRGB colour textures.
    bool IsLinear = false;
};
/// Bounded counted UTF-8 source material name; inline materials may have an empty name.
using SceneMaterialName = content::Text<content::scene_format::MAX_MATERIAL_NAME_BYTES>;
/// Versioned RGB reflection, source optical parameters and authored emission.
struct SceneMaterial final
{
    uint32 Texture = ~uint32{0};          ///< Scene-local texture index; all ones means black untextured surface.
    bool Repeat = false;                  ///< Repeat UV addressing; false clamps at texture borders.
    float32 Metallic = 0;                 ///< Metallic fraction in [0,1].
    float32 Roughness = .5F;              ///< Perceptual roughness in [0.045,1], matching renderer admission.
    foundation::math::Vector3 Emission{}; ///< Linear RGB nits in v3; legacy scene-linear emission otherwise.
    bool IsEmissionTwoSided = true;       ///< Legacy v1/v2 defaults to two-sided; v3 uses its flags.
    bool HasEmissionPower = false;        ///< Resolve EmissionPower independently per placed Shape.
    uint64 AreaSourceId =
        0; ///< Stable emitter group ID; derived from material order in legacy bundles; zero for nonemitters.
    float32 EmissionPower = 0; ///< Total lumens after scale; zero without HasEmissionPower.
    /// Discard surface points whose base texture alpha is below AlphaCutoff (v5 ALPHA_MASKED).
    /// False before v5 and for opaque v5 materials, which ignore texture alpha.
    bool IsAlphaMasked = false;
    float32 AlphaCutoff = 0; ///< Masked threshold in [0,1]; zero when IsAlphaMasked is false.
    /// v6 linear surface map index (RG tangent normal, B roughness and A metallic multipliers),
    /// or all ones. It shares Texture's coordinates and addressing; see content::scene_format::MaterialRecordV6.
    uint32 SurfaceTexture = ~uint32{0};
    /// v6 sRGB emission colour map index whose RGB multiplies Emission, or all ones.
    uint32 EmissionTexture = ~uint32{0};
    /// World-space raster cliff tile width in metres, or zero for ordinary mesh UVs.
    float32 CliffRepeatMetres = 0;
    /// v22 layered terrain images (content::scene_format::TerrainLayerMapsRecord): scene-local texture indices, all
    /// set or all ones. Texture then holds a flat base colour for consumers that cannot blend layers.
    uint32 TerrainColorAtlas = ~uint32{0};
    uint32 TerrainSurfaceAtlas = ~uint32{0}; ///< Linear normal, roughness and metallic atlas of the same layers.
    uint32 TerrainControl = ~uint32{0};      ///< Linear control image, already checked by TryReadTerrainControl.
    float32 NormalScale = 0;                 ///< Tangent-normal strength in [0,8]; zero without a surface map.
    /// Original named material identity; empty for inline and legacy materials.
    SceneMaterialName Name;
    uint32 SourceIdentity = 0;                      ///< Source command index plus one; zero for legacy assets.
    foundation::math::Vector3 Reflectance{1, 1, 1}; ///< Linear RGB factor; legacy NO_TEXTURE remains black.
    /// Version 7 typed optical parameters. A version 12 MediumInterface material marks its objects as the closed
    /// boundary of an absorbing medium whose per-metre absorption is Scattering.K; such objects are not surfaces.
    /// Renderers reject the material, and RT1 reference captures take the boundary as a ReferenceMediumDescription.
    /// A version 13 HairCard material has zero Metallic; Scattering holds its strand direction, highlight shifts
    /// and weights (content::scene_format::GetHairCardParameters).
    /// A version 14 Skin material has zero Metallic, and Scattering.K holds its RGB scattering distance in metres.
    content::scene_format::MaterialScattering Scattering{};
    bool HasSourceMaterial = false; ///< Version 7 retains reflectance even without a texture.
    /// Version 11 closure program, valid when Scattering.Model is Program and zero-initialized otherwise.
    /// No renderer evaluates programs yet; installing such a material reports an invalid description.
    content::scene_format::MaterialProgram Program{};
    /// Version 18 keeps emission for direct Raster views and omits it from lights, bakes and ray transport.
    bool IsEmissionDisplayOnly = false;
};
/// Owned immutable CPU mesh arrays. Renderer installation copies these attributes.
struct SceneMesh final
{
    foundation::Array<foundation::math::Vector3> Positions; ///< Finite mesh-local positions.
    foundation::Array<foundation::math::Vector3> Normals;   ///< Finite nonzero authored shading normals.
    foundation::Array<foundation::math::Vector2> Texcoords; ///< Finite mip-zero texture coordinates.
    foundation::Array<foundation::math::Vector2>
        BakeTexcoords; ///< Stored v3 bake UVs; empty in v1/v2/v4, whose charts are implicit (see TryGetBakeChartUv).
    /// v6 mesh-local tangent XYZ and handedness W (+1/-1), or all zero where a vertex has none;
    /// empty before v6. Layout matches graphics::renderer::MeshDescription::Tangents.
    foundation::Array<foundation::math::Vector4> Tangents;
    foundation::Array<uint32> Indices; ///< Triangle list, bounded by Positions count.
};
/// Transient resolved binding; persist resource IDs in the level, never these indices.
struct SceneObject final
{
    uint32 Mesh = 0;                     ///< Index into SceneDefinition::Meshes.
    uint32 Material = 0;                 ///< Index into SceneDefinition::Materials.
    uint64 SourceId = 0;                 ///< Stable nonzero instance ID; derived from object order in legacy bundles.
    foundation::math::Affine3 Transform; ///< Finite nonsingular mesh-local to world transform.
};
/// Versioned authored analytic light kind, independent of renderer GPU types.
enum class SceneLightKind : uint8
{
    Directional = 0, ///< IntensityRgb is illuminance in lux.
    Point = 1,       ///< IntensityRgb is luminous intensity in candela.
    Spot = 2,        ///< Candela with cosine cone attenuation.
};
/// CPU-owned authored light in the fixed Rec.709 photometric proxy.
struct SceneLight final
{
    uint64 SourceId = 0;                         ///< Stable nonzero identity unique in Lights.
    SceneLightKind Kind = SceneLightKind::Point; ///< Selects intensity units and attenuation.
    bool IsEnabled = true;                       ///< Disabled source keeps authoring values without transporting light.
    foundation::math::Vector3 IntensityRgb{};    ///< Nonnegative finite lux or candela, up to 1e6 per channel.
    foundation::math::Vector3 PositionWorld{};   ///< Metres; zero for a directional light with an angular radius.
    foundation::math::Vector3 DirectionWorld{0, -1, 0}; ///< Nonzero outgoing direction; not necessarily normalized.
    float32 Range = 100;                                ///< Positive transport/shadow range in metres, at most 1e6.
    float32 InnerCos = .9F;                             ///< Full-intensity cone cosine in (-1,1].
    float32 OuterCos = .8F;                             ///< Zero-intensity cone cosine in (-1,InnerCos).
    /// Angular radius of a directional light's disk in radians, at most 0.5; zero for a parallel light and for
    /// other kinds. IntensityRgb stays the illuminance of the whole disk at normal incidence.
    float32 AngularRadiusRadians = 0;
};
/// Retained linear HDR source; workers decode without Qt, GPU calls or tone mapping.
struct SceneEnvironment final
{
    uint32 Width = 0;                ///< Equirectangular width; zero for constant radiance.
    uint32 Height = 0;               ///< Equirectangular height; zero for constant radiance.
    foundation::math::Vector3 Rgb{}; ///< RGB scale of Pixels, or constant nits when dimensions are zero.
    foundation::Array<foundation::math::Vector3> Pixels; ///< Width*Height finite nonnegative RGB nits, north-to-south.
};
/// Shape of a SceneAnalyticSurface, with the LUSCN record tags.
// NOLINTNEXTLINE(performance-enum-size): 32-bit LUSCN record tag.
enum class SceneAnalyticSurfaceKind : uint32
{
    Sphere = content::scene_format::ANALYTIC_SPHERE, ///< Unit sphere around the local origin; its outside is the front.
    Plane = content::scene_format::ANALYTIC_PLANE,   ///< Unbounded local plane z = 0; its +Z side is the front.
    HalfPlane = content::scene_format::ANALYTIC_HALF_PLANE,   ///< The half x >= 0 of that plane (LUSCN v23).
    PlanarMask = content::scene_format::ANALYTIC_PLANAR_MASK, ///< That plane outside Mask's openings (LUSCN v25).
};
/// Exact sphere, unbounded plane, half-plane or planar mask (LUSCN v21 and later). It has no mesh, and planes have no
/// bounds.
struct SceneAnalyticSurface final
{
    uint64 SourceId = 0; ///< Stable nonzero identity unique among AnalyticSurfaces and Objects.
    SceneAnalyticSurfaceKind Kind = SceneAnalyticSurfaceKind::Sphere; ///< Local shape.
    uint32 Material = 0;                                              ///< Index into SceneDefinition::Materials.
    foundation::math::Affine3 Transform{};    ///< Invertible local-to-world map; a sphere's radius is its scale.
    content::scene_format::PlanarMask Mask{}; ///< Valid openings of a PlanarMask; empty for every other kind.
};
/// Cooked foliage of one terrain (LUSCN v24). Its placements draw through SceneFoliagePart, never as SceneObject.
struct SceneFoliageSet final
{
    uint64 SourceId = 0;                     ///< Stable nonzero identity unique among FoliageSets.
    uint64 DomainId = 0;                     ///< Lattice domain Pages carries; part of every placement's identity.
    uint64 TerrainRevision = 0;              ///< Terrain revision Pages was cooked against.
    float32 SampleMetres = 1;                ///< Horizontal metres per terrain sample.
    foundation::math::Vector3 OriginWorld{}; ///< World position of the lattice origin at height zero, in metres.
    foundation::Array<uint8> Pages;          ///< One LUFOL page set, already validated against the two IDs above.
};
/// Mesh part drawn at every placement of one species variant (LUSCN v24).
struct SceneFoliagePart final
{
    uint64 SpeciesKey = 0;   ///< Species key in the set's page set.
    uint32 Set = 0;          ///< Index into SceneDefinition::FoliageSets.
    uint32 Variant = 0;      ///< Variant index of the species.
    uint32 Mesh = 0;         ///< Index into SceneDefinition::Meshes.
    uint32 Material = 0;     ///< Index into SceneDefinition::Materials.
    uint32 LodMesh = 0;      ///< Coarse mesh index; equals Mesh when LodPixels is zero.
    float32 LodPixels = 0;   ///< Projected diameter in pixels below which LodMesh is drawn; zero keeps Mesh.
    bool IsCosmetic = false; ///< Whether camera density may thin the placements.
};
/// Fully resident initial reference profile. Independent of Qt, source formats and GPU handles.
/// Decode on a worker, then publish immutable storage on the Manager control owner.
/// Runtime reconstruction uses exact project artifact revisions; no source parser is called.
struct SceneDefinition final
{
    // Counts are bounded by the bundle version's content::scene_format::GetBundleLimits:
    // the resident reference profile (versions 1-4) or the assembly profile (versions 5-11).
    foundation::Array<SceneTexture> Textures;   ///< Textures; 32 MiB (v1-v4) or 352 MiB (v5-v11) combined pixels.
    foundation::Array<SceneMaterial> Materials; ///< Distinct materials; at most 8 (v1-v4) or 256 (v5).
    foundation::Array<SceneMesh> Meshes;        ///< Distinct meshes; at most 6 (v1-v4) or 256 (v5).
    foundation::Array<SceneObject> Objects;     ///< Independent instances; at most 128 (v1-v4) or 1024 (v5).
    foundation::Array<SceneLight> Lights;       ///< At most 128 analytic sources; empty for legacy bundles.
    foundation::Array<SceneAnalyticSurface> AnalyticSurfaces; ///< At most MAX_ANALYTIC_SURFACES; empty before v21.
    foundation::Array<SceneFoliageSet> FoliageSets;           ///< At most MAX_FOLIAGE_SETS; empty before v24.
    foundation::Array<SceneFoliagePart> FoliageParts;         ///< At most MAX_FOLIAGE_PARTS; empty before v24.
    SceneEnvironment Environment;                             ///< Authored environment; black for legacy bundles.
    foundation::math::Vector3 Eye;                            ///< Authored perspective pinhole in world units.
    foundation::math::Vector3 Target;                         ///< Finite look-at target distinct from Eye.
    foundation::math::Vector3 Up; ///< Camera up direction not parallel to its forward direction.
    float32 VerticalFov = 1;      ///< Perspective vertical field of view in radians, in (0,pi).
    /// Decode LUSCN01 versions one through twenty-four little-endian interchange, at most 64 MiB for versions one to
    /// four and 576 MiB for later versions (BundleLimits::BundleBytes). No file I/O or source
    /// import. Failure preserves output; allocation failures return OutOfMemory. The caller owns all resulting arrays
    /// and must keep them immutable while any adapter/lease references them.
    [[nodiscard]] static Status Decode(const uint8* bytesOrNull, usize count, SceneDefinition& outScene) noexcept;
    /// Known owned array bytes, excluding allocator metadata and driver allocations.
    [[nodiscard]] uint64 Bytes() const noexcept;
    /// Deep-copy every array and value into outScene, for a caller that derives a new immutable
    /// definition (for example with edited object transforms) while this one stays shared.
    /// @param outScene Replaced on success; a different object than this definition.
    /// @return Ok, or OutOfMemory when an allocation fails; failure preserves outScene.
    [[nodiscard]] Status TryCopyTo(SceneDefinition& outScene) const noexcept;
};
/// Aggregate CPU scene adapter for the fully resident profile; GPU ownership is separate.
/// Uses one prevalidated immutable definition borrowed from its composition owner. The owner
/// keeps it alive through Manager::Shutdown returning Ok. No I/O, decoder, allocation or waits
/// occur in callbacks. The renderer copies geometry/textures and owns submitted-use retirement.
/// This aggregate is a transient render binding, not the project catalog's per-asset graph.
class SceneDefinitionAdapter final
{
public:
    /// Construct an unbound context without allocation.
    SceneDefinitionAdapter() noexcept = default;
    /// Release control storage. @pre Every manager using Descriptor has drained Shutdown (Ok).
    ~SceneDefinitionAdapter() noexcept;
    /// Context identities cannot be copied.
    SceneDefinitionAdapter(const SceneDefinitionAdapter&) = delete;
    /// Context identities cannot be assigned.
    SceneDefinitionAdapter& operator=(const SceneDefinitionAdapter&) = delete;
    /// Bind a predecoded scene and an exact derived snapshot ID. An initialized adapter
    /// cannot be rebound. @pre scene is an unchanged successful Decode result. Type must be CookedScene; invalid input
    /// preserves the adapter.
    [[nodiscard]] Status Initialize(const content::Resource& resource, const SceneDefinition& scene) noexcept;
    /// Copied callback table; CPU bytes remain composition-owned, outside manager reservations.
    /// @pre Initialize succeeded; adapter and scene outlive the manager and its leases.
    [[nodiscard]] Adapter Descriptor() noexcept;

private:
    struct State;
    State* mState = nullptr;
    static uint64 Epoch(void* context) noexcept;
    static Status Begin(void* context, const content::Resource& resource, void*& candidate) noexcept;
    static Status Poll(void* context, void* candidate, const void*& payload) noexcept;
    static void Cancel(void* context, void* candidate) noexcept;
    static Status Retire(void* context, void* candidate) noexcept;
    static Status Validate(void* context, const void* payload) noexcept;
};
} // namespace ludus::resources
