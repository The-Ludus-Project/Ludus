#pragma once

#include <ludus/content/render_graph_format/scene_data.h>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/reference_path_trace.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/lifetime.h>

#include "../../shaders/renderer_gpu_preview_layout.h"
#include "../../shaders/renderer_reference_layout.h"
#include "../../shaders/wave_connection_layout.h"
#include "../../shaders/wave_sampling_layout.h"
#include "environment_data.h"
#include "reference_bvh.h"
#include "reference_fiber.h"
#include "reference_light_sampling.h"
#include "reference_medium.h"
#include "reference_sky.h"
#include "reference_strand_scene.h"
#include "wave_polarization.h"

namespace ludus::graphics::renderer::internal
{
/// Shared addressed-random domain for reference captures and authored triangle-ray graph jobs.
inline constexpr foundation::uint32 REFERENCE_RANDOM_DOMAIN = 0x52543031;
/// Largest absolute world-space coordinate, in metres, that reference and preview rays accept.
inline constexpr foundation::float32 MAX_WORLD_COORDINATE = 1000000;
namespace math = foundation::math;
using namespace foundation;
struct ReferenceMeshData final
{
    rhi::DeviceHandle Device;
    Array<math::Vector3> Positions, Normals;
    Array<math::Vector2> Uvs;
    Array<math::Vector2> MaterialUvs1;
    Array<math::Vector4> Tangents;
    Array<math::Vector4> Colors;
    Array<uint32> Indices;
    rhi::RayGeometryHandle Geometry{};
    rhi::RasterStatus NativeStatus = rhi::RasterStatus::NotReady;
    usize CpuBytes = 0;
    ~ReferenceMeshData() noexcept
    {
        static_cast<void>(rhi::Destroy(Device, Geometry));
    }
};
struct ReferenceSurfaceData final
{
    ReferenceBsdf Bsdf;
    /// Program of a Program-model Bsdf; tracers point Bsdf.ProgramOrNull at it for each evaluation.
    content::scene_format::MaterialProgram Program{};
    math::Vector4 Tint{1, 1, 1, 1}, UvTransform{1, 1, 0, 0};
    math::Vector3 Emission{};
    bool IsEmissionTwoSided = true;
    rhi::SamplerDescription Sampler;
    MaterialAlpha Alpha = MaterialAlpha::Opaque;
    float32 AlphaCutoff = 0.5F;
    bool HasTexture = false;
    bool HasSurfaceMap = false;
    bool HasEmissionMap = false;
    float32 NormalScale = 1;
    bool AreAuthoredInputsEnabled = false;
    uint32 MaterialUvSet = 0;
    /// Skin materials: the linear RGB scattering distance of Christensen and Burley's normalized diffusion profile, in
    /// world metres (MaterialScattering::K). Zero for every other model; Bsdf keeps the surface lobes either way.
    math::Vector3 SubsurfaceDistanceWorld{};
};
struct ReferenceTriangle final
{
    math::Vector3 Positions[3], Normals[3];
    math::Vector2 Uvs[3];
    math::Vector4 Tangents[3];
    math::Vector4 Colors[3];
    math::Vector3 GeometricNormal{}, Error{};
    float32 Area = 0;
    uint32 Instance = 0, Primitive = 0;
    uint32 ShaderInstance = 0;
    uint32 ShaderDraw = 0;
    uint32 ShaderMaterial = DEFAULT_SCENE_MATERIAL;
    uint32 ShaderSlot = 0;
    uint32 ShaderMaterialKind = 0;
    uint32 ShaderEmitter = DEFAULT_SCENE_MATERIAL;
    uint64 ShaderSourceId = 0;
    /// Connected subsurface region of a positive-distance skin triangle (BuildReferenceSubsurfaceRegions);
    /// LUDUS_REFERENCE_SUBSURFACE_NO_REGION for every other triangle.
    uint32 SubsurfaceRegion = LUDUS_REFERENCE_SUBSURFACE_NO_REGION;
};
/// World bounds of one authored-graph mesh emitter's positive-area triangles, read by
/// scene_shader.slang GetEmitterBounds. Fixed for the scene's SourceGeneration.
struct ReferenceEmitterBounds final
{
    /// Centred on the vertex AABB; encloses every vertex up to float32 rounding.
    math::Sphere SphereWorld;
    /// Unit area-weighted mean geometric normal; +Z when the normals cancel.
    math::Vector3 NormalAxisWorld = {0, 0, 1};
    /// Every geometric normal is within acos(CosConeHalfAngle) of the axis; -1 covers all directions.
    float32 CosConeHalfAngle = -1;
    bool IsEmissionTwoSided = true;
};
struct ReferenceInstance final
{
    const ReferenceSurfaceData* Surface = nullptr;
    rhi::TextureCpuContent Texture;
    rhi::TextureCpuContent SurfaceMap;
    rhi::TextureCpuContent EmissionMap;
    usize FirstTriangle = 0, TriangleCount = 0;
    uint64 SourceId = 0;
};
static_assert(REFERENCE_BVH_MAX_DEPTH + 2 < LUDUS_REFERENCE_STACK_SIZE, "traversal stack covers the deepest leaf");
/// Per-triangle uint32 arrays of ReferenceSceneData (Order, Emitters and EmitterCdf)
/// that scene memory estimates reserve before the BVH and emitter CDF are built.
inline constexpr usize REFERENCE_TRIANGLE_INDEX_ARRAYS = 3;
struct ReferenceSceneData final
{
    math::Aabb3 Bounds;
    Array<ReferenceTriangle> Triangles;
    /// BVH primitive order, or the exact plane index for native queries (no CPU hierarchy).
    Array<uint32> Order;
    Array<uint32> Emitters;
    /// Inclusive cumulative integer selection weights, one per ascending `Emitters` entry.
    /// BuildReferenceEmitterSelection derives them from emitted luminance times area.
    Array<uint32> EmitterCdf;
    Array<ReferenceBvhNode> Nodes;
    Array<ReferenceInstance> Instances;
    usize InstanceCount = 0;
    rhi::RaySceneHandle Native{};
    /// HasReferenceDielectric of the final instances: shadow segments of delta lights may cross panes.
    bool HasDielectric = false;
    uint64 FingerprintLow = 0, FingerprintHigh = 0;
    usize CpuBytes = 0;
};
struct ReferenceSum final
{
    math::Vector3 Value{}, Compensation{};
    void Add(math::Vector3 sample) noexcept
    {
        const auto adjusted = sample - Compensation;
        const auto combined = Value + adjusted;
        Compensation = (combined - Value) - adjusted;
        Value = combined;
    }
};
struct ReferenceAccumulator final
{
    ReferenceSum Emission, Direct, Indirect;
    uint32 Samples = 0;
};
/// Means of the committed sums, zero without samples. The radiance adds the scaled components: scaling their sum
/// instead rounds differently when the count is not a power of two.
[[nodiscard]] inline ReferencePixel ComputeReferencePixel(const ReferenceAccumulator& accumulator) noexcept
{
    const float32 weight = accumulator.Samples == 0 ? 0.0F : 1 / static_cast<float32>(accumulator.Samples);
    const math::Vector3 emission = accumulator.Emission.Value * weight;
    const math::Vector3 direct = accumulator.Direct.Value * weight;
    const math::Vector3 indirect = accumulator.Indirect.Value * weight;
    return {emission + direct + indirect, emission, direct, indirect, accumulator.Samples};
}
/// Most visibility queries the single-scattering event of one segment through a medium issues: its light sample and,
/// under SeparateDirectional, its directional light sample.
inline constexpr usize REFERENCE_MEDIUM_SHADOWS_PER_EVENT = 2;
/// Most visibility queries one path vertex issues: one per light technique of the resampled estimator, and one
/// for UniformArea, plus those of the medium scattering event of the segment that reached it.
inline constexpr usize REFERENCE_MAX_SHADOWS_PER_VERTEX =
    REFERENCE_LIGHT_TECHNIQUE_COUNT + REFERENCE_MEDIUM_SHADOWS_PER_EVENT;
/// Whether `sampling` resamples emitters (sampler versions 2 and 3), which share one estimator and random layout.
[[nodiscard]] inline constexpr bool IsReferenceResampled(ReferenceLightSampling sampling) noexcept
{
    return sampling == ReferenceLightSampling::ResampledProjectedSolidAngle ||
           sampling == ReferenceLightSampling::ResampledFormFactor;
}
/// Queries one tile path may submit in a bounce: its shadow rays, those of a scattering medium's event when
/// isMediumScattering is true, and its continuation.
[[nodiscard]] inline constexpr usize GetReferenceRaysPerPath(ReferenceLightSampling sampling,
                                                             bool isMediumScattering) noexcept
{
    const usize surfaceShadows =
        IsReferenceResampled(sampling) == true || sampling == ReferenceLightSampling::SeparateDirectional
            ? REFERENCE_LIGHT_TECHNIQUE_COUNT
            : 1;
    return surfaceShadows + (isMediumScattering == true ? REFERENCE_MEDIUM_SHADOWS_PER_EVENT : 0) + 1;
}
/// Camera segments of a specular chain: the glass events a path followed since its last non-specular vertex (or the
/// camera). When the chain reaches an emitter, the optical profile relays the light's connection back through them.
struct ReferenceOpticalRelay final
{
    /// Start of each camera segment: the receiver's offset ray origin (the vertex whose scattering ended coherence, or
    /// the camera), then each glass event's surface position. A transmitted ray's offset origin lies beyond its
    /// interface, so events keep the surface point and the connection's endpoint escapes clear the interface.
    StaticArray<math::Vector3, LUDUS_WAVE_CONNECTION_LEGS> OriginsWorld{};
    /// Real refractive index of each segment's medium; zero until an event on that segment infers it.
    StaticArray<float32, LUDUS_WAVE_CONNECTION_LEGS> RefractiveIndices{};
    /// The event that ends segment i reflects; otherwise it transmits.
    StaticArray<bool, LUDUS_WAVE_CONNECTION_LEGS> IsReflected{};
    /// Segments begun: one more than the specular events recorded.
    uint32 SegmentCount = 0;
    /// Two events disagreed about a segment's medium, or the chain needs more than LUDUS_WAVE_CONNECTION_LEGS legs.
    bool HasConflict = false;
};
/// ReferenceOpticalPathSampling::BidirectionalLightSubpaths: the multiple-importance state that a camera subpath
/// carries between its rough vertices (reference_path.cpp, "Light subpaths"). A density is the area density of a rough
/// vertex given the rough vertex before it; across a link through glass it drops the squared distance and the Fresnel
/// choices, which every strategy that samples the link shares.
struct ReferenceSubpathWeights final
{
    /// The last rough vertex before the current vertex.
    math::Vector3 LastRoughWorld{};
    /// Sum of the squared density ratios of the light strategies that split the path before the last rough vertex,
    /// relative to the camera's, finalized with the direction that left that vertex.
    float32 Sum = 0;
    /// The camera's density of the last rough vertex; zero for the first rough vertex.
    float32 LastForwardDensity = 0;
    /// |cos| between the last rough vertex's geometric normal and the direction that left it.
    float32 LastLeaveCosine = 0;
    /// The camera's BSDF density per steradian of the direction that left the last rough vertex.
    float32 LinkPdf = 0;
    bool HasLastRough = false;
    /// The link from the last rough vertex to the current vertex crossed no glass.
    bool IsLinkDirect = false;
    /// A link without glass joined two rough vertices before the last rough vertex.
    bool HasEarlierDirectLink = false;
};
/// Progress of one delta light's shadow segment through glass (reference_pane_shadow.h).
struct ReferencePaneWalk final
{
    /// The next closest-hit query.
    rhi::RayInput Ray{};
    /// The light's position, meaningful with HasFiniteEndpoint.
    math::Vector3 EndWorld{};
    /// Product of the crossed thin panes' transmittances.
    float32 Transmittance = 1;
    /// Dielectric triangles crossed so far.
    uint32 InterfaceCount = 0;
    bool HasFiniteEndpoint = false;
    /// The segment crossed solid glass, so no light arrives along it.
    bool HasSolidGlass = false;
};
struct ReferencePath final
{
    math::Vector3 Emission{}, Direct{}, Indirect{}, Throughput{1, 1, 1};
    math::Vector3 PreviousPoint{};
    /// Shadowed contributions of this vertex's light samples; ShadowCount entries are pending.
    StaticArray<math::Vector3, REFERENCE_MAX_SHADOWS_PER_VERTEX> PendingDirects{};
    rhi::RayInput Ray{};
    rhi::RayInput Next{};
    StaticArray<rhi::RayInput, REFERENCE_MAX_SHADOWS_PER_VERTEX> Shadows{};
    /// Whether an occluded shadow segment continues through panes: its light is a delta light and the scene has glass.
    StaticArray<bool, REFERENCE_MAX_SHADOWS_PER_VERTEX> CanCrossPanes{};
    /// Initialized for segments that can cross panes.
    StaticArray<ReferencePaneWalk, REFERENCE_MAX_SHADOWS_PER_VERTEX> PaneWalks{};
    /// Unoccluded fraction of each PendingDirects entry, valid after its shadow segment was traced.
    StaticArray<float32, REFERENCE_MAX_SHADOWS_PER_VERTEX> ShadowTransmittances{};
    uint32 Pixel = 0, Sample = 0, Depth = 0, DirectDepth = 0;
    uint32 ShadowCount = 0;
    float32 PreviousPdf = 0;
    /// The previous scattering event was a specular delta lobe: emission it reaches takes full weight.
    bool IsPreviousSpecular = false;
    /// Specular chain since the last non-specular vertex, for relayed optical connections.
    ReferenceOpticalRelay OpticalRelay{};
    /// ReferenceOpticalPolarization::Polarimetric: the camera measurement's Stokes covector, scattered back through
    /// every vertex so far (wave_polarization.h). Unused by scalar captures.
    WavePolarization Polarization{};
    /// ReferenceOpticalPathSampling::BidirectionalLightSubpaths: multiple-importance state of the rough vertices so
    /// far.
    ReferenceSubpathWeights SubpathWeights{};
    /// Medium inside count (0 or 1) at the current ray's origin; derived from the primary ray's crossings.
    uint32 MediumInside = 0;
    /// ReferenceOpticalSpectrum::Visible: the path's sampled vacuum wavelength in nanometres, drawn with its primary
    /// vertex. Zero for every other capture, whose transport stays RGB.
    float32 WavelengthNanometers = 0;
    /// Resampled modes: the previous vertex's receiver and its Z-hat cache, read bit-identically by the
    /// BSDF-hit MIS density of the emitter that the continuation reaches.
    ReferenceReceiverFrame PreviousReceiver{};
    ReferenceTargetTotal PreviousTargetTotal{};
    StaticArray<usize, REFERENCE_MAX_SHADOWS_PER_VERTEX> ShadowQueries{};
    usize NextQuery = ~usize{0};
    /// Result of NextQuery while shadow segments still cross panes.
    rhi::RayResult NextHit{};
    bool IsActive = true;
    bool HasNext = false;
    /// Solid glass blocked a delta light of this path; counted once in ReferenceCaptureInfo::GlassBlockedLightSamples.
    bool HasGlassBlockedLight = false;
};
enum class ReferenceStage : uint8
{
    Setup,
    Primary,
    WaitPrimary,
    Bounce,
    WaitBounce,
    // Closest hits of the shadow segments that cross panes, one interface per pass.
    Panes,
    WaitPanes,
    Commit,
    Complete,
    Failed,
    // GpuCompute: submit the bands of one sample, read its reduced status, then
    // periodically read the committed sums back for copy/export.
    Dispatch,
    WaitDispatch,
    ReadStatus,
    ReadPixels,
};
/// Most simultaneous readback slices one GPU-compute capture uses; the RHI allows four.
inline constexpr usize REFERENCE_COMPUTE_READBACKS = 4;
/// Committed-sum bytes read back per pixel: emission/count, direct/status, indirect.
inline constexpr usize REFERENCE_COMPUTE_SUM_BYTES = LUDUS_REFERENCE_SUM_WORDS * sizeof(math::Vector4);
/// Accumulation bytes per pixel on the device: committed sums and their compensation.
[[nodiscard]] constexpr usize GetComputePixelBytes(bool hasStrands) noexcept
{
    return (LUDUS_REFERENCE_PIXEL_WORDS + (hasStrands == true ? LUDUS_REFERENCE_STRAND_CONTINUATION_WORDS : 0)) *
           sizeof(math::Vector4);
}
/// Reduced dispatch status bytes read back after every sample.
inline constexpr usize REFERENCE_COMPUTE_STATUS_BYTES = LUDUS_REFERENCE_STATUS_WORDS * sizeof(math::Vector4);
/// Apply a completed dispatch status without publishing pixels; preserves the addressed
/// failing sample and returns Failed or CapacityExceeded when any pixel was rejected.
rhi::RasterStatus ApplyReferenceComputeStatus(const StaticArray<uint8, REFERENCE_COMPUTE_STATUS_BYTES>& bytes,
                                              ReferenceCaptureInfo& inoutInfo) noexcept;
struct ReferenceJob;
struct ReferencePath;
struct ReferencePathTraceRecorder;
[[nodiscard]] rhi::RasterStatus
TraceReferenceStrandPath(const ReferenceJob& job, ReferenceCaptureInfo& inoutInfo, ReferencePath& inoutPath) noexcept;

/// Shared GPU-compute kernels and layout, created by EnableReferenceRendering.
struct ReferenceComputePipelines final
{
    /// Geometric kernel (renderer_reference), dispatched for captures without a positive optical wavelength.
    rhi::RasterShaderHandle TraceShader{};
    /// Optional optical kernel (renderer_reference_optical), dispatched for a positive OpticalWavelengthWorld.
    rhi::RasterShaderHandle OpticalTraceShader{};
    rhi::RasterShaderHandle ReduceShader{};
    rhi::BindingLayoutHandle Layout{};
    rhi::ComputePipelineHandle TracePipeline{};
    rhi::ComputePipelineHandle OpticalTracePipeline{};
    rhi::ComputePipelineHandle ReducePipeline{};
    /// True when EnableReferenceRendering received the optical kernel; optical captures are Unsupported otherwise.
    bool HasOpticalTrace = false;
    /// The renderer's LTC table (ltc_table_data.h), uploaded once and bound by every capture's trace kernel.
    rhi::BufferHandle LtcTable{};
    /// RT1's GGX albedo table (ggx_albedo_table.h), uploaded once and bound by every capture's trace kernel.
    rhi::BufferHandle GgxAlbedoTable{};
    uint32 Phase = 0;
    rhi::RasterStatus Setup = rhi::RasterStatus::Pending;
};
/// Preserve the packed preview fields, including the reference-specific uses of Tile.
/// Two trailing uint4 words distinguish band-aware kernels in binding reflection.
struct ReferenceComputeParameters final
{
    StaticArray<uint8, LUDUS_GPU_PREVIEW_PARAMETERS_BYTES> Scene{};
    uint32 FirstRow = 0;
    uint32 EndRow = 0;
    uint32 StrandDepth = 0;
    uint32 StrandPixelOffset = 0;
    /// One-based start of the LUDUS_REFERENCE_LENS_WORDS thin-lens words; zero for a pinhole.
    uint32 LensWord = 0;
    uint32 ReservedX = 0;
    uint32 ReservedY = 0;
    uint32 ReservedZ = 0;
};
static_assert(sizeof(ReferenceComputeParameters) == LUDUS_GPU_PREVIEW_PARAMETERS_BYTES + 2 * sizeof(math::Vector4));

/// One GPU-compute capture's device buffers and dispatch/readback progress.
/// Destruction releases tickets and destroys handles; the RHI retains accepted
/// GPU uses through their completion.
struct ReferenceComputeJob final
{
    rhi::DeviceHandle Device;
    rhi::BufferHandle Parameters{};
    rhi::BufferHandle Scene{};
    rhi::BufferHandle Texels{};
    rhi::BufferHandle Accumulation{};
    rhi::BufferHandle Status{};
    rhi::BindingSetHandle Bindings{};
    bool IsBindingsCreated = false;
    ReferenceComputeParameters Uniform;
    uint32 BandIndex = 0;
    usize AccumulationBytes = 0;
    usize SceneBytes = 0;
    usize TexelBytes = 0;
    usize GpuBytes = 0;
    rhi::SubmissionToken Dispatch{};
    rhi::ReadbackTicket StatusReadback{};
    StaticArray<rhi::ReadbackTicket, REFERENCE_COMPUTE_READBACKS> PixelReadbacks{};
    StaticArray<usize, REFERENCE_COMPUTE_READBACKS> ReadbackFirstPixels{};
    StaticArray<usize, REFERENCE_COMPUTE_READBACKS> ReadbackPixelCounts{};
    /// Pixels per readback slice, bounded by the device transfer size.
    usize ChunkPixels = 0;
    usize NextReadPixel = 0;
    usize ReadPixels = 0;
    /// Failure observed by the last status readback, reported once pixels are read.
    rhi::RasterStatus Failure = rhi::RasterStatus::Ready;
    Array<uint8> Chunk;
    ~ReferenceComputeJob() noexcept;
};
/// An admitted analytic surface with everything its packed record needs.
struct ReferenceAnalyticSurface final
{
    AnalyticSurface Surface{};
    math::Matrix3 NormalWorldMatrix{}; ///< Inverse transpose: its columns are the rows of the world-to-shape map.
    uint32 Instance = 0;               ///< Index after the submitted items, for stable ties.
    uint32 SurfaceIndex = 0;           ///< Scene.Instances entry that holds the material.
    uint32 MaterialKind = 0;           ///< LUDUS_SCENE_MATERIAL_KIND_*.
};
/// Aperture plane of a thin-lens capture, prepared once from the camera matrix and packed for the GPU kernel in the
/// order of LUDUS_REFERENCE_LENS_*_WORD.
struct ReferenceLensFrame final
{
    /// Unit axis from the pupil's centre to its first blade vertex.
    math::Vector3 AxisXWorld{};
    /// Unit axis completing the aperture plane, towards the image's top for an unrotated aperture.
    math::Vector3 AxisYWorld{};
    /// Unit view axis, normal to the aperture and focus planes.
    math::Vector3 ForwardWorld{};
    /// Pupil radius in world units; zero for a pinhole.
    float32 RadiusWorld = 0;
    /// Reciprocal focus distance along the view axis; zero when focused at infinity.
    float32 InverseFocusDistanceWorld = 0;
    /// Blade count; zero for a circular aperture.
    uint32 BladeCount = 0;
};
struct ReferenceJob final
{
    rhi::DeviceHandle Device;
    bool IsCpuOnly = false;
    ReferenceCaptureDescription Description;
    DirectLight Lights[128];
    /// Transport order has directional lights first. The original order stays available for scene identity.
    StaticArray<uint32, MAX_DIRECT_LIGHTS> LightOrder{};
    uint32 DirectionalLightCount = 0;
    /// Admitted panel luminaires of a scene-shader job, in SourceId order; packed after the lights.
    PanelLuminaire Luminaires[MAX_PANEL_LUMINAIRES];
    uint32 LuminaireCount = 0;
    /// Admitted analytic surfaces of a scene-shader job, in submission order; packed after the closure programs. The
    /// CPU reference captures trace triangles only and never receive any.
    Array<ReferenceAnalyticSurface> AnalyticSurfaces;
    /// Frozen v2 grid descriptors and packed hierarchy words. No borrowed input survives Update.
    Array<math::Vector4> VoxelWords;
    /// Packed bounded fields with their directory word first, or empty; stored after the voxel words.
    Array<math::Vector4> FieldWords;
    EnvironmentData* EnvironmentOrNull = nullptr;
    ReferenceSky Sky;
    /// Admitted copy of Description.MediumOrNull, which the job keeps null; empty for vacuum.
    ReferenceMediumData Medium;
    math::Matrix4 ClipToWorld;
    /// Clip to eye-relative world: world axes with the origin at Description.CameraPosition. Camera rays are built
    /// from it and translated last, so a camera far from the world origin keeps its pixel-scale ray directions.
    math::Matrix4 ClipToEye;
    /// Aperture plane of Description.Lens in world axes; a zero radius is a pinhole.
    ReferenceLensFrame Lens;
    math::RandomKey Key;
    ReferenceSceneData Scene;
    ReferenceStrandScene StrandScene;
    ReferenceFiberParameters StrandMaterial;
    math::Vector3 StrandBacklightDirectionWorld{};
    bool ShouldGroupByStrand = false;
    usize StrandGeometryByteBudget = 0;
    Array<ReferenceSurfaceData> FlatSurfaces;
    uint64 SourceGeneration = 0;
    uint32 SceneData = ::ludus::content::render_graph_format::SCENE_DATA_ALL;
    Array<math::Vector4> ShaderEmitters;
    Array<ReferenceEmitterBounds> ShaderEmitterBounds; // Parallel to ShaderEmitters.
    /// Frozen material textures of a graph ray scene in the packed GPU texel layout: each distinct texture once,
    /// tight RGBA8 rows from a float4 word boundary. Instance textures point into it, and PackGpuScene uploads it in
    /// place rather than copying the texels into a second array.
    Array<math::Vector4> ShaderTexelWords;
    /// World-feature tables of a graph ray scene (RenderGraphSceneDescription), packed after the scene words.
    Array<math::Vector4> AtmosphereSkyTable;
    Array<math::Vector4> AerialPerspectiveTable;
    Array<ReferenceProbeRay> ProbeRayStorage;
    Array<ReferenceAccumulator> Pixels;
    Array<ReferencePath> Paths;
    Array<rhi::RayInput> Rays;
    Array<rhi::RayResult> Hits;
    rhi::RayQueryBatch Batch{};
    core::UniquePtr<ReferenceComputeJob> Compute;
    ReferenceStage Stage = ReferenceStage::Setup;
    ReferenceCaptureInfo Info;
    usize FirstPixel = 0, PathCount = 0, QueryCount = 0;
    ~ReferenceJob() noexcept
    {
        ReleaseEnvironment(EnvironmentOrNull);
        if (IsCpuOnly == false)
        {
            static_cast<void>(rhi::Destroy(Device, Batch));
            static_cast<void>(rhi::Destroy(Device, Scene.Native));
        }
    }
};
[[nodiscard]] LUDUS_INLINE const DirectLight& GetOrderedReferenceLight(const ReferenceJob& job, usize index) noexcept
{
    return job.Lights[job.DirectionalLightCount == 0 ? index : job.LightOrder[index]];
}
struct ReferenceCaptureRecord final
{
    uint64 Generation = 1;
    bool Used = false, Owned = false;
    usize SnapshotSlot = 0;
    core::UniquePtr<ReferenceJob> Job;
};
struct ReferenceState final
{
    ReferenceRenderingOptions Options;
    rhi::RayQueryProgram Program{};
    ReferenceComputePipelines Compute;
    ReferenceCaptureRecord Captures[4];
    usize CpuBytes = 0;
    usize GpuBytes = 0;
};
[[nodiscard]] inline bool ReferenceColor(math::Vector3 value, float32 maximum) noexcept
{
    return math::IsFinite(value) && value.X >= 0 && value.Y >= 0 && value.Z >= 0 && value.X <= maximum &&
           value.Y <= maximum && value.Z <= maximum;
}
[[nodiscard]] inline float32 ReferencePowerWeight(float32 pdf, float32 other) noexcept
{
    // Ratio form avoids overflow and underflow when converting area PDFs to angle.
    if (pdf <= 0)
    {
        return 0;
    }
    if (other <= 0)
    {
        return 1;
    }
    const auto maximum = math::Max(pdf, other);
    const auto a = pdf / maximum, b = other / maximum;
    return a * a / (a * a + b * b);
}
[[nodiscard]] inline float32
ReferenceRandom(const ReferenceJob& job, const ReferencePath& path, uint16 dimension) noexcept
{
    return math::SampleFloat01(job.Key, {path.Pixel, path.Sample, dimension});
}
/// ReferenceCaptureInfo::SamplerVersion of each light-sampling mode.
inline constexpr uint32 REFERENCE_UNIFORM_AREA_SAMPLER_VERSION = 1;
inline constexpr uint32 REFERENCE_RESAMPLED_SAMPLER_VERSION = 2;
inline constexpr uint32 REFERENCE_RESAMPLED_FORM_FACTOR_SAMPLER_VERSION = 3;
inline constexpr uint32 REFERENCE_SEPARATE_DIRECTIONAL_SAMPLER_VERSION = 4;
[[nodiscard]] inline constexpr uint32 GetReferenceSamplerVersion(ReferenceLightSampling sampling) noexcept
{
    return sampling == ReferenceLightSampling::SeparateDirectional   ? REFERENCE_SEPARATE_DIRECTIONAL_SAMPLER_VERSION
           : sampling == ReferenceLightSampling::ResampledFormFactor ? REFERENCE_RESAMPLED_FORM_FACTOR_SAMPLER_VERSION
           : sampling == ReferenceLightSampling::ResampledProjectedSolidAngle ? REFERENCE_RESAMPLED_SAMPLER_VERSION
                                                                              : REFERENCE_UNIFORM_AREA_SAMPLER_VERSION;
}
/// M, the frozen RIS candidate count of a resampled mode's sampler version.
[[nodiscard]] inline constexpr uint32 GetReferenceRisCandidateCount(ReferenceLightSampling sampling) noexcept
{
    // Each sampler version freezes its own counts; they are equal today, which is not a cloned branch.
    // NOLINTNEXTLINE(bugprone-branch-clone)
    return sampling == ReferenceLightSampling::ResampledFormFactor ? LUDUS_REFERENCE_FORM_FACTOR_RIS_CANDIDATE_COUNT
                                                                   : LUDUS_REFERENCE_RIS_CANDIDATE_COUNT;
}
/// K, the frozen normalization candidate count of a resampled mode's sampler version.
[[nodiscard]] inline constexpr uint32 GetReferenceRisNormalizationCount(ReferenceLightSampling sampling) noexcept
{
    // Each sampler version freezes its own counts; they are equal today, which is not a cloned branch.
    // NOLINTBEGIN(bugprone-branch-clone)
    return sampling == ReferenceLightSampling::ResampledFormFactor
               ? LUDUS_REFERENCE_FORM_FACTOR_RIS_NORMALIZATION_CANDIDATE_COUNT
               : LUDUS_REFERENCE_RIS_NORMALIZATION_CANDIDATE_COUNT;
    // NOLINTEND(bugprone-branch-clone)
}
static_assert(LUDUS_REFERENCE_FORM_FACTOR_RIS_CANDIDATE_COUNT >= 1 &&
                  LUDUS_REFERENCE_FORM_FACTOR_RIS_CANDIDATE_COUNT <= LUDUS_REFERENCE_RIS_CANDIDATE_COUNT &&
                  LUDUS_REFERENCE_FORM_FACTOR_RIS_NORMALIZATION_CANDIDATE_COUNT >= 1 &&
                  LUDUS_REFERENCE_FORM_FACTOR_RIS_NORMALIZATION_CANDIDATE_COUNT <=
                      LUDUS_REFERENCE_RIS_NORMALIZATION_CANDIDATE_COUNT,
              "sampler version 3 reads a prefix of version 2's candidate and normalization slots");
static_assert(LUDUS_PATH_RANDOM_FIRST_BOUNCE_DIMENSION +
                      LUDUS_REFERENCE_MAX_DEPTH * LUDUS_PATH_RANDOM_DIMENSIONS_PER_BOUNCE - 1 <=
                  math::RandomMaxDimension,
              "every admitted sampler version 1 bounce dimension must fit addressed-random layout v1");
static_assert(LUDUS_PATH_RANDOM_FIRST_BOUNCE_DIMENSION +
                      LUDUS_REFERENCE_MAX_DEPTH * LUDUS_PATH_RANDOM_VERSION2_DIMENSIONS_PER_BOUNCE - 1 <=
                  math::RandomMaxDimension,
              "every admitted sampler version 2 bounce dimension must fit addressed-random layout v1");
static_assert(LUDUS_REFERENCE_RIS_NORMALIZATION_FIRST_SLOT + LUDUS_REFERENCE_RIS_NORMALIZATION_CANDIDATE_COUNT <=
                      LUDUS_PATH_RANDOM_VERSION2_DIMENSIONS_PER_BOUNCE &&
                  LUDUS_REFERENCE_RIS_CANDIDATE_FIRST_SLOT +
                          LUDUS_REFERENCE_RIS_CANDIDATE_COUNT * LUDUS_REFERENCE_RIS_SLOTS_PER_CANDIDATE <=
                      LUDUS_REFERENCE_RIS_NORMALIZATION_FIRST_SLOT,
              "sampler version 2 slots stay disjoint within one bounce");
static_assert(LUDUS_GPU_PREVIEW_MAX_DEPTH <= LUDUS_REFERENCE_MAX_DEPTH, "GPU preview mirrors reference addresses");
static_assert(LUDUS_REFERENCE_DIRECTIONAL_FIRST_DIMENSION + LUDUS_REFERENCE_MAX_DEPTH - 1 <= math::RandomMaxDimension);
static_assert(LUDUS_REFERENCE_DIRECTIONAL_DISK_FIRST_DIMENSION +
                  LUDUS_REFERENCE_DIRECTIONAL_DISK_DIMENSIONS * LUDUS_REFERENCE_MAX_DEPTH - 1 <=
              math::RandomMaxDimension);
static_assert(LUDUS_REFERENCE_WAVELENGTH_DIMENSION <= math::RandomMaxDimension);
static_assert(LUDUS_REFERENCE_COHERENCE_FIRST_DIMENSION +
                      LUDUS_REFERENCE_COHERENCE_DIMENSIONS * LUDUS_REFERENCE_MAX_DEPTH - 1 <=
                  math::RandomMaxDimension,
              "every distant-coherence dimension must fit addressed-random layout v1");
static_assert(LUDUS_REFERENCE_MEDIUM_FIRST_DIMENSION + LUDUS_REFERENCE_MEDIUM_DIMENSIONS * LUDUS_REFERENCE_MAX_DEPTH -
                      1 <=
                  math::RandomMaxDimension,
              "every medium scattering dimension must fit addressed-random layout v1");
static_assert(LUDUS_REFERENCE_LENS_FIRST_DIMENSION + LUDUS_REFERENCE_LENS_DIMENSIONS - 1 <= math::RandomMaxDimension,
              "the lens dimensions must fit addressed-random layout v1");
static_assert(LUDUS_REFERENCE_MEDIUM_DISK_FIRST_SLOT + LUDUS_REFERENCE_DIRECTIONAL_DISK_DIMENSIONS <=
                      LUDUS_REFERENCE_MEDIUM_DIRECTIONAL_SLOT &&
                  LUDUS_REFERENCE_MEDIUM_DIRECTIONAL_SLOT < LUDUS_REFERENCE_MEDIUM_DIMENSIONS,
              "medium scattering slots stay disjoint within one event");
/// Dimensions per scattering event of `sampling`'s sampler version.
[[nodiscard]] inline constexpr uint32 GetReferenceDimensionsPerBounce(ReferenceLightSampling sampling) noexcept
{
    return IsReferenceResampled(sampling) == true ? LUDUS_PATH_RANDOM_VERSION2_DIMENSIONS_PER_BOUNCE
                                                  : LUDUS_PATH_RANDOM_DIMENSIONS_PER_BOUNCE;
}
// Dimension `slot` of scattering event `depth` under `sampling`'s sampler version. Admission bounds MaxDepth by
// LUDUS_REFERENCE_MAX_DEPTH, so the result never narrows a wider value.
[[nodiscard]] inline uint16
ReferenceBounceDimension(ReferenceLightSampling sampling, uint32 depth, uint32 slot) noexcept
{
    const uint32 stride = GetReferenceDimensionsPerBounce(sampling);
    LUDUS_ASSERT(depth < LUDUS_REFERENCE_MAX_DEPTH && slot < stride);
    return static_cast<uint16>(LUDUS_PATH_RANDOM_FIRST_BOUNCE_DIMENSION + depth * stride + slot);
}
/// Point at barycentric (u, v) of `triangle`; u weights its second vertex and v its third.
[[nodiscard]] inline math::Vector3
InterpolateReferencePosition(const ReferenceTriangle& triangle, float32 u, float32 v) noexcept
{
    return triangle.Positions[0] * (1 - u - v) + triangle.Positions[1] * u + triangle.Positions[2] * v;
}
/// Texture coordinate at barycentric (u, v) of `triangle`.
[[nodiscard]] inline math::Vector2
InterpolateReferenceUv(const ReferenceTriangle& triangle, float32 u, float32 v) noexcept
{
    return triangle.Uvs[0] * (1 - u - v) + triangle.Uvs[1] * u + triangle.Uvs[2] * v;
}
/// Unnormalized shading normal at barycentric (u, v) of `triangle`.
[[nodiscard]] inline math::Vector3
InterpolateReferenceShadingNormal(const ReferenceTriangle& triangle, float32 u, float32 v) noexcept
{
    return triangle.Normals[0] * (1 - u - v) + triangle.Normals[1] * u + triangle.Normals[2] * v;
}
/// Interpolated world tangent XYZ and signed handedness at the given barycentric coordinates.
[[nodiscard]] LUDUS_INLINE math::Vector4 InterpolateReferenceTangent(const ReferenceTriangle& triangle,
                                                                     math::Vector2 barycentric) noexcept
{
    return triangle.Tangents[0] * (1 - barycentric.X - barycentric.Y) + triangle.Tangents[1] * barycentric.X +
           triangle.Tangents[2] * barycentric.Y;
}
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering: From Theory to
// Implementation", 4th edition (2023), section 6.5.3 (Triangle Meshes, Intersection Coordinates) and pbrt-v4's
// Triangle::InteractionFromIntersection and Triangle::Sample: an authored shading normal decides the side of the
// geometric normal, so a triangle reflects and emits towards the interpolated shading normal whatever its winding.
// https://pbr-book.org/4ed/Shapes/Triangle_Meshes
/// The geometric normal of `triangle` flipped, as pbrt-v4's FaceForward does, into the hemisphere of the
/// interpolated shading normal at barycentric (u, v). Corner normals on one side of the face give the same result
/// over the whole triangle; corners on both sides orient each point separately.
[[nodiscard]] inline math::Vector3
OrientReferenceGeometricNormal(const ReferenceTriangle& triangle, float32 u, float32 v) noexcept
{
    return math::Dot(InterpolateReferenceShadingNormal(triangle, u, v), triangle.GeometricNormal) < 0
               ? -triangle.GeometricNormal
               : triangle.GeometricNormal;
}
/// Whether some point of `triangle` faces `pointWorld` under OrientReferenceGeometricNormal: the oriented side
/// of every point lies between its corners' sides.
[[nodiscard]] inline bool CanReferenceTriangleFace(const ReferenceTriangle& triangle, math::Vector3 pointWorld) noexcept
{
    const float32 side = math::Dot(triangle.GeometricNormal, pointWorld - triangle.Positions[0]);
    for (const math::Vector3& normal : triangle.Normals)
    {
        if ((math::Dot(normal, triangle.GeometricNormal) < 0 ? -side : side) > 0)
        {
            return true;
        }
    }
    return false;
}
[[nodiscard]] inline math::Vector3 ReferenceNormalize(math::Vector3 v) noexcept
{
    math::Vector3 result;
    static_cast<void>(math::TryNormalize(v, result));
    return result;
}
[[nodiscard]] inline rhi::RayInput
ReferenceRay(math::Vector3 origin, math::Vector3 direction, float32 distance) noexcept
{
    rhi::RayInput result;
    result.Origin[0] = origin.X;
    result.Origin[1] = origin.Y;
    result.Origin[2] = origin.Z;
    result.Direction[0] = direction.X;
    result.Direction[1] = direction.Y;
    result.Direction[2] = direction.Z;
    result.MaxDistance = distance;
    return result;
}
[[nodiscard]] inline math::Vector3 ReferenceDirection(const rhi::RayInput& ray) noexcept
{
    return {ray.Direction[0], ray.Direction[1], ray.Direction[2]};
}
[[nodiscard]] inline math::Vector3 ReferenceOrigin(const rhi::RayInput& ray) noexcept
{
    return {ray.Origin[0], ray.Origin[1], ray.Origin[2]};
}
[[nodiscard]] math::Vector3 ComputeReferencePositionError(const math::Affine3& meshToWorld,
                                                          math::Vector3 positionMesh) noexcept;
struct ReferenceBuildStop;
/// Private implementations in reference_scene.cpp; no renderer/resource ownership.
/// BuildReferenceBvh builds the binned-SAH hierarchy. A requested stopOrNull, read at large nodes, makes it return
/// InvalidState early with a partial hierarchy to discard.
[[nodiscard]] rhi::RasterStatus BuildReferenceBvh(ReferenceSceneData&,
                                                  const ReferenceBuildStop* stopOrNull = nullptr) noexcept;
/// Integer total that emitter selection weights are quantized against before rounding.
/// Positive weights keep at least one unit, so every sampleable emitter stays reachable.
inline constexpr uint32 REFERENCE_EMITTER_WEIGHT_TOTAL = uint32{1} << 24;
/// Builds `EmitterCdf` from every emitter's luminance times area after `Emitters` and
/// instance surfaces are final. Leaves `EmitterCdf` unchanged and fails when emitter
/// indices are not strictly ascending triangle indices or the integer total exceeds 32 bits.
[[nodiscard]] rhi::RasterStatus BuildReferenceEmitterSelection(ReferenceSceneData& inoutScene) noexcept;
/// Returns the emitter whose CDF interval contains `value`; `value` must be below the CDF total.
[[nodiscard]] usize SelectReferenceEmitter(const ReferenceSceneData& scene, uint32 value) noexcept;
/// Finds the emitter entry of `triangle`; false leaves `outEmitter` unchanged.
[[nodiscard]] bool FindReferenceEmitter(const ReferenceSceneData& scene, uint32 triangle, usize& outEmitter) noexcept;
/// Probability that the emitter CDF selects `emitter`, or zero for an empty total.
[[nodiscard]] float32 GetReferenceEmitterProbability(const ReferenceSceneData& scene, usize emitter) noexcept;
/// Writes the one packed power CDF that GPU reference, preview and graph kernels read:
/// emitter `i` stores its ascending triangle index in X and its inclusive cumulative
/// weight in Y, both as uint32 bits; Z and W are left unchanged. Returns false and
/// writes nothing when `EmitterCdf` is stale or `outWords` holds fewer than one word
/// per emitter.
[[nodiscard]] bool PackReferenceEmitterSelection(const ReferenceSceneData& scene,
                                                 BorrowedView<math::Vector4> outWords) noexcept;
/// Emissive triangle drawn from the power-weighted CDF; scene_shader.slang's
/// EmissiveTriangleSelection mirrors it field by field.
struct ReferenceEmissiveTriangleSelection final
{
    /// Scene triangle index, or LUDUS_GPU_PREVIEW_INVALID_TRIANGLE without a sample.
    uint32 TriangleIndex = LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
    /// Discrete probability of TriangleIndex among emissive triangles; zero without a sample.
    float32 SelectionPmf = 0;
    bool HasSample = false;
};
/// C++ counterpart of scene_shader.slang's SelectEmissiveTriangle: one bounded draw at
/// `address` over the CDF total, then the triangle whose interval contains it. An empty
/// or zero-total CDF, a stale CDF and an exhausted bounded draw return no sample.
[[nodiscard]] ReferenceEmissiveTriangleSelection SelectReferenceEmissiveTriangle(const ReferenceSceneData& scene,
                                                                                 math::RandomKey key,
                                                                                 math::RandomAddress address) noexcept;
/// C++ counterpart of scene_shader.slang's EvaluateEmissiveTriangleSelectionPmf: the
/// probability that the power CDF selects `triangle`, or zero when it is not an emitter.
[[nodiscard]] float32 EvaluateReferenceEmissiveTriangleSelectionPmf(const ReferenceSceneData& scene,
                                                                    uint32 triangle) noexcept;
[[nodiscard]] rhi::RasterStatus
TraceReferenceOracle(const ReferenceSceneData&, const rhi::RayInput&, rhi::RayResult&) noexcept;
/// Group axis-aligned triangles by world plane, then by packed identity, for native closest hits.
[[nodiscard]] rhi::RasterStatus BuildReferencePlaneIndex(ReferenceSceneData& inoutScene) noexcept;
/// Resolve ambiguity on the validated hardware hit's exact plane only.
void ResolveReferenceNativeTie(const ReferenceSceneData& scene,
                               const rhi::RayInput& ray,
                               rhi::RayResult& inoutHit) noexcept;
[[nodiscard]] math::Vector4 SampleReferenceTexture(const ReferenceInstance&, math::Vector2) noexcept;
[[nodiscard]] math::Vector3 SampleReferenceEmission(const ReferenceInstance&, math::Vector2) noexcept;
/// Interpolates admitted [0,1] vertex multipliers, bounding finite rounding/extrapolation error.
/// Nonfinite arithmetic remains visible to the reference path's validation.
[[nodiscard]] math::Vector4 InterpolateReferenceColor(const ReferenceTriangle& triangle, float32 u, float32 v) noexcept;
[[nodiscard]] math::Vector4 SampleReferenceSurfaceMap(const ReferenceInstance&, math::Vector2) noexcept;
[[nodiscard]] math::Vector3 ApplyReferenceNormal(const ReferenceTriangle&,
                                                 const ReferenceSurfaceData&,
                                                 math::Vector3,
                                                 math::Vector3,
                                                 float32 = 0,
                                                 float32 = 0) noexcept;
[[nodiscard]] bool ReferenceOpacity(const ReferenceInstance&, math::Vector2, float32 = 1) noexcept;
struct ReferenceProbeAddress final
{
    static constexpr float32 CENTROID_COORDINATE = 1.F / 3.F;
    uint32 TriangleIndex = 0;
    uint32 SampleIndex = 0;
    bool ShouldIncludeAnalyticDirect = false;
    // Coordinates in the original triangle. The default retains the legacy centroid.
    math::Vector2 Barycentric{CENTROID_COORDINATE, CENTROID_COORDINATE};
    uint32 Stream = 0;
};
// Reads the job immutably, so disjoint probes may run concurrently against one
// prepared job. Path diagnostics go to the caller's counters, never job.Info.
// UniformArea only: a resampled job returns Unsupported and leaves the output unchanged.
[[nodiscard]] rhi::RasterStatus EvaluateReferenceDiffuseProbe(const ReferenceJob& job,
                                                              ReferenceCaptureInfo& inoutInfo,
                                                              const ReferenceProbeAddress& address,
                                                              math::Vector3& outIrradiance) noexcept;
/// Trace incoming radiance at a volume probe for an analytic-only offline bake.
[[nodiscard]] rhi::RasterStatus TraceReferenceGiProbe(const ReferenceJob& job,
                                                      ReferenceCaptureInfo& inoutInfo,
                                                      const ReferenceProbeAddress& address,
                                                      math::Vector3 positionWorld,
                                                      math::Vector3 directionWorld,
                                                      math::Vector3& outRadiance) noexcept;
[[nodiscard]] rhi::RasterStatus PrepareReferenceCamera(ReferenceJob&) noexcept;
/// Private GPU-compute implementations in reference_compute.cpp.
/// Validate the reflected kernels against the frozen ABI and create their shaders. A null opticalTraceOrNull
/// leaves optical captures unsupported.
[[nodiscard]] rhi::RasterStatus CreateReferenceComputePipelines(rhi::DeviceHandle device,
                                                                const rhi::RasterShaderDescription& trace,
                                                                const rhi::RasterShaderDescription* opticalTraceOrNull,
                                                                const rhi::RasterShaderDescription& reduce,
                                                                bool hasStrandTrace,
                                                                ReferenceComputePipelines& outPipelines) noexcept;
/// Advance layout/pipeline creation without waiting; Ready once every created pipeline is.
[[nodiscard]] rhi::RasterStatus PollReferenceComputePipelines(rhi::DeviceHandle device,
                                                              ReferenceComputePipelines& inoutPipelines) noexcept;
void DestroyReferenceComputePipelines(rhi::DeviceHandle device, ReferenceComputePipelines& inoutPipelines) noexcept;
/// Packed scene inputs of one capture; borrowed until CreateReferenceComputeJob returns.
struct ReferenceComputeInputs final
{
    BorrowedView<const math::Vector4> Scene;
    BorrowedView<const math::Vector4> Texels;
    BorrowedView<const uint8> Parameters;
    /// Zero bytes covering the accumulation and status buffers' initial contents.
    BorrowedView<const uint8> Zeros;
    /// ReferenceComputeParameters::LensWord of the packed scene.
    uint32 LensWord = 0;
    /// Remaining renderer CPU bytes for the job's own state and readback scratch.
    usize CpuByteLimit = 0;
    /// Remaining GpuByteBudget bytes for the job's buffers.
    usize GpuByteLimit = 0;
};
/// Create the device buffers of inoutJob.Compute and enter Setup. Failure leaves the
/// job without compute resources.
[[nodiscard]] rhi::RasterStatus CreateReferenceComputeJob(const ReferenceComputeInputs& inputs,
                                                          ReferenceJob& inoutJob) noexcept;
/// Advance one GPU-compute stage of inoutJob, updating its read-back pixels and info.
[[nodiscard]] rhi::RasterStatus AdvanceReferenceCompute(const ReferenceComputePipelines& pipelines,
                                                        rhi::SurfaceHandle surface,
                                                        ReferenceJob& inoutJob) noexcept;
/// Resume a GPU-compute job after only its target changed; returns Ready when complete.
[[nodiscard]] rhi::RasterStatus ResumeReferenceCompute(ReferenceJob& inoutJob) noexcept;
[[nodiscard]] rhi::RasterStatus GenerateReferencePrimary(const ReferenceJob&, ReferencePath&, rhi::RayInput&) noexcept;
// Writes path diagnostics only to inoutInfo (and optional recorderOrNull); the job itself is read-only.
[[nodiscard]] rhi::RasterStatus PrepareReferenceVertex(const ReferenceJob& job,
                                                       ReferenceCaptureInfo& inoutInfo,
                                                       ReferencePath& inoutPath,
                                                       const rhi::RayResult& result,
                                                       ReferencePathTraceRecorder* recorderOrNull = nullptr) noexcept;
/// Synchronous single-pixel/single-sample CPU-oracle diagnostic replay (reference_path.cpp).
[[nodiscard]] rhi::RasterStatus TraceReferencePathFromJob(const ReferenceJob& job,
                                                          const ReferencePathTraceRequest& request,
                                                          ReferencePathTraceResult& outResult) noexcept;
} // namespace ludus::graphics::renderer::internal
