#pragma once

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/camera_candidates.hpp>
#include <ludus/graphics/renderer/deferred_layout.h>
#include <ludus/graphics/renderer/foliage.hpp>
#include <ludus/graphics/renderer/foliage_wind.hpp>
#include <ludus/graphics/renderer/gpu_preview.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/materials.hpp>
#include <ludus/graphics/renderer/rain.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/skinning.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include <ludus/graphics/renderer/world_grid.hpp>

namespace ludus::graphics::rhi
{
class ComputeWorkload;
}

namespace ludus::graphics::renderer
{
struct RenderGraphSceneDescription;
class RenderGraph;
struct ReferencePathTraceRequest;
struct ReferencePathTraceResult;
/// Borrowed persistent storage bound to one graph ray slot; the graph owns its lifetime.
struct GpuPreviewGraphBuffer final
{
    rhi::BufferHandle Buffer{}; ///< Ready Storage buffer, retained by the immutable binding set.
    foundation::usize Size = 0; ///< Full byte range, a positive multiple of sixteen.
};
/// One graph node's sampling policy and cooked callback selection; consumed during BeginGpuPreview.
struct GpuPreviewGraphInvocation final
{
    foundation::uint32 Program = 0; ///< Cooked callback-set index below RenderGraphFormat::MAX_RAY_PROGRAMS.
    /// Zero or two slots. A null Buffer with zero Size requests a private zeroed dummy.
    /// Non-null storage remains owned by the caller through job release and submitted completion.
    foundation::BorrowedView<const GpuPreviewGraphBuffer> Buffers;
    /// Zero outputs individual samples; a positive value up to RenderGraphFormat::MAX_ACCUMULATION_SAMPLES
    /// averages linear radiance before display conversion. Camera/scene replacement restarts the mean. A frame
    /// capture's graph may use up to MAX_RENDER_GRAPH_CAPTURE_SAMPLES (RenderGraph::SetAccumulationLimitOverride).
    foundation::uint32 AccumulationSamples = 0;
    /// Graph-owned display conversion: zero bypasses it; a finite multiplier in the RenderGraphFormat
    /// tone-mapping exposure range applies ToneMappingCurve and sRGB after optional accumulation.
    foundation::float32 ToneMappingExposure = 0;
    /// Zero bypasses OIDN. Otherwise RenderGraphFormat::ProcessingQuality selects RT HDR
    /// filtering before display conversion. Metal GPU only; unavailable builds reject explicitly.
    foundation::uint32 DenoisingQuality = 0;
    /// Ray path capture buffer bound at slot 10 of a capture-variant kernel; required exactly when the
    /// enabled compute shader declares that binding. Size is a positive multiple of four. Caller-owned,
    /// shared by every pass of the graph and retained through job release and submitted completion.
    GpuPreviewGraphBuffer RayPathCapture{};
    /// Execute the enabled native ray stages. False selects the ordinary compute artifact.
    bool HasNativeRayInvocation = false;
    /// Optional live job of this renderer whose uploaded scene this job shares instead of packing
    /// another copy to the GPU: triangles, BVH, emitters, surfaces, lights, environment, texels and
    /// native geometry, charged to the preview and RHI byte budgets once. Requires a graph scene
    /// description with the same content and SceneData as the source's, such as another ray pass
    /// of one RenderGraph update; the camera, extent and kernel may differ. When the capture also
    /// differs from the source's only in camera, extent and TargetSamples, the job reuses the
    /// source's packed scene without building or packing it again and waits for it while the source
    /// is still preparing. The shared scene stays alive until every job that references it is
    /// released and retired. A stale or released source returns InvalidHandle; a scene that packs
    /// differently returns InvalidDescription. Null uploads this job's own scene.
    const GpuPreview* SceneSourceOrNull = nullptr;
    /// Curve of a nonzero ToneMappingExposure: Reinhard or PbrNeutral. Ignored when exposure is zero.
    ToneCurve ToneMappingCurve = ToneCurve::Reinhard;
    /// Positive logical invocation count for a compatible buffer-only graph kernel. Requires a 1x1 private
    /// scratch extent in BeginGpuPreview and graph storage bindings. Zero selects the image launch.
    foundation::uint32 WorkItemCount = 0;
    /// Earlier ordered scene pass's single-sample RGBA8 color texture. The graph must retain it through
    /// job release and submitted completion. Null selects the renderer's black fallback when the compute
    /// layout includes a sampled color binding. Buffer-only launches require null.
    rhi::TextureHandle ColorInput{};
    /// Optional initialized RGBA8Unorm storage view's allocation for a shader-owned output.
    /// Its extent is independent of the invocation extent. Retain it through job release
    /// and submitted completion. A null handle selects the existing image or buffer path.
    rhi::TextureHandle StorageTexture{};
    /// Allow the returned image to use a different extent from the graph attachment. The image is placed
    /// at the attachment origin and clipped to its bounds after the attachment clear. Requires an image job.
    bool HasExplicitImageLaunch = false;
    /// Use the ordered compute kernel with a read-only shared graph record binding.
    bool IsRecordReadCompute = false;
    /// Independently bound storage allocations in shader-slot order. A null entry uses a private fallback.
    /// The graph keeps each allocation alive through job release and submitted completion.
    foundation::StaticArray<rhi::TextureHandle, content::render_graph_format::MAX_SHADER_TEXTURES> ShaderTextures{};
    /// Dispatch and publish shader texture writes without compositing returned RGB.
    bool HasShaderOutputsOnly = false;
    /// Sampled color inputs after ColorInput, in shader slot order. Null entries use the black fallback.
    /// Keep each supplied allocation alive through job release and submitted completion.
    foundation::StaticArray<rhi::TextureHandle, content::render_graph_format::MAX_ADDITIONAL_SAMPLED_TEXTURES>
        AdditionalSampledTextures{};
    /// One bit per bound ShaderTextures slot. Clear the full attachment to transparent black before dispatch.
    /// Each selected allocation must also support color attachment use.
    foundation::uint32 ShaderTextureClearMask = 0;
    /// Read-only external input storage in shader slot order. Each slot that the kernel binds needs a Ready Storage
    /// buffer that is not one of Buffers or RayPathCapture; the same buffer may fill several slots. Slots that the
    /// kernel does not bind stay null. Keep each buffer alive through job release and submitted completion.
    foundation::StaticArray<GpuPreviewGraphBuffer, content::render_graph_format::MAX_PASS_EXTERNAL_INPUTS>
        ExternalInputs{};
};
namespace internal
{
class RenderGraphDeferredPass;
class ForwardSceneGeneration;
class ForwardSceneResources;
struct MeshUpdate;
struct DeferredMaterialBindings;
struct ClearGlassExtent;
class ClearGlassTarget;
struct DeferredShadowAtlas;
struct MeshLightShadowCaster;
struct OrderedViewDraws;
/// Private access to renderer logical identities.
struct Access;
class RenderGraphRayPass;
struct GpuPreviewTileRegion;
} // namespace internal
/// Renderer-owned mesh incarnation; copies do not transfer ownership.
struct Mesh final
{
private:
    ludus::foundation::uint64 Owner = 0, Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Grants the private renderer access to assign and validate this incarnation.
    friend struct internal::Access;
};
/// Immutable copied scene incarnation; Release detaches public ownership.
struct Snapshot final
{
private:
    ludus::foundation::uint64 Owner = 0, Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Grants the private renderer access to assign and validate this incarnation.
    friend struct internal::Access;
};
/// Immutable prepared view retaining its snapshot and static instance buffer.
struct PreparedView final
{
private:
    ludus::foundation::uint64 Owner = 0, Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Grants the private renderer access to assign and validate this incarnation.
    friend struct internal::Access;
};
class Renderer;
/// Borrowed ready visibility raster producers; consumed synchronously during graph preparation.
/// Producers/views/attachment must match the ray job's scene/camera generation. Only visibility-ABI views
/// without materials, overlays or grid are admitted. A view of opaque items binds no uniforms; a view of
/// masked items may bind each draw's uniform set for its coverage function.
/// One producer clears and stores the pair. A scene with opaque and masked items records two: the base
/// producer clears and stores the pair, then the producer loads and stores it with the other coverage family.
struct VisibilityRasterPass final
{
    Renderer* ProducerOrNull = nullptr; ///< Valid producer; borrowed through graph preparation.
    PreparedView View{};                ///< Ready immutable view; its resources are copied into the ordered graph.
    /// Paired color/depth attachment, stored in both aspects; Load in both aspects exactly when
    /// BaseProducerOrNull is set, else Clear.
    rhi::RasterPassDescription Attachment{};
    /// Optional earlier producer of the other coverage family that clears the pair before Producer loads it;
    /// borrowed through graph preparation. Null records Producer alone.
    Renderer* BaseProducerOrNull = nullptr;
    PreparedView BaseView{}; ///< Ready view of BaseProducerOrNull; ignored when it is null.
};
/// Immutable copied per-draw uniform blocks and binding snapshot of a bound flat program.
/// Copies do not transfer ownership; Release detaches it and snapshots retain the exact version.
struct UniformSet final
{
private:
    ludus::foundation::uint64 Owner = 0;
    ludus::foundation::uint64 Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Grants the private renderer access to assign and validate this incarnation.
    friend struct internal::Access;
};
/// Forward declaration of the shared logical/physical mapping contract in views.hpp.
struct ViewMapping;
/// Immutable sampled target and presentation geometry retained through GPU completion.
struct Presentation final
{
private:
    ludus::foundation::uint64 Owner = 0, Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Grants private access to the renderer incarnation.
    friend struct internal::Access;
};
/// Explicit pairing of projection matrices, clear values and comparisons.
enum class DepthConvention : ludus::foundation::uint8
{
    /// R1 compatibility: near zero, far one, clear one, strict Less.
    Conventional,
    /// Near one, far zero, clear zero, strict Greater.
    ReverseZ,
};
/// Opaque scene geometry precedes painter-ordered overlays.
enum class Layer : ludus::foundation::uint8
{
    /// Depth-tested, depth-writing, alpha-one geometry.
    Opaque,
    /// Depth-disabled, premultiplied-alpha geometry in snapshot input order.
    Overlay,
};
/// Flat material in linear RGB; default magenta identifies missing material authoring.
struct FlatMaterial final
{
    /// Straight RGBA in [0,1]; opacity must be one for Opaque. Renderer premultiplies Overlay RGB.
    ludus::foundation::math::Vector4 Color{1, 0, 1, 1};
};
/// Logical bytes per ordinary rigid vertex for upload admission, excluding visibility and skin streams.
[[nodiscard]] foundation::usize GetRigidVertexBytes() noexcept;
/// Logical bytes per regular camera instance in ViewReport::InstanceBytes.
[[nodiscard]] foundation::usize GetViewInstanceBytes() noexcept;

/// Borrowed static position/optional-UV triangle-list geometry, copied by CreateMesh.
/// Authored views must be empty or contain exactly VertexCount elements; creation validates
/// their extents before reading and copies them without retaining the caller's storage.
struct MeshDescription final
{
    /// Finite mesh-local XYZ positions, tightly packed Vector3 records.
    const ludus::foundation::math::Vector3* Positions = nullptr;
    /// Number of positions, positive and representable by uint32.
    ludus::foundation::usize VertexCount = 0;
    /// Mesh-local uint32 indices; every value must be below VertexCount.
    const ludus::foundation::uint32* Indices = nullptr;
    /// Positive multiple of three, representable by uint32.
    ludus::foundation::usize IndexCount = 0;
    /// Optional finite top-left UVs, exactly VertexCount records; null supplies zero UV.
    /// Copied into the shared position/UV mesh stream during creation.
    const ludus::foundation::math::Vector2* Texcoords = nullptr;
    /// Optional finite nonzero mesh-local normals, normalized while copying. Lit snapshots require them.
    const ludus::foundation::math::Vector3* Normals = nullptr;
    /// Optional finite bake-chart UVs, exactly VertexCount records; null uses Texcoords.
    const ludus::foundation::math::Vector2* BakeTexcoords = nullptr;
    /// Optional authored tangent XYZ and handedness W (+1/-1), one per vertex.
    /// Requires normals; finite nonzero XYZ is normalized/orthogonalized on copy.
    /// W=0 explicitly marks an unavailable vertex tangent and selects UV fallback.
    /// An empty view keeps the UV-derived frame. Mirrored object transforms adjust handedness.
    // Explicit default preserves partial aggregate callers under -Wmissing-field-initializers.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    ludus::foundation::BorrowedView<const ludus::foundation::math::Vector4> Tangents{};
    /// Optional linear RGBA multiplier [0,1], one per vertex; an empty view supplies white.
    /// Used by authored material programs, including alpha acceptance.
    // Explicit default preserves partial aggregate callers under -Wmissing-field-initializers.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    ludus::foundation::BorrowedView<const ludus::foundation::math::Vector4> Colors{};
    /// Optional second material UV set, one per vertex; an empty view copies Texcoords.
    /// Independent of BakeTexcoords; authored material programs select UV0 or UV1.
    // Explicit default preserves partial aggregate callers under -Wmissing-field-initializers.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    ludus::foundation::BorrowedView<const ludus::foundation::math::Vector2> MaterialTexcoords1{};
    /// Optional influences of a skinned mesh, one per vertex; an empty view creates a rigid mesh. A skinned mesh's
    /// other vertex data is its bind pose. Creation validates and renormalizes the weights, keeps the vertex order
    /// and skips the rigid-only terrain preparation. Requires three vertex-stage storage buffers
    /// (rhi::RasterStorageCapabilities), and returns Unsupported without them, for a visibility program and for a
    /// renderer with reference path tracing enabled, which has no deformed geometry.
    // Explicit default preserves partial aggregate callers under -Wmissing-field-initializers.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    ludus::foundation::BorrowedView<const SkinInfluence> SkinInfluences{};
    /// Entries of the palettes this mesh is drawn with, in [1, MAX_SKIN_PALETTE_ENTRIES]; zero for a rigid mesh.
    ludus::foundation::uint32 SkinPaletteSize = 0;
};
/// Ordinary scene values; renderer has no ECS, gameplay camera or UI dependency.
struct SceneItem final
{
    /// Ready owned mesh at snapshot creation; accepted snapshots retain its incarnation.
    Mesh Geometry{};
    /// Optional coarse mesh incarnation, retained with Geometry. Opaque camera views only.
    /// Both meshes must use compatible material UVs/normals; shadow views retain full detail.
    Mesh LodGeometry{};
    /// Select coarse detail below this projected bounding-box diameter in pixels, positive when authored.
    ludus::foundation::float32 LodPixels = 0;
    /// Caller-owned previous coarse selection for hysteresis; copied with this snapshot.
    bool PreviousLod = false;
    /// Local-to-world for Opaque; local-to-canonical-clip for Overlay (view matrix ignored).
    ludus::foundation::math::Affine3 Transform{};
    /// Copied flat color; default is the error material.
    FlatMaterial Material{};
    /// Nonzero unique application source identity within this snapshot, for diagnostics.
    ludus::foundation::uint64 SourceId = 0;
    /// Pass and ordering semantics.
    Layer Pass = Layer::Opaque;
    /// Optional ready material incarnation replacing FlatMaterial entirely. Null keeps
    /// the L0 flat/error material. Snapshot retains its exact texture/program version.
    MaterialVersion Surface{};
    /// Optional ready per-draw uniform set of a bound flat program; requires a null Surface.
    /// Null binds the program's zero-filled defaults. Snapshot retains the exact version.
    UniformSet Uniforms{};
    /// Exact bake scene revision; zero declares no valid baked chart.
    ludus::foundation::uint64 BakeSceneRevision = 0;
    /// Exact bake dependency revision; mismatch selects environment and dynamic direct lighting.
    ludus::foundation::uint64 BakeDependencyRevision = 0;
    /// Visibility ABI draw/mesh reference, exact through 16-bit range; stable within the scene generation.
    ludus::foundation::uint32 DrawIndex = 0;
    /// Zero-based extraction item index. Visibility snapshots require an index below VISIBILITY_MAX_INSTANCE_COUNT
    /// so alpha can store the index plus one without using the invalid sentinel.
    ludus::foundation::uint32 InstanceIndex = 0;
    /// Lower values draw first in a transparent render graph pass. Ignored by ordinary surface and overlay draws.
    ludus::foundation::int32 SortLayer = 0;
    /// Optional shared World roots. Transform is then identity and Geometry denotes one mesh part.
    foundation::SharedPtr<const FoliageStand> FoliageOrNull = nullptr;
    /// Optional wind deformation profile for FoliageOrNull. Trunks set IsAnchored = true; default stays rigid.
    FoliageWindProfile FoliageWind{};
    /// Pose of a skinned Geometry, created for exactly that mesh; null for a rigid one. A skinned item is Opaque and
    /// needs a Surface of a skinned lit program, and its bounds follow the pose. Transform is applied once, after
    /// skinning. Baked charts, refraction, raster water and foliage do not combine with skinning (Unsupported).
    SkinPose Skin{};
    /// Pose of a skinned LodGeometry, created for that mesh from its own palette; null exactly when LodGeometry is
    /// null or rigid. Both levels are skinned or both are rigid.
    SkinPose LodSkin{};
    /// Transform the object had in the previously presented frame, read only by motion views.
    ludus::foundation::math::Affine3 PreviousTransform = ludus::foundation::math::Affine3::Identity();
    /// Whether PreviousTransform holds one. Leave false on the first frame and after a teleport or replacement.
    bool HasPreviousTransform = false;
};
/// Which lighting shader a drawable deferred pass uses for its surfaces.
enum class DeferredLightingSource : foundation::uint8
{
    /// No drawable deferred surface resolve for this output.
    None,
    /// The graph package supplies the lighting fragment.
    Package,
    /// The engine supplies Atmosphere lighting for a package without that variant.
    Atmosphere,
    /// The engine writes separate radiance and diffuse targets for skin diffusion.
    Skin,
    /// An isolated lighting term uses an engine diagnostic shader.
    LightingView,
    /// The engine composites diffuse bounce lighting.
    DiffuseBounce,
};

/// Lighting term the clustered deferred resolve draws in place of its final colour, to see where each part of the
/// lighting comes from (render-graph-authoring.md, "Lighting views"). Radiance views keep the pass's ToneMap
/// exposure and curve, so they compare directly with Final. Other renderer entry points ignore it.
enum class DeferredLightingView : foundation::uint8
{
    /// Ordinary radiance of every term.
    Final = DEFERRED_LIGHTING_VIEW_FINAL,
    /// Shadowed direct radiance of every analytic (directional, point, spot) light, without sky or emission.
    DirectLights = DEFERRED_LIGHTING_VIEW_DIRECT_LIGHTS,
    /// Shadowed direct radiance of the light ViewDescription::LightingViewSourceId names.
    Light = DEFERRED_LIGHTING_VIEW_LIGHT,
    /// Shadow-map test of the light ViewDescription::LightingViewSourceId names, regardless of its angle to the
    /// surface: white where its map sees the surface, black where a caster occludes it, magenta where the light has
    /// maps but none covers the surface (it is lit unshadowed there), cyan where the light has no map at all.
    ShadowCoverage = DEFERRED_LIGHTING_VIEW_SHADOW_COVERAGE,
    /// Diffuse environment or Atmosphere sky radiance, after sky visibility.
    SkyDiffuse = DEFERRED_LIGHTING_VIEW_SKY_DIFFUSE,
    /// Specular environment or Atmosphere sky radiance, after sky visibility.
    SkySpecular = DEFERRED_LIGHTING_VIEW_SKY_SPECULAR,
    /// Shadowed radiance of every emissive mesh (area) light.
    AreaLights = DEFERRED_LIGHTING_VIEW_AREA_LIGHTS,
    /// Radiance the Atmosphere scatters in between the camera and the surface; black without an Atmosphere.
    AerialPerspective = DEFERRED_LIGHTING_VIEW_AERIAL_PERSPECTIVE,
    /// Each pixel in the hue of its largest contributor (GetDeferredLightingViewHue): sky, area lights, or one
    /// analytic light. Brightness follows the final colour from 35% to full, so dim pixels keep a readable hue;
    /// pixels no term lights are black.
    DominantLight = DEFERRED_LIGHTING_VIEW_DOMINANT_LIGHT,
    /// Cosine-weighted fraction of the sky the surface sees past the scene, black to white; magenta where the scene
    /// has no sky visibility maps.
    SkyVisibility = DEFERRED_LIGHTING_VIEW_SKY_VISIBILITY,
    /// Selected diffuse bounce alone at the normal display exposure. Black when DiffuseBounce is off,
    /// the clustered deferred pass cannot run the trial, or the receiver has no bounce. Overlays are omitted.
    IndirectDiffuse = DEFERRED_LIGHTING_VIEW_INDIRECT_DIFFUSE,
};
/// Linear RGB hue the DominantLight lighting view draws contributor category in: DEFERRED_LIGHTING_VIEW_SKY_CATEGORY,
/// DEFERRED_LIGHTING_VIEW_AREA_CATEGORY, or DEFERRED_LIGHTING_VIEW_FIRST_LIGHT_CATEGORY plus an analytic light's index
/// among the scene's lights in ascending source ID order. Fully saturated, maximum channel one. For legends.
[[nodiscard]] foundation::math::Vector3 GetDeferredLightingViewHue(foundation::uint32 category) noexcept;
/// Experimental indirect diffuse sources for the clustered deferred graph.
enum class ScreenSpaceDiffuse : foundation::uint8
{
    Off,           ///< Draw the ordinary deferred resolve.
    Half,          ///< Trace at half width and height, reconstructing with depth and normals.
    Full,          ///< Full-resolution control for measuring reconstruction error and cost.
    DynamicProbes, ///< Native ray-query DDGI. Enabling requires a new scene submission. Camera changes reuse the field.
};
/// Finite canonical clip transform: XY [-1,1], Z [0,1], Y up.
struct ViewDescription final
{
    /// Finite world-to-clip matrix matching the explicit Depth convention.
    ludus::foundation::math::Matrix4 WorldToClip = ludus::foundation::math::Matrix4::Identity();
    /// Finite nonnegative world-unit margin for conservative opaque AABB culling.
    ludus::foundation::float32 CullMargin = 0;
    /// Keep source order and one draw per object, with visibility disabled, for image comparison.
    bool Reference = false;
    /// L5 diagnostic: evaluate all admitted lights while retaining ordinary culling/batching.
    bool DirectLighting = false;
    /// Enable authored screen-size LOD and error-bounded LOD on regular terrain grids.
    /// Reference and shadow views retain full geometry.
    bool EnableLod = false;
    /// Physical viewport dimensions used only for LOD; both positive when EnableLod is true.
    ludus::foundation::uint32 LodWidth = 0;
    /// Physical viewport height for LOD, positive when EnableLod is true.
    ludus::foundation::uint32 LodHeight = 0;
    /// Fractional transition band [0,0.5]; previous selection comes from SceneItem::PreviousLod.
    ludus::foundation::float32 LodHysteresis = 0.1F;
    /// Also prepare DrawMotionView's per-object transforms; requires Ready InitializeMotion.
    bool ShouldPrepareMotion = false;
    /// Whether PreviousWorldToClip holds the previously presented frame's camera. False on the first frame and after
    /// a camera cut: every object then reports no motion and no usable history.
    bool HasPreviousCamera = false;
    /// World-to-clip matrix of the previously presented frame, in the same depth convention.
    ludus::foundation::math::Matrix4 PreviousWorldToClip = ludus::foundation::math::Matrix4::Identity();
    /// Schedule a bounded R2 upload version instead of immediate immutable creation.
    /// PrepareView then returns Pending; poll GetStatus between frames before drawing.
    /// Caller snapshots/arrays may be released immediately; accepted GPU versions never change.
    bool ScheduledUpload = false;
    /// Defaults preserve existing L0 projection behavior; reverse-Z requires InitializeViews.
    DepthConvention Depth = DepthConvention::Conventional;
    /// Select five-plane culling for an infinite reverse-Z perspective projection.
    bool InfiniteFar = false;
    /// Finite world-space camera position in meters, [-1000000,1000000]; required for lit shading.
    ludus::foundation::math::Vector3 CameraPosition{0, 0, 1};
    /// Prepare an opaque/masked caster view; skips overlays and disables camera visibility shortcuts.
    /// ShadowAtlas preparation sets this; ordinary callers should keep false.
    bool ShadowCasters = false;
    /// Use constant CameraForward for orthographic specular evaluation; perspective uses CameraPosition.
    bool OrthographicCamera = false;
    /// Nonzero finite world direction from camera into scene, normalized during preparation.
    ludus::foundation::math::Vector3 CameraForward{0, 0, -1};
    /// Canonical overlay crop transform, applied independently of the world camera.
    ludus::foundation::math::Matrix4 OverlayToClip = ludus::foundation::math::Matrix4::Identity();
    /// World-unit camera distances {near, far} that MaterialDebugView::LinearDepth maps to black
    /// and white. Perspective views measure radial distance from CameraPosition; orthographic
    /// views measure distance along CameraForward. Finite, 0 <= near < far <= 1e7, or {0, 0}
    /// (the default) to leave depth unmapped (black). Ignored by ordinary lit programs.
    ludus::foundation::math::Vector2 DebugDepthRange{0, 0};
    /// Optional depth-tested world coordinate guide. It does not alter scene bounds, item counts or shadows.
    /// Ignored by reference/path tracing captures; raster drawing retains guide buffers with this view.
    WorldGridDescription WorldGrid{};
    /// Maximum absolute adjustment of the clustered deferred graph's exposure, in stops.
    static constexpr ludus::foundation::float32 MAXIMUM_RASTER_EXPOSURE_STOPS = 6;
    /// Finite adjustment in [-MAXIMUM_RASTER_EXPOSURE_STOPS, MAXIMUM_RASTER_EXPOSURE_STOPS].
    /// Zero uses the base exposure that Exposure selects. Each positive stop doubles that multiplier.
    /// Applies to enabled ToneMap nodes on clustered deferred passes only. Invalid values reject
    /// graph updates before publication. Other renderer entry points ignore this field.
    ludus::foundation::float32 RasterExposureStops = 0;
    /// Base exposure of enabled clustered deferred ToneMap nodes, before RasterExposureStops. Graph keeps each
    /// node's authored multiplier; Physical replaces it with ComputeExposureMultiplier(ExposureValue100), for
    /// scenes lit in physical units such as an Earth Sun. Values outside ExposureMode reject graph updates before
    /// publication. Raw linear outputs, ray captures and other renderer entry points are unaffected.
    ExposureMode Exposure = ExposureMode::Graph;
    /// Camera exposure value at ISO 100 that ExposureMode::Physical uses, within
    /// [MIN_EXPOSURE_VALUE_100, MAX_EXPOSURE_VALUE_100]. ComputeIncidentExposureValue100 meters one from an
    /// illuminance. Physical views with a nonfinite or out-of-range value reject graph updates; Graph ignores it.
    ludus::foundation::float32 ExposureValue100 = 0;
    /// Lighting term clustered deferred passes draw instead of their final colour. Values outside
    /// DeferredLightingView reject graph updates before publication. Other renderer entry points ignore it.
    DeferredLightingView LightingView = DeferredLightingView::Final;
    /// Source ID of the analytic light the Light and ShadowCoverage lighting views isolate. A light the scene does
    /// not hold draws black (Light) or cyan (ShadowCoverage).
    ludus::foundation::uint64 LightingViewSourceId = 0;
    /// Optional Earth clear-sky background for the clustered deferred graph.
    /// Out-of-shell cameras use the graph clear. Invalid inputs reject a new candidate. A render graph without the
    /// clustered deferred programs draws what its ray kernels call World-feature functions for
    /// (GetWorldFeatureSupport) and reports the rest in RenderGraphReport::UnrenderedWorldFeatures.
    AtmosphereDescription Atmosphere{};
    /// Fixed-tick precipitation and retained film for the clustered deferred graph. Dry by default.
    RainDescription Rain{};
    /// Add a short-range, shadowless camera spotlight to the clustered deferred graph's final colour.
    /// Points along the centre ray. Starts at the eye in perspective and the centre of the near plane in
    /// orthographic views. Off by default. Reference views, lighting diagnostics and other entry points
    /// ignore this display aid. It does not change scene lights or baked data.
    bool ShouldShowWorkLight = false;
    /// Leave the final colour of clustered deferred passes unfiltered, whatever their Antialias nodes select. For
    /// captures and comparisons that measure shading, where a display filter would add its own differences.
    bool ShouldSkipAntialiasing = false;
    /// Trial thickness for a solid smooth dielectric, in world metres. Zero selects the ordinary raster profile.
    /// A finite positive value up to one metre enables clear glass for opaque-coverage typed dielectrics in a
    /// single clear-and-store clustered deferred pass on Metal or Vulkan. Thin dielectrics use zero displacement.
    /// The graph rejects unsupported requests before replacing the displayed view. Standalone DrawView ignores it.
    ludus::foundation::float32 RasterClearGlassThicknessMetres = 0;
    /// Opt-in indirect diffuse for Final and IndirectDiffuse in a native clustered deferred view.
    /// Admitted baked irradiance, Atmosphere, skin diffusion or clear glass suppress the trial.
    ScreenSpaceDiffuse DiffuseBounce = ScreenSpaceDiffuse::Off;
    /// Render materials marked IsRasterWater using screen-space refraction and Fresnel reflection.
    /// Requires the direct, clear-and-store clustered deferred raster profile and an HDR-capable Metal or Vulkan
    /// device. An unsupported graph update leaves the last presented view available.
    bool ShouldRenderRasterWater = false;
    /// Optional phase of fine standing ripples, in turns [0,1]. Zero lets the mesh normals drive all water motion.
    ludus::foundation::float32 RasterWaterRipplePhase = 0;
    /// Draw the assigned material when the view cannot use the water pass. RenderGraphReport signals the fallback.
    /// This does not relax explicit clear-glass requests.
    bool ShouldAllowOpaqueWaterFallback = false;
    /// Fraction of cosmetic roots to keep, in [0,1]. Ignored by reference and light views.
    foundation::float32 FoliageDensity = 1;
    /// Thin below this projected diameter in pixels, or zero to apply only FoliageDensity.
    foundation::float32 FoliageDensityPixels = 0;
    /// Submit intersecting foliage pages whole for culling comparisons. Density and LOD still apply.
    bool ShouldSubmitWholePages = false;
    /// Optional last presented view of this snapshot, for per-placement LOD hysteresis.
    PreparedView PreviousFoliageView{};
    /// Standalone picking with renderer_flat or renderer_material on a black linear RGBA8 target.
    /// RGB holds the one-based index into ViewReport detail output, least significant byte first.
    /// Preserve the color view's geometry, alpha cutoffs, LOD, hysteresis and density inputs.
    bool ShouldEncodePicking = false;
    /// Immutable presentation wind snapshot for foliage deformation. Calm by default.
    FoliageWindDescription FoliageWind{};
    /// Default five-centimetre contact allowance for regular World terrain meshes.
    static constexpr foundation::float64 DEFAULT_TERRAIN_ERROR_METRES = 0.05;
    /// Maximum geometric deviation in world metres from the uploaded terrain triangles.
    /// Finite and nonnegative. Zero retains full resolution. Does not include source cooking error.
    ludus::foundation::float64 MaximumTerrainErrorMetres = DEFAULT_TERRAIN_ERROR_METRES;
    /// Host preparation before raster packet construction. Reference and light views ignore the selection.
    content::render_graph_format::CameraPreparationPlan Preparation{};
    /// Optional Compact program. Null uses the built-in conservative frustum selector.
    CameraSelector SelectCameraGeometryOrNull = nullptr;
    /// Record CPU intervals in camera and graph reports. Off avoids clock reads in normal preparation.
    bool ShouldMeasurePreparation = false;
};
/// Packet counts and a diagnostic prefix, copied to caller storage; IDs follow draw/instance order.
struct ViewReport final
{
    /// Number of foliage runs rejected before testing any roots.
    foundation::uint32 CulledFoliagePages = 0;
    /// Bytes uploaded for all submitted instance rows, excluding mesh buffers.
    foundation::usize InstanceBytes = 0;
    /// Optional per-instance picking output, using DetailCapacity. Non-foliage entries have domain zero.
    FoliageKey* FoliageKeysOrNull = nullptr;
    /// True when foliage wind used explicit calm fallback (requested, invalid snapshot, or unsupported device/program).
    bool IsFoliageWindCalmFallback = false;
    /// Number of visible foliage instances deformed by active wind in this view.
    foundation::uint32 DeformedFoliageInstances = 0;
    /// Largest conservative mesh-local displacement bound among deformed foliage instances, in metres.
    foundation::float32 MaximumFoliageDisplacementMetres = 0;
    /// Number of submitted snapshot objects.
    ludus::foundation::uint32 Submitted = 0;
    /// Retained visible objects, including overlays.
    ludus::foundation::uint32 Visible = 0;
    /// Objects conservatively rejected by the CPU clip/frustum tests.
    ludus::foundation::uint32 Culled = 0;
    /// Indexed draws after adjacent compatible instancing.
    ludus::foundation::uint32 Draws = 0;
    /// Visible lit instances using environment because an authored bake key/transform mismatched.
    ludus::foundation::uint32 BakeFallbacks = 0;
    /// Visible lit instances using unshadowed direct light after conservative caster invalidation.
    ludus::foundation::uint32 ShadowFallbacks = 0;
    /// Number of conservative 16-object groups rejected before individual AABB tests.
    ludus::foundation::uint32 CulledGroups = 0;
    /// Number of individual AABB tests; fully inside/rejected groups avoid them.
    ludus::foundation::uint32 BoundsTests = 0;
    /// Number of visible objects selecting coarse detail.
    ludus::foundation::uint32 LodObjects = 0;
    /// First Reported coarse selections; feed back by source identity for hysteresis.
    bool SelectedLods[256]{};
    /// First Reported source identities in actual per-instance order.
    ludus::foundation::uint64 SourceIds[256]{};
    /// Number of meaningful entries in the inline arrays, min(Visible, 256).
    ludus::foundation::uint32 Reported = 0;
    /// Optional borrowed full-order output, written only after successful preparation.
    /// Null omits this output; otherwise DetailCapacity must accommodate every visible object.
    ludus::foundation::uint64* SourceIdOutput = nullptr;
    /// Optional borrowed full-order LOD output with the same capacity contract.
    bool* SelectedLodOutput = nullptr;
    /// Caller-provided element capacity for either nonnull output array. Failure preserves both arrays.
    ludus::foundation::usize DetailCapacity = 0;
    /// Largest world-space deviation bound of selected terrain cuts, zero at full detail.
    foundation::float64 TerrainErrorMetres = 0;
    /// Largest projected terrain displacement bound over the selected objects, in physical pixels.
    foundation::float64 TerrainErrorPixels = 0;
    CameraPreparationReport Preparation{}; ///< Receiver selection for this view.
};
/// Initialization-time renderer capacities. All counts are positive and below UINT32_MAX.
/// Metadata and per-view/snapshot workspaces are reserved once; no runtime pool growth.
/// Detached incarnations consume slots until their renderer references retire.
/// RHI byte/resource/packet budgets are independent and may exhaust earlier.
struct Limits final
{
    /// Maximum resident/retained meshes (two RHI buffers each).
    ludus::foundation::uint32 Meshes = 6;
    /// Maximum resident/retained snapshots.
    ludus::foundation::uint32 Snapshots = 4;
    /// Maximum prepared views, including shadow light views.
    ludus::foundation::uint32 Views = 8;
    /// Maximum objects and draw packets per snapshot/view; must fit RHI DrawsPerFrame.
    ludus::foundation::uint32 Objects = 256;
    /// Default maximum submitted foliage rows per view.
    static constexpr foundation::uint32 DEFAULT_FOLIAGE_INSTANCES = 250000;
    /// Default foliage upload ceiling in bytes.
    static constexpr foundation::usize DEFAULT_FOLIAGE_UPLOAD_BYTES = foundation::usize{48} * 1024 * 1024;
    /// Per-view foliage submissions, including repeated mesh parts. Independent of draw packet capacity.
    foundation::uint32 FoliageInstances = DEFAULT_FOLIAGE_INSTANCES;
    /// Maximum foliage instance upload bytes per view and per deferred shadow atlas.
    foundation::usize FoliageUploadBytes = DEFAULT_FOLIAGE_UPLOAD_BYTES;
    /// Maximum retained target presentations, each consuming RHI buffers and binding sets.
    ludus::foundation::uint32 Presentations = 4;
    /// Maximum overlapping prewarmed shader/layout incarnations for reload.
    ludus::foundation::uint32 MaterialPrograms = 2;
    /// Maximum live/retained immutable parameter and texture versions.
    ludus::foundation::uint32 Materials = 8;
    /// Maximum resident/retained immutable shadow atlases for overlap and replacement.
    ludus::foundation::uint32 ShadowAtlases = 2;
    /// Maximum live/retained per-draw uniform sets of a bound flat program, each one RHI
    /// buffer and binding snapshot. Unbound programs reserve the records but never use them.
    ludus::foundation::uint32 UniformSets = 8;
    /// Default maximum of live skin poses.
    static constexpr foundation::uint32 DEFAULT_SKIN_POSES = 64;
    /// Maximum live/retained skin poses, each one or two palette buffers and one binding snapshot. A character
    /// uses one per drawn level per frame, for as long as snapshots of that frame are retained.
    foundation::uint32 SkinPoses = DEFAULT_SKIN_POSES;
    /// Positive byte ceiling for State, registry records and all reserved CPU workspaces.
    /// Excludes allocator overhead, transient mesh upload conversion, RT1's separately budgeted
    /// CPU data, RHI resources and driver allocations. Exhaustion returns CapacityExceeded.
    ludus::foundation::usize HostBytes = ludus::foundation::usize{64} * 1024 * 1024;
};
/// Transfer already applied to RGB in a presentation source. Alpha is always linear.
enum class PresentationTransfer : foundation::uint8
{
    Linear, ///< The sampled RGB values are display-linear.
    Srgb,   ///< The sampled RGB values are sRGB codes stored in a UNORM texture.
};

/// Portable flat/unlit/lit renderer, one owner thread per device.
/// Setup copies data and may allocate/create GPU resources. Repeated Submit creates
/// no renderer resources or heap allocations; RHI retains accepted work through completion.
/// Setup/release and destruction require a closed RHI frame; DrawView/DrawPresentation
/// require an acquired open frame. Reset before destroying the device.
/// See the portable scene submission section in `docs/architecture/renderer-systems.md` for the canonical guide.
class Renderer final
{
public:
    /// Construct an uninitialized renderer; no allocation or global registration.
    Renderer() noexcept;
    /// Release renderer ownership; submitted GPU uses retain their own RHI leases.
    ~Renderer();
    /// Renderer identity and owner thread cannot be copied.
    Renderer(const Renderer&) = delete;
    /// Renderer identity and owner thread cannot be assigned.
    Renderer& operator=(const Renderer&) = delete;
    /// Initialize on a ready portable-raster device using the shipped renderer_flat.lusl program
    /// or an authored program with the same six-location interface.
    /// Ready/Pending publishes renderer ownership; failures leave it uninitialized.
    /// Shader inputs must match six shipped locations. Bindings, when present, must be
    /// constant scalar read-only uniform buffers (a bound flat program): one layout merges
    /// both stages, a binding number shared by both stages needs an equal MinSize, and
    /// every flat pipeline uses it. Items then select a UniformSet or zero-filled defaults.
    /// @param device Borrowed ready device, which must outlive this renderer.
    /// @param vertex Cooked vertex description from the installed shader helper.
    /// @param fragment Cooked fragment description from the same flat program.
    /// @param limits Copied capacities and host budget; invalid/overflowing requests preserve uninitialized state.
    [[nodiscard]] rhi::RasterStatus Initialize(rhi::DeviceHandle device,
                                               const rhi::RasterShaderDescription& vertex,
                                               const rhi::RasterShaderDescription& fragment,
                                               const Limits& limits = {}) noexcept;
    /// Advance asynchronous shader/layout/pipeline setup without blocking. Ready permits scene setup.
    /// Pending/failure retains ownership until Reset; no automatic backend switch.
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    /// Opt in to the analytic world grid after Initialize is Ready, using the shipped renderer_grid.lusl
    /// stages. A visible ViewDescription::WorldGrid then draws one world-space plane whose fragment stage
    /// computes antialiased lines, plus one ribbon for the axis off the plane, instead of 165 ribbons.
    /// Views prepared before this call keep their ribbons. Pending shaders make PrepareView return Pending
    /// for grid views; failed shaders fall back to ribbons. Unsupported with uniform-bound or visibility
    /// flat programs. Between frames, owner thread.
    /// @param vertex Cooked renderer_grid vertex stage: twelve locations, no bindings.
    /// @param fragment Cooked renderer_grid fragment stage: no inputs or bindings.
    /// @return Ready, Pending while the shaders are created, or the failure; the ribbon grid is unaffected.
    [[nodiscard]] rhi::RasterStatus InitializeGrid(const rhi::RasterShaderDescription& vertex,
                                                   const rhi::RasterShaderDescription& fragment) noexcept;
    /// Opt in to retained CPU geometry and the selected RT0/RT1 traversal before
    /// any meshes or material versions are live. Native mode requires ready optional RHI ray support and
    /// the installed fixed query shader; CpuOracle ignores the shader explicitly.
    /// Failure preserves disabled state. Owner-thread/between-frames only.
    [[nodiscard]] rhi::RasterStatus EnableReferenceRendering(const rhi::ShaderDescription&,
                                                             const ReferenceRenderingOptions&) noexcept;
    /// Opt in to the GPU-compute RT1 reference before any meshes or material versions
    /// are live. Retains the same CPU geometry/material inputs as CpuOracle; captures then
    /// traverse the median BVH and integrate transport on the device, without native rays.
    /// The geometric kernel compiles no optical connections: a capture with a positive
    /// ReferenceCaptureDescription::OpticalWavelengthWorld reports Unsupported unless the
    /// renderer was enabled with the overload that also takes `renderer_reference_optical`.
    /// @param trace Cooked `renderer_reference` compute kernel from the installed helper.
    /// @param reduce Cooked `renderer_reference_reduce` kernel from the same source.
    /// @param options Traversal must be GpuCompute with positive CPU and GPU byte budgets.
    /// @return Ready once shaders are accepted (pipelines finish while captures set up);
    /// Unsupported without negotiated compute or on WebGPU reporting Intel gen-9, where
    /// pipeline compilation can terminate the GPU process. InvalidDescription for another traversal
    /// or reflected bindings that differ from the frozen kernel ABI. Failure preserves
    /// disabled state. Owner-thread/between-frames only.
    [[nodiscard]] rhi::RasterStatus EnableReferenceRendering(const rhi::RasterShaderDescription& trace,
                                                             const rhi::RasterShaderDescription& reduce,
                                                             const ReferenceRenderingOptions& options) noexcept;
    /// Opt in to the GPU-compute RT1 reference with optical captures. As the three-argument
    /// overload, and captures with a positive OpticalWavelengthWorld dispatch opticalTrace,
    /// which adds the optical connections' interaction regions, field lattices and relay
    /// chains to the geometric transport. Geometric captures keep dispatching trace, so they
    /// do not pay for that state. Pipeline preparation also compiles opticalTrace.
    /// @param trace Cooked `renderer_reference` compute kernel from the installed helper.
    /// @param opticalTrace Cooked `renderer_reference_optical` kernel from the same helper.
    /// @param reduce Cooked `renderer_reference_reduce` kernel from the same source.
    /// @param options Traversal must be GpuCompute with positive CPU and GPU byte budgets.
    /// @return As the three-argument overload; InvalidDescription also when opticalTrace's
    /// reflected bindings differ from the frozen kernel ABI.
    [[nodiscard]] rhi::RasterStatus EnableReferenceRendering(const rhi::RasterShaderDescription& trace,
                                                             const rhi::RasterShaderDescription& opticalTrace,
                                                             const rhi::RasterShaderDescription& reduce,
                                                             const ReferenceRenderingOptions& options) noexcept;
    /// Cancel reference jobs, detach their accepted native work and drop retained
    /// CPU mesh/material copies. Raster versions remain usable. Re-enabling requires
    /// reauthoring meshes/materials after all existing incarnations are released.
    /// Owner-thread/between-frames only; no GPU wait or device capability switch.
    /// InvalidState while GPU preview owns retained input setup; Reset releases
    /// both services. Never disables preview input retention implicitly.
    [[nodiscard]] rhi::RasterStatus DisableReferenceRendering() noexcept;
    /// Freeze all opaque/masked snapshot objects and exact surface/texture versions,
    /// including offscreen objects and full-detail geometry. Overlays are excluded.
    /// Unlit/error surfaces or missing CPU texture shadows return Unsupported;
    /// uninitialized mips return InvalidDescription, pending uploads NotReady.
    /// Missing geometry, capacity and allocation failures preserve null output.
    /// Ready/Pending publishes one of at most four renderer-owned capture jobs.
    /// Native build readiness and progressive samples advance explicitly afterward.
    [[nodiscard]] rhi::RasterStatus
    BeginReferenceCapture(Snapshot, const ReferenceCaptureDescription&, ReferenceCapture&) noexcept;
    /// Advance at most one tile stage without blocking. Pending means native work
    /// or further stages/samples remain; Ready means the requested target is complete.
    /// Failed contributions leave that tile's old sums/counts intact and identify
    /// the offending pixel/depth. Owner-thread/between-frames only; no raster frame
    /// submission, denoising, silent fallback or synchronous GPU readback occurs.
    [[nodiscard]] rhi::RasterStatus AdvanceReferenceCapture(ReferenceCapture) noexcept;
    /// Advance one GPU-compute stage without blocking. Poll setup, submit one row band
    /// in a frame of surface, or poll completion or readback. Only the last band of a
    /// sample reduces status and advances the reported per-pixel counts.
    /// CpuOracle/NativeQueries captures ignore surface and behave as the overload above.
    /// @param handle Live capture of this renderer.
    /// @param surface Device surface whose frame carries dispatches; a null surface
    /// returns InvalidDescription when a GpuCompute dispatch is due, without failing it.
    /// @return Pending while setup, dispatches or readbacks remain; Ready at the target
    /// once its committed sums are read back. A pixel with an invalid contribution keeps
    /// its committed sums; the capture then fails after reading back every pixel.
    [[nodiscard]] rhi::RasterStatus AdvanceReferenceCapture(ReferenceCapture handle,
                                                            rhi::SurfaceHandle surface) noexcept;
    /// Update the frozen integral transactionally. Snapshot, camera, image extent,
    /// lights, mip, seed or integrator changes reset accumulation; a TargetSamples
    /// change alone continues it. Failure preserves the previous image/job. The
    /// identical request retries a failed uncommitted tile with the same addresses.
    /// Ready/Pending publishes copied input; caller arrays need not remain alive.
    [[nodiscard]] rhi::RasterStatus
    UpdateReferenceCapture(ReferenceCapture, Snapshot, const ReferenceCaptureDescription&) noexcept;
    /// Query progressive completion without advancing CPU path stages or polling native
    /// setup/work (AdvanceReferenceCapture performs that bounded polling). Pending/Failed
    /// remain owned; Update can retry a failed tile or Release cancels it. Invalid
    /// identity returns InvalidHandle. Owner-thread only.
    [[nodiscard]] rhi::RasterStatus GetStatus(ReferenceCapture) const noexcept;
    /// Copy bounded progress and profile evidence. Failure preserves output; valid
    /// failed captures still report their diagnostic counters. Owner-thread only.
    [[nodiscard]] rhi::RasterStatus GetReferenceCaptureInfo(ReferenceCapture, ReferenceCaptureInfo&) const noexcept;
    /// Replay one addressed pixel and sample synchronously through the CPU oracle on the frozen capture.
    /// Does not modify the capture's accumulated pixels, sample identity or info counters.
    /// @param handle Live CpuOracle capture owned by this renderer.
    /// @param request Pixel, sample, optional revision/seed guards, cancellation predicate and capped output buffer.
    /// @param outResult Populated with identity, single-sample AOVs, truncation, record size and timing.
    /// @return Ready when replayed (including truncated or cancelled runs; inspect outResult flags),
    /// InvalidHandle for an unknown capture, Unsupported for non-CpuOracle/strand/optical captures,
    /// InvalidState when ExpectedRevision or ExpectedSeed mismatches, InvalidDescription for out-of-range
    /// pixel/sample indices, or Failed if the path hits an invalid validation state.
    [[nodiscard]] rhi::RasterStatus TraceReferencePath(ReferenceCapture handle,
                                                       const ReferencePathTraceRequest& request,
                                                       ReferencePathTraceResult& outResult) const noexcept;
    /// Enable GPU preview before creating meshes/materials, with a Ready renderer and
    /// negotiated Compute/StorageVertex. Select the installed native-query or explicit
    /// software-triangle preview recipe; a RayScene shader binding additionally requires
    /// enabled native rays. Unsupported devices reject without selecting another traversal
    /// recipe or CPU rendering fallback.
    /// Uses the compute artifact's reflected positive X/Y workgroup dimensions; Z must be 1.
    /// Zero dimensions reject with InvalidDescription; device workgroup/dispatch limits reject
    /// with Unsupported. Image extents need not divide evenly into groups.
    /// Copies options; positive budgets and finite exposure are required. Owner-thread,
    /// between frames. Failure preserves the previous disabled state. Pending owns
    /// setup and requires PollGpuPreview; Reset releases it.
    /// Optional options.StorageBuffers extend the compute ABI in user slots 6/7;
    /// descriptors are copied. Every job owns independent zero-initialized storage,
    /// retained across dispatches and retired on job release. Stride/access must
    /// match the supplied shader; checked byte counts obey CPU/GPU/device budgets. CPU input retention
    /// must be disabled before enable; it is enabled internally without CPU tracing.
    [[nodiscard]] rhi::RasterStatus EnableGpuPreview(const rhi::RasterShaderDescription& compute,
                                                     const rhi::RasterShaderDescription& vertex,
                                                     const rhi::RasterShaderDescription& fragment,
                                                     const GpuPreviewOptions&) noexcept;
    /// Enable the graph triangle kernel with flat opaque snapshots, without lit-material programs.
    /// Same GPU setup, budgets and lifetime as EnableGpuPreview; the compute stage must implement
    /// the authored triangle-ray ABI. BeginGpuPreview then copies flat tint/geometry only, with no
    /// lighting or CPU tracing. Ready/Pending owns setup; failure preserves the disabled state.
    [[nodiscard]] rhi::RasterStatus EnableTriangleRayPipeline(const rhi::RasterShaderDescription& compute,
                                                              const rhi::RasterShaderDescription& vertex,
                                                              const rhi::RasterShaderDescription& fragment,
                                                              const GpuPreviewOptions& options) noexcept;
    /// Poll asynchronous GPU preview setup and retire cancelled completed jobs on
    /// the owner thread between frames.
    /// No waiting; failure remains observable until Reset.
    [[nodiscard]] rhi::RasterStatus PollGpuPreview() noexcept;
    /// Copy an admitted static snapshot/camera/material integral into owned GPU
    /// buffers. Four live jobs; old/new GPU bytes share the enable-time budget.
    /// RT1 supported RGB reflection/opacity/emission only, fixed retained mip;
    /// overlay items are excluded. No
    /// baked/atlas lighting, transmission or deformation. Target <=4096, depth <=8,
    /// pixel count <=2^24; negotiated storage limits can be tighter.
    /// RGB emissive triangles, up to 128 analytic lights and constant/HDR environment.
    /// Only ReferenceMaterialProfile::SingleScattering and pinhole cameras; another material profile, or a
    /// ReferenceCaptureDescription::Lens with a positive aperture, is Unsupported.
    /// Ready/Pending publish ownership into a null output; rejection preserves it. All caller
    /// owners may detach after success. Changing camera/content/exposure creates a
    /// new job and restarts accumulation. Setup can allocate/upload; never shades.
    /// @param graphSceneOrNull Optional graph scene instead of Snapshot. Its borrowed inputs are copied before return,
    /// unless its InputRetentionOrNull retains them for a scene of many triangles; then the copy runs on the
    /// renderer's worker lane. A scene of many triangles builds its BVH and packed words there too, and the job stays
    /// Pending until GetGpuPreviewInfo or PollGpuPreview finds them done. Its DiagnosticsOrNull, if any, must stay
    /// valid until the job leaves Pending or is released; findings of the worker's stages are written there.
    /// Requires EnableTriangleRayPipeline. Material defaults/errors follow its declared policy.
    /// @param invocationOrNull Optional graph-only sample limit, callback and borrowed buffers.
    /// Requires EnableTriangleRayPipeline; null retains the capture description's sample limit.
    /// A nonzero Program or nonempty Buffers requires the persistent ABI.
    [[nodiscard]] rhi::RasterStatus
    BeginGpuPreview(Snapshot,
                    const ReferenceCaptureDescription&,
                    GpuPreview&,
                    const RenderGraphSceneDescription* graphSceneOrNull = nullptr,
                    const GpuPreviewGraphInvocation* invocationOrNull = nullptr) noexcept;
    /// Dispatch one full-image GPU sample, shade/accumulate/tone-map on GPU, and
    /// rasterize GPU-produced colors into an available output texture. Ordered GDI
    /// dependencies include compute-to-fragment storage reads and output export. Never reads rays,
    /// radiance or pixels to host. Owner-thread, closed frame; completion starts null.
    /// NotReady means an earlier producer is pending or both output images are leased.
    /// Success publishes producing completion; acquired images are never overwritten.
    [[nodiscard]] rhi::RasterStatus AdvanceGpuPreview(GpuPreview, rhi::SurfaceHandle, rhi::SubmissionToken&) noexcept;
    /// Prepare a one-sample GPU job's compute and image commands for an external graph-owned target.
    /// Owner thread, between frames. The target must be a ready offscreen RGBA8 attachment with the
    /// job's exact extent. Copies/retains resource uses in a new compiled OrderedGraph; never shades.
    /// The caller encodes it into a frame, tracks the actual EndFrame completion, and rebuilds it
    /// only after that producer finishes. The GPU job/target outlive graph encoding; RHI retains
    /// submitted resources through completion. Job progress/preview frame leases are unaffected.
    /// @param job Ready GPU job; do not also AdvanceGpuPreview this job.
    /// @param target Borrowed attachment, cleared/stored in color; private depth is discarded. An image
    /// job uses its exact extent unless HasExplicitImageLaunch permits clipping to the attachment bounds.
    /// @param visibilityOrNull Optional visibility producer, appended before the ray dispatch; source differs from
    /// target.
    /// @param outGraph Null graph receives the commands. Failure preserves it and releases temporary leases.
    [[nodiscard]] rhi::RasterStatus
    PrepareGpuPreviewGraph(GpuPreview job,
                           rhi::TextureHandle target,
                           rhi::OrderedGraph& outGraph,
                           const VisibilityRasterPass* visibilityOrNull = nullptr) noexcept;
    /// Append one visibility-ABI view to an uncompiled graph between frames. No allocation survives
    /// outside the graph; partial failure leaves the caller responsible for discarding the graph.
    /// @param handle Ready visibility view without materials or world grid. A program with authored uniforms
    /// binds each draw's uniform set, or its zero-filled defaults, and declares those buffer reads in the graph.
    /// @param inoutGraph Caller-owned uncompiled ordered graph on this renderer's device.
    /// @param attachment RGBA8/private-depth attachment, stored in both aspects. Clear in both writes a new pair;
    /// Load in both adds this view's draws to the pair previous holds, as a masked producer after an opaque one.
    /// @param previous Imported or earlier written version of attachment.Color.
    /// @param outWritten Receives the next written version on success; preserved on failure.
    [[nodiscard]] rhi::RasterStatus AppendVisibilityView(PreparedView handle,
                                                         rhi::OrderedGraph& inoutGraph,
                                                         const rhi::RasterPassDescription& attachment,
                                                         rhi::GraphVersion previous,
                                                         rhi::GraphVersion& outWritten) noexcept;
    /// Compile a consecutive sequence of ready graph ray jobs into one ordered graph.
    /// Owner thread, between frames. Jobs and targets have equal nonzero lengths (at most four).
    /// Shared buffers and targets import once and advance explicit versions, preserving cross-pass
    /// RAW/WAR/WAW dependencies. Storage history is retained across executions; no CPU readback.
    /// Caller keeps jobs/targets alive through encoding and tracks actual frame completion before
    /// rebuilding. The null output is unchanged on rejection; temporary graph leases are released.
    /// @param visibilityOrNull Optional opaque visibility producer, appended once before the first ray dispatch.
    /// Every job then samples that same written color/depth image, so the source must not be any job's target.
    /// @param jobs Ready jobs from this Renderer; never also AdvanceGpuPreview them.
    /// @param targets Borrowed ready RGBA8 attachments. An image job requires its own extent unless
    /// HasExplicitImageLaunch permits clipping to the attachment bounds.
    /// @param outGraph Receives compiled commands on Ready; caller discards or encodes once.
    [[nodiscard]] rhi::RasterStatus
    PrepareGpuPreviewGraphSequence(foundation::BorrowedView<const GpuPreview> jobs,
                                   foundation::BorrowedView<const rhi::TextureHandle> targets,
                                   rhi::OrderedGraph& outGraph,
                                   const VisibilityRasterPass* visibilityOrNull = nullptr) noexcept;
    /// Poll GPU completion and copy progress; no waiting or GPU-buffer readback.
    /// Ready/Pending copy progress; rejection preserves output. Owner-thread,
    /// between frames. Pending means creation or producer work is outstanding.
    [[nodiscard]] rhi::RasterStatus GetGpuPreviewInfo(GpuPreview, GpuPreviewInfo&) noexcept;
    /// Acquire latest GPU-complete output. Ready fills a null frame lease and
    /// copied image; Pending/NotReady/rejection preserves both outputs. The same
    /// output cannot be acquired twice. Retain through external sampling completion.
    [[nodiscard]] rhi::RasterStatus AcquireGpuPreviewFrame(GpuPreview, GpuPreviewFrame&, GpuPreviewImage&) noexcept;
    /// Return an acquired output lease and clear identity. @pre Every external GPU
    /// use completed and its RHI interoperability lease was released. Never releases
    /// on behalf of Qt; stale/foreign frames preserve input. Owner-thread, between frames.
    [[nodiscard]] rhi::RasterStatus Release(GpuPreviewFrame&) noexcept;
    /// Cancel future preview work and clear owner. Acquired frames keep GPU scene
    /// storage alive until returned. Pending producers keep their GPU budget until
    /// PollGpuPreview or the next Begin retires them after completion.
    /// Stale/foreign jobs preserve input. Owner-thread, between frames.
    [[nodiscard]] rhi::RasterStatus Release(GpuPreview&) noexcept;
    /// Copy exactly Width*Height raw unexposed means/AOVs and committed counts.
    /// Incomplete images expose zero/unequal counts; native pending work never
    /// enters the copied data. Failure preserves output. No allocation or GPU wait.
    /// GpuCompute copies its latest read-back sums, which may trail Info.MinimumSamples
    /// between periodic readbacks; a Ready capture's pixels are fully read back.
    [[nodiscard]] rhi::RasterStatus
    CopyReferencePixels(ReferenceCapture, ReferencePixel* output, ludus::foundation::usize count) const noexcept;
    /// Copy part of the image CopyReferencePixels returns, so a caller can spread a large copy over several frames.
    /// Copies between calls to AdvanceReferenceCapture come from one state of the capture; copies on either side of
    /// one may hold different committed counts.
    /// @param capture Capture owned by this renderer.
    /// @param firstPixel First pixel to copy, in top-left row order.
    /// @param outPixels Destination; its size is the number of consecutive pixels to copy.
    /// @return Ready after the copy; InvalidHandle for a stale or foreign capture; InvalidDescription for an empty
    ///         destination or a range outside the image. Failure preserves outPixels. No allocation or GPU wait.
    /// @note Owner thread, between frames.
    [[nodiscard]] rhi::RasterStatus
    CopyReferencePixelRange(ReferenceCapture capture,
                            ludus::foundation::usize firstPixel,
                            ludus::foundation::BorrowedView<ReferencePixel> outPixels) const noexcept;
    /// Encode the versioned LUHDR01 little-endian FP32 RGB/count capture and frozen
    /// profile metadata into caller storage. Required bytes and PFM conversion are
    /// documented in the renderer guide. Capacity/other failure preserves output
    /// and written; partial images retain exact per-pixel counts. No file I/O/wait.
    /// The RGB of each pixel holds the bits of the Radiance that CopyReferencePixels returns.
    /// Fixed-probe captures return Unsupported because the format describes a camera raster.
    [[nodiscard]] rhi::RasterStatus EncodeReferenceHdr(ReferenceCapture,
                                                       ludus::foundation::uint8* output,
                                                       ludus::foundation::usize capacity,
                                                       ludus::foundation::usize& written) const noexcept;
    /// Cancel future samples and detach capture ownership. Accepted native batches
    /// retire through completion; invalid identity preserves handle, success clears
    /// it. Snapshot/material/mesh references release exactly once. Between frames.
    [[nodiscard]] rhi::RasterStatus Release(ReferenceCapture&) noexcept;
    /// Enable L1 surface/offscreen reverse-Z and target composition after Initialize is Ready.
    /// Uses the shipped renderer_composite.lusl stages, whose texture, sampler and vertex input
    /// must sit at the slots and location renderer_composite_slots.h names; other layouts return
    /// InvalidDescription. Ready/Pending publishes setup ownership.
    /// Failure preserves the usable L0 profile; failed published setup requires Reset.
    [[nodiscard]] rhi::RasterStatus InitializeViews(const rhi::RasterShaderDescription& vertex,
                                                    const rhi::RasterShaderDescription& fragment) noexcept;
    /// Advance L1 resource/pipeline creation on later owner turns; no GPU wait or backend switch.
    [[nodiscard]] rhi::RasterStatus PollViews() noexcept;
    /// Validate the installed unlit material ABI and prewarm every legal surface/offscreen
    /// conventional/reverse-Z/painter pipeline through R2's bounded cache, between frames.
    /// Two logical program versions; all six pipelines must be Ready before material creation.
    /// Null output required; Ready/Pending grants ownership. Failures preserve output.
    /// No driver pipeline work occurs in DrawView/Submit; no persistent native cache is implied.
    [[nodiscard]] rhi::RasterStatus PrewarmMaterialProgram(const rhi::RasterShaderDescription& vertex,
                                                           const rhi::RasterShaderDescription& fragment,
                                                           MaterialProgram& output) noexcept;
    /// Advance candidate prewarming between frames; Ready is immutable and allocation-free.
    [[nodiscard]] rhi::RasterStatus GetStatus(MaterialProgram handle) noexcept;
    /// Detach program ownership; earlier material/snapshot/GPU uses retain its resources.
    [[nodiscard]] rhi::RasterStatus Release(MaterialProgram& handle) noexcept;
    /// Copy parameters, sampler and exact sampled view; eight logical material versions.
    /// Requires a Ready owned program and Ready RGBA8 texture (or null white fallback).
    /// Ready/Pending grants ownership; invalid input/capacity preserves null output.
    [[nodiscard]] rhi::RasterStatus
    CreateMaterial(MaterialProgram program, const MaterialDescription& description, MaterialVersion& output) noexcept;
    /// Complete candidate binding creation between frames, without blocking.
    [[nodiscard]] rhi::RasterStatus GetStatus(MaterialVersion handle) noexcept;
    /// Atomically publish a Ready candidate and detach current (which may be null).
    /// Both are owned by this renderer and must be different. Failure preserves both;
    /// earlier snapshots/views retain current's old contents. Invalid reload never swaps.
    [[nodiscard]] rhi::RasterStatus PublishMaterial(MaterialVersion& candidate, MaterialVersion& current) noexcept;
    /// Detach material ownership; earlier snapshot/view/GPU uses retain the exact version.
    [[nodiscard]] rhi::RasterStatus Release(MaterialVersion& handle) noexcept;
    /// Enable linear lighting output and opaque shadow rendering after InitializeViews is Ready.
    /// Uses renderer_output.lusl and renderer_shadow.lusl; Ready/Pending owns setup resources.
    /// HdrColor enables prewarmed RGBA16F flat pipelines; RGBA8 remains the authored fallback.
    /// Failures preserve earlier profiles; a failed published setup requires Reset.
    [[nodiscard]] rhi::RasterStatus InitializeLighting(const rhi::RasterShaderDescription& outputVertex,
                                                       const rhi::RasterShaderDescription& outputFragment,
                                                       const rhi::RasterShaderDescription& shadowFragment) noexcept;
    /// Advance lighting setup without blocking, between frames.
    [[nodiscard]] rhi::RasterStatus PollLighting() noexcept;
    /// Validate the renderer_lit or renderer_clustered recipe (renderer_lit.lusl) and prewarm linear RGBA8/RGBA16F
    /// plus masked shadows. Clustered programs require their reflected binding/uniform range; pass
    /// LitMaterialDescription::Clusters when creating their materials. Unsupported capabilities reject.
    /// Shadow fragment uses the same typed uniform schema and a subset of the lit bindings.
    /// Sixteen vertex locations required; HDR variants are omitted when HdrColor is false.
    /// Ready/Pending grants program ownership; failure preserves null output.
    /// @param vertex Cooked geometry stage shared by color and optional depth pipelines.
    /// @param fragment Cooked material-shading stage with the selected lit ABI.
    /// @param shadowFragment Coverage stage with the matching material uniform schema.
    /// @param outProgram Receives an owned program on Ready/Pending; preserved on failure.
    /// @param depthOrNull Optional opaque void fragment with no bindings or uniforms. Enables conventional and
    /// reverse-Z RGBA8 depth prepasses. Masked packets reuse shadowFragment's coverage with color writes disabled;
    /// both depth paths retain the color vertex, instances and material bindings.
    /// @param fillMode Rasterization of the colour and depth pipelines; shadow pipelines always fill. Lines draws
    /// triangle edges for MaterialDebugView::Wireframe and returns Unsupported unless
    /// rhi::RasterCapabilities::HasLineFill.
    [[nodiscard]] rhi::RasterStatus
    PrewarmLitProgram(const rhi::RasterShaderDescription& vertex,
                      const rhi::RasterShaderDescription& fragment,
                      const rhi::RasterShaderDescription& shadowFragment,
                      MaterialProgram& outProgram,
                      const rhi::RasterShaderDescription* depthOrNull = nullptr,
                      rhi::RasterFillMode fillMode = rhi::RasterFillMode::Solid) noexcept;
    /// Copy an immutable lit material and normalized bounded light list, between frames.
    /// Report and null output are preserved on failure. Shadows must be rendered and Ready;
    /// bake/shadow views are retained even after their owners are released.
    [[nodiscard]] rhi::RasterStatus CreateLitMaterial(MaterialProgram program,
                                                      const LitMaterialDescription& description,
                                                      MaterialVersion& output,
                                                      LightSelection& report) noexcept;
    /// Copy light regions and prepare retained conventional-depth caster views/atlas, between frames.
    /// Invalid gutters/overlap, unsupported masked-unlit casters or incomplete/noncanonical cube maps preserve null
    /// output. Ready/Pending grants ownership; drawing is required before material sampling is admitted.
    [[nodiscard]] rhi::RasterStatus
    PrepareShadowAtlas(Snapshot handle, const ShadowAtlasDescription& description, ShadowAtlas& output) noexcept;
    /// Poll retained atlas/instance setup. Ready does not mean it has been rendered yet.
    [[nodiscard]] rhi::RasterStatus GetStatus(ShadowAtlas handle) const noexcept;
    /// Render all prepared regions in an acquired frame; no allocation or shader creation.
    /// @pre Call before indexed draws in this frame; reservedDraws budgets the
    /// subsequent scene/composition draws. Aggregate packet overflow preserves
    /// the unrendered candidate before GPU work; other GPU failures may be partial.
    /// Configure enough Views for every region and retained prior incarnation.
    /// Only one accepted draw per immutable atlas. A partial failure permanently rejects reuse;
    /// recreate a candidate. Caller must end/submit the frame before material creation.
    [[nodiscard]] rhi::RasterStatus DrawShadowAtlas(ShadowAtlas handle,
                                                    ludus::foundation::uint32 reservedDraws = 0) noexcept;
    /// Detach atlas ownership; materials retain the exact rendered texture and caster version.
    [[nodiscard]] rhi::RasterStatus Release(ShadowAtlas& handle) noexcept;
    /// Prepare retained linear scene/display source and immutable exposure/output parameters.
    /// Accepts RGBA8 or supported RGBA16F attachments. Encode=false selects a linear display
    /// target for UI blending; Encode=true permits a final sRGB-encoded RGBA8Unorm
    /// texture for external presentation. Consumers must not encode that again.
    [[nodiscard]] rhi::RasterStatus PrepareLightingPresentation(rhi::TextureHandle source,
                                                                const ViewMapping& mapping,
                                                                const LightingOutput& lighting,
                                                                Presentation& output) noexcept;
    /// Compose a Ready lighting presentation in an acquired frame; select surface or linear RGBA8.
    /// Actual surface encoding selects shader or hardware conversion, exactly once. No blending.
    /// Use Encode=false for a linear UI intermediate. Encode=true encodes once for
    /// RGBA8Unorm offscreen output, or selects shader/hardware surface encoding.
    [[nodiscard]] rhi::RasterStatus DrawLightingPresentation(Presentation handle,
                                                             const rhi::RasterPassDescription& description =
                                                             {
                                                                 .ColorLoad = rhi::RasterLoad::Load,
                                                             }) noexcept;
    /// Release all public identities/resources; accepted CPU/GPU uses retire through RHI.
    /// @pre Owner thread, no open frame; invalidates every previously issued logical handle.
    void Reset() noexcept;
    /// Return compatibility defaults; use GetConfiguredLimits for an initialized renderer.
    [[nodiscard]] static Limits GetLimits() noexcept;
    /// Copied configured capacities, or defaults while uninitialized. Owner-thread only.
    [[nodiscard]] Limits GetConfiguredLimits() const noexcept;
    /// Reserved renderer metadata/workspace bytes, zero while uninitialized.
    /// Exclusions match Limits::HostBytes; this is requested storage, not physical memory usage.
    [[nodiscard]] ludus::foundation::usize GetHostBytes() const noexcept;
    /// Bytes a bound flat program's uniform set copies: each binding's declared stage MinSize,
    /// concatenated in ascending binding order. Zero for an unbound program or before Initialize.
    [[nodiscard]] ludus::foundation::usize GetUniformBytes() const noexcept;
    /// Copy per-draw uniform blocks into an immutable buffer and binding snapshot, between frames.
    /// @param bytes Exactly GetUniformBytes() target-packed bytes; need only survive the call.
    /// @param output Null set receiving ownership on Ready/Pending.
    /// @return NotReady before setup is Ready, InvalidDescription for an unbound program or a
    /// wrong size, CapacityExceeded when Limits::UniformSets are live; failures preserve output.
    [[nodiscard]] rhi::RasterStatus
    CreateUniformSet(ludus::foundation::BorrowedView<const ludus::foundation::uint8> bytes,
                     UniformSet& output) noexcept;
    /// Advance uniform buffer/binding creation without blocking; stale or foreign sets reject.
    [[nodiscard]] rhi::RasterStatus GetStatus(UniformSet handle) noexcept;
    /// Detach set ownership and clear handle; existing snapshots/views retain the exact version.
    [[nodiscard]] rhi::RasterStatus Release(UniformSet& handle) noexcept;
    /// Copy geometry and derive exact mesh-local bounds. Null output required.
    /// Ready/Pending publishes mesh ownership; rejected input preserves output.
    [[nodiscard]] rhi::RasterStatus CreateMesh(const MeshDescription& description, Mesh& output) noexcept;
    /// Poll owned mesh creation; stale/foreign or detached public identities reject.
    [[nodiscard]] rhi::RasterStatus GetStatus(Mesh handle) const noexcept;
    /// Detach mesh ownership and clear handle. Existing snapshots/views retain the old geometry.
    [[nodiscard]] rhi::RasterStatus Release(Mesh& handle) noexcept;
    /// Opt into Vulkan compute deformation before creating skinned meshes or initializing motion.
    /// Use ordinary lit programs for these meshes and renderer_motion_computed for their motion.
    /// @param kernel Compute stage of renderer_compute_skinning. Borrowed for the call.
    /// @return Ready or Pending on acceptance. Unsupported leaves vertex skinning available.
    [[nodiscard]] rhi::RasterStatus InitializeComputeSkinning(const rhi::RasterShaderDescription& kernel) noexcept;
    /// Advance asynchronous setup between frames. Wait for Ready before creating meshes.
    [[nodiscard]] rhi::RasterStatus PollComputeSkinning() noexcept;
    /// Encode a Ready computed pose once in the acquired frame before any pass reads it.
    /// @param pose Owned pose. Each level used now or as history needs its own dispatch.
    /// @param surface Acquired surface. End the frame even after an encoding error.
    /// @return Ready publishes immutable vertex data to subsequent draws. A repeat returns InvalidState.
    [[nodiscard]] rhi::RasterStatus EncodeSkinning(SkinPose pose, rhi::SurfaceHandle surface) noexcept;
    /// Upload one pose of a skinned mesh, between frames.
    /// @param mesh Ready owned skinned mesh. The pose belongs to this incarnation and draws no other mesh.
    /// @param description Palettes, borrowed for the call.
    /// @param outPose Null pose receiving ownership on Ready/Pending; preserved on failure.
    /// @return InvalidDescription for a rigid mesh, a palette of another size or nonfinite values;
    /// CapacityExceeded when Limits::SkinPoses are live; NotReady while the mesh is pending.
    [[nodiscard]] rhi::RasterStatus
    CreateSkinPose(Mesh mesh, const SkinPoseDescription& description, SkinPose& outPose) noexcept;
    /// Advance palette and binding creation without blocking; stale or foreign poses reject.
    [[nodiscard]] rhi::RasterStatus GetStatus(SkinPose handle) noexcept;
    /// Detach pose ownership and clear inoutHandle; existing snapshots/views retain the exact version, and the RHI
    /// retires its buffers after submitted GPU work completes.
    [[nodiscard]] rhi::RasterStatus Release(SkinPose& inoutHandle) noexcept;
    /// Copy all items and retain mesh incarnations; accepts zero count with null items.
    /// Visibility indices outside the RGBA8 identity range return CapacityExceeded.
    /// Invalid IDs, duplicate source IDs, nonfinite transforms/colors, capacity or unready meshes
    /// reject atomically, preserving output and all existing scenes. Null output required.
    [[nodiscard]] rhi::RasterStatus
    CreateSnapshot(const SceneItem* items, ludus::foundation::usize count, Snapshot& output) noexcept;
    /// Atomically replace an owned snapshot with a complete copied dynamic scene.
    /// Earlier views retain exact snapshot/mesh versions. Admission failure preserves
    /// current; requires one free snapshot slot, between frames.
    [[nodiscard]] rhi::RasterStatus
    ReplaceSnapshot(const SceneItem* items, ludus::foundation::usize count, Snapshot& current) noexcept;
    /// Detach snapshot ownership and clear handle; existing prepared views remain valid.
    [[nodiscard]] rhi::RasterStatus Release(Snapshot& handle) noexcept;
    /// Cull, safely order and instance a copied view during setup, retaining the snapshot.
    /// Opaque mesh sorting is confined to mutually disjoint projected-bound runs; overlapping
    /// objects and overlays preserve source order. Reference disables sorting/culling/instancing.
    /// Ready/Pending publishes view ownership and report; failures preserve both outputs.
    /// @param handle Owned snapshot incarnation.
    /// @param description Copied view transform and reference policy.
    /// @param output Null prepared view receiving ownership; Pending requires GetStatus before Submit.
    /// @param report Copied visibility/draw/source diagnostics, unchanged on rejection.
    [[nodiscard]] rhi::RasterStatus
    PrepareView(Snapshot handle, const ViewDescription& description, PreparedView& output, ViewReport& report) noexcept;
    /// Poll the prepared immutable instance buffer without blocking.
    [[nodiscard]] rhi::RasterStatus GetStatus(PreparedView handle) const noexcept;
    /// Record/submit conventional-depth packets with R1 clear/depth behavior.
    /// Reverse-Z views return InvalidDescription; use DrawView in an acquired shared frame.
    /// @param handle Ready view. It remains reusable after successful submission.
    /// @param surface Borrowed surface owned by the initialized device.
    /// @param completion Null completion receiving accepted GPU work; may be published on partial failure.
    /// NotReady preserves a finished batch for retry. Other preflight failures drop that batch.
    /// Returned failure is independent of a possible non-null completion (R2 partial-work contract).
    [[nodiscard]] rhi::RasterStatus
    Submit(PreparedView handle, rhi::SurfaceHandle surface, rhi::SubmissionToken& completion) noexcept;
    /// Draw a ready view in an acquired frame using explicit attachment/load/store/rectangles.
    /// L1 must be Ready. Null pass.Color selects the acquired surface; offscreen targets must
    /// be linear RGBA8 attachments. View depth chooses Less/Greater and the matching clear.
    /// Clear is whole-attachment regardless of viewport/scissor; use offscreen composition
    /// for independently cleared neighboring views. Accepted packets retain resources until
    /// the caller ends the frame with R2 EndFrame. Later rejection does not undo earlier work.
    [[nodiscard]] rhi::RasterStatus DrawView(PreparedView handle,
                                             const rhi::RasterPassDescription& description) noexcept;
    /// Draw opaque depth through the void fragment, then masked depth through the shadow coverage fragment,
    /// with color writes disabled. Both use the retained color geometry, material uniforms and base texture.
    /// Skips overlays/grid; opaque packets evaluate no material terms. Requires an offscreen RGBA8 attachment
    /// and depth-enabled lit programs; supports conventional and reverse-Z depth.
    /// @pre Owner thread inside an acquired frame; view and attachment must be Ready.
    /// @return Unsupported before recording when a packet lacks a prewarmed depth program.
    [[nodiscard]] rhi::RasterStatus DrawDepthView(PreparedView handle,
                                                  const rhi::RasterPassDescription& description) noexcept;
    /// Enable motion views after Initialize is Ready, with the renderer_motion and renderer_motion_skinned recipes.
    /// Ready/Pending owns setup resources; a failure before that leaves the renderer unchanged.
    /// @param rigidVertex Vertex stage of renderer_motion.
    /// @param fragment Fragment stage of renderer_motion.
    /// @param skinnedVertexOrNull Vertex stage of renderer_motion_skinned or renderer_motion_computed. Pass null when
    /// no skinned item needs motion.
    /// @return Unsupported without HdrColor or, with a skinned stage, three vertex-stage storage buffers, and for a
    /// renderer initialized with a visibility or transparent program.
    [[nodiscard]] rhi::RasterStatus
    InitializeMotion(const rhi::RasterShaderDescription& rigidVertex,
                     const rhi::RasterShaderDescription& fragment,
                     const rhi::RasterShaderDescription* skinnedVertexOrNull = nullptr) noexcept;
    /// Advance motion setup on later owner turns, without blocking.
    [[nodiscard]] rhi::RasterStatus PollMotion() noexcept;
    /// Draw screen motion of a view prepared with ShouldPrepareMotion into an RGBA16F attachment with its own depth.
    ///
    /// XY is the offset in top-left UV units to add to a pixel's UV to reach the same surface point in the previous
    /// frame, Z is zero, and W is one where the object has a usable history. Without one (SceneItem's
    /// HasPreviousTransform, a skinned item's previous palette or computed pose or the view's HasPreviousCamera is
    /// missing) W is zero and XY keeps the motion that is known. Pixels of the pass's clear value belong to no drawn
    /// object. Masked materials, foliage and overlays draw nothing.
    /// @pre Owner thread inside an acquired frame; view, attachment and PollMotion are Ready.
    /// @return InvalidDescription for a view without motion; Unsupported before recording for another attachment
    /// format or for a skinned item without the skinned stage.
    [[nodiscard]] rhi::RasterStatus DrawMotionView(PreparedView handle,
                                                   const rhi::RasterPassDescription& description) noexcept;

