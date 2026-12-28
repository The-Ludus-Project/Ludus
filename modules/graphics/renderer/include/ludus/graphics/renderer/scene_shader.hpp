#pragma once

#include <ludus/content/render_graph_format/scene_domains.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/content/scene_format/material_program.h>

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>
#include <ludus/graphics/renderer/virtual_detector.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer
{
struct VoxelInstance;
/// Logical scene API revision checked by generated graph headers and runtime identities.
inline constexpr foundation::uint32 SCENE_SHADER_INTERFACE_VERSION = LUDUS_SCENE_SHADER_INTERFACE_VERSION;
/// Maximum renderables in a standard RGBA8 visibility extraction, including raster-only label exports.
/// Alpha stores the zero-based index plus one, reserving zero for background and 255 for invalid data.
inline constexpr foundation::uint32 VISIBILITY_MAX_INSTANCE_COUNT = LUDUS_VISIBILITY_MAX_INSTANCE_COUNT;
/// Maximum visible intervals in one `FindVisibleLineIntervals` result, the length of the Slang
/// `LineVisibility::Intervals` array. The query keeps at most one fewer occluded intervals while it
/// scans; a segment that needs more fails the query rather than approximating its visibility.
inline constexpr foundation::uint32 SCENE_LINE_INTERVAL_CAPACITY = LUDUS_SCENE_LINE_INTERVAL_CAPACITY;
/// Line visibility merge tolerance as a fraction of the segment, unitless in [0, 1]. Occluded
/// intervals separated by at most this merge, and shorter visible intervals are dropped, so the
/// rule can only shrink the visible set; it never reports an occluded point as visible.
inline constexpr foundation::float32 SCENE_LINE_INTERVAL_MERGE_TOLERANCE =
    static_cast<foundation::float32>(LUDUS_SCENE_LINE_INTERVAL_MERGE_TOLERANCE);
/// Explicitly unassigned material slot: use neutral rough non-emissive material.
inline constexpr foundation::uint32 DEFAULT_SCENE_MATERIAL = ~foundation::uint32{0};
/// Instance override sentinel: retain the mesh slot's assignment.
inline constexpr foundation::uint32 INHERIT_SCENE_MATERIAL = DEFAULT_SCENE_MATERIAL - 1;
/// Borrowed fixed-mip RGB reflection material. Scene graph Update copies all values
/// and texture bytes before returning. Maps are RGBA8 unorm or sRGB color/emission;
/// surface data is unorm RG normal, B roughness and A metallic. Omitted maps are white.
/// Typed conductor evaluation uses constant Scattering alpha/Eta/K instead of the
/// base colour and roughness/metallic multipliers; surface normals still apply.
/// Layered coatings use the base colour for their diffuse substrate and keep the
/// constant Scattering alpha/IOR/thickness; normal mapping still applies.
struct SceneShaderMaterial final
{
    foundation::math::Vector3 BaseColor{0.5F, 0.5F, 0.5F}; ///< Linear reflectance in [0,1].
    foundation::float32 Metallic = 0;  ///< Metallic fraction in [0,1], or the conductor weight for DiffuseConductorMix.
    foundation::float32 Roughness = 1; ///< Perceptual roughness in [0.045,1].
    foundation::math::Vector3 Emission{};              ///< Linear RGB emission in [0,10000].
    bool IsEmissionTwoSided = false;                   ///< Geometric emission sidedness, independent of reflection.
    foundation::math::Vector4 UvTransform{1, 1, 0, 0}; ///< UV scale XY and offset ZW.
    foundation::float32 NormalScale = 1;               ///< Tangent normal XY strength in [0,8].
    rhi::SamplerDescription Sampler{};                 ///< Fixed-mip filter/address policy.
    rhi::TextureCpuContent ColorTexture{};             ///< Optional retained source mip, copied synchronously.
    rhi::TextureCpuContent SurfaceTexture{};           ///< Optional linear data mip, copied synchronously.
    rhi::TextureCpuContent EmissionTexture{};          ///< Optional linear/sRGB emission multiplier.
    bool HasError = false; ///< Import diagnostic: error material in preview; reject strict admission.
    /// Typed optical parameters; default preserves the legacy metallic/roughness model.
    content::scene_format::MaterialScattering Scattering{};
    /// Closure program read when Scattering.Model is Program; it must satisfy IsMaterialProgramValid.
    content::scene_format::MaterialProgram Program{};
    /// Test base-texture and vertex coverage against AlphaCutoff. Supported by the
    /// ray scene, raster color/G-buffer, shadow and clustered Z prepasses. Masked depth
    /// uses the shadow coverage stage with the color geometry and color writes disabled.
    bool IsAlphaMasked = false;
    foundation::float32 AlphaCutoff = 0.5F; ///< Inclusive coverage threshold in [0,1], used only for masks.
    /// Set false to display Emission on the surface without registering it as a raster mesh light.
    bool ShouldRegisterRasterMeshLight = true;
    /// Keep emission in the direct Raster surface while omitting it from mesh lights and all ray-scene queries.
    /// Reflection of other lights, occlusion and alpha coverage still use the material normally.
    bool IsEmissionDisplayOnly = false;
    /// Selects the texture-free water interface in a clustered deferred view with ShouldRenderRasterWater enabled.
    /// Supply the evolving surface normals as mesh data. Reference transport retains the authored Scattering model.
    bool IsRasterWater = false;
    /// Opt-in authored raster cliff projection. Zero uses mesh UVs. A positive repeat in world metres
    /// requires opaque metallic-roughness, repeat addressing and a packed surface map. The projection
    /// replaces UV selection and transform for colour and surface. Emission maps are unsupported.
    ludus::foundation::float32 CliffRepeatMetres = 0;
    /// Persistent coordinate of the current World origin in metres. Update on rebase to anchor the
    /// projected texture. Keep this offset small by reducing it modulo CliffRepeatMetres.
    ludus::foundation::math::Vector3 CliffOriginWorld{};
    /// Optional layered terrain control image (terrain_layers.h), linear Rgba8Unorm with tightly packed rows. When
    /// present, the authored raster path blends the two layer atlases below, tinted by BaseColor, and ignores
    /// ColorTexture, SurfaceTexture, Metallic, Roughness, NormalScale and the UV transform. Requires an opaque
    /// metallic-roughness material without emission map or cliff repeat. Ray scenes reject it; a graph built before
    /// layered terrain rejects it with RenderGraphSceneRejection::TerrainLayers. CliffOriginWorld anchors the tiles.
    /// All three are copied on update.
    rhi::TextureCpuContent TerrainControl{};
    rhi::TextureCpuContent TerrainColorAtlas{};   ///< sRGB layer base colours; same slots as TerrainSurfaceAtlas.
    rhi::TextureCpuContent TerrainSurfaceAtlas{}; ///< Linear RG normal, B roughness and A metallic per layer.
};
/// One ready irradiance chart for the triangle order of a render-graph placement.
struct SceneSurfaceChart final
{
    foundation::uint64 SourceId = 0;         ///< Matching RenderGraphItem identity; zero denotes an empty slot.
    foundation::math::Affine3 MeshToWorld{}; ///< Placement at bake time; mismatches select realtime.
    rhi::TextureCpuContent
        Irradiance{}; ///< Linear Rgba8Unorm or filterable Rgba16Float triangle chart, copied on update.
    foundation::math::Vector3 Scale{}; ///< Per-channel multiplier that decodes the stored texels.
};
/// One ready baked probe volume, in the StaticGiProbeAtlas layout, for GI Probe Receivers of a render graph.
/// An empty Atlas, or a grid that fails IsGiProbeGridValid, supplies no volume.
struct SceneGiProbeVolume final
{
    GiProbeGrid Grid{};                      ///< World-space grid in metres that produced the atlas.
    foundation::float32 IrradianceScale = 0; ///< Multiplier for the normalized linear RGB irradiance, [0,10000].
    /// Linear RGBA8 atlas whose extent satisfies HasGiProbeAtlasExtent for Grid; copied on update.
    rhi::TextureCpuContent Atlas{};
};
/// A World member whose content is still streaming. It draws nothing; reports keep it apart from a World without the
/// member (scene_participation.hpp).
struct ScenePendingMember final
{
    /// Stable nonzero identity the member will use as RenderGraphItem::SourceId once its content arrives.
    foundation::uint64 SourceId = 0;
    /// Class the content will have.
    content::render_graph_format::SceneClass Class = content::render_graph_format::SceneClass::Opaque;
};
/// Optional shared scene inputs. Empty material assignments use the neutral default;
/// malformed references use diagnostic magenta only under DiagnosticColor admission.
/// Analytic lights have no required geometry. Raster area proxy records are rejected:
/// submit real mesh emitters instead to avoid duplicate illumination.
struct SceneShaderInputs final
{
    foundation::BorrowedView<const SceneShaderMaterial> Materials; ///< Global material table.
    foundation::BorrowedView<const DirectLight> Lights;            ///< Directional, point and spot sources.
    /// At most MAX_PANEL_LUMINAIRES panel luminaires, admitted by NormalizePanelLuminaires. Only scene shaders that
    /// read them (GetLuminaireCount/GetLuminaireInfo) are lit by them; they are submitted with the lights.
    foundation::BorrowedView<const PanelLuminaire> Luminaires;
    foundation::math::Vector3 Environment{};  ///< Constant RGB, or HDR pixel multiplier, [0,10000].
    foundation::uint32 EnvironmentWidth = 0;  ///< Equirectangular width, zero for a constant.
    foundation::uint32 EnvironmentHeight = 0; ///< Equirectangular height, zero for a constant.
    /// North-to-south finite nonnegative HDR texels. After multiplication by
    /// Environment, each channel must fit MAX_ENVIRONMENT_RADIANCE, the same
    /// source-radiance bound as EnvironmentMap. Preparation copies these samples.
    foundation::BorrowedView<const foundation::math::Vector3> EnvironmentPixels;
    /// Spatial coherence width in metres of the environment's field across each of its directions, in
    /// [0,MAX_DISTANT_COHERENCE_WIDTH_METERS], as DirectLight::CoherenceWidthMeters declares it for a directional
    /// light. Scene shaders read it with GetDistantCoherenceWidth; only the wave-tracing template's optical
    /// connections use it. Zero keeps each direction one coherent beam.
    foundation::float32 EnvironmentCoherenceWidthMeters = 0;
    /// Optional charts parallel to RenderGraphItem order. Submit only data verified against the current geometry,
    /// materials and lights. Forward passes with a connected Baked Lighting input copy accepted charts on update.
    foundation::BorrowedView<const SceneSurfaceChart> SurfaceCharts;
    /// Analytic light identities whose diffuse contributions the supplied charts replace. Leave empty for
    /// additive bounce-only charts that keep direct lighting live. Copied on update.
    foundation::BorrowedView<const foundation::uint64> BakedLightIds;
    /// Optional probe volume for ProbeReceiverIds. Clustered deferred passes with a connected Baked Lighting input
    /// add its diffuse bounce to those draws; other passes and draws keep realtime lighting. Copied on update.
    SceneGiProbeVolume ProbeVolume{};
    /// RenderGraphItem source identities that sample ProbeVolume; at most format::MAX_ITEMS. Copied on update.
    foundation::BorrowedView<const foundation::uint64> ProbeReceiverIds;
    /// Spheres, unbounded planes, half-planes and planar masks, at most MAX_ANALYTIC_SURFACES, traced by packages that
    /// declare the "Analytic" scene query provider (RenderGraphPrograms::HasAnalyticQueries). A graph that traces rays
    /// without it rejects the scene with RenderGraphSceneRejection::AnalyticSurfaceProvider; a graph without ray passes
    /// omits them and reports WorldFeature::AnalyticSurfaces. They enter neither the triangle BVH nor the scene bounds.
    /// Copied on update.
    // Keep partial aggregate callers warning-clean when this optional field is omitted.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const AnalyticSurface> AnalyticSurfaces{};
    /// Cooked grids and transforms borrowed until Update freezes them. Ray graphs require the Voxel provider unless the
    /// Scene's domains exclude the Voxel class from every role they trace.
    // Like AnalyticSurfaces, keep omitted trailing fields warning-clean in aggregate callers.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const VoxelInstance> Voxels{};
    /// Bounded distance fields, at most MAX_BOUNDED_FIELDS, marched by packages that declare the "Field" scene query
    /// provider (RenderGraphPrograms::HasFieldQueries). A graph that traces rays without it rejects the scene with
    /// RenderGraphSceneRejection::FieldProvider; a graph without ray passes omits them and reports
    /// WorldFeature::DistanceFields. They enter neither the triangle BVH nor the scene bounds. Copied on update.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const BoundedField> Fields{};
    /// Members still streaming, at most format::MAX_ITEMS, each with a nonzero SourceId that no item uses. Only
    /// participation reports read them. A caller that promises revisions changes Instances when this list changes.
    /// Copied on update.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const ScenePendingMember> PendingMembers{};
    /// Optional virtual detector, which scene shaders read with TryGetSceneDetector and measure with
    /// MeasureSceneDetectorSample. It is passive: no ray meets it and no item draws it. ValidateVirtualDetector must
    /// accept it, or preparation returns InvalidDescription with SceneShaderDiagnostics::DetectorError. A caller that
    /// promises revisions changes Instances when the detector changes. Copied on update.
    const VirtualDetector* DetectorOrNull = nullptr;
};
/// Ray preparation byte ceiling that rejected a candidate; independent of allocator failure.
enum class SceneMemoryBudget : foundation::uint8
{
    None,               ///< No measured byte ceiling was exceeded.
    CpuScene,           ///< Frozen triangles, BVH, surfaces, textures and environment setup.
    CpuScratch,         ///< Fingerprint, packed upload data or pixel initialization scratch.
    GpuPreview,         ///< Logical preview buffers/images, including retained preview jobs.
    RhiResources,       ///< Device-wide logical resource bytes, including other live/retained resources.
    DeviceStorageRange, ///< One buffer exceeds the device's storage binding byte range.
};
/// Candidate material/geometry diagnostics, separate from the last drawable scene.
struct SceneShaderDiagnostics final
{
    foundation::uint32 DefaultBindings = 0;  ///< Referenced unassigned instance/material slots.
    foundation::uint32 ErrorBindings = 0;    ///< Referenced broken/unsupported instance/material slots.
    foundation::uint32 SkippedTriangles = 0; ///< Exactly zero-area source triangles excluded from traversal.
    foundation::uint32 ErrorMaterial = DEFAULT_SCENE_MATERIAL; ///< First erroneous global material index.
    foundation::uint64 ErrorSourceId = 0; ///< First erroneous instance, if binding resolution reached it.
    SceneMemoryBudget ExceededBudget = SceneMemoryBudget::None; ///< First measured byte ceiling exceeded.
    /// Candidate bytes required by ExceededBudget; zero when no byte ceiling was diagnosed.
    foundation::uint64 RequiredBytes = 0;
    /// Bytes available at the failed stage, after retained/setup usage; not total physical memory.
    foundation::uint64 AvailableBytes = 0;
    /// First problem with an analytic surface; ErrorSourceId names the surface and ErrorMaterial its material. Under
    /// DiagnosticColor a material problem draws the error material and keeps this value.
    AnalyticSurfaceError AnalyticError = AnalyticSurfaceError::None;
    PlanarMaskError MaskError = PlanarMaskError::None; ///< Problem of that surface under AnalyticSurfaceError::Mask.
    foundation::uint32 ErrorOpening = 0;               ///< Opening index that MaskError refers to.
    /// First problem with a bounded field, reported as AnalyticError reports one with an analytic surface.
    BoundedFieldError FieldError = BoundedFieldError::None;
    /// Why the scene's virtual detector was refused; ErrorSourceId names it.
    VirtualDetectorError DetectorError = VirtualDetectorError::None;
};
struct RenderGraphSceneDescription;
} // namespace ludus::graphics::renderer
