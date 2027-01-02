#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/plan.h>

/// @file
/// Versioned runtime generation (`.lurgrt`) layout for RG3 atomic activation.
/// The offline tool writes every field in little-endian order; decoders read it
/// field by field and never copy host struct bytes. The file carries the same
/// numeric plan records as a compiled RG2 header, plus cooked stage artifacts and
/// the CPU interface identity. It contains no source text that needs parsing.
///
/// Layout: a header of HEADER_FIELD_COUNT uint32 values (magic, version,
/// resource/pass/camera counts, uniform value/binding/block/field counts and the
/// stage count) followed by the interface and generation identities;
/// ResourceCount resource, CameraCount camera, PassCount pass, UniformBindingCount
/// binding, UniformBlockCount block and UniformFieldCount field records; then
/// StageCount stage records. A stage record holds STAGE_FIELD_COUNT uint32 values
/// (role, target, input count, entry bytes, artifact bytes, block name count), its
/// input pairs, its GLSL ES uniform block names (slot, byte count, zero-padded
/// name), the entry name and the artifact bytes, with every byte string zero-padded
/// to a four-byte boundary. Version 3 appends PassCount names, each a uint32 byte
/// count and that many UTF-8 bytes zero-padded to four bytes. Names are nonempty,
/// contain no zero, and have at most MAX_PASS_NAME_BYTES bytes. No trailing bytes
/// are permitted. Version 2 has no name table. Version 4 adds ViewNumerator and
/// ViewDenominator after each resource's six legacy fields; versions 2/3 are fixed.
/// Version 8 inserts a storage count and that many four-word StorageBuffer records
/// after stage records and before pass names. Version 6 has native-query ray stages.
/// Version 5 appends one SceneData mask to each pass; older versions imply all scene data.
/// Version 10 appends visibility color/depth resource indices to every pass.
/// Version 7 admits additional raster shader-pair IDs and stage roles; record widths are unchanged.
/// Version 9 appends RayProgram, Buffer0 and Buffer1 to each pass and admits Buffer resources.
/// Older records imply callback zero with no persistent buffers.
/// Version 11 appends BytesPerPixel to each resource for RenderSize-derived storage.
/// Version 12 admits six forward support roles. Only those stage records insert a
/// texture-name count after block names, then (texture slot, sampler slot, byte count,
/// padded name) records. Non-GLSL targets carry zero texture names; older roles keep
/// their existing stage record layout. Sampler slot ABSENT means no paired sampler.
/// Version 13 appends AccumulationSamples to every pass. Older ray packages retain
/// their implicit averaging; new packages require an authored Accumulate node.
/// Version 14 appends float32 ToneMappingExposure to every pass. Older scene-ray packages
/// retain Reinhard/sRGB conversion at unit exposure; new packages require an authored ToneMap.
/// Version 15 appends SourceColor and admits the renderer-owned BilinearUpscale technique.
/// Version 16 appends DenoisingQuality for OIDN RT HDR filtering before display conversion.
/// Version 17 admits MetalFX Spatial roles without changing the version 16 record layout.
/// Version 18 appends Traversal to every pass; earlier ray records require native queries.
/// Version 19 admits authored custom compute traversal; the version 18 record layout is unchanged.
/// Version 20 admits native ray-stage artifacts and explicit hardware invocation.
/// Version 21 inserts RAY_WORKGROUP_DIMENSIONS uint32 values after the six fixed fields
/// of each RayCompute/SceneRayCompute/PersistentRayCompute stage record. X/Y must be positive and Z
/// must be one; targets of the same role must agree. Earlier compute stages imply 64x1x1.
/// Version 22 admits RayTraversal::ComputeBvh in each pass's traversal word.
/// Version 24 adds four clustered deferred support roles without changing record widths.
/// Version 23 admits ClusteredForwardFragment in place of ForwardFragment; other forward
/// stages then use the clustered material ABI. ForwardDepth carries its matching opaque
/// depth-only fragment. It preserves the version 22 record widths.
/// Version 25 appends one scene resource word after the storage records. Bit
/// SCENE_RESOURCE_LTC_TABLE means the linked scene ray kernel reads the renderer's LTC table at
/// LUDUS_GRAPH_LTC_TABLE_BINDING; SCENE_RESOURCE_FAILURE_SUMMARY that every ray kernel counts its failed pixels
/// at LUDUS_GRAPH_FAILURE_BINDING; other bits must be zero. Earlier packages bind neither.
/// Version 29 appends ToneMappingCurve to every pass and admits ToneMap exposure on clustered deferred
/// ColorAndDepth raster passes, fused into their lighting resolve. Earlier nonzero exposures imply Reinhard.
/// Version 33 inserts MAX_RAY_PROGRAMS uint32 capture warm-up counts after the scene resource word and
/// before the pass-name table. Earlier packages imply zero counts and contain no warm-up table.
/// Version 35 inserts a uint32 recipe-key count before the pass-name table. Each record
/// carries a Technique, ShaderTarget (both uint32), and an IDENTITY_BYTES digest.
/// Records are strictly ascending by (Technique, ShaderTarget). Earlier versions
/// supply no recipe keys. Keys identify build inventory entries for diagnostics.
/// Version 38 admits the World-feature scene resource bits SCENE_RESOURCE_ATMOSPHERE_SKY and
/// SCENE_RESOURCE_AERIAL_PERSPECTIVE without changing any record width.
/// Version 44 inserts the shared structured graph buffer stride before the storage records.
/// The persistent compute stage writes its second graph binding; the native Metal stage reads
/// that same binding. A zero stride leaves the older word-buffer layout in effect.
/// Version 45 adds a read-only compute stage role and writes its callback mask after the stride.
/// Its reader and writer stages may carry one program per ordered-scene compute target.
/// Version 50 appends a uint32 program compute mask after the shader texture clear masks. Bit k means passes with
/// Pass::RayProgram k dispatch the kernel in role RAY_PROGRAM_COMPUTE_STAGE_ROLE_FIRST + k instead of the persistent
/// compute kernel, or of the record reader kernel when the record reader mask also has bit k; that kernel shares the
/// replaced kernel's bindings and workgroup. The cooker writes version 50 only for a nonzero mask
/// (scene_interface.kernel_linking "PerProgram"); see docs/development/render-graph-ray-passes.md, "Link one kernel
/// per ray program".
/// Version 51 adds a length-prefixed, padded program ID to each stage record.
/// Version 52 appends ResourceCount ColorEncoding words after the program compute mask.
/// Version 53 appends one DrawSelection word per pass after the resource encodings. Earlier passes use OpaqueAndMasked.
/// Version 54 keeps that layout and identifies deferred resolves that read per-face point shadow sizes.
/// Version 55 appends one SpatialAntialiasing word per pass after the draw selections. The cooker writes it only when a
/// pass filters its image.
/// Version 56 appends the SceneIntent and SceneService words of each pass after the antialiasing modes. The cooker
/// writes it only when the Scene declares domains.
namespace ludus::content::render_graph_format
{
/// "LURG" read as a little-endian uint32.
inline constexpr foundation::uint32 PACKAGE_MAGIC = 0x4752554CU;
/// "LURP" read as a little-endian uint32: an editor-only diagnostic ray path capture generation.
/// Its layout is a runtime package's, but its ray kernel is the `LUDUS_RAY_PATH_CAPTURE` variant
/// compiled from the same source snapshot. Runtime decoding rejects this magic, so a shipping host
/// never loads it; see docs/architecture/render-graph-authoring.md, "Ray path inspection".
inline constexpr foundation::uint32 RAY_PATH_CAPTURE_PACKAGE_MAGIC = 0x5052554CU;
/// "LURC" read as a little-endian uint32: a frame capture profile generation. Its layout is a runtime
/// package's, but its ray kernels link scene_interface.capture_visibility_queries in place of
/// visibility_queries. Runtime decoding rejects this magic, so the larger shadow-query budget never
/// reaches an interactive graph; see docs/architecture/render-graph-frame-capture.md.
inline constexpr foundation::uint32 CAPTURE_PROFILE_PACKAGE_MAGIC = 0x4352554CU;
/// First generation admitting MetalFX Spatial roles; version 16's pass layout is unchanged.
inline constexpr foundation::uint32 METALFX_SPATIAL_PACKAGE_VERSION = 17;
/// First generation carrying software/native ray traversal requirements per pass.
inline constexpr foundation::uint32 SOFTWARE_RAY_PACKAGE_VERSION = 18;
/// First generation admitting authored custom compute traversal without native ray resources.
inline constexpr foundation::uint32 CUSTOM_RAY_PACKAGE_VERSION = 19;
/// First generation carrying native ray-stage artifacts and explicit hardware invocation.
inline constexpr foundation::uint32 NATIVE_RAY_PIPELINE_PACKAGE_VERSION = 20;
/// First generation carrying reflected X/Y/Z dimensions on ray compute stages.
inline constexpr foundation::uint32 RAY_WORKGROUP_PACKAGE_VERSION = 21;
/// First generation admitting the ComputeBvh pass traversal; version 21's layout is unchanged.
inline constexpr foundation::uint32 COMPUTE_BVH_PACKAGE_VERSION = 22;
/// First generation admitting the clustered forward fragment role; record widths are unchanged.
inline constexpr foundation::uint32 CLUSTERED_FORWARD_PACKAGE_VERSION = 23;
/// First generation carrying the four clustered deferred support stages; record widths are unchanged.
inline constexpr foundation::uint32 CLUSTERED_DEFERRED_PACKAGE_VERSION = 24;
/// First generation carrying the scene resource word after the storage records.
inline constexpr foundation::uint32 LTC_TABLE_PACKAGE_VERSION = 25;
/// Scene resource bit: the linked scene ray kernel reads the renderer-owned LTC table.
inline constexpr foundation::uint32 SCENE_RESOURCE_LTC_TABLE = 1U;
/// Scene resource bit: every ray kernel counts its latched pixels by failure reason in a renderer-owned summary
/// at LUDUS_GRAPH_FAILURE_BINDING, its last binding (RenderGraph::PollRayFailures). Packages without the bit report
/// no reasons; rebuilding the graph adds it.
inline constexpr foundation::uint32 SCENE_RESOURCE_FAILURE_SUMMARY = 2U;
/// First generation using mesh-triangle and LTC storage in the deferred resolve.
inline constexpr foundation::uint32 RASTER_MESH_LIGHT_PACKAGE_VERSION = 26;
/// First generation whose deferred resolve reads convex emitter polygon records instead of triangles.
inline constexpr foundation::uint32 RASTER_MESH_LIGHT_POLYGON_PACKAGE_VERSION = 27;
/// First generation whose ray kernels dispatch the ray uniform's tile region, so a frame capture may split a
/// sample into bands (RenderGraph::SetRayTileGrid); the record layout is unchanged.
inline constexpr foundation::uint32 TILED_RAY_PACKAGE_VERSION = 28;
/// First generation carrying a display curve per pass and admitting ToneMap on clustered deferred raster output.
inline constexpr foundation::uint32 RASTER_TONE_MAPPING_PACKAGE_VERSION = 29;
/// First generation whose deferred resolve reads a bounding-sphere header word in each emitter polygon record
/// (deferred_layout.h), which it uses to cull and to evaluate far records as points.
inline constexpr foundation::uint32 RASTER_MESH_LIGHT_BOUND_PACKAGE_VERSION = 30;
/// First generation whose clustered deferred packages carry DeferredOpaqueGBufferFragment.
inline constexpr foundation::uint32 OPAQUE_GBUFFER_PACKAGE_VERSION = 31;
/// First generation admitting the scene-resource Light Transformer bit; model assets remain caller-owned inputs.
inline constexpr foundation::uint32 LIGHT_TRANSFORMER_PACKAGE_VERSION = 32;
/// Requires fixed-scale trained model setup at graph initialization and GPU encoder preparation per scene.
inline constexpr foundation::uint32 SCENE_RESOURCE_LIGHT_TRANSFORMER = 4U;
/// First generation carrying MAX_RAY_PROGRAMS capture warm-up invocation counts after the scene resource word.
/// Earlier packages imply zero. This metadata does not alter interactive accumulation or shader execution.
inline constexpr foundation::uint32 CAPTURE_WARMUP_PACKAGE_VERSION = 33;
/// First generation carrying specialized forward realtime and optional surface-chart fragments.
inline constexpr foundation::uint32 FORWARD_SURFACE_CHART_PACKAGE_VERSION = 34;
/// First generation carrying recipe keys for device preparation reports.
inline constexpr foundation::uint32 RECIPE_KEY_PACKAGE_VERSION = 35;
/// First generation carrying the optional deferred probe G-buffer fragment, which a clustered deferred pass with a
/// connected Baked Lighting input draws for GI Probe Receivers. Earlier packages render every draw in realtime.
inline constexpr foundation::uint32 DEFERRED_PROBE_GBUFFER_PACKAGE_VERSION = 36;
/// First generation carrying the optional deferred surface-chart G-buffer fragment, which a clustered deferred pass
/// with a connected Baked Lighting input draws for static surfaces with a ready chart. Earlier packages render those
/// surfaces in realtime.
inline constexpr foundation::uint32 DEFERRED_SURFACE_CHART_GBUFFER_PACKAGE_VERSION = 37;
/// First generation admitting the World-feature scene resource bits; record widths are unchanged.
inline constexpr foundation::uint32 WORLD_FEATURE_PACKAGE_VERSION = 38;
/// Scene resource bit: the linked scene ray kernel calls EvaluateEnvironment and reads the renderer's Atmosphere sky
/// table at LUDUS_GRAPH_ATMOSPHERE_SKY_BINDING, its last binding after the failure summary
/// (docs/development/render-graph-scene-shaders.md, "World features").
inline constexpr foundation::uint32 SCENE_RESOURCE_ATMOSPHERE_SKY = 8U;
/// Scene resource bit: the linked scene ray kernel calls ApplyAerialPerspective and reads the renderer's aerial
/// perspective table at LUDUS_GRAPH_AERIAL_PERSPECTIVE_BINDING, before the LTC table.
inline constexpr foundation::uint32 SCENE_RESOURCE_AERIAL_PERSPECTIVE = 16U;
/// Scene resource bit: the package declares the "Analytic" scene query provider, so interface v2 queries intersect the
/// scene's analytic surfaces. Admitted from WORLD_FEATURE_PACKAGE_VERSION without a version of its own: decoders that
/// predate the bit reject the unknown value, and it changes no record width. A ray package without it cannot draw a
/// scene with analytic surfaces (docs/development/render-graph-scene-shaders.md, "Trace analytic spheres and planes").
inline constexpr foundation::uint32 SCENE_RESOURCE_ANALYTIC_QUERIES = 32U;
/// Ray kernels link voxel closest and visibility queries, without a voxel light proposal.
inline constexpr foundation::uint32 SCENE_RESOURCE_VOXEL_QUERIES = 64U;
/// Scene resource bit: the linked "Analytic" provider intersects half-planes. Every package with
/// SCENE_RESOURCE_ANALYTIC_QUERIES sets it since half-planes exist. An earlier kernel would trace one as a sphere.
inline constexpr foundation::uint32 SCENE_RESOURCE_HALF_PLANE_QUERIES = 128U;
/// Scene resource bit: the package declares the "Field" scene query provider, so interface v2 queries march the scene's
/// bounded distance fields. Admitted like SCENE_RESOURCE_ANALYTIC_QUERIES, without a package version of its own.
inline constexpr foundation::uint32 SCENE_RESOURCE_FIELD_QUERIES = 256U;
/// Scene resource bit: the linked "Analytic" provider intersects planar masks. Set and used like
/// SCENE_RESOURCE_HALF_PLANE_QUERIES.
inline constexpr foundation::uint32 SCENE_RESOURCE_PLANAR_MASK_QUERIES = 512U;
/// Analytic provider understands finite, directed planar mask loops. Earlier kernels would see an opaque plane.
inline constexpr foundation::uint32 SCENE_RESOURCE_CONTOUR_QUERIES = 1024U;
/// First generation carrying each pass's buffer-only scene dispatch work item count.
inline constexpr foundation::uint32 SCENE_WORK_ITEMS_PACKAGE_VERSION = 39;
/// First package whose deferred resolve blends a stabilized near directional region with its whole-scene region.
inline constexpr foundation::uint32 DIRECTIONAL_NEAR_PACKAGE_VERSION = 40;
/// Version 41 admits SourceColor on scene compute consumers using the sampled color binding.
inline constexpr foundation::uint32 SCENE_COLOR_INPUT_PACKAGE_VERSION = 41;
/// Version 42 carries explicit launch sizes for independently sized storage textures and native shader workgroup sizes.
inline constexpr foundation::uint32 STORAGE_TEXTURE_PACKAGE_VERSION = 42;
/// First generation carrying explicit launch sizes for image returns.
inline constexpr foundation::uint32 IMAGE_LAUNCH_PACKAGE_VERSION = 43;
/// First package carrying the reflected stride for a shared structured graph buffer.
inline constexpr foundation::uint32 NATIVE_GRAPH_RECORD_PACKAGE_VERSION = 44;
/// First package with a separate structured-buffer reader for ordered compute invocations.
inline constexpr foundation::uint32 RECORD_READER_PACKAGE_VERSION = 45;
/// Default runtime generation layout. Use NATIVE_GRAPH_RECORD_PACKAGE_VERSION for a shared native record.
inline constexpr foundation::uint32 PACKAGE_VERSION = IMAGE_LAUNCH_PACKAGE_VERSION;
/// First package separating shader color access from launch size and carrying optional named texture mappings.
inline constexpr foundation::uint32 SHADER_TEXTURE_ACCESS_PACKAGE_VERSION = 46;
/// Version 47 appends additional sampled color IDs after the shader-storage texture table.
inline constexpr foundation::uint32 SAMPLED_TEXTURES_PACKAGE_VERSION = 47;
/// Adds one per-pass named shader texture clear mask after the sampled texture table.
inline constexpr foundation::uint32 SHADER_TEXTURE_CLEAR_PACKAGE_VERSION = 48;
/// Adds the vertex interface identity after the generation identity: the interface identity's digest of the same
/// CPU-visible interface with no per-draw uniform schemas. The cooker writes it for packages with uniform values;
/// earlier packages report their interface identity in its place.
inline constexpr foundation::uint32 NAMED_UNIFORM_PACKAGE_VERSION = 49;
/// First package carrying per-program compute kernels and their mask after the shader texture clear masks.
inline constexpr foundation::uint32 PROGRAM_COMPUTE_PACKAGE_VERSION = 50;
/// Adds a length-prefixed, padded GpuDebugName program ID to each stage record.
inline constexpr foundation::uint32 PROGRAM_NAME_PACKAGE_VERSION = 51;
/// First package carrying the color attachment encoding of each resource.
inline constexpr foundation::uint32 COLOR_ENCODING_PACKAGE_VERSION = 52;
/// First package carrying the draw selection and its fixed order per pass.
inline constexpr foundation::uint32 DRAW_SELECTION_PACKAGE_VERSION = 53;
/// First clustered deferred package whose punctual resolve supports one doubled cube face per point light.
inline constexpr foundation::uint32 POINT_SHADOW_FACE_PACKAGE_VERSION = 54;
/// First package carrying the spatial antialiasing mode of each pass.
inline constexpr foundation::uint32 SPATIAL_ANTIALIASING_PACKAGE_VERSION = 55;
/// First package carrying the scene intent and service words of each pass.
inline constexpr foundation::uint32 SCENE_DOMAIN_PACKAGE_VERSION = 56;
/// First package whose authored lit stages sample layered terrain materials.
inline constexpr foundation::uint32 TERRAIN_LAYER_PACKAGE_VERSION = 57;
/// First package carrying read-only external inputs (external_input.h). The cooker writes it only for a graph that
/// declares one, and it implies every earlier capability. After the scene words follow a uint32 row count, up to
/// MAX_EXTERNAL_INPUTS, and that many rows: Version, Stride, Count and TargetMask, one IDENTITY_BYTES layout digest for
/// each set target in ascending ShaderTarget order, a uint32 name byte count and the name's UTF-8 bytes, zero-padded to
/// four bytes and at most MAX_PASS_NAME_BYTES. Then each pass has MAX_PASS_EXTERNAL_INPUTS uint32 row indices.
inline constexpr foundation::uint32 EXTERNAL_INPUT_PACKAGE_VERSION = 58;
/// Every deferred target carries the Atmosphere variant of the authored lighting callback. The external input
/// table can be empty when the graph needs no external inputs.
inline constexpr foundation::uint32 ATMOSPHERE_LIGHTING_PACKAGE_VERSION = 59;
/// First package carrying explicit OIDN denoising quality per ray pass.
inline constexpr foundation::uint32 DENOISING_PACKAGE_VERSION = 16;
/// First package carrying the renderer-owned bilinear image operation.
inline constexpr foundation::uint32 BILINEAR_PACKAGE_VERSION = 15;
/// First generation carrying explicit ToneMap exposure multipliers.
inline constexpr foundation::uint32 TONE_MAPPING_PACKAGE_VERSION = 14;
/// First generation requiring explicit Accumulate operations in the source graph.
inline constexpr foundation::uint32 ACCUMULATION_PACKAGE_VERSION = 13;
/// First generation carrying the six forward support roles and texture names.
inline constexpr foundation::uint32 FORWARD_PACKAGE_VERSION = 12;
/// Last generation before forward material stages; adds pixel-derived storage.
inline constexpr foundation::uint32 PIXEL_BUFFER_PACKAGE_VERSION = 11;
/// First generation carrying visibility color/depth resource indices in pass records.
inline constexpr foundation::uint32 VISIBILITY_PACKAGE_VERSION = 10;
/// First generation with ordered callback selectors and persistent buffer references.
inline constexpr foundation::uint32 ORDERED_PACKAGE_VERSION = 9;
/// Structured-storage records with the previous ten-word pass layout.
inline constexpr foundation::uint32 STORAGE_PACKAGE_VERSION = 8;
/// First generation supporting independent raster shader pairs, without storage records.
inline constexpr foundation::uint32 INDEPENDENT_PROGRAM_PACKAGE_VERSION = 7;
/// First generation using native hardware ray traversal.
inline constexpr foundation::uint32 NATIVE_RAY_PACKAGE_VERSION = 6;
/// Last package version carrying explicit scene inputs with portable software ray traversal.
inline constexpr foundation::uint32 SCENE_PACKAGE_VERSION = 5;
/// Version with view-relative resources and implicit full-scene pass inputs.
inline constexpr foundation::uint32 VIEW_PACKAGE_VERSION = 4;
/// Version with pass names and fixed resource extents.
inline constexpr foundation::uint32 NAMED_PACKAGE_VERSION = 3;
/// Previous numeric-only runtime generation, accepted with fallback debug names.
inline constexpr foundation::uint32 LEGACY_PACKAGE_VERSION = 2;
/// Maximum encoded UTF-8 bytes of an authored pass name (excludes terminating zero).
inline constexpr foundation::usize MAX_PASS_NAME_BYTES = 127;
/// SHA-256 digest width of interface and generation identities.
inline constexpr foundation::usize IDENTITY_BYTES = 32;
/// At most one recipe key per technique and shader target.
inline constexpr foundation::usize MAX_RECIPE_KEYS = TECHNIQUE_COUNT * SHADER_TARGET_COUNT;
/// Largest accepted runtime generation.
inline constexpr foundation::usize MAX_PACKAGE_BYTES = foundation::usize{16} * 1024 * 1024;
/// Largest single stage artifact, matching the RG1 per-artifact bound.
inline constexpr foundation::usize MAX_ARTIFACT_BYTES = foundation::usize{2} * 1024 * 1024;
/// Largest stage entry-point or GLSL ES uniform block name.
inline constexpr foundation::usize MAX_ENTRY_BYTES = 63;
/// Legacy and scene callback compute roles plus shared image stages.
inline constexpr foundation::usize LEGACY_RAY_STAGE_ROLE_COUNT = 4;
/// Compute/image roles including persistent compute and native ray-stage roles.
inline constexpr foundation::usize RAY_STAGE_ROLE_COUNT = LEGACY_RAY_STAGE_ROLE_COUNT + 2;
/// Legacy stage-role prefix, including ray roles whose IDs remain stable.
inline constexpr foundation::usize LEGACY_STAGE_ROLE_COUNT =
    RASTER_TECHNIQUE_COUNT * TECHNIQUE_STAGE_COUNT + LEGACY_RAY_STAGE_ROLE_COUNT;
/// Additional vertex/fragment roles; each pair follows its compiled technique ID.
inline constexpr foundation::usize ADDITIONAL_RASTER_STAGE_COUNT =
    ADDITIONAL_RASTER_TECHNIQUE_COUNT * TECHNIQUE_STAGE_COUNT;
/// First appended forward material support role; earlier role IDs stay stable.
inline constexpr foundation::usize FORWARD_STAGE_ROLE_FIRST =
    LEGACY_STAGE_ROLE_COUNT + ADDITIONAL_RASTER_STAGE_COUNT + 1;
/// Number of forward material and lighting support stages.
inline constexpr foundation::usize FORWARD_STAGE_ROLE_COUNT = 6;
/// Authored forward vertex interface size.
inline constexpr foundation::usize FORWARD_INPUT_COUNT = 16;
/// Appended native Metal stage role; earlier role identifiers stay stable.
inline constexpr foundation::usize NATIVE_RAY_STAGE_ROLE = FORWARD_STAGE_ROLE_FIRST + FORWARD_STAGE_ROLE_COUNT;
/// Fragment-role marker selecting the complete clustered material ABI for all forward stages.
inline constexpr foundation::usize CLUSTERED_FORWARD_FRAGMENT_ROLE = NATIVE_RAY_STAGE_ROLE + 1;
/// Void clustered forward prepass fragment sharing the authored material vertex entry.
inline constexpr foundation::usize FORWARD_DEPTH_STAGE_ROLE = CLUSTERED_FORWARD_FRAGMENT_ROLE + 1;
/// First appended deferred support role; earlier stage IDs are unchanged.
inline constexpr foundation::usize DEFERRED_STAGE_ROLE_FIRST = FORWARD_DEPTH_STAGE_ROLE + 1;
/// Geometry fragment, lighting vertex/fragment and depth-copy fragment roles.
inline constexpr foundation::usize DEFERRED_STAGE_ROLE_COUNT = 4;
/// Appended G-buffer fragment compiled without the alpha-coverage test, for opaque materials; packages from
/// OPAQUE_GBUFFER_PACKAGE_VERSION carry it with every deferred target.
inline constexpr foundation::usize DEFERRED_OPAQUE_GBUFFER_STAGE_ROLE =
    DEFERRED_STAGE_ROLE_FIRST + DEFERRED_STAGE_ROLE_COUNT;
/// Forward fragment selected for draws with a valid baked irradiance chart.
inline constexpr foundation::usize FORWARD_SURFACE_CHART_STAGE_ROLE = DEFERRED_OPAQUE_GBUFFER_STAGE_ROLE + 1;
/// Forward realtime fragment compiled without baked-lighting resources.
inline constexpr foundation::usize FORWARD_REALTIME_STAGE_ROLE = FORWARD_SURFACE_CHART_STAGE_ROLE + 1;
/// Deferred G-buffer fragment that adds the baked probe volume's diffuse bounce to the emission target. Present for
/// every deferred target, or for none, when a deferred pass connects Baked Lighting.
inline constexpr foundation::usize DEFERRED_PROBE_GBUFFER_STAGE_ROLE = FORWARD_REALTIME_STAGE_ROLE + 1;
/// Deferred G-buffer fragment that adds a static surface's baked chart diffuse to the emission target and marks the
/// pixel so the resolve omits the baked lights' live diffuse. Present for every deferred target, or for none, when a
/// deferred pass connects Baked Lighting.
inline constexpr foundation::usize DEFERRED_SURFACE_CHART_GBUFFER_STAGE_ROLE = DEFERRED_PROBE_GBUFFER_STAGE_ROLE + 1;
/// Ordered compute kernel whose shared graph record binding is read-only.
inline constexpr foundation::usize RECORD_READ_COMPUTE_STAGE_ROLE = DEFERRED_SURFACE_CHART_GBUFFER_STAGE_ROLE + 1;
/// First per-program compute kernel role; role RAY_PROGRAM_COMPUTE_STAGE_ROLE_FIRST + k holds the kernel of
/// Pass::RayProgram k when bit k of the version 50 program compute mask is set.
inline constexpr foundation::usize RAY_PROGRAM_COMPUTE_STAGE_ROLE_FIRST = RECORD_READ_COMPUTE_STAGE_ROLE + 1;
/// Fullscreen surface lighting with Atmosphere tables, appended after all per-program ray kernels.
inline constexpr foundation::usize ATMOSPHERE_LIGHTING_STAGE_ROLE =
    RAY_PROGRAM_COMPUTE_STAGE_ROLE_FIRST + MAX_RAY_PROGRAMS;
/// Total number of admitted shader roles.
inline constexpr foundation::usize STAGE_ROLE_COUNT = ATMOSPHERE_LIGHTING_STAGE_ROLE + 1;
/// Return a raster pair's vertex (stage 0) or fragment (stage 1) role.
/// @pre technique is a bounded raster role and stage is below TECHNIQUE_STAGE_COUNT.
[[nodiscard]] LUDUS_INLINE constexpr foundation::usize GetRasterStageRole(Technique technique,
                                                                          foundation::usize stage) noexcept
{
    const foundation::usize index = static_cast<foundation::usize>(technique);
    return index < LEGACY_TECHNIQUE_COUNT
               ? index * TECHNIQUE_STAGE_COUNT + stage
               : LEGACY_STAGE_ROLE_COUNT + (index - LEGACY_TECHNIQUE_COUNT) * TECHNIQUE_STAGE_COUNT + stage;
}
/// Largest stage table: one artifact per role and target.
inline constexpr foundation::usize MAX_STAGES = STAGE_ROLE_COUNT * SHADER_TARGET_COUNT;
/// Renderer static vertex/instance interface: position plus four transform rows and color.
inline constexpr foundation::usize STATIC_INPUT_COUNT = 6;
/// Fixed uint32 fields before the identities.
inline constexpr foundation::usize HEADER_FIELD_COUNT = 10;
/// Serialized header width before the version that adds the vertex interface identity.
inline constexpr foundation::usize HEADER_BYTES = HEADER_FIELD_COUNT * sizeof(foundation::uint32) + 2 * IDENTITY_BYTES;
/// Return the header width for a package version, including its serialized interface identities.
[[nodiscard]] LUDUS_INLINE constexpr foundation::usize GetPackageHeaderBytes(foundation::uint32 version) noexcept
{
    return HEADER_BYTES + (version >= NAMED_UNIFORM_PACKAGE_VERSION ? IDENTITY_BYTES : 0);
}
/// Serialized resource record width, derived from the explicit field schema.
inline constexpr foundation::usize RESOURCE_RECORD_BYTES = (RESOURCE_FIELD_COUNT - 1) * sizeof(foundation::uint32);
/// Serialized resource width for relative-size package versions 4 through 10.
inline constexpr foundation::usize RELATIVE_RESOURCE_RECORD_BYTES = 8 * sizeof(foundation::uint32);
/// Serialized structured storage record width; fields are encoded independently of host padding.
inline constexpr foundation::usize STORAGE_BUFFER_RECORD_BYTES =
    STORAGE_BUFFER_FIELD_COUNT * sizeof(foundation::uint32);
/// Serialized camera record width; matches Camera's one field.
inline constexpr foundation::usize CAMERA_RECORD_BYTES = sizeof(foundation::uint32);
/// Serialized pass record width; version 5 appends SceneData to the nine legacy fields.
inline constexpr foundation::usize PASS_RECORD_BYTES = PASS_FIELD_COUNT * sizeof(foundation::uint32);
/// Serialized uniform binding record width; matches UniformBinding's five fields.
inline constexpr foundation::usize UNIFORM_BINDING_RECORD_BYTES = 5 * sizeof(foundation::uint32);
/// Serialized uniform block record width; matches UniformBlock's three fields.
inline constexpr foundation::usize UNIFORM_BLOCK_RECORD_BYTES = 3 * sizeof(foundation::uint32);
/// Serialized uniform field record width; matches UniformField's five fields.
inline constexpr foundation::usize UNIFORM_FIELD_RECORD_BYTES = 5 * sizeof(foundation::uint32);
/// Fixed uint32 fields at the start of each stage record.
inline constexpr foundation::usize STAGE_FIELD_COUNT = 6;
/// Reflected X, Y and Z words on a ray compute stage in version 19 and later.
inline constexpr foundation::usize RAY_WORKGROUP_DIMENSIONS = 3;
/// Serialized width of one (location, format) stage input pair.
inline constexpr foundation::usize INPUT_RECORD_BYTES = 2 * sizeof(foundation::uint32);
/// Explicit program role: raster vertex/fragment pairs, followed by three linked ray roles.
// NOLINTNEXTLINE(performance-enum-size): versioned numeric fields have explicit 32-bit widths.
enum class StageRole : foundation::uint32
{
    ColorVertex,         ///< ColorAndDepth geometry entry.
    ColorFragment,       ///< ColorAndDepth color entry.
    DepthVertex,         ///< DepthOnly geometry entry.
    DepthFragment,       ///< DepthOnly void coverage entry.
    MaskedColorVertex,   ///< MaskedColorAndDepth geometry entry.
    MaskedColorFragment, ///< MaskedColorAndDepth color entry with authored coverage.
    MaskedDepthVertex,   ///< MaskedDepthOnly geometry entry.
    MaskedDepthFragment, ///< MaskedDepthOnly separately authored void coverage entry.
    RayCompute,          ///< Linked authored ray functions and renderer-owned GPU BVH traversal.
    RayImageVertex,      ///< Renderer-owned GPU color/index presentation vertex entry.
    RayImageFragment,    ///< Renderer-owned color presentation fragment entry.
    SceneRayCompute,     ///< Scene/material/light callback compute profile; mutually exclusive with RayCompute.
    PersistentRayCompute = LEGACY_STAGE_ROLE_COUNT +
        ADDITIONAL_RASTER_STAGE_COUNT, ///< Ordered callback sets with two persistent storage slots; exclusive with
                                       ///< other computes.
    ForwardVertex = FORWARD_STAGE_ROLE_FIRST, ///< Authored forward geometry entry.
    ForwardFragment,                          ///< Authored forward material and direct-light entry.
    ForwardShadow,                            ///< Matching material shadow coverage entry.
    LightingVertex,                           ///< Renderer lighting composition vertex.
    LightingFragment,                         ///< Renderer lighting composition fragment.
    LightingShadow,                           ///< Renderer flat shadow fragment.
    /// Clustered material fragment; replaces ForwardFragment without renumbering earlier roles.
    ClusteredForwardFragment = CLUSTERED_FORWARD_FRAGMENT_ROLE,
    /// Optional opaque depth-only fragment, executed with the exact forward vertex entry.
    ForwardDepth = FORWARD_DEPTH_STAGE_ROLE,
    DeferredGBufferFragment = DEFERRED_STAGE_ROLE_FIRST, ///< Authored opaque material to three G-buffer targets.
    DeferredLightingVertex,                              ///< Fullscreen clustered lighting geometry.
    DeferredLightingFragment,  ///< Authored lighting resolve with reconstructed world position and exported depth.
    DeferredDepthCopyFragment, ///< Copies optional prepass depth to the G-buffer owner.
    /// DeferredGBufferFragment without the alpha-coverage discard, drawn for opaque materials so tile-based GPUs keep
    /// hidden-surface removal; masked materials keep DeferredGBufferFragment.
    DeferredOpaqueGBufferFragment = DEFERRED_OPAQUE_GBUFFER_STAGE_ROLE,
    /// Forward material fragment selected for draws with valid surface charts.
    ForwardSurfaceChartFragment = FORWARD_SURFACE_CHART_STAGE_ROLE,
    /// Forward material fragment without baked-lighting sampling.
    ForwardRealtimeFragment = FORWARD_REALTIME_STAGE_ROLE,
    /// G-buffer fragment for draws that sample the baked probe volume; other draws keep DeferredGBufferFragment.
    DeferredProbeGBufferFragment = DEFERRED_PROBE_GBUFFER_STAGE_ROLE,
    /// G-buffer fragment for draws with a ready surface chart; other draws keep DeferredGBufferFragment.
    DeferredSurfaceChartGBufferFragment = DEFERRED_SURFACE_CHART_GBUFFER_STAGE_ROLE,
    /// Project lighting callback linked against the Atmosphere surface recipe.
    DeferredAtmosphereLightingFragment = ATMOSPHERE_LIGHTING_STAGE_ROLE,
    NativeRayStages = NATIVE_RAY_STAGE_ROLE, ///< Linked native ray stages sharing the persistent scene ABI.
};
/// Float vertex input width of one stage input record.
// NOLINTNEXTLINE(performance-enum-size): versioned numeric fields have explicit 32-bit widths.
enum class InputFormat : foundation::uint32
{
    Float32, ///< One float.
    Float2,  ///< Two floats.
    Float3,  ///< Three floats.
    Float4,  ///< Four floats.
};
static_assert(HEADER_BYTES == 104);
static_assert(RESOURCE_RECORD_BYTES + sizeof(foundation::uint32) == sizeof(Resource));
static_assert(CAMERA_RECORD_BYTES == sizeof(Camera));
static_assert(UNIFORM_BINDING_RECORD_BYTES == sizeof(UniformBinding));
static_assert(UNIFORM_BLOCK_RECORD_BYTES == sizeof(UniformBlock));
static_assert(UNIFORM_FIELD_RECORD_BYTES == sizeof(UniformField));
} // namespace ludus::content::render_graph_format