    /// Copy presentation geometry/mapping and retain the sampled linear RGBA8 attachment.
    /// Four presentation slots, one vertex buffer and binding snapshot each; shared RHI
    /// budgets may exhaust earlier. Ready/Pending publishes output; failure preserves it.
    /// Source must already be Ready, but may have undefined contents until a later draw.
    /// Its pixel aspect must equal the mapping's logical aspect; render resolution may differ.
    /// @param source Owned RHI attachment; may be destroyed after accepted preparation.
    /// @param mapping Resolved output mapping; recreated explicitly after drawable resize.
    /// @param output Null presentation receiving ownership.
    [[nodiscard]] rhi::RasterStatus
    PreparePresentation(rhi::TextureHandle source, const ViewMapping& mapping, Presentation& output) noexcept;
    /// Prepare a display-referred SDR copy with one sRGB transfer in the stored destination RGB.
    /// Alpha passes through unchanged. No tone curve is applied. An sRGB surface encodes on write.
    /// @param source Ready RGBA8 UNORM attachment, or RGBA16F for a display-linear source.
    /// @param mapping Resolved output mapping. Recreate after a change to drawable extent.
    /// @param transfer Transfer of the sampled RGB values.
    /// @param target Surface or a matching RGBA8 UNORM/sRGB offscreen attachment.
    /// @param outPresentation Null lease. Ready or Pending publishes ownership and retains source.
    /// Failure preserves the output. Call between frames; builds without offline shaders return Unsupported.
    [[nodiscard]] rhi::RasterStatus PrepareSdrPresentation(rhi::TextureHandle source,
                                                           const ViewMapping& mapping,
                                                           PresentationTransfer transfer,
                                                           rhi::RasterTarget target,
                                                           Presentation& outPresentation) noexcept;
    /// Advance asynchronous presentation geometry/view/binding creation between frames;
    /// may create its binding snapshot once dependencies become Ready. Failure still requires Release.
    [[nodiscard]] rhi::RasterStatus GetStatus(Presentation handle) noexcept;
    /// Composite into the acquired surface, preserving its defined color outside the mapped
    /// viewport/scissor. Undefined sampled color rejects; resize mismatch returns NotReady
    /// before changing the current pass. Mapping uses the actual acquired extent.
    /// Caller ends the shared frame with R2 EndFrame; no renderer allocations during drawing.
    [[nodiscard]] rhi::RasterStatus DrawPresentation(Presentation handle) noexcept;
    /// Composite to the pass attachment selected during PrepareSdrPresentation, with its load/store actions.
    /// The presentation mapping supplies the viewport/scissor. A mismatch rejects before recording.
    /// @pre Owner thread inside an acquired frame. The ready presentation retains its source.
    [[nodiscard]] rhi::RasterStatus DrawPresentation(Presentation handle,
                                                     const rhi::RasterPassDescription& description) noexcept;
    /// Detach presentation CPU ownership; sampled texture/geometry retire after accepted GPU uses.
    [[nodiscard]] rhi::RasterStatus Release(Presentation& handle) noexcept;
    /// Drop a prepared view and any retry batch; clear handle. GPU retirement remains in RHI.
    [[nodiscard]] rhi::RasterStatus Release(PreparedView& handle) noexcept;

private:
    /// Grants graph preparation access to the fixed deferred material pipeline.
    friend class RenderGraph;
    [[nodiscard]] rhi::RasterStatus initializeFlat(rhi::DeviceHandle device,
                                                   const rhi::RasterShaderDescription& vertex,
                                                   const rhi::RasterShaderDescription& fragment,
                                                   const Limits& limits,
                                                   bool isTransparent) noexcept;
    /// Prepare flat raster view pipelines for the graph's offscreen attachment format.
    [[nodiscard]] rhi::RasterStatus initializeViews(const rhi::RasterShaderDescription& vertex,
                                                    const rhi::RasterShaderDescription& fragment,
                                                    rhi::RasterTarget offscreenTarget) noexcept;
    /// Grants the renderer-owned deferred resolve access to immutable view/material bindings.
    friend class internal::RenderGraphDeferredPass;
    /// Allows the deferred scene generation to supply its directional shadow regions during material preparation.
    friend class internal::ForwardSceneGeneration;
    /// The optional prepared atlas supplies the deferred light and sky regions in their packed draw order.
    [[nodiscard]] rhi::RasterStatus
    createLitMaterial(MaterialProgram program,
                      const LitMaterialDescription& description,
                      MaterialVersion& outMaterial,
                      LightSelection& outSelection,
                      const internal::DeferredShadowAtlas* deferredAtlasOrNull) noexcept;
    /// Allows the scene resource cache to change the meshes that callers identify.
    friend class internal::ForwardSceneResources;
    /// How a mesh's content is used after its creation.
    enum class MeshUse : foundation::uint8
    {
        Fixed,    ///< Never changes. A terrain grid gets coarser levels and repaired normals.
        Changing, ///< updateMesh may replace parts of it. The buffers have room to grow.
    };
    [[nodiscard]] rhi::RasterStatus createMesh(const MeshDescription& input, MeshUse use, Mesh& outMesh) noexcept;
    /// Whether updateMesh can change meshes of this renderer. Visibility inputs and reference tracing keep copies of a
    /// mesh that it does not change.
    [[nodiscard]] bool canUpdateMeshes() const noexcept;
    /// Replace the changed runs of a MeshUse::Changing mesh that no snapshot, submitted frame or lease uses.
    /// @param update Current mesh and the runs that differ from the content of `inoutMesh`.
    /// @param inoutMesh Mesh to change. Success gives it a new handle. A failure after the first write releases the
    /// mesh and clears the handle; after every other failure the mesh is unchanged.
    /// @return Ready; InvalidState while the mesh is in use; NotReady while an earlier write is unfinished;
    /// CapacityExceeded when the mesh has outgrown its buffers; InvalidDescription for invalid values; Unsupported.
    [[nodiscard]] rhi::RasterStatus updateMesh(const internal::MeshUpdate& update, Mesh& inoutMesh) noexcept;
    enum class DrawMode : foundation::uint8
    {
        Color,
        Depth,
        GBuffer,
        GBufferWithoutGlass,
        Overlays
    };
    [[nodiscard]] rhi::RasterStatus
    drawView(PreparedView handle, const rhi::RasterPassDescription& description, DrawMode mode) noexcept;
    [[nodiscard]] rhi::RasterStatus prepareClearGlass(internal::ClearGlassTarget& inoutTarget,
                                                      internal::ClearGlassExtent extent,
                                                      const rhi::RasterPipelineDescription& lighting) noexcept;
    [[nodiscard]] rhi::RasterStatus
    drawClearGlass(PreparedView handle, rhi::RasterPipelineHandle pipeline, rhi::BindingSetHandle bindings) noexcept;
    /// What describeOpaqueView adds to an ordered graph for one view.
    struct OpaqueViewCost final
    {
        foundation::uint32 DrawCount = 0; ///< Draw packets.
        /// Imported buffers: the instance table and each distinct mesh's vertex/index pair.
        foundation::uint32 BufferCount = 0;
    };
    /// Between frames and without graph changes, admit a ready view to describeOpaqueView and count what its pass
    /// adds. Unsupported for materials, uniform sets, overlays or visibility inputs. A view's world grid is admitted
    /// and left out: describeOpaqueView records the scene draws only.
    /// @param handle Ready view of this renderer.
    /// @param outCost Receives the counts on Ready; preserved on failure.
    [[nodiscard]] rhi::RasterStatus measureOpaqueView(PreparedView handle, OpaqueViewCost& outCost) const noexcept;
    /// Between frames, describe the commands DrawView records for a view admitted by measureOpaqueView into an
    /// RGBA8 offscreen attachment: the draws, the instance table, the pipeline of the view's depth convention,
    /// the shared bindings and the clear depth. The ordered-graph lowering declares and retains the buffers.
    /// @param handle Ready view of this renderer; its packets and instance table must outlive the graph's setup.
    /// @param outDraws Receives the description on Ready; preserved on failure.
    [[nodiscard]] rhi::RasterStatus describeOpaqueView(PreparedView handle,
                                                       internal::OrderedViewDraws& outDraws) const noexcept;
    /// Resolve bindings of one opaque packet's material in a Ready view. Every lit material of a prepared scene
    /// carries the same lights, shadows and clusters, so any one serves the deferred resolve; a surface-chart material
    /// is preferred because only its light words mark the baked lights whose diffuse charted pixels omit.
    [[nodiscard]] rhi::RasterStatus getDeferredMaterial(PreparedView handle,
                                                        internal::DeferredMaterialBindings& outBindings) noexcept;
    /// Between frames, build a prepared scene's mesh-light shadow face packets from snapshot, culling its opaque and
    /// masked items to each face's frustum and caster range, and upload their instances. Repeated calls poll the
    /// upload: Pending until it is usable, then Ready.
    [[nodiscard]] rhi::RasterStatus
    prepareDeferredShadows(Snapshot snapshot,
                           foundation::BorrowedView<const internal::MeshLightShadowCaster> casters,
                           internal::DeferredShadowAtlas& inoutAtlas) noexcept;
    /// Inside the open frame and before frameView's deferred passes, clear the prepared atlas once to the far depth,
    /// then draw whole faces while the frame's draw budget, less frameView's draws, allows. Faces not yet drawn read
    /// as unoccluded.
    [[nodiscard]] rhi::RasterStatus drawDeferredShadows(PreparedView frameView,
                                                        internal::DeferredShadowAtlas& inoutAtlas) noexcept;
    /// Copy the raster pipeline handles compiled from this context's Initialize stages (its default and
    /// InitializeViews variants; the renderer-owned composite pipeline is excluded) into outPipelines.
    /// Pipelines not yet created are null handles, which RHI queries reject as InvalidHandle.
    /// @return Number written, at most outPipelines.GetSize(); zero before Initialize. No allocation or GPU work.
    [[nodiscard]] foundation::usize
    getStagePipelines(foundation::BorrowedView<rhi::RasterPipelineHandle> outPipelines) const noexcept;
    /// Copy the raster pipeline handles of one owned material program, null when not yet created, into outPipelines.
    /// @return Number written, at most outPipelines.GetSize(); zero for an invalid program. No allocation.
    [[nodiscard]] foundation::usize
    getProgramPipelines(MaterialProgram program,
                        foundation::BorrowedView<rhi::RasterPipelineHandle> outPipelines) const noexcept;
    /// Shared GPU-compute EnableReferenceRendering; a null opticalTraceOrNull leaves optical captures unsupported.
    [[nodiscard]] rhi::RasterStatus enableReferenceCompute(const rhi::RasterShaderDescription& trace,
                                                           const rhi::RasterShaderDescription* opticalTraceOrNull,
                                                           const rhi::RasterShaderDescription& reduce,
                                                           const ReferenceRenderingOptions& options) noexcept;
    [[nodiscard]] rhi::RasterStatus prewarmProgram(const rhi::RasterShaderDescription& vertex,
                                                   const rhi::RasterShaderDescription& fragment,
                                                   const rhi::RasterShaderDescription* shadowOrNull,
                                                   MaterialProgram& outProgram,
                                                   const rhi::RasterShaderDescription* depthOrNull = nullptr,
                                                   const rhi::RasterShaderDescription* gBufferOrNull = nullptr,
                                                   const rhi::RasterShaderDescription* opaqueGBufferOrNull = nullptr,
                                                   rhi::RasterFillMode fillMode = rhi::RasterFillMode::Solid) noexcept;
    [[nodiscard]] rhi::RasterStatus CreateMaterialData(MaterialProgram program,
                                                       const MaterialDescription& description,
                                                       const ludus::foundation::uint8* bytes,
                                                       ludus::foundation::usize size,
                                                       const LitMaterialDescription* lighting,
                                                       MaterialVersion& output,
                                                       const LightClusters* clusters = nullptr) noexcept;
    [[nodiscard]] rhi::RasterStatus
    preparePresentationData(rhi::TextureHandle source,
                            const ViewMapping& mapping,
                            const LightingOutput* lightingOrNull,
                            Presentation& outPresentation,
                            const PresentationTransfer* transferOrNull = nullptr,
                            rhi::RasterTarget target = rhi::RasterTarget::Surface) noexcept;
    /// Grants graph camera transactions access to staged GPU preview parameters.
    friend class internal::RenderGraphRayPass;
    /// Values that the samples of one staged camera use.
    struct GpuPreviewCameraInputs final
    {
        foundation::float32 ToneMappingExposure = 1.0F; ///< Display exposure multiplier.
        foundation::uint32 AccumulationSamples = 0;     ///< Sample limit; 0 keeps the job's current one.
        /// Storage for each external input slot that the kernel binds, as in GpuPreviewGraphInvocation.
        foundation::StaticArray<GpuPreviewGraphBuffer, content::render_graph_format::MAX_PASS_EXTERNAL_INPUTS>
            ExternalInputs{};
    };
    [[nodiscard]] rhi::RasterStatus prepareGpuPreviewCamera(GpuPreview handle,
                                                            const ViewDescription& camera,
                                                            foundation::uint64 revision,
                                                            const GpuPreviewCameraInputs& inputs) noexcept;
    [[nodiscard]] rhi::RasterStatus pollGpuPreviewCamera(GpuPreview handle) noexcept;
    void commitGpuPreviewCamera(GpuPreview handle) noexcept;
    void discardGpuPreviewCamera(GpuPreview handle) noexcept;
    // One band of a tiled capture (RenderGraph::SetRayTileGrid): create, or keep, its uniform copy and binding set
    // from the committed camera, replacing another band's. The whole image releases them. Ready once the band is
    // bound. Pass the visibility producer that prepareGpuPreviewGraphSequence will receive: a job that reads one has
    // no bindings to copy until its views are attached, which this does for the first band.
    [[nodiscard]] rhi::RasterStatus prepareGpuPreviewTile(GpuPreview handle,
                                                          const internal::GpuPreviewTileRegion& region,
                                                          const VisibilityRasterPass* visibilityOrNull) noexcept;
    // Emissive triangles plus analytic lights of a ready job's scene.
    [[nodiscard]] foundation::uint32 getGpuPreviewLightCount(GpuPreview handle) const noexcept;
    // Borrow a job's failure summary of its current camera history; Unsupported when its kernel declares none.
    [[nodiscard]] rhi::RasterStatus getGpuPreviewFailures(GpuPreview handle,
                                                          rhi::BufferHandle& outBuffer) const noexcept;
    // PrepareGpuPreviewGraphSequence for the band that prepareGpuPreviewTile prepared for each job; untiled jobs
    // dispatch their whole image.
    [[nodiscard]] rhi::RasterStatus
    prepareGpuPreviewGraphSequence(foundation::BorrowedView<const GpuPreview> jobs,
                                   foundation::BorrowedView<const rhi::TextureHandle> targets,
                                   const internal::GpuPreviewTileRegion& region,
                                   rhi::OrderedGraph& outGraph,
                                   const VisibilityRasterPass* visibilityOrNull,
                                   const rhi::ComputeWorkload* prefixOrNull = nullptr) noexcept;
    struct State;
    ludus::foundation::core::UniquePtr<State> mState;
};
} // namespace ludus::graphics::renderer
