#pragma once

#include <ludus/content/scene_format/material.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/content/scene_format/terrain_layers.h>

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/environment.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/lighting_layout.h>
#include <ludus/graphics/renderer/materials.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer
{
struct FoliageWindDescription;
namespace internal
{
struct Access;
}
/// Immutable caster snapshot, light projections and rendered RGBA8 depth atlas.
/// Release detaches ownership; lit materials retain this exact incarnation.
struct ShadowAtlas final
{
public:
    /// Whether both name the same atlas incarnation.
    [[nodiscard]] constexpr bool operator==(const ShadowAtlas&) const noexcept = default;

private:
    ludus::foundation::uint64 Owner = 0, Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Grants private access to the renderer incarnation.
    friend struct internal::Access;
};
/// Resolve RGB emission color and total lumens to nits for one placed emitter.
/// Uses the Renderer Rec.709 photometric proxy and world area in square metres;
/// two-sided emitters split total power across both sides. Finite nonnegative color,
/// power and positive area are required. Invalid/out-of-profile values preserve outEmission.
[[nodiscard]] rhi::RasterStatus ResolveMeshEmissionPower(foundation::math::Vector3 color,
                                                         foundation::float32 lumens,
                                                         foundation::float64 areaWorld,
                                                         bool isTwoSided,
                                                         foundation::math::Vector3& outEmission) noexcept;
/// Number of corners in a triangle emitter.
inline constexpr ludus::foundation::usize AREA_TRIANGLE_CORNERS = 3;
/// Bounded deterministic quadrature, trading near-field accuracy for raster cost.
enum class AreaLightQuadrature : ludus::foundation::uint8
{
    Centroid,   ///< One sample at the centroid; coarse near-field approximation.
    ThreePoint, ///< Three symmetric barycentric samples, each with area/3 weight.
};
/// Finite world-space Lambertian triangle emitter; power must be resolved first.
struct TriangleAreaLightDescription final
{
    ludus::foundation::StaticArray<ludus::foundation::math::Vector3, AREA_TRIANGLE_CORNERS>
        PositionsWorld{};                        ///< Winding defines outward emitting normal; metres.
    ludus::foundation::math::Vector3 Emission{}; ///< Nonnegative RGB nits, each channel at most 10000.
    ludus::foundation::uint64 FirstSampleSourceId =
        0; ///< Nonzero base ID; consecutive IDs must fit uint64 and be unique in the final light list.
    ludus::foundation::float32 Range = 100; ///< Smooth transport/shadow range in metres, [.01,1e6].
    bool IsTwoSided = false;                ///< Whether both geometric sides emit.
    AreaLightQuadrature Quadrature = AreaLightQuadrature::Centroid; ///< Declared integration approximation.
};
/// Owned fixed-capacity output; no allocation, retained pointers or GPU resources.
struct AreaLightSamples final
{
    ludus::foundation::StaticArray<DirectLight, AREA_TRIANGLE_CORNERS>
        Lights{};                        ///< Valid prefix of quadrature samples.
    ludus::foundation::uint32 Count = 0; ///< One or three samples on success.
};
/// Expand a nondegenerate finite triangle into weighted Lambertian samples.
/// Returns CapacityExceeded if radiance*sample area exceeds the direct-light
/// intensity budget; malformed inputs return InvalidDescription. All failures
/// preserve outSamples. This quadrature does not reproduce finite-source soft
/// shadows exactly; each sample needs six cube shadow faces for visibility.
[[nodiscard]] rhi::RasterStatus BuildTriangleAreaLights(const TriangleAreaLightDescription& description,
                                                        AreaLightSamples& outSamples) noexcept;
/// One connected planar source patch; triangle tessellation does not change its
/// area-weighted centroid or emitted power. Borrowed inputs are consumed synchronously.
struct PlanarAreaLightDescription final
{
    ludus::foundation::BorrowedView<const ludus::foundation::math::Vector3>
        PositionsMesh; ///< Finite mesh-local positions; borrowed for this call.
    ludus::foundation::BorrowedView<const ludus::foundation::uint32>
        Indices; ///< Triangle list with consistent outward winding; producer guarantees one connected patch.
    ludus::foundation::math::Affine3
        MeshToWorld{};                           ///< Finite nonsingular transform; areas are computed in world metres.
    ludus::foundation::math::Vector3 Emission{}; ///< Resolved RGB nits, each channel in [0,10000].
    ludus::foundation::uint64 SourceId = 0;      ///< Unique nonzero proxy identity.
    ludus::foundation::float32 Range = 100;      ///< Smooth attenuation/shadow range in metres.
    bool IsTwoSided = false;                     ///< Emit from both geometric sides.
};
/// Construct one tessellation-independent centroid quadrature sample. Validate
/// bounds, nondegeneracy, consistent normals and coplanarity within 0.1 mm plus
/// FP32 coordinate error. Centroid must lie inside one supplied triangle;
/// unsupported curved/disjoint/concave-centroid sources preserve outLight.
/// Connectivity is a producer contract, not a topology proof. Near-field light
/// shape and soft shadows are approximated; report this declared quality profile.
[[nodiscard]] rhi::RasterStatus BuildPlanarAreaLight(const PlanarAreaLightDescription& description,
                                                     DirectLight& outLight) noexcept;
/// Cube projection count per point or area sample.
inline constexpr ludus::foundation::uint32 POINT_SHADOW_FACES = 6;
/// Build a conventional-depth 90-degree point-light projection, faces in order
/// +X,-X,+Y,-Y,+Z,-Z. Distances are metres, with 0 < nearDistance < farDistance.
/// Invalid/nonrepresentable input preserves outWorldToClip; no allocation.
[[nodiscard]] rhi::RasterStatus BuildPointShadowMatrix(ludus::foundation::math::Vector3 positionWorld,
                                                       ludus::foundation::uint32 face,
                                                       ludus::foundation::float32 nearDistance,
                                                       ludus::foundation::float32 farDistance,
                                                       ludus::foundation::math::Matrix4& outWorldToClip) noexcept;
/// Validate up to 128 lights and retain the eight smallest unique SourceIds.
/// No allocation; invalid/count overflow preserves output. Saturation succeeds with Dropped.
[[nodiscard]] rhi::RasterStatus
SelectDirectLights(const DirectLight* lights, ludus::foundation::usize count, LightSelection& output) noexcept;
/// Validate/normalize and copy every one of at most 128 unique lights in SourceId
/// order. No saturation or allocation; failure preserves output. Used by explicit
/// reference transport, where silently dropping illumination would change the integral.
[[nodiscard]] rhi::RasterStatus
NormalizeDirectLights(const DirectLight* lights, ludus::foundation::usize count, LightSelection& output) noexcept;
/// Validate every one of at most MAX_PANEL_LUMINAIRES panel luminaires against the PanelLuminaire ranges, make each
/// frame orthonormal (tangent normalized, bitangent made perpendicular to it) and copy them in SourceId order.
/// @param luminairesOrNull Borrowed for the call; may be null only when count is zero.
/// @param count Number of submitted luminaires.
/// @param outSelection Replaced on success.
/// @return Ready; CapacityExceeded above MAX_PANEL_LUMINAIRES; InvalidDescription for a value out of range, a zero or
/// duplicate SourceId, or a degenerate frame. No allocation; failure preserves outSelection.
[[nodiscard]] rhi::RasterStatus NormalizePanelLuminaires(const PanelLuminaire* luminairesOrNull,
                                                         ludus::foundation::usize count,
                                                         PanelLuminaireSelection& outSelection) noexcept;
/// Largest absolute grid bound coordinate in metres for the portable clustered profile.
inline constexpr foundation::float32 MAX_CLUSTER_COORDINATE = 1000000;
/// Minimum grid extent per axis in metres; prevents unstable reciprocal cell sizes.
inline constexpr foundation::float32 MIN_CLUSTER_EXTENT = 0.01F;
/// Maximum grid extent per axis in metres.
inline constexpr foundation::float32 MAX_CLUSTER_EXTENT = 2 * MAX_CLUSTER_COORDINATE;
/// Regular 8x8x8 grid in a rigidly transformed space, independent of opaque depth.
struct LightClusterDescription final
{
    /// World-to-grid rigid transform; columns must be orthonormal within 1e-5.
    ludus::foundation::math::Affine3 WorldToGrid{};
    /// Finite grid-space bounds in meters, each extent [0.01,2000000].
    /// Surfaces outside this box evaluate the full admitted light list.
    ludus::foundation::math::Aabb3 Bounds{{-10, -10, -10}, {10, 10, 10}};
};
/// Inspectable CPU assignment, copied on success; no resource ownership or allocation.
struct LightClusters final
{
    /// All admitted normalized lights in ascending SourceId order, at most 128.
    DirectLight Lights[MAX_DIRECT_LIGHTS]{};
    /// Initialized light count; assignment never drops admitted lights.
    ludus::foundation::uint32 Count = 0;
    /// Cell counts, capped at 32; x varies fastest, then y, then z.
    ludus::foundation::uint8 Counts[512]{};
    /// Cells with more than 32 intersections. The renderer's own texture gives such a cell an exact light mask;
    /// a shader reading Texels evaluates the full list.
    bool Overflow[512]{};
    /// Fixed-stride indices plus one; zero terminates. Overflow starts with 255.
    /// Uploaded as a nearest-sampled 64x64 RGBA8 texture (32 bytes per cell).
    ludus::foundation::uint8 Texels[16384]{};
    /// Number of overflow cells, explicitly reported rather than dropping lights.
    ludus::foundation::uint32 OverflowCells = 0;
    /// Written cell/light intersections, at most 512*32.
    ludus::foundation::uint32 Assignments = 0;
};
/// Validate and normalize up to 128 unique lights, then assign conservative sphere/AABB lists.
/// Directional lights intersect every cell; spot cones use their enclosing range sphere.
/// No occupied-depth or normal rejection. Failure preserves output; no allocation.
[[nodiscard]] rhi::RasterStatus BuildLightClusters(const LightClusterDescription& description,
                                                   const DirectLight* lightsOrNull,
                                                   ludus::foundation::usize count,
                                                   LightClusters& outClusters) noexcept;
/// Metadata accompanying one baked irradiance chart; no runtime bake or chart packing.
struct BakedLighting final
{
    /// Ready single-mip linear Rgba8Unorm chart with replicated gutters; null declares environment fallback.
    /// Triangle charts also accept signed Rgba16Float, which must be filterable on the device.
    rhi::TextureHandle Texture{};
    /// Linear irradiance multiplier in [0,10000]. Signed texels can extend the RGB range beyond [0,1]
    /// outside the triangle; covered points must still decode to nonnegative irradiance.
    ludus::foundation::math::Vector3 Scale{1, 1, 1};
    /// Bake UV scale XY and offset ZW, selecting at least two interior texel centers per axis.
    /// Bounds must leave a replicated gutter texel plus half a texel on every side (1e-6 UV rounding tolerance).
    ludus::foundation::math::Vector4 UvTransform{1, 1, 0, 0};
    /// True selects independent guttered triangle charts from SceneFormat helpers,
    /// with power-of-two dimensions up to 4096, identity UvTransform and no mipmaps. False retains the legacy
    /// subrectangle transform admission. The producer must replicate each chart's gutter texels.
    bool AreTriangleChartsEnabled = false;
    /// True declares static area direct diffuse in this chart; do not also submit
    /// raster area samples for its diffuse term. Analytic direct stays raster.
    bool HasStaticAreaDirect = false;
    /// Exact nonzero source identity and authoring revisions required for bake validity.
    ludus::foundation::uint64 SourceId = 0;
    /// Scene bake revision; SceneItem must supply the same value.
    ludus::foundation::uint64 SceneRevision = 0;
    /// Cook dependency revision/hash; SceneItem must supply the same value.
    ludus::foundation::uint64 DependencyRevision = 0;
    /// Exact local-to-world used by the bake; moved objects use environment fallback.
    ludus::foundation::math::Affine3 Transform{};
    /// Optional baked direct-light identity; replace that light's diffuse term only for valid bakes.
    /// Zero selects no light here. HasStaticAreaDirect separately declares area diffuse, and
    /// LitMaterialDescription::BakedDirectLightIds selects additional analytic lights.
    ludus::foundation::uint64 DirectLightId = 0;
    /// Add the valid chart's diffuse irradiance to live environment irradiance. False replaces it.
    bool ShouldAddToEnvironment = false;
    /// Compares every value; texture handles compare by identity.
    [[nodiscard]] constexpr bool operator==(const BakedLighting&) const noexcept = default;
};
/// Largest supported number of sample points on each axis of an irradiance volume.
inline constexpr ludus::foundation::uint32 MAX_GI_PROBE_AXIS_COUNT = 12;
/// Smallest allowed distance between adjacent probes, in metres.
inline constexpr ludus::foundation::float64 MIN_GI_PROBE_SPACING_METRES = .1;
/// Largest allowed distance between adjacent probes, in metres.
inline constexpr ludus::foundation::float64 MAX_GI_PROBE_SPACING_METRES = 100;

/// Number of spatial axes in a probe grid.
inline constexpr ludus::foundation::usize GI_PROBE_DIMENSIONS = 3;

/// Axis-aligned, uniformly spaced world-space grid. Zero counts disable the bake when all three are zero.
struct GiProbeGrid final
{
    /// World-space position of the grid's first probe, in metres.
    ludus::foundation::math::Vector3 OriginWorld{};
    /// Distance between adjacent probes, in metres.
    ludus::foundation::float32 Spacing = 1;
    /// Probe counts on the X, Y and Z axes. Enabled grids require 2 through MAX_GI_PROBE_AXIS_COUNT on each axis.
    ludus::foundation::StaticArray<ludus::foundation::uint32, GI_PROBE_DIMENSIONS> Counts{};
    /// Compares every value.
    [[nodiscard]] constexpr bool operator==(const GiProbeGrid&) const noexcept = default;
};

/// Accepts a disabled grid or an enabled grid with representable bounds and supported counts and spacing.
[[nodiscard]] bool IsGiProbeGridValid(const GiProbeGrid& grid) noexcept;

/// Check that a saved or uploaded atlas has the exact width and height in texels for an enabled grid.
/// Invalid or disabled grids have no atlas and always return false.
[[nodiscard]] bool HasGiProbeAtlasExtent(const GiProbeGrid& grid,
                                         ludus::foundation::uint32 width,
                                         ludus::foundation::uint32 height) noexcept;

/// Ready sampled volume for authored lit materials without a chart.
struct BakedGiProbeVolume final
{
    /// Ready RGBA8Unorm one-mip atlas returned by the static lighting bake, retained through a texture view.
    rhi::TextureHandle Texture{};
    /// World-space sampling grid that produced the atlas.
    GiProbeGrid Grid{};
    /// Scalar multiplier for normalized linear RGB irradiance, in the renderer's irradiance units.
    ludus::foundation::float32 IrradianceScale = 0;
    /// Compares every value; texture handles compare by identity.
    [[nodiscard]] constexpr bool operator==(const BakedGiProbeVolume&) const noexcept = default;
};

/// Diagnostic output selected by the debug-view lit recipes (`renderer_lit_debug`,
/// `renderer_clustered_authored_debug`). Ordinary lit programs ignore it and shade normally.
/// Debug colours are pre-compensated for RasterViewport's PBR Neutral (ToneCurve::PbrNeutral) + sRGB
/// presentation at exposure one (InvertPbrNeutral), so they display as described; RGBA8 scene targets clip scene values
/// above one, which limits a white debug colour to 0.87 display-linear.
enum class MaterialDebugView : ludus::foundation::uint8
{
    /// Ordinary lit shading.
    None = MATERIAL_DEBUG_VIEW_NONE,
    /// Shaded world-space normal mapped from [-1,1] to [0,1] RGB.
    NormalWorld = MATERIAL_DEBUG_VIEW_NORMAL_WORLD,
    /// Camera distance mapped linearly over ViewDescription::DebugDepthRange, near dark purple to far yellow on the
    /// viridis ramp.
    LinearDepth = MATERIAL_DEBUG_VIEW_LINEAR_DEPTH,
    /// Perceptual roughness after surface-map scaling, as grey.
    Roughness = MATERIAL_DEBUG_VIEW_ROUGHNESS,
    /// Metallic fraction after surface-map scaling, as grey.
    Metallic = MATERIAL_DEBUG_VIEW_METALLIC,
    /// Fractional mesh UV0 as red (U) and green (V).
    TexcoordUv = MATERIAL_DEBUG_VIEW_TEXCOORD_UV,
    /// Direct lights with a nonzero shadowed contribution at the pixel, as a viridis
    /// ramp saturating at MATERIAL_DEBUG_LIGHT_COUNT_SATURATION; dark purple means no direct light.
    LightCount = MATERIAL_DEBUG_VIEW_LIGHT_COUNT,
    /// Light grey brightening as the surface faces the camera. Draws triangle edges only when the material's
    /// program was prewarmed with rhi::RasterFillMode::Lines; a solid program fills triangles in that colour.
    Wireframe = MATERIAL_DEBUG_VIEW_WIREFRAME,
    /// Draw light edges over dark, depth-writing faces. Use solid fill and supply (0,0), (1,0), (0,1)
    /// per triangle in MeshDescription::BakeTexcoords in place of a lighting chart.
    OpaqueWireframe = MATERIAL_DEBUG_VIEW_OPAQUE_WIREFRAME,
    /// Linear base colour after textures, layered terrain blending, tint and vertex colour, without lighting. The
    /// presentation shows it with only its sRGB encoding, up to 0.995 linear.
    BaseColor = MATERIAL_DEBUG_VIEW_BASE_COLOR,
};
/// Immutable unlit base schema plus the L4 metallic/roughness lighting terms.
struct LitMaterialDescription final
{
    // Compare a new field in internal::AreLitMaterialsEqual too, or scenes keep materials made from its old value.
    /// Base texture, tint, alpha and sampler retain the L3 contracts.
    MaterialDescription Surface{};
    /// Legacy metallic fraction in [0,1]; ignored by typed diffuse/conductor reference evaluation.
    ludus::foundation::float32 Metallic = 0;
    /// Legacy/raster perceptual roughness in [0.045,1]; typed conductor/coating reference uses Scattering alpha.
    ludus::foundation::float32 Roughness = 0.5F;
    /// Optional ready sampled Rgba8Unorm surface map: RG encodes tangent normal XY
    /// as 2*channel-1; positive Z is reconstructed. B multiplies perceptual roughness
    /// (floored at 0.045), A multiplies metallic. Typed conductor/coating reference keeps its constant
    /// Scattering alpha and ignores these two multipliers; normal mapping still applies.
    /// It shares Surface UV/sampler/LOD.
    /// Requires renderer_surface.slang or renderer_clustered_surface.slang; other
    /// programs return Unsupported. Null preserves the constant surface model.
    /// Creation retains the exact view; the caller may destroy its texture owner.
    /// Reference captures require retained CPU bytes for the selected capture mip.
    rhi::TextureHandle SurfaceMap{};
    /// Tangent normal XY strength [0,8]; zero disables perturbation, preserving
    /// roughness/metallic sampling. Degenerate UV frames preserve the mesh normal.
    ludus::foundation::float32 NormalScale = 1;
    /// Opt-in authored tangent/color/UV profile; requires an authored shader recipe.
    /// False preserves legacy geometry semantics. Authored normals are not regenerated.
    bool AreAuthoredInputsEnabled = false;
    /// Base/surface-map material UV channel, 0 or 1. Both maps share the transform.
    /// UV1 requires AreAuthoredInputsEnabled; independently transformed maps must be cooked.
    ludus::foundation::uint32 MaterialUvSet = 0;
    /// Optional ready HDR map on the same device, retained during creation.
    /// Requires an authored recipe. Its SH/prefiltered specular replace the constant
    /// environment terms. A valid bake may replace or augment diffuse irradiance. Null uses constants.
    const EnvironmentMap* EnvironmentOrNull = nullptr;
    /// Linear surface emission in [0,10000]; does not create a scene light.
    ludus::foundation::math::Vector3 Emission{};
    /// Legacy default is two-sided emission. False emits only from front-facing geometry;
    /// reference transport evaluates the triangle's geometric winding.
    bool IsEmissionTwoSided = true;
    /// Whether the clustered deferred screen-space diffuse pass may sample this material's emission.
    bool ShouldBounceEmission = true;
    /// Optional ready RGBA8 linear/sRGB RGB multiplier for Emission; alpha ignored.
    /// Authored recipes only. Shares the selected material UV transform and sampler.
    /// Creation retains its exact view; reference requires CPU bytes at TextureMip.
    rhi::TextureHandle EmissionMap{};
    /// Constant diffuse irradiance in [0,10000], used when no valid chart replaces the environment term.
    ludus::foundation::math::Vector3 EnvironmentIrradiance{};
    /// Hemispheric variation of the constant EnvironmentIrradiance in [0,1]: it is the irradiance of a surface
    /// facing +Y (the sky), and a surface facing -Y receives that much times this scale, blended by the
    /// normal's Y. One keeps the irradiance constant. Ignored when authored irradiance or a replacement chart applies.
    ludus::foundation::float32 EnvironmentGroundScale = 1;
    /// Constant filtered environment radiance in [0,10000]; single-scatter Fresnel approximation.
    ludus::foundation::math::Vector3 EnvironmentRadiance{};
    /// Borrowed list, validated and copied before CreateLitMaterial returns.
    const DirectLight* Lights = nullptr;
    /// At most 128 input lights; L4 retains eight, L5 clusters retain all.
    ludus::foundation::usize LightCount = 0;
    /// Optional immutable bake chart/version with explicit direct-light replacement.
    BakedLighting Bake{};
    /// Optional L5 assignment profile; requires a clustered shader program. Copied during creation.
    /// Null retains the L4 eight-light selection. Lights/LightCount supply either profile.
    const LightClusterDescription* Clusters = nullptr;
    /// Ready rendered atlas; null supplies unshadowed direct lighting.
    ShadowAtlas Shadows{};
    /// Diagnostic output for debug-view programs; ignored by ordinary lit programs.
    /// Values outside the enumeration are rejected.
    MaterialDebugView DebugView = MaterialDebugView::None;
    /// Typed optical parameters; default preserves the legacy metallic/roughness model. A HairCard requires zero
    /// Metallic: authored lit programs shade its strand highlight two-sided (hair_card.hpp), other programs and
    /// reference captures its metallic/roughness lobes. A Skin material requires zero Metallic; the clustered deferred
    /// profile spreads its diffuse lighting over Scattering.K metres and every other program shades its
    /// metallic/roughness lobes. Each distinct nonzero distance takes one of DEFERRED_MAX_SKIN_PROFILES profile slots
    /// while a material uses it; creation returns CapacityExceeded when every slot holds another distance.
    content::scene_format::MaterialScattering Scattering{};
    /// Closure program read when Scattering.Model is Program; it must satisfy IsMaterialProgramValid.
    content::scene_format::MaterialProgram Program{};
    /// Additional direct-light IDs whose diffuse terms are in Bake. Borrowed only during material creation.
    /// Valid charts replace these terms while preserving live specular and shadows.
    ludus::foundation::BorrowedView<const ludus::foundation::uint64> BakedDirectLightIds;
    /// Optional additive bounced diffuse from baked lights. Requires an authored lit program.
    /// A material can bind either a chart or a volume. Direct light stays realtime when a volume is bound.
    BakedGiProbeVolume ProbeVolume{};
    /// Select the water optical interface in a clustered deferred view with ShouldRenderRasterWater enabled.
    /// The raster pass consumes mesh normals and the current scene color and depth, with no material textures.
    bool IsRasterWater = false;
    /// Opt-in authored raster cliff projection. Zero uses mesh UVs. A positive repeat in world metres
    /// requires opaque metallic-roughness, repeat addressing and a packed surface map. The projection
    /// replaces UV selection and transform for colour and surface. Emission maps are unsupported.
    ludus::foundation::float32 CliffRepeatMetres = 0;
    /// Persistent coordinate of the current World origin in metres. Update on rebase to anchor the
    /// projected texture. Keep this offset small by reducing it modulo CliffRepeatMetres, or for a layered
    /// terrain modulo a common multiple of its layers' repeats.
    ludus::foundation::math::Vector3 CliffOriginWorld{};
    /// Ready linear Rgba8Unorm control image of a layered terrain (terrain_layers.h). Null draws an ordinary material.
    /// Surface.Texture then holds the sRGB layer atlas and SurfaceMap the linear one, both sized by
    /// GetTerrainAtlasHeight. Requires an authored program, linear filtering and an opaque metallic-roughness
    /// material without emission map, cliff repeat or UV transform. CliffOriginWorld anchors the tiles.
    /// Borrowed under the same texture lifetime rules as SurfaceMap.
    rhi::TextureHandle TerrainControlMap{};
    /// Dimensions encoded in TerrainControlMap, which must have exactly the extent they declare.
    content::scene_format::TerrainLayerDimensions TerrainDimensions{};
};
/// Decoded linear surface-map parameters, with a unit positive-hemisphere tangent normal.
struct SurfaceParameters final
{
    /// Unit tangent-space direction; positive Y follows increasing transformed texture V.
    ludus::foundation::math::Vector3 NormalTangent{0, 0, 1};
    /// Texture-modulated metallic in [0,1].
    ludus::foundation::float32 Metallic = 0;
    /// Texture-modulated perceptual roughness in [0.045,1].
    ludus::foundation::float32 Roughness = 0.5F;
};
/// Decode a filtered linear RGBA surface-map texel without allocation.
/// Texel channels/metallic must be [0,1], roughness [0.045,1], strength [0,8].
/// RG outside the unit disk is normalized to its rim before Z reconstruction;
/// strength scales XY after reconstruction and the direction is normalized again.
/// Invalid inputs return InvalidDescription and preserve outParameters.
[[nodiscard]] rhi::RasterStatus DecodeSurfaceParameters(ludus::foundation::math::Vector4 texel,
                                                        ludus::foundation::float32 metallic,
                                                        ludus::foundation::float32 roughness,
                                                        ludus::foundation::float32 normalScale,
                                                        SurfaceParameters& outParameters) noexcept;
/// One atlas cell, authored from an unjittered light view; order selects overlapping cascades.
struct ShadowRegion final
{
    /// Exact light description. Point/area samples require all six canonical cube faces.
    DirectLight Light{};
    /// Cube face 0..5 for point/area; all ones for directional/spot projections.
    ludus::foundation::uint32 CubeFace = ~ludus::foundation::uint32{0};
    /// Cube near distance in metres; canonical far distance is Light.Range.
    ludus::foundation::float32 NearDistance = .01F;
    /// Canonical conventional-depth light projection, Z [0,1], XY [-1,1], Y up.
    ludus::foundation::math::Matrix4 WorldToClip = ludus::foundation::math::Matrix4::Identity();
    /// Inner drawing rectangle; must leave at least one texel of clear gutter on every side.
    rhi::RasterRectangle Interior{};
    /// Receiver bias in normalized light depth, [0,0.01], independent of camera reverse-Z.
    ludus::foundation::float32 Bias = 0.001F;
    /// Compares every value.
    [[nodiscard]] constexpr bool operator==(const ShadowRegion&) const noexcept = default;
};
/// Bounded 80-region atlas; thirteen point/area samples with all six cube faces.
struct ShadowAtlasDescription final
{
    /// RGBA8 atlas width, [4,2048], subject to device limits.
    ludus::foundation::uint32 Width = 256;
    /// RGBA8 atlas height, [4,2048], subject to device limits.
    ludus::foundation::uint32 Height = 256;
    /// Borrowed disjoint guttered regions; copied during preparation.
    const ShadowRegion* Regions = nullptr;
    /// Positive count, at most SHADOW_REGION_CAPACITY; cascades may share one directional light identity.
    ludus::foundation::usize Count = 0;
    /// Optional presentation wind snapshot for shadow caster deformation; null keeps rest geometry.
    const FoliageWindDescription* FoliageWindOrNull = nullptr;
    /// Optional viewing camera position in metres used for foliage wind detail-fade parity with the color pass.
    /// Null uses the default view camera position.
    const ludus::foundation::math::Vector3* FoliageWindCameraPositionOrNull = nullptr;
};
/// Fit a stabilized directional light projection to finite receiver/caster bounds.
/// Snaps the light-space XY center to the texel grid, widens collapsed axes in light space
/// and leaves a texel of margin. Depth is conventional. Use unjittered bounds for a cascade.
/// Invalid or nonrepresentable input preserves output. Allocation-free.
[[nodiscard]] rhi::RasterStatus BuildDirectionalShadowMatrix(const ludus::foundation::math::Aabb3& bounds,
                                                             ludus::foundation::math::Vector3 direction,
                                                             ludus::foundation::uint32 resolution,
                                                             ludus::foundation::math::Matrix4& output) noexcept;
/// Spatial antialiasing applied to the display image in the output pass, after exposure, tone mapping and encoding.
/// FXAA 3.11 on the display colour: one fullscreen pass that touches only edge pixels beyond five loads.
/// It acts on the source texels, so it assumes the image maps to the target one to one, as RasterViewport's does.
enum class SpatialAntialiasing : ludus::foundation::uint8
{
    /// No filtering; the output pass takes its single sample as before.
    Off,
    /// Wider contrast threshold, edge walks of up to four pixels and a lighter blend for isolated bright pixels.
    Fast,
    /// Tighter threshold, edge walks of up to sixteen pixels and the full sub-pixel blend.
    Balanced,
};
/// Display composition parameters for one immutable presentation version.
struct LightingOutput final
{
    /// Manual scene exposure multiplier, [0.000001,1000], applied exactly once.
    ludus::foundation::float32 Exposure = 1;
    /// Apply the Curve after exposure; false preserves linear RGB.
    bool ToneMap = true;
    /// Display curve used when ToneMap is true. Reinhard stays the default so existing presentations are unchanged.
    ToneCurve Curve = ToneCurve::Reinhard;
    /// Encode to sRGB for unorm display textures/surfaces; hardware sRGB surfaces encode instead.
    /// False selects a linear display intermediate, suitable for subsequent linear UI blending.
    bool Encode = true;
    /// Show the editor backdrop (a vertical gradient between the surface.viewportTop and surface.viewport tokens)
    /// behind every pixel the scene left uncovered. The scene target must be cleared to alpha zero, which
    /// RasterViewport does for the viewports it prepares with a backdrop. False leaves the image unchanged.
    bool HasBackdrop = false;
    /// Spatial antialiasing of the display image; Off leaves the image unchanged.
    SpatialAntialiasing Antialiasing = SpatialAntialiasing::Off;
};
/// Independent CPU reference for the documented single-scatter GGX/Smith/Schlick + Lambert BRDF.
/// Base color and metallic [0,1], roughness [0.045,1]; directions normalized on admission.
/// Returns the BRDF times max(N dot L,0), without incident radiance; failure preserves output.
[[nodiscard]] rhi::RasterStatus EvaluateLitBrdf(ludus::foundation::math::Vector3 baseColor,
                                                ludus::foundation::float32 metallic,
                                                ludus::foundation::float32 roughness,
                                                ludus::foundation::math::Vector3 normal,
                                                ludus::foundation::math::Vector3 view,
                                                ludus::foundation::math::Vector3 light,
                                                ludus::foundation::math::Vector3& output) noexcept;
/// Share of a uniform environment's irradiance that the Fresnel-weighted Lambert lobe of EvaluateLitBrdf reflects,
/// before base color: A(viewCosine) = (1 / pi) * integral of (1 - (1 - l.h)^5) * max(n.l, 0) over incident directions
/// l, with h the half vector. The lobe's directional albedo is baseColor * (1 - metallic) * (1 - F0) * A. The raster
/// profile weights environment, baked and mesh-light irradiance with it, through the same cubic fit.
/// @param viewCosine N dot V in [0,1]; values outside are clamped and NaN is not admitted.
/// @return A within 1e-4 of its integral, between 0.971 at grazing and 1 at normal view.
[[nodiscard]] ludus::foundation::float32 ComputeLitDiffuseTransmission(ludus::foundation::float32 viewCosine) noexcept;
} // namespace ludus::graphics::renderer
