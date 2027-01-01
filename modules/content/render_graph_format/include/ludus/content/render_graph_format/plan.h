#pragma once

#include <ludus/foundation/base/compiler.h>

#include <ludus/content/render_graph_format/scene_data.h>
#include <ludus/content/render_graph_format/scene_domains.h>
#include <ludus/foundation/base/types.h>

/// @file
/// Versioned numeric render-plan records shared by offline tools and Renderer.
/// Generated C++ plans use these records directly. A file codec must write each
/// field in little-endian order, never copy host struct bytes. No GPU ownership.
namespace ludus::content::render_graph_format
{
/// Static triangle execution profile: opaque/masked raster with per-draw uniforms,
/// and authored ray functions over immutable scene geometry, materials and lighting.
inline constexpr foundation::uint32 VERSION = 17;
/// Opt-in portable raster ABI: static inputs plus primitive halves and draw/instance references.
inline constexpr foundation::usize VISIBILITY_INPUT_COUNT = 8;
/// Maximum authored passes in one admitted configuration.
inline constexpr foundation::usize MAX_PASSES = 16;
/// Maximum logical resources; depth may alias a color allocation's private aspect.
inline constexpr foundation::usize MAX_RESOURCES = 32;
/// Maximum camera inputs per plan; indices are stable within its generation.
inline constexpr foundation::usize MAX_CAMERAS = 8;
/// Largest live draw extraction; admits the current imported scene profile. Setup byte budgets remain separate.
inline constexpr foundation::usize MAX_ITEMS = 1024;
/// Host preparation subgraph of a raster camera. Selected at view submission, outside the serialized pass ABI.
enum class CameraTraversal : foundation::uint8
{
    SharedGroups, ///< Reuse the snapshot's group hierarchy and test intersecting leaves inline (default).
    FullScan,     ///< Test every receiver's current world bounds independently, without group shortcuts.
    Compact,      ///< Finish producing a stable list of receiver indices before any packet reads it.
};
/// Bounded candidate resource of one camera and pass. The immutable snapshot supplies the live input count.
/// Every view rewrites the list, including after resize or reload. No index can cross a snapshot incarnation.
/// Only [0, retained) is readable. Zero means no receivers. Overflow discards the entire prefix and scans all
/// bounds. Shadow and reflection work always reads its own unrestricted domain.
struct CameraPreparationPlan final
{
    /// Maximum live geometry records per selection invocation. Empty input invokes no program.
    static constexpr foundation::usize BATCH_CAPACITY = 16;
    CameraTraversal Traversal = CameraTraversal::SharedGroups; ///< Strategy for non-reference raster receivers.
    foundation::uint32 Capacity = MAX_ITEMS; ///< Maximum compact indices per pass, clamped to renderer storage.
};
/// Largest supported mesh table in one scene replacement.
inline constexpr foundation::usize MAX_MESHES = 256;
/// Legacy program roles, including the one ray role; their numeric IDs remain stable.
inline constexpr foundation::usize LEGACY_TECHNIQUE_COUNT = 5;
/// Maximum authored techniques, matching the build-manifest configuration bound.
inline constexpr foundation::usize MAX_AUTHORED_TECHNIQUES = 8;
/// Number of additional shader pairs per raster coverage family.
inline constexpr foundation::usize ADDITIONAL_VARIANTS_PER_FAMILY = MAX_AUTHORED_TECHNIQUES - 1;
/// Number of raster stage pairs; ray traversal uses separate compute/image roles.
inline constexpr foundation::usize RASTER_TECHNIQUE_COUNT = 4;
/// Additional raster roles encode family as (role - LEGACY_TECHNIQUE_COUNT) modulo RASTER_TECHNIQUE_COUNT.
inline constexpr foundation::usize ADDITIONAL_RASTER_TECHNIQUE_COUNT =
    RASTER_TECHNIQUE_COUNT * ADDITIONAL_VARIANTS_PER_FAMILY;
/// Bounded shader-pair slots, independent of how many graph passes reuse a pair.
inline constexpr foundation::usize SCENE_TECHNIQUE_COUNT = LEGACY_TECHNIQUE_COUNT + ADDITIONAL_RASTER_TECHNIQUE_COUNT;
/// Renderer-owned image roles: bilinear and two MetalFX Spatial color interpretations.
inline constexpr foundation::usize IMAGE_TECHNIQUE_COUNT = 3;
/// All scene shader pairs and image operations.
inline constexpr foundation::usize TECHNIQUE_COUNT = SCENE_TECHNIQUE_COUNT + IMAGE_TECHNIQUE_COUNT;
/// Maximum consecutive ray invocations in one configuration.
inline constexpr foundation::usize MAX_RAY_PASSES = 12;
/// Maximum distinct callback sets shared by all configurations in one shader package.
/// This bounds callback selection, independently of each configuration's invocation count.
inline constexpr foundation::usize MAX_RAY_PROGRAMS = 16;
/// Read/write uint4 storage slots per ray invocation; shared across passes and frames.
inline constexpr foundation::usize MAX_RAY_BUFFERS = 2;
/// Read-only external input slots per ray invocation (external_input.h), separate from the persistent storage slots.
inline constexpr foundation::usize MAX_PASS_EXTERNAL_INPUTS = 2;
/// Most distinct external inputs in one configuration.
inline constexpr foundation::usize MAX_EXTERNAL_INPUTS = 8;
/// Compute binding of external input slot 0; the other slots follow it.
inline constexpr foundation::uint32 FIRST_EXTERNAL_INPUT_BINDING = 18;
/// Byte width of one persistent buffer word, matching RWStructuredBuffer<uint4>.
inline constexpr foundation::uint32 RAY_BUFFER_WORD_BYTES = 16;
/// Maximum logical bytes per RenderSize pixel in shared uint4 storage.
inline constexpr foundation::uint32 MAX_RAY_BUFFER_PIXEL_BYTES = 4096;
/// Maximum bytes in one persistent buffer, fixed or resolved per pixel.
inline constexpr foundation::uint32 MAX_RAY_BUFFER_BYTES = 256 * 1024 * 1024;
/// Maximum logical invocations in an explicit scene dispatch.
inline constexpr foundation::uint32 MAX_SCENE_WORK_ITEMS = 16 * 1024 * 1024;
/// Number of shader stages (vertex and fragment) of one technique.
inline constexpr foundation::usize TECHNIQUE_STAGE_COUNT = 2;
/// Number of artifact targets a generation may carry.
inline constexpr foundation::usize SHADER_TARGET_COUNT = 5;
/// Largest logical float32 uniform value table supplied by one draw item.
inline constexpr foundation::usize MAX_UNIFORM_VALUES = 64;
/// Largest number of uniform bindings across every technique of one plan.
inline constexpr foundation::usize MAX_UNIFORM_BINDINGS = 16;
/// Largest uniform binding slot plus one; matches the RG1 build profile (slots 0-7).
inline constexpr foundation::usize UNIFORM_SLOT_COUNT = 8;
/// Largest number of per-target block records: one per binding and carried target.
inline constexpr foundation::usize MAX_UNIFORM_BLOCKS = MAX_UNIFORM_BINDINGS * SHADER_TARGET_COUNT;
/// Largest number of per-target field records across every binding.
inline constexpr foundation::usize MAX_UNIFORM_FIELDS = 256;
/// Largest occupied byte size of one uniform block on any target.
inline constexpr foundation::usize MAX_UNIFORM_BLOCK_BYTES = 1024;
/// Largest number of distinct per-draw uniform value sets one technique prepares per extraction.
inline constexpr foundation::usize MAX_UNIFORM_SETS = 16;
/// Number of explicitly serialized four-byte fields in a current pass record (uint32 or float32).
inline constexpr foundation::usize PASS_FIELD_COUNT = 26;
/// First shader binding for independently named graph textures. This profile reuses the
/// ray visibility and capture slots. These bindings appear only in ordinary scene kernels.
inline constexpr foundation::uint32 FIRST_SHADER_TEXTURE_BINDING = 8;
/// Maximum distinct shader read/write textures a ray pass may bind.
inline constexpr foundation::uint32 MAX_SHADER_TEXTURES = 3;
/// Additional sampled color slots following the legacy GraphColorInput slot.
inline constexpr foundation::uint32 MAX_ADDITIONAL_SAMPLED_TEXTURES = 2;
/// Maximum read-only color textures exposed to a scene compute pass.
inline constexpr foundation::uint32 MAX_SAMPLED_TEXTURES = 1 + MAX_ADDITIONAL_SAMPLED_TEXTURES;
/// Shader binding for the first scene sampled texture, also exposed as GraphColorInput.
inline constexpr foundation::uint32 FIRST_SAMPLED_TEXTURE_BINDING = 12;
/// First binding in the contiguous range for the remaining sampled textures.
inline constexpr foundation::uint32 FIRST_ADDITIONAL_SAMPLED_TEXTURE_BINDING = 16;
/// Get the compute shader binding for a sampled texture slot below MAX_SAMPLED_TEXTURES.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint32 GetSampledTextureBinding(foundation::uint32 slot) noexcept
{
    return slot == 0 ? FIRST_SAMPLED_TEXTURE_BINDING : FIRST_ADDITIONAL_SAMPLED_TEXTURE_BINDING + slot - 1;
}
/// Serialized four-byte field index of Pass::DenoisingQuality, stable since it was appended in
/// runtime package version 16; later versions append fields after it.
inline constexpr foundation::usize PASS_DENOISING_QUALITY_FIELD = 18;
static_assert(PASS_DENOISING_QUALITY_FIELD < PASS_FIELD_COUNT);
/// Maximum samples in an authored Accumulate operation; zero selects individual ray samples.
inline constexpr foundation::uint32 MAX_ACCUMULATION_SAMPLES = 4096;
/// Smallest admitted positive linear exposure multiplier for an authored ToneMap operation.
inline constexpr foundation::float32 MIN_TONE_MAPPING_EXPOSURE = .01F;
/// Largest admitted linear exposure multiplier; zero bypasses tone mapping and display encoding.
inline constexpr foundation::float32 MAX_TONE_MAPPING_EXPOSURE = 64;
/// Display curve an authored ToneMap applies after exposure and before sRGB encoding. Serialized values are
/// stable. Zero is Reinhard, the curve every earlier generation applied, and the value a pass without a
/// ToneMap (zero exposure) carries.
// NOLINTNEXTLINE(performance-enum-size): serialized fields use explicit 32-bit widths.
enum class DisplayCurve : foundation::uint32
{
    Reinhard = 0,   ///< Per-channel x / (1 + x); admitted for ray and clustered deferred raster output.
    PbrNeutral = 1, ///< Khronos PBR Neutral; admitted for ray and clustered deferred raster output.
};
/// Spatial antialiasing (FXAA 3.11) an authored Antialias applies to a pass's finished image. Serialized values are
/// stable. Zero, the value of every earlier generation, leaves the image unfiltered.
// NOLINTNEXTLINE(performance-enum-size): serialized fields use explicit 32-bit widths.
enum class SpatialAntialiasing : foundation::uint32
{
    Off = 0,      ///< No filter pass and no intermediate image.
    Fast = 1,     ///< Short edge search with a wider contrast threshold.
    Balanced = 2, ///< Longer edge search, tighter threshold and a stronger sub-pixel blend.
};
/// Quality/cost preference for image processing. Serialized values are stable; zero is reserved.
// NOLINTNEXTLINE(performance-enum-size): serialized fields use explicit 32-bit widths.
enum class ProcessingQuality : foundation::uint32
{
    Fast = 1, ///< Favor throughput and lower memory use; suitable for previews.
    Balanced, ///< Trade quality for interactive rendering cost.
    High,     ///< Favor reconstruction quality; suitable for final images.
};
/// Resource or input index absent from the declared plan.
inline constexpr foundation::uint32 ABSENT = ~foundation::uint32{0};
/// Compiled scene shader-pair or renderer-owned image operation, independent of graph instance and viewport size.
/// Values below LEGACY_TECHNIQUE_COUNT name the historical pairs. Additional
/// raster pairs occupy [LEGACY_TECHNIQUE_COUNT, SCENE_TECHNIQUE_COUNT); GetTechniqueFamily
/// returns their coverage family and preserves image operations. Numeric plans select these bounded values explicitly.
// NOLINTNEXTLINE(performance-enum-size): versioned numeric fields have explicit 32-bit widths.
enum class Technique : foundation::uint32
{
    ColorAndDepth,       ///< Authored opaque color plus depth stage pair.
    DepthOnly,           ///< Authored opaque void fragment plus identical static geometry path.
    MaskedColorAndDepth, ///< Authored masked color stage pair with its own coverage function.
    MaskedDepthOnly,     ///< Separately authored masked coverage function plus identical masked geometry path.
    RayTracing,          ///< Authored triangle ray generation/miss/closest-hit functions, lowered to GPU BVH traversal.
    /// Full-target bilinear RGBA8 reconstruction using renderer-owned composition shaders; no scene draw.
    BilinearUpscale = SCENE_TECHNIQUE_COUNT,
    /// MetalFX Spatial, single-sample RGBA8 linear-light reconstruction on supported Metal devices.
    MetalFxSpatialUpscale,
    /// MetalFX Spatial, RGBA8 perceptual tone-mapped reconstruction on supported Metal devices.
    MetalFxSpatialPerceptualUpscale,
};
/// Whether this is a valid renderer-owned image operation without scene shader stages.
[[nodiscard]] LUDUS_INLINE constexpr bool IsImageTechnique(Technique technique) noexcept
{
    const foundation::usize index = static_cast<foundation::usize>(technique);
    return index >= SCENE_TECHNIQUE_COUNT && index < TECHNIQUE_COUNT;
}
/// Return a scene coverage family, or an image operation unchanged; no allocation.
/// @pre The numeric role is less than TECHNIQUE_COUNT.
[[nodiscard]] LUDUS_INLINE constexpr Technique GetTechniqueFamily(Technique technique) noexcept
{
    const foundation::usize index = static_cast<foundation::usize>(technique);
    return index < LEGACY_TECHNIQUE_COUNT || index >= SCENE_TECHNIQUE_COUNT
               ? technique
               : static_cast<Technique>((index - LEGACY_TECHNIQUE_COUNT) % RASTER_TECHNIQUE_COUNT);
}
/// Logical image aspect; physical depth is owned by its Backing allocation.
// NOLINTNEXTLINE(performance-enum-size): versioned numeric fields have explicit 32-bit widths.
enum class Aspect : foundation::uint32
{
    Color,  ///< Color attachment; stored channel interpretation belongs to its producing technique.
    Depth,  ///< Depth32Float private depth aspect.
    Buffer, ///< Zero-initialized persistent uint4 storage; Width is bytes and Height is one.
};
/// Initialization of the complete attachment, before viewport/scissor clipping.
// NOLINTNEXTLINE(performance-enum-size): versioned numeric fields have explicit 32-bit widths.
enum class Load : foundation::uint32
{
    Clear,   ///< Define the full attachment.
    Load,    ///< Preserve initialized earlier contents.
    Discard, ///< Earlier contents are undefined.
};
/// Contents retained after execution.
// NOLINTNEXTLINE(performance-enum-size): versioned numeric fields have explicit 32-bit widths.
enum class Store : foundation::uint32
{
    Store,   ///< Preserve defined output.
    Discard, ///< Output becomes undefined.
};
/// Artifact representation; also selects the target-specific uniform layout records.
// NOLINTNEXTLINE(performance-enum-size): versioned numeric fields have explicit 32-bit widths.
enum class ShaderTarget : foundation::uint32
{
    Metal,  ///< Metal Shading Language source text.
    Spirv,  ///< SPIR-V words; the byte length is a multiple of four.
    Wgsl,   ///< WGSL source text.
    GlslEs, ///< GLSL ES 3.00 source text.
    /// Direct3D 12 DXIL container bytes (shader model 6.0), signed by the pinned DXC. The
    /// stage record layout is unchanged; readers that predate this target reject it.
    Dxil,
};
/// Shader stages that read one uniform binding.
// NOLINTNEXTLINE(performance-enum-size): versioned numeric fields have explicit 32-bit widths.
enum class Visibility : foundation::uint32
{
    Vertex = 1,   ///< Read by the technique's vertex stage only.
    Fragment = 2, ///< Read by the technique's fragment stage only.
    Both = 3,     ///< Read by both stages with one identical schema and layout.
};
/// Authored encoding of a graph-owned color attachment.
// NOLINTNEXTLINE(performance-enum-size): The versioned render graph encoding is a 32-bit word.
enum class ColorEncoding : foundation::uint32
{
    Rgba8Unorm,  ///< Default linear normalized color attachment.
    Rgba16Float, ///< Linear floating-point color attachment for HDR raster output.
};
/// Largest resolved image dimension and scale component admitted by graph authoring.
inline constexpr foundation::uint32 MAX_TARGET_EXTENT = 16384;
/// Logical image requirement. Fixed extents are pixels; relative extents carry
/// nominal offline dimensions plus a rational scale of each view's drawable size.
/// No runtime native handle. Width/Height are resolved per instance before allocation.
struct Resource final
{
    foundation::uint32 Width;               ///< Positive pixel width, or Buffer byte capacity (multiple of 16).
    foundation::uint32 Height;              ///< Positive physical height.
    Aspect Kind;                            ///< Color, depth or persistent raw storage.
    foundation::uint32 Backing;             ///< Index of the color/private-depth allocation owner; may name itself.
    foundation::uint32 IsSurface;           ///< Zero or one; owner is the acquired presentation surface.
    foundation::uint32 IsExported;          ///< Zero or one; output may be leased after producer completion.
    foundation::uint32 ViewNumerator = 0;   ///< Zero selects fixed Width/Height; otherwise scale numerator.
    foundation::uint32 ViewDenominator = 1; ///< Positive scale denominator; both components at most MAX_TARGET_EXTENT.
    foundation::uint32 BytesPerPixel = 0;   ///< Buffer byte stride per RenderSize pixel; zero selects fixed capacity.
    ColorEncoding Encoding = ColorEncoding::Rgba8Unorm; ///< Encoding for graph-owned color only.
};
/// Maximum named structured buffers in one native triangle-ray invocation.
inline constexpr foundation::usize MAX_STORAGE_BUFFERS = 2;
/// First user storage slot; lower slots belong to the renderer's ray interface.
inline constexpr foundation::uint32 FIRST_STORAGE_SLOT = 6;
/// Maximum reflected element stride, in bytes.
inline constexpr foundation::uint32 MAX_STORAGE_STRIDE = 4096;
/// Maximum fixed or per-pixel element count admitted by authoring.
inline constexpr foundation::uint32 MAX_STORAGE_ELEMENTS = 16 * 1024 * 1024;
/// Number of serialized uint32 fields in a structured storage record.
inline constexpr foundation::usize STORAGE_BUFFER_FIELD_COUNT = 4;
/// Graph-owned, zero-initialized structured storage for one ray job. Contents persist
/// across dispatches and reset with scene/camera/extent/generation replacement.
/// Buffers are private to that job; no host upload, export or implicit ping-pong.
struct StorageBuffer final
{
    foundation::uint32 Slot; ///< Unique shader slot in [FIRST_STORAGE_SLOT, FIRST_STORAGE_SLOT + MAX_STORAGE_BUFFERS).
    foundation::uint32 Stride;     ///< Reflected element bytes, positive multiple of four, at most MAX_STORAGE_STRIDE.
    foundation::uint32 Count;      ///< Fixed element count; zero means one element per resolved color-target pixel.
    foundation::uint32 IsReadOnly; ///< One for StructuredBuffer, zero for RWStructuredBuffer.
};
/// Required destination for one active camera, verified independently of pass coverage.
struct Camera final
{
    foundation::uint32 Target; ///< Logical surface color or exported color/depth resource.
};
/// Traversal required by a ray pass; callback signatures are shared by every strategy.
/// Compute strategies are the per-pass LUDUS_GRAPH_TRAVERSAL_* codes of the linked ray kernel.
// NOLINTNEXTLINE(performance-enum-size): versioned numeric field has an explicit width.
enum class RayTraversal : foundation::uint32
{
    NativeQuery,      ///< Native inline queries require an enabled hardware ray profile.
    TriangleLoop,     ///< Ordinary GPU compute intersects packed World triangles; no native ray resources.
    Custom,           ///< Authored compute traversal supplies closest and visibility queries; no native ray resources.
    HardwarePipeline, ///< Native ray-generation/hit/miss stages with hardware BVH traversal.
    ComputeBvh,       ///< Ordinary GPU compute walks the renderer's packed BVH; no native ray resources.
};
/// Admitted draw classes. Transparent fixes the order to back-to-front, all other choices use state order.
// NOLINTNEXTLINE(performance-enum-size): serialized as one 32-bit word.
enum class DrawSelection : foundation::uint32
{
    OpaqueAndMasked, ///< Historical default, narrowed by the pass's material technique.
    Opaque,          ///< Only solid static items.
    Masked,          ///< Only masked items using the authored discard technique.
    Transparent,     ///< Flat premultiplied color with read-only depth testing.
};
/// One retained scene raster or triangle ray operation; indices are checked before GPU setup.
struct Pass final
{
    Technique Program;         ///< Explicit authored shader choice.
    foundation::uint32 Camera; ///< Camera extraction index, or ABSENT for a buffer-only scene dispatch.
    foundation::uint32 Color;  ///< Logical color resource, or ABSENT for a depth-only or buffer-only pass.
    foundation::uint32 Depth;  ///< Logical depth resource; ABSENT for ray passes, which produce only color.
    Load ColorLoad;            ///< For depth-only techniques, declares compatibility color initialization.
    Store ColorStore;          ///< For depth-only techniques, controls compatibility allocation color retention.
    Load DepthLoad;            ///< Depth initialization.
    Store DepthStore;          ///< Depth validity after this operation.
    foundation::uint32 AllowsRepeatedCoverage; ///< Zero or one; explicitly permits repeated rendering in a role/view.
    /// Selected SCENE_DATA_* groups. Geometry is mandatory; default preserves full-scene callers.
    foundation::uint32 SceneData = SCENE_DATA_ALL;
    foundation::uint32 RayProgram = 0;   ///< Callback-set selector in the cooked ray kernel; zero for raster.
    foundation::uint32 Buffer0 = ABSENT; ///< First persistent storage resource, or ABSENT for a private dummy.
    foundation::uint32 Buffer1 = ABSENT; ///< Second persistent storage resource, or ABSENT for a private dummy.
    /// Optional RGBA8 visibility read; paired with VisibilityDepth and produced by the preceding raster pass.
    foundation::uint32 Visibility = ABSENT;
    /// Optional Depth32Float read, sharing Visibility's backing allocation, camera and scene generation.
    foundation::uint32 VisibilityDepth = ABSENT;
    /// Authored Accumulate sample limit, bounded by MAX_ACCUMULATION_SAMPLES. Zero outputs
    /// individual samples indefinitely. Positive values average linear radiance before display
    /// conversion and reset on accepted camera, scene, extent or shader replacement.
    foundation::uint32 AccumulationSamples = 0;
    /// Zero bypasses display conversion. Otherwise a finite multiplier within
    /// [MIN_TONE_MAPPING_EXPOSURE, MAX_TONE_MAPPING_EXPOSURE] applies exposure, ToneMappingCurve and
    /// sRGB encoding: after the optional linear RGB mean of a ray pass, or inside the lighting resolve
    /// of a clustered deferred ColorAndDepth pass. Other techniques require zero.
    foundation::float32 ToneMappingExposure = 0;
    /// Offscreen initialized RGBA8 source for image operations, or an earlier ordered scene pass's
    /// color output sampled by scene compute. Color is a distinct output allocation. ABSENT when unused.
    foundation::uint32 SourceColor = ABSENT;
    /// Zero bypasses denoising; otherwise ProcessingQuality selects OIDN RT HDR filtering
    /// after accumulation and before display conversion. Requires an enabled native OIDN profile.
    foundation::uint32 DenoisingQuality = 0;
    /// Ray-pass traversal requirement; ignored for raster/image passes, which retain NativeQuery (zero).
    RayTraversal Traversal = RayTraversal::NativeQuery;
    /// Curve of the ToneMap described by ToneMappingExposure; Reinhard when that exposure is zero.
    /// Packages before RASTER_TONE_MAPPING_PACKAGE_VERSION imply Reinhard.
    DisplayCurve ToneMappingCurve = DisplayCurve::Reinhard;
    /// Positive for a scene compute work-item pass with no camera or automatic color output.
    foundation::uint32 WorkItemCount = 0;
    /// Explicit storage-texture launch width in existing numeric plans. Both dimensions must be
    /// positive together. New callers can select a storage texture independently with HasStorageTexture.
    foundation::uint32 StorageLaunchWidth = 0;
    /// Explicit storage-texture launch height in existing numeric plans.
    foundation::uint32 StorageLaunchHeight = 0;
    /// Explicit launch width for ray dispatch. Zero derives the size from Color or the legacy storage size.
    foundation::uint32 ImageLaunchWidth = 0;
    /// Explicit launch height. The automatic output writes RGB at the matching launch coordinate in Color,
    /// while a storage texture shader can select any texel in Color.
    foundation::uint32 ImageLaunchHeight = 0;
    /// Whether the shader reads and writes Color through GraphStorageTexture. Requires a dedicated offscreen
    /// RGBA8 target. Explicit storage launch dimensions also select this access mode for existing plans.
    bool HasStorageTexture = false;
    /// Graph resource IDs in shader storage slot order. Unused slots are ABSENT and follow the bound slots.
    foundation::uint32 ShaderTextures[MAX_SHADER_TEXTURES]{ABSENT, ABSENT, ABSENT};
    /// Sampled color inputs after SourceColor, in shader slot order. Unused trailing slots are ABSENT.
    foundation::uint32 AdditionalSampledTextures[MAX_ADDITIONAL_SAMPLED_TEXTURES]{ABSENT, ABSENT};
    /// One bit per occupied ShaderTextures slot. Set to clear the full target to transparent black before dispatch.
    foundation::uint32 ShaderTextureClearMask = 0;
    /// Raster selection and associated ordering policy. Other operations retain the default.
    DrawSelection Selection = DrawSelection::OpaqueAndMasked;
    /// Filter of the pass's finished color, after its display conversion and overlays. Off except for a clustered
    /// deferred ColorAndDepth pass; see IsAntialiasingAdmitted.
    SpatialAntialiasing Antialiasing = SpatialAntialiasing::Off;
    /// Declared per-role domains of the Scene the pass reads (scene_domains.h); equal in every scene pass of a plan,
    /// which reads one Scene. Zero when the Scene declares none, and in image operations.
    foundation::uint32 SceneIntent = 0;
    /// Classes the pass serves per role with their quality (scene_domains.h). Zero when the cooker recorded none.
    foundation::uint32 SceneService = 0;
    /// Rows of the plan's external input table (external_input.h) in shader slot order. Unused trailing slots are
    /// ABSENT. The pass can only read them.
    foundation::uint32 ExternalInputs[MAX_PASS_EXTERNAL_INPUTS]{ABSENT, ABSENT};
};
/// Number of occupied external input slots. An admitted Pass has no gaps between bound slots.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint32 GetExternalInputCount(const Pass& pass) noexcept
{
    foundation::uint32 count = 0;
    while (count < MAX_PASS_EXTERNAL_INPUTS && pass.ExternalInputs[count] != ABSENT)
    {
        ++count;
    }
    return count;
}
/// Whether a pass's scene words are both zero, or both known on a scene pass.
[[nodiscard]] LUDUS_INLINE constexpr bool AreSceneDomainsAdmitted(const Pass& pass) noexcept
{
    if (pass.SceneIntent == 0 && pass.SceneService == 0)
    {
        return true;
    }
    return IsImageTechnique(pass.Program) == false && pass.SceneIntent != 0 && pass.SceneService != 0 &&
           IsSceneIntentAdmitted(pass.SceneIntent) == true && IsSceneServiceAdmitted(pass.SceneService) == true;
}
/// Whether a pass may filter its finished image: Off anywhere, or a known mode on a ColorAndDepth pass that clears its
/// color. Any other mode also needs the clustered deferred profile, which owns the filter; that program check belongs
/// to its consumer.
[[nodiscard]] LUDUS_INLINE constexpr bool IsAntialiasingAdmitted(const Pass& pass) noexcept
{
    if (pass.Antialiasing == SpatialAntialiasing::Off)
    {
        return true;
    }
    return (pass.Antialiasing == SpatialAntialiasing::Fast || pass.Antialiasing == SpatialAntialiasing::Balanced) &&
           pass.Program == Technique::ColorAndDepth && pass.ColorLoad == Load::Clear;
}
/// Check the selection against the shader family and attachment loads before creating device resources.
[[nodiscard]] LUDUS_INLINE constexpr bool IsDrawSelectionValid(const Pass& pass) noexcept
{
    const Technique family = GetTechniqueFamily(pass.Program);
    switch (pass.Selection)
    {
        case DrawSelection::OpaqueAndMasked:
            return true;
        case DrawSelection::Opaque:
            return family == Technique::ColorAndDepth || family == Technique::DepthOnly;
        case DrawSelection::Masked:
            return family == Technique::MaskedColorAndDepth || family == Technique::MaskedDepthOnly;
        case DrawSelection::Transparent:
            return family == Technique::ColorAndDepth && pass.ColorLoad == Load::Load && pass.DepthLoad == Load::Load;
    }
    return false;
}
/// Number of occupied slots. An admitted Pass has no gaps between bound slots.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint32 GetShaderTextureCount(const Pass& pass) noexcept
{
    foundation::uint32 count = 0;
    while (count < MAX_SHADER_TEXTURES && pass.ShaderTextures[count] != ABSENT)
    {
        ++count;
    }
    return count;
}
/// Get the resource ID for a RayTracing pass's sampled texture slot below MAX_SAMPLED_TEXTURES.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint32 GetSampledTexture(const Pass& pass,
                                                                          foundation::uint32 slot) noexcept
{
    return slot == 0 ? pass.SourceColor : pass.AdditionalSampledTextures[slot - 1];
}
/// Get the number of occupied sampled color slots in an admitted pass. Image operations return zero.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint32 GetSampledTextureCount(const Pass& pass) noexcept
{
    foundation::uint32 count = 0;
    while (pass.Program == Technique::RayTracing && count < MAX_SAMPLED_TEXTURES &&
           GetSampledTexture(pass, count) != ABSENT)
    {
        ++count;
    }
    return count;
}
/// Whether Color is bound for shader read/write access, including existing numeric plans with explicit storage sizes.
[[nodiscard]] LUDUS_INLINE constexpr bool UsesStorageTexture(const Pass& pass) noexcept
{
    return pass.HasStorageTexture == true || pass.StorageLaunchWidth != 0;
}
/// Whether a pass's ToneMap fields form an admitted pair: a zero exposure with the Reinhard (zero) code, or an exposure
/// in [MIN_TONE_MAPPING_EXPOSURE, MAX_TONE_MAPPING_EXPOSURE] with either curve on a RayTracing or ColorAndDepth pass.
/// A raster pass additionally needs the clustered deferred profile, whose lighting resolve applies it; that program
/// check belongs to its consumer.
[[nodiscard]] LUDUS_INLINE constexpr bool IsToneMappingAdmitted(const Pass& pass) noexcept
{
    if (pass.ToneMappingExposure == 0)
    {
        return pass.ToneMappingCurve == DisplayCurve::Reinhard;
    }
    if ((pass.ToneMappingExposure >= MIN_TONE_MAPPING_EXPOSURE &&
         pass.ToneMappingExposure <= MAX_TONE_MAPPING_EXPOSURE) == false)
    {
        return false;
    }
    return (pass.Program == Technique::RayTracing || pass.Program == Technique::ColorAndDepth) &&
           (pass.ToneMappingCurve == DisplayCurve::Reinhard || pass.ToneMappingCurve == DisplayCurve::PbrNeutral);
}
/// One read-only uniform binding of a technique, filled per draw from logical values.
/// Its values occupy [ValueOffset, ValueOffset + ValueCount) of each item's float32
/// table; bindings of different techniques that use one schema share that span.
struct UniformBinding final
{
    Technique Program;              ///< Technique whose stages read the binding.
    foundation::uint32 Slot;        ///< Group/set-zero binding number, below UNIFORM_SLOT_COUNT.
    Visibility Stages;              ///< Stages that declare the binding.
    foundation::uint32 ValueOffset; ///< First logical float32 value of its schema.
    foundation::uint32 ValueCount;  ///< Positive logical float32 value count of its schema.
};
/// Occupied byte size of one binding on one carried target, from target reflection.
struct UniformBlock final
{
    foundation::uint32 Binding; ///< Index into the plan's uniform binding table.
    ShaderTarget Target;        ///< Target whose emitted layout this describes.
    foundation::uint32 Size;    ///< Positive occupied bytes, at most MAX_UNIFORM_BLOCK_BYTES.
};
/// Target byte offset of one schema field; fields of a block appear in schema order.
struct UniformField final
{
    foundation::uint32 Binding;     ///< Index into the plan's uniform binding table.
    ShaderTarget Target;            ///< Target whose emitted layout this describes.
    foundation::uint32 ValueOffset; ///< First logical value, relative to the binding's ValueOffset.
    foundation::uint32 Components;  ///< Float32 component count, 1 to 4.
    foundation::uint32 ByteOffset;  ///< Four-byte aligned offset inside the target block.
};
/// Header for a generated configuration; limits include unexecuted root effects.
struct Header final
{
    foundation::uint32 Version;             ///< VERSION.
    foundation::uint32 ResourceCount;       ///< Bounded resource table size.
    foundation::uint32 PassCount;           ///< Bounded scene operation count.
    foundation::uint32 CameraCount;         ///< Required current camera input count.
    foundation::uint32 UniformValueCount;   ///< Logical float32 values each drawn item supplies; zero when unbound.
    foundation::uint32 UniformBindingCount; ///< Bounded uniform binding table size.
    foundation::uint32 UniformBlockCount;   ///< Bounded per-target block table size.
    foundation::uint32 UniformFieldCount;   ///< Bounded per-target field table size.
};
static_assert(sizeof(StorageBuffer) == sizeof(foundation::uint32) * STORAGE_BUFFER_FIELD_COUNT);
/// Number of explicitly serialized resource fields in the current runtime layout.
inline constexpr foundation::usize RESOURCE_FIELD_COUNT = 10;
static_assert(sizeof(Resource) == sizeof(foundation::uint32) * RESOURCE_FIELD_COUNT);
static_assert(sizeof(Camera) == sizeof(foundation::uint32));
static_assert(sizeof(UniformBinding) == sizeof(foundation::uint32) * 5);
static_assert(sizeof(UniformBlock) == sizeof(foundation::uint32) * 3);
static_assert(sizeof(UniformField) == sizeof(foundation::uint32) * 5);
static_assert(sizeof(Header) == sizeof(foundation::uint32) * 8);
} // namespace ludus::content::render_graph_format
