#include "internal/ggx_albedo_table.h"
#include "internal/gpu_preview_data.h"
#include "internal/ltc_table_data.h"
#include "internal/reference_data.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/raster.h>
#if defined(LUDUS_PLATFORM_WEB)
#    include <ludus/graphics/rhi/measurement.h>
#endif

#include <cstring>
#include <new>

// GPU-compute RT1 reference: renderer_reference.lusl traverses the frozen BVH
// and integrates the same transport as the CPU oracle (reference_path.cpp). The host
// packs inputs, submits each row band separately, reduces once per sample and
// reads back the reduced status and, periodically, the committed sums. Per-pixel
// transactions follow Jakub Boksansky and Adam Marrs, "The Reference Path Tracer", Ray
// Tracing Gems II, chapter 14, section 14.3.7 (progressive accumulation); thanks to them.
namespace ludus::graphics::renderer::internal
{
using Status = rhi::RasterStatus;
namespace
{
// Windows compiles the DXIL trace entry. The single-group reduction has its own fixed width.
#if defined(LUDUS_PLATFORM_WINDOWS)
constexpr uint32 TRACE_GROUP_WIDTH = LUDUS_REFERENCE_DXIL_TRACE_GROUP_WIDTH;
#else
constexpr uint32 TRACE_GROUP_WIDTH = LUDUS_REFERENCE_GROUP_WIDTH;
#endif
/// Status bytes are four uint4 words.
constexpr usize STATUS_WORD_COUNT = REFERENCE_COMPUTE_STATUS_BYTES / sizeof(uint32);
/// Committed sums are read back on every multiple of this sample count, as well as at
/// powers of two, failure and completion, bounding readback traffic for long captures.
constexpr uint32 READBACK_SAMPLE_INTERVAL = 16;
/// Status word indices; see renderer_reference_layout.h.
constexpr usize MINIMUM_SAMPLES_WORD = 0;
constexpr usize MAXIMUM_SAMPLES_WORD = 1;
constexpr usize COMMITTED_WORD = 2;
constexpr usize INVALID_WORD = 3;
constexpr usize CLOSEST_WORD = 4;
constexpr usize VISIBILITY_WORD = 5;
constexpr usize NULL_BSDF_WORD = 6;
constexpr usize ROULETTE_WORD = 7;
constexpr usize FAILURE_PIXEL_WORD = 8;
constexpr usize FAILURE_DEPTH_WORD = 9;
constexpr usize CAPACITY_WORD = 10;
constexpr usize FAILURE_REASON_WORD = 11;
constexpr usize GLASS_BLOCKED_WORD = 12;
/// Float components of one read-back pixel: emission, direct and indirect float4 words.
constexpr usize EMISSION_COMPONENT = 0;
constexpr usize SAMPLES_COMPONENT = 3;
constexpr usize DIRECT_COMPONENT = 4;
constexpr usize INDIRECT_COMPONENT = 8;
constexpr usize COMPONENT_BYTES = sizeof(float32);
constexpr uint32 VECTOR_BYTES = sizeof(math::Vector4);
constexpr StaticArray<rhi::RasterBinding, LUDUS_REFERENCE_BINDING_COUNT> COMPUTE_BINDINGS{{
    {LUDUS_REFERENCE_PARAMETERS_BINDING,
     rhi::RasterBindingKind::UniformBuffer,
     rhi::RasterVisibility::Compute,
     sizeof(ReferenceComputeParameters)},
    {LUDUS_REFERENCE_SCENE_BINDING, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, VECTOR_BYTES},
    {LUDUS_REFERENCE_ACCUMULATION_BINDING,
     rhi::RasterBindingKind::StorageReadWrite,
     rhi::RasterVisibility::Compute,
     VECTOR_BYTES},
    {LUDUS_REFERENCE_STATUS_BINDING,
     rhi::RasterBindingKind::StorageReadWrite,
     rhi::RasterVisibility::Compute,
     VECTOR_BYTES},
    {LUDUS_REFERENCE_TEXELS_BINDING, rhi::RasterBindingKind::StorageRead, rhi::RasterVisibility::Compute, VECTOR_BYTES},
    {LUDUS_REFERENCE_LTC_TABLE_BINDING,
     rhi::RasterBindingKind::StorageRead,
     rhi::RasterVisibility::Compute,
     VECTOR_BYTES},
    {LUDUS_REFERENCE_GGX_ALBEDO_TABLE_BINDING,
     rhi::RasterBindingKind::StorageRead,
     rhi::RasterVisibility::Compute,
     VECTOR_BYTES},
}};
static_assert(sizeof(LtcTableEntry) == VECTOR_BYTES, "the trace kernel reads the LTC table as float4 entries");
static_assert(sizeof(GGX_ALBEDO_TABLE) == usize{LUDUS_GGX_ALBEDO_TABLE_ENTRY_COUNT} * VECTOR_BYTES,
              "the trace kernel reads the GGX albedo table as float4 entries");
static_assert(static_cast<uint32>(ReferenceFailure::None) == LUDUS_REFERENCE_FAILURE_NONE);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidHit) == LUDUS_REFERENCE_FAILURE_INVALID_HIT);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidEmitterPdf) == LUDUS_REFERENCE_FAILURE_INVALID_EMITTER_PDF);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidSurfaceParameters) ==
              LUDUS_REFERENCE_FAILURE_INVALID_SURFACE_PARAMETERS);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidLightSample) ==
              LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidBsdfEvaluation) ==
              LUDUS_REFERENCE_FAILURE_INVALID_BSDF_EVALUATION);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidDirectContribution) ==
              LUDUS_REFERENCE_FAILURE_INVALID_DIRECT_CONTRIBUTION);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidShadowSegment) ==
              LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidBsdfSample) == LUDUS_REFERENCE_FAILURE_INVALID_BSDF_SAMPLE);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidThroughput) == LUDUS_REFERENCE_FAILURE_INVALID_THROUGHPUT);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidRayOrigin) == LUDUS_REFERENCE_FAILURE_INVALID_RAY_ORIGIN);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidRadiance) == LUDUS_REFERENCE_FAILURE_INVALID_RADIANCE);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidAccumulation) ==
              LUDUS_REFERENCE_FAILURE_INVALID_ACCUMULATION);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidCameraRay) == LUDUS_REFERENCE_FAILURE_INVALID_CAMERA_RAY);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidSceneLayout) ==
              LUDUS_REFERENCE_FAILURE_INVALID_SCENE_LAYOUT);
static_assert(static_cast<uint32>(ReferenceFailure::TraversalCapacityExceeded) ==
              LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED);
static_assert(static_cast<uint32>(ReferenceFailure::OpticalRegionCapacity) ==
              LUDUS_REFERENCE_FAILURE_OPTICAL_REGION_CAPACITY);
static_assert(static_cast<uint32>(ReferenceFailure::OpticalPropagationCapacity) ==
              LUDUS_REFERENCE_FAILURE_OPTICAL_PROPAGATION_CAPACITY);
static_assert(static_cast<uint32>(ReferenceFailure::InvalidMediumCrossing) ==
              LUDUS_REFERENCE_FAILURE_INVALID_MEDIUM_CROSSING);
static_assert(static_cast<uint32>(ReferenceFailure::OpticalInterface) == LUDUS_REFERENCE_FAILURE_OPTICAL_INTERFACE);
bool Accepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
bool IsExpectedBinding(const rhi::RasterBinding& actual) noexcept
{
    for (const rhi::RasterBinding& expected : COMPUTE_BINDINGS)
    {
        if (actual.Binding == expected.Binding)
        {
            return actual.Kind == expected.Kind && actual.Visibility == expected.Visibility &&
                   actual.MinSize == expected.MinSize && actual.HasDynamicOffset == false && actual.Count == 1 &&
                   actual.IsRuntimeSized == false && actual.HasPartialBinding == false;
        }
    }
    return false;
}
bool IsExpectedKernel(const rhi::RasterShaderDescription& kernel, uint32 groupWidth, bool shouldBindEverything) noexcept
{
    if (kernel.WorkgroupSize[0] != groupWidth || kernel.WorkgroupSize[1] != 1 || kernel.WorkgroupSize[2] != 1 ||
        kernel.Bindings.GetSize() > COMPUTE_BINDINGS.GetSize() ||
        (shouldBindEverything == true && kernel.Bindings.GetSize() != COMPUTE_BINDINGS.GetSize()))
    {
        return false;
    }
    for (const rhi::RasterBinding& binding : kernel.Bindings)
    {
        if (IsExpectedBinding(binding) == false)
        {
            return false;
        }
    }
    return true;
}
bool IsReadbackDue(uint32 samples, uint32 target) noexcept
{
    return samples >= target || (samples & (samples - 1)) == 0 || samples % READBACK_SAMPLE_INTERVAL == 0;
}
float32 ReadComponent(const uint8* bytes, usize component) noexcept
{
    uint32 bits = 0;
    static_cast<void>(TryReadLittleEndian({bytes + component * COMPONENT_BYTES, COMPONENT_BYTES}, bits));
    float32 value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}
uint32 ReadWord(const uint8* bytes, usize word) noexcept
{
    uint32 value = 0;
    static_cast<void>(TryReadLittleEndian({bytes + word * sizeof(uint32), sizeof(uint32)}, value));
    return value;
}
math::Vector3 ReadVector(const uint8* bytes, usize first) noexcept
{
    return {ReadComponent(bytes, first), ReadComponent(bytes, first + 1), ReadComponent(bytes, first + 2)};
}
Status Fail(ReferenceJob& inoutJob, Status status) noexcept
{

    inoutJob.Stage = ReferenceStage::Failed;
    return status;
}
// Charge at least the measured depth-eight cost, scaling deeper captures conservatively.
// Keep a whole row even when it alone exceeds the estimate. See renderer-systems.md.
uint32 ChooseBandCount(const ReferenceCaptureDescription& description, uint32 requested) noexcept
{
    if (requested != 0)
    {
        return math::Min(description.Height, requested);
    }
    constexpr uint64 MEASURED_DEPTH = 8;
    constexpr uint64 PIXEL_NANOSECONDS = 1'100;
    const uint64 rowNanoseconds = uint64{description.Width} * PIXEL_NANOSECONDS *
                                  math::Max(uint64{description.MaxDepth}, MEASURED_DEPTH) / MEASURED_DEPTH;
    const uint64 rows = math::Max(uint64{1}, RENDER_GRAPH_CAPTURE_TILE_NANOSECONDS / rowNanoseconds);
    return static_cast<uint32>(1 + (description.Height - 1) / rows);
}

Status CreateBandParameters(const ReferenceCaptureInfo& info, ReferenceComputeJob& inoutCompute) noexcept
{
    const uint64 height = info.Height;
    ReferenceComputeParameters& uniform = inoutCompute.Uniform;
    uniform.FirstRow = static_cast<uint32>(height * inoutCompute.BandIndex / info.GpuBandCount);
    uniform.EndRow = static_cast<uint32>(height * (inoutCompute.BandIndex + 1) / info.GpuBandCount);
    return rhi::CreateBuffer(inoutCompute.Device,
                             {rhi::BufferRole::Uniform, sizeof(uniform)},
                             {reinterpret_cast<const uint8*>(&uniform), sizeof(uniform)},
                             inoutCompute.Parameters);
}

// Only one immutable uniform and binding set are live. The previous submission has completed.
void RetireBand(ReferenceComputeJob& inoutCompute) noexcept
{
    static_cast<void>(rhi::Destroy(inoutCompute.Device, inoutCompute.Bindings));
    static_cast<void>(rhi::Destroy(inoutCompute.Device, inoutCompute.Parameters));
    inoutCompute.IsBindingsCreated = false;
}

// The 32 x 4 Hair Curls strip fits in two groups. Keep the same bound when
// a viewport has many rows or even one row exceeds the measured workload.
constexpr uint32 STRAND_SEGMENT_PIXELS = 2 * LUDUS_REFERENCE_GROUP_WIDTH;

[[nodiscard]] uint32 GetRemainingBandPixels(const ReferenceJob& job) noexcept
{
    const ReferenceComputeParameters& uniform = job.Compute->Uniform;
    return (uniform.EndRow - uniform.FirstRow) * job.Description.Width - uniform.StrandPixelOffset;
}

[[nodiscard]] bool HasAnotherStrandTile(const ReferenceJob& job) noexcept
{
    return job.StrandScene.Spans.IsEmpty() == false && GetRemainingBandPixels(job) > STRAND_SEGMENT_PIXELS;
}

// Keep a long strand walk off the device watchdog. Only the final segment of the last band
// reduces the image. Terminated pixels keep their per-sample status across later segments.
[[nodiscard]] bool HasAnotherStrandSegment(const ReferenceJob& job) noexcept
{
    return job.StrandScene.Spans.IsEmpty() == false && job.Compute->Uniform.StrandDepth < job.Description.MaxDepth;
}

// Import every buffer of the shared binding set, then order trace -> reduce writes.
Status BuildDispatchGraph(const ReferenceComputePipelines& pipelines,
                          const ReferenceJob& job,
                          rhi::OrderedGraph& outGraph) noexcept
{
    const ReferenceComputeJob& compute = *job.Compute;
    const rhi::DeviceHandle device = compute.Device;
    const usize accumulationBytes = compute.AccumulationBytes;
    Status status = rhi::CreateOrderedGraph(device, outGraph);
    rhi::GraphVersion parameters;
    rhi::GraphVersion scene;
    rhi::GraphVersion texels;
    rhi::GraphVersion accumulation;
    rhi::GraphVersion statusVersion;
    rhi::GraphVersion ltcTable;
    rhi::GraphVersion albedoTable;
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphBuffer(device, outGraph, compute.Parameters, parameters);
    }
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphBuffer(device, outGraph, pipelines.LtcTable, ltcTable);
    }
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphBuffer(device, outGraph, pipelines.GgxAlbedoTable, albedoTable);
    }
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphBuffer(device, outGraph, compute.Scene, scene);
    }
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphBuffer(device, outGraph, compute.Texels, texels);
    }
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphBuffer(device, outGraph, compute.Accumulation, accumulation);
    }
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphBuffer(device, outGraph, compute.Status, statusVersion);
    }
    // Each pass writes the next accumulation/status versions; the reduction reads the transport's.
    const auto appendPass =
        [&](const char* name, rhi::ComputePipelineHandle pipeline, uint32 groupsX, uint32 groupsY) noexcept {
            rhi::GraphVersion nextAccumulation;
            rhi::GraphVersion nextStatus;
            Status result = rhi::NextGraphVersion(device, outGraph, accumulation, nextAccumulation);
            if (result == Status::Ready)
            {
                result = rhi::NextGraphVersion(device, outGraph, statusVersion, nextStatus);
            }
            if (result != Status::Ready)
            {
                return result;
            }
            accumulation = nextAccumulation;
            statusVersion = nextStatus;
            // GraphUse::Visibility defaults to RasterVisibility::Both; every entry sets it explicitly.
            // NOLINTBEGIN(bugprone-invalid-enum-default-initialization)
            const StaticArray<rhi::GraphUse, LUDUS_REFERENCE_BINDING_COUNT> uses{{
                {parameters, rhi::GraphAccessMode::Uniform, 0, sizeof(compute.Uniform), rhi::RasterVisibility::Compute},
                {scene, rhi::GraphAccessMode::StorageRead, 0, compute.SceneBytes, rhi::RasterVisibility::Compute},
                {accumulation,
                 rhi::GraphAccessMode::StorageReadWrite,
                 0,
                 accumulationBytes,
                 rhi::RasterVisibility::Compute},
                {statusVersion,
                 rhi::GraphAccessMode::StorageReadWrite,
                 0,
                 REFERENCE_COMPUTE_STATUS_BYTES,
                 rhi::RasterVisibility::Compute},
                {texels, rhi::GraphAccessMode::StorageRead, 0, compute.TexelBytes, rhi::RasterVisibility::Compute},
                {ltcTable, rhi::GraphAccessMode::StorageRead, 0, sizeof(LTC_TABLE), rhi::RasterVisibility::Compute},
                {albedoTable,
                 rhi::GraphAccessMode::StorageRead,
                 0,
                 sizeof(GGX_ALBEDO_TABLE),
                 rhi::RasterVisibility::Compute},
            }};
            // NOLINTEND(bugprone-invalid-enum-default-initialization)
            const rhi::ComputeDispatch dispatch{pipeline, compute.Bindings, {groupsX, groupsY, 1}};
            rhi::GraphPassDescription description;
            description.Name = name;
            description.Uses = uses.GetData();
            description.UseCount = uses.GetSize();
            description.Dispatch = &dispatch;
            return rhi::AddGraphPass(device, outGraph, description);
        };
    if (status == Status::Ready)
    {
        // An optical capture reaches here only with the optical kernel (BeginReferenceCapture checks it).
        const bool isOptical = job.Description.OpticalWavelengthWorld > 0;
        const bool hasStrands = job.StrandScene.Spans.IsEmpty() == false;
        const uint32 width =
            hasStrands == true ? math::Min(STRAND_SEGMENT_PIXELS, GetRemainingBandPixels(job)) : job.Description.Width;
        status = appendPass("Reference compute transport",
                            isOptical == true ? pipelines.OpticalTracePipeline : pipelines.TracePipeline,
                            1 + (width - 1) / TRACE_GROUP_WIDTH,
                            hasStrands == true ? 1 : compute.Uniform.EndRow - compute.Uniform.FirstRow);
    }
    // All bands read the same minimum count. Reduce the entire image once, including failed pixels.
    if (status == Status::Ready && compute.Uniform.EndRow == job.Description.Height &&
        HasAnotherStrandSegment(job) == false && HasAnotherStrandTile(job) == false)
    {
        status = appendPass("Reference compute reduction", pipelines.ReducePipeline, 1, 1);
    }
    if (status == Status::Ready)
    {
        status = rhi::AddGraphRoot(device, outGraph, accumulation, rhi::GraphRoot::History);
    }
    if (status == Status::Ready)
    {
        status = rhi::AddGraphRoot(device, outGraph, statusVersion, rhi::GraphRoot::History);
    }

    rhi::GraphReport report;
    if (status == Status::Ready)
    {
        status = rhi::CompileOrderedGraph(device, outGraph, report);
    }

    return status;
}
// Copy one completed slice of committed sums into the host pixel array.
void ApplyPixels(BorrowedView<const uint8> bytes, usize firstPixel, ReferenceJob& inoutJob) noexcept
{
    const usize count = bytes.GetSize() / REFERENCE_COMPUTE_SUM_BYTES;
    for (usize index = 0; index < count; ++index)
    {
        const uint8* pixelBytes = bytes.GetDataOrNull() + index * REFERENCE_COMPUTE_SUM_BYTES;
        ReferenceAccumulator& pixel = inoutJob.Pixels[firstPixel + index];
        pixel.Emission = {ReadVector(pixelBytes, EMISSION_COMPONENT), {}};
        pixel.Direct = {ReadVector(pixelBytes, DIRECT_COMPONENT), {}};
        pixel.Indirect = {ReadVector(pixelBytes, INDIRECT_COMPONENT), {}};
        uint32 samples = 0;
        static_cast<void>(
            TryReadLittleEndian({pixelBytes + SAMPLES_COMPONENT * COMPONENT_BYTES, sizeof(uint32)}, samples));
        pixel.Samples = samples;
    }
}
Status AdvanceSetup(const ReferenceComputePipelines& pipelines, ReferenceJob& inoutJob) noexcept
{
    ReferenceComputeJob& compute = *inoutJob.Compute;
    const rhi::BufferHandle buffers[]{compute.Parameters,
                                      compute.Scene,
                                      compute.Texels,
                                      compute.Accumulation,
                                      compute.Status};
    for (const rhi::BufferHandle buffer : buffers)
    {
        const Status status = rhi::GetStatus(compute.Device, buffer);
        if (status != Status::Ready)
        {
            return Accepted(status) == true ? Status::Pending : Fail(inoutJob, status);
        }
    }
    if (compute.IsBindingsCreated == false)
    {
        const StaticArray<rhi::RasterBindingResource, LUDUS_REFERENCE_BINDING_COUNT> resources{{
            {LUDUS_REFERENCE_PARAMETERS_BINDING, compute.Parameters, 0, sizeof(compute.Uniform)},
            {LUDUS_REFERENCE_SCENE_BINDING, compute.Scene, 0, compute.SceneBytes},
            {LUDUS_REFERENCE_ACCUMULATION_BINDING, compute.Accumulation, 0, compute.AccumulationBytes},
            {LUDUS_REFERENCE_STATUS_BINDING, compute.Status, 0, REFERENCE_COMPUTE_STATUS_BYTES},
            {LUDUS_REFERENCE_TEXELS_BINDING, compute.Texels, 0, compute.TexelBytes},
            {LUDUS_REFERENCE_LTC_TABLE_BINDING, pipelines.LtcTable, 0, sizeof(LTC_TABLE)},
            {LUDUS_REFERENCE_GGX_ALBEDO_TABLE_BINDING, pipelines.GgxAlbedoTable, 0, sizeof(GGX_ALBEDO_TABLE)},
        }};
        const Status created = rhi::CreateBindingSet(compute.Device,
                                                     pipelines.Layout,
                                                     {resources.GetData(), resources.GetSize()},
                                                     compute.Bindings);
        if (Accepted(created) == false)
        {
            return Fail(inoutJob, created);
        }
        compute.IsBindingsCreated = true;
    }
    const Status bindings = rhi::GetStatus(compute.Device, compute.Bindings);
    if (bindings != Status::Ready)
    {
        return Accepted(bindings) == true ? Status::Pending : Fail(inoutJob, bindings);
    }
    inoutJob.Stage = ReferenceStage::Dispatch;
    return Status::Pending;
}
Status
AdvanceDispatch(const ReferenceComputePipelines& pipelines, rhi::SurfaceHandle surface, ReferenceJob& inoutJob) noexcept
{
    ReferenceComputeJob& compute = *inoutJob.Compute;
    if (compute.Parameters == rhi::BufferHandle{})
    {
        const Status created = CreateBandParameters(inoutJob.Info, compute);
        if (Accepted(created) == false)
        {
            return Fail(inoutJob, created);
        }
        inoutJob.Stage = ReferenceStage::Setup;
        return Status::Pending;
    }
    rhi::OrderedGraph graph;
    Status status = BuildDispatchGraph(pipelines, inoutJob, graph);
    rhi::SubmissionToken completion;
    if (status == Status::Ready)
    {
        status = rhi::ExecuteOrderedGraph(compute.Device, surface, graph, completion);
    }
    static_cast<void>(rhi::DiscardOrderedGraph(compute.Device, graph));
    if (status == Status::NotReady)
    {
        return Status::Pending; // The frame target was skipped; retry on a later call.
    }
    if (status == Status::InvalidHandle)
    {
        return Status::InvalidDescription; // A foreign/null surface leaves the capture retryable.
    }
    if (status != Status::Ready)
    {
        return Fail(inoutJob, status);
    }
    ++inoutJob.Info.GpuTransportDispatches;
    compute.Dispatch = completion;
    inoutJob.Stage = ReferenceStage::WaitDispatch;
    return Status::Pending;
}
Status AdvanceWaitDispatch(ReferenceJob& inoutJob) noexcept
{
    ReferenceComputeJob& compute = *inoutJob.Compute;
    const Status completion = rhi::GetStatus(compute.Device, compute.Dispatch);
    if (completion != Status::Ready)
    {
        return completion == Status::Pending ? completion : Fail(inoutJob, completion);
    }
    const bool hasNextSegment = HasAnotherStrandSegment(inoutJob);
    const bool hasNextTile = HasAnotherStrandTile(inoutJob);
    if (hasNextSegment == true || hasNextTile == true || compute.Uniform.EndRow < inoutJob.Description.Height)
    {
        RetireBand(compute);
        if (hasNextSegment == true)
        {
            ++compute.Uniform.StrandDepth;
        }
        else
        {
            compute.Uniform.StrandDepth = 0;
            if (hasNextTile == true)
            {
                compute.Uniform.StrandPixelOffset += STRAND_SEGMENT_PIXELS;
            }
            else
            {
                compute.Uniform.StrandPixelOffset = 0;
                ++compute.BandIndex;
            }
        }
        inoutJob.Stage = ReferenceStage::Dispatch;
        return Status::Pending;
    }
    const Status requested = rhi::RequestBufferReadback(compute.Device,
                                                        compute.Status,
                                                        0,
                                                        REFERENCE_COMPUTE_STATUS_BYTES,
                                                        compute.StatusReadback);
    if (requested == Status::CapacityExceeded)
    {
        return Status::Pending; // Every readback slice is busy; retry on a later call.
    }
    if (Accepted(requested) == false)
    {
        return Fail(inoutJob, requested);
    }
    inoutJob.Stage = ReferenceStage::ReadStatus;
    return Status::Pending;
}
Status AdvanceReadStatus(ReferenceJob& inoutJob) noexcept
{
    ReferenceComputeJob& compute = *inoutJob.Compute;
    Status status = rhi::GetStatus(compute.Device, compute.StatusReadback);
    if (status != Status::Ready)
    {
        return status == Status::Pending ? status : Fail(inoutJob, status);
    }
    StaticArray<uint8, REFERENCE_COMPUTE_STATUS_BYTES> bytes{};
    status = rhi::CopyReadback(compute.Device, compute.StatusReadback, bytes.GetData(), bytes.GetSize());
    static_cast<void>(rhi::Release(compute.Device, compute.StatusReadback));
    if (status != Status::Ready)
    {
        return Fail(inoutJob, status);
    }
    static_assert(STATUS_WORD_COUNT > GLASS_BLOCKED_WORD, "status words cover every decoded field");
    if (compute.BandIndex != 0 || compute.Uniform.StrandDepth != 0 || compute.Uniform.StrandPixelOffset != 0)
    {
        RetireBand(compute);
        compute.BandIndex = 0;
        compute.Uniform.StrandPixelOffset = 0;
        compute.Uniform.StrandDepth = 0;
    }
    compute.Failure = ApplyReferenceComputeStatus(bytes, inoutJob.Info);
    if (compute.Failure == Status::Ready &&
        IsReadbackDue(inoutJob.Info.MinimumSamples, inoutJob.Description.TargetSamples) == false)
    {
        inoutJob.Stage = ReferenceStage::Dispatch;
        return Status::Pending;
    }
    compute.NextReadPixel = 0;
    compute.ReadPixels = 0;
    inoutJob.Stage = ReferenceStage::ReadPixels;
    return Status::Pending;
}
Status AdvanceReadPixels(ReferenceJob& inoutJob) noexcept
{
    ReferenceComputeJob& compute = *inoutJob.Compute;
    const usize pixels = inoutJob.Pixels.GetSize();
    for (usize slot = 0; slot < REFERENCE_COMPUTE_READBACKS; ++slot)
    {
        rhi::ReadbackTicket& ticket = compute.PixelReadbacks[slot];
        if (compute.ReadbackPixelCounts[slot] != 0)
        {
            Status status = rhi::GetStatus(compute.Device, ticket);
            if (status == Status::Pending)
            {
                continue;
            }
            if (status == Status::Ready)
            {
                status = rhi::CopyReadback(compute.Device, ticket, compute.Chunk.GetData(), compute.Chunk.GetSize());
            }
            static_cast<void>(rhi::Release(compute.Device, ticket));
            if (status != Status::Ready)
            {
                return Fail(inoutJob, status);
            }
            ApplyPixels({compute.Chunk.GetData(), compute.ReadbackPixelCounts[slot] * REFERENCE_COMPUTE_SUM_BYTES},
                        compute.ReadbackFirstPixels[slot],
                        inoutJob);
            compute.ReadPixels += compute.ReadbackPixelCounts[slot];
            compute.ReadbackPixelCounts[slot] = 0;
        }
        if (compute.NextReadPixel < pixels)
        {
            const usize count = math::Min(compute.ChunkPixels, pixels - compute.NextReadPixel);
            const Status requested = rhi::RequestBufferReadback(compute.Device,
                                                                compute.Accumulation,
                                                                compute.NextReadPixel * REFERENCE_COMPUTE_SUM_BYTES,
                                                                count * REFERENCE_COMPUTE_SUM_BYTES,
                                                                ticket);
            if (requested == Status::CapacityExceeded)
            {
                break; // Every readback slice is busy; retry on a later call.
            }
            if (Accepted(requested) == false)
            {
                return Fail(inoutJob, requested);
            }
            compute.ReadbackFirstPixels[slot] = compute.NextReadPixel;
            compute.ReadbackPixelCounts[slot] = count;
            compute.NextReadPixel += count;
        }
    }
    if (compute.ReadPixels < pixels)
    {
        return Status::Pending;
    }
    if (compute.Failure != Status::Ready)
    {
        return Fail(inoutJob, compute.Failure);
    }
    inoutJob.Info.Complete = inoutJob.Info.MinimumSamples >= inoutJob.Description.TargetSamples;
    inoutJob.Stage = inoutJob.Info.Complete == true ? ReferenceStage::Complete : ReferenceStage::Dispatch;
    return inoutJob.Info.Complete == true ? Status::Ready : Status::Pending;
}
} // namespace
// Decode the reduced status of the completed dispatch into the capture evidence.
Status ApplyReferenceComputeStatus(const StaticArray<uint8, REFERENCE_COMPUTE_STATUS_BYTES>& bytes,
                                   ReferenceCaptureInfo& inoutInfo) noexcept
{
    const uint32 dispatchedSample = inoutInfo.MinimumSamples;
    inoutInfo.MinimumSamples = ReadWord(bytes.GetData(), MINIMUM_SAMPLES_WORD);
    inoutInfo.MaximumSamples = ReadWord(bytes.GetData(), MAXIMUM_SAMPLES_WORD);
    inoutInfo.CommittedSamples += ReadWord(bytes.GetData(), COMMITTED_WORD);
    inoutInfo.ClosestQueries += ReadWord(bytes.GetData(), CLOSEST_WORD);
    inoutInfo.VisibilityQueries += ReadWord(bytes.GetData(), VISIBILITY_WORD);
    inoutInfo.NullBsdfSamples += ReadWord(bytes.GetData(), NULL_BSDF_WORD);
    inoutInfo.RouletteTerminations += ReadWord(bytes.GetData(), ROULETTE_WORD);
    inoutInfo.GlassBlockedLightSamples += ReadWord(bytes.GetData(), GLASS_BLOCKED_WORD);
    const uint32 invalid = ReadWord(bytes.GetData(), INVALID_WORD);
    if (invalid != 0)
    {
        inoutInfo.InvalidContributions += invalid;
        inoutInfo.FailurePixel = ReadWord(bytes.GetData(), FAILURE_PIXEL_WORD);
        inoutInfo.FailureDepth = ReadWord(bytes.GetData(), FAILURE_DEPTH_WORD);
        inoutInfo.FailureSample = dispatchedSample;
        inoutInfo.Failure = static_cast<ReferenceFailure>(ReadWord(bytes.GetData(), FAILURE_REASON_WORD));
        return ReadWord(bytes.GetData(), CAPACITY_WORD) != 0 ? Status::CapacityExceeded : Status::Failed;
    }
    return Status::Ready;
}
ReferenceComputeJob::~ReferenceComputeJob() noexcept
{
    static_cast<void>(rhi::Release(Device, StatusReadback));
    for (rhi::ReadbackTicket& ticket : PixelReadbacks)
    {
        static_cast<void>(rhi::Release(Device, ticket));
    }
    RetireBand(*this);
    static_cast<void>(rhi::Destroy(Device, Scene));
    static_cast<void>(rhi::Destroy(Device, Texels));
    static_cast<void>(rhi::Destroy(Device, Accumulation));
    static_cast<void>(rhi::Destroy(Device, Status));
}
Status CreateReferenceComputePipelines(rhi::DeviceHandle device,
                                       const rhi::RasterShaderDescription& trace,
                                       const rhi::RasterShaderDescription* opticalTraceOrNull,
                                       const rhi::RasterShaderDescription& reduce,
                                       bool hasStrandTrace,
                                       ReferenceComputePipelines& outPipelines) noexcept
{
    rhi::ComputeCapabilities capabilities;
    const Status supported = rhi::GetComputeCapabilities(device, capabilities);
    if (supported != Status::Ready)
    {
        return supported;
    }
    if (capabilities.MaxStorageBindings < LUDUS_REFERENCE_BINDING_COUNT - 1)
    {
        return Status::Unsupported;
    }
    if (IsExpectedKernel(trace, TRACE_GROUP_WIDTH, hasStrandTrace == false) == false ||
        IsExpectedKernel(reduce, LUDUS_REFERENCE_GROUP_WIDTH, false) == false ||
        (opticalTraceOrNull != nullptr && IsExpectedKernel(*opticalTraceOrNull, TRACE_GROUP_WIDTH, true) == false))
    {
        return Status::InvalidDescription;
    }
#if defined(LUDUS_PLATFORM_WEB)
    // Chrome lost its GPU process compiling TraceMain on Intel gen-9 (#4324). The browser can
    // withhold the device model. Use the active adapter's family before creating either shader.
    rhi::MeasurementAdapter adapter;
    const Status measured = rhi::GetMeasurementAdapter(device, adapter);
    if (measured != Status::Ready)
    {
        return measured;
    }
    if (adapter.WebGpuVendor.GetView() == "intel" && adapter.WebGpuArchitecture.GetView() == "gen-9")
    {
        return Status::Unsupported;
    }
#endif
    ReferenceComputePipelines pipelines;
    Status status = rhi::CreateRasterShader(device, trace, pipelines.TraceShader);
    if (Accepted(status) == true && opticalTraceOrNull != nullptr)
    {
        status = rhi::CreateRasterShader(device, *opticalTraceOrNull, pipelines.OpticalTraceShader);
        pipelines.HasOpticalTrace = Accepted(status);
    }
    if (Accepted(status) == true)
    {
        status = rhi::CreateRasterShader(device, reduce, pipelines.ReduceShader);
    }
    if (Accepted(status) == true)
    {
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Storage, sizeof(LTC_TABLE)},
                                   {reinterpret_cast<const uint8*>(LTC_TABLE.GetData()), sizeof(LTC_TABLE)},
                                   pipelines.LtcTable);
    }
    if (Accepted(status) == true)
    {
        status =
            rhi::CreateBuffer(device,
                              {rhi::BufferRole::Storage, sizeof(GGX_ALBEDO_TABLE)},
                              {reinterpret_cast<const uint8*>(GGX_ALBEDO_TABLE.GetData()), sizeof(GGX_ALBEDO_TABLE)},
                              pipelines.GgxAlbedoTable);
    }
    if (Accepted(status) == false)
    {
        DestroyReferenceComputePipelines(device, pipelines);
        return status;
    }
    outPipelines = pipelines;
    return Status::Ready;
}
Status PollReferenceComputePipelines(rhi::DeviceHandle device, ReferenceComputePipelines& inoutPipelines) noexcept
{
    constexpr uint32 LAYOUT_PHASE = 0;
    constexpr uint32 TRACE_PHASE = 1;
    constexpr uint32 OPTICAL_TRACE_PHASE = 2;
    constexpr uint32 REDUCE_PHASE = 3;
    ReferenceComputePipelines& pipelines = inoutPipelines;
    while (pipelines.Setup == Status::Pending)
    {
        Status status = Status::Ready;
        bool isCreated = false;
        if (pipelines.Phase == LAYOUT_PHASE)
        {
            status = rhi::GetStatus(device, pipelines.TraceShader);
            if (status == Status::Ready && pipelines.HasOpticalTrace == true)
            {
                status = rhi::GetStatus(device, pipelines.OpticalTraceShader);
            }
            if (status == Status::Ready)
            {
                status = rhi::GetStatus(device, pipelines.ReduceShader);
            }
            if (status == Status::Ready)
            {
                status = rhi::GetStatus(device, pipelines.LtcTable);
            }
            if (status == Status::Ready)
            {
                status = rhi::GetStatus(device, pipelines.GgxAlbedoTable);
            }
            if (status == Status::Ready)
            {
                status = rhi::CreateBindingLayout(device,
                                                  {COMPUTE_BINDINGS.GetData(), COMPUTE_BINDINGS.GetSize()},
                                                  pipelines.Layout);
                isCreated = Accepted(status);
            }
        }
        else if (pipelines.Phase == TRACE_PHASE)
        {
            status = rhi::GetStatus(device, pipelines.Layout);
            if (status == Status::Ready)
            {
                status = rhi::CreateComputePipeline(device,
                                                    {pipelines.TraceShader, pipelines.Layout},
                                                    pipelines.TracePipeline);
                isCreated = Accepted(status);
            }
        }
        else if (pipelines.Phase == OPTICAL_TRACE_PHASE)
        {
            // Without the optical kernel the phase creates nothing and advances.
            isCreated = true;
            if (pipelines.HasOpticalTrace == true)
            {
                status = rhi::CreateComputePipeline(device,
                                                    {pipelines.OpticalTraceShader, pipelines.Layout},
                                                    pipelines.OpticalTracePipeline);
                isCreated = Accepted(status);
            }
        }
        else if (pipelines.Phase == REDUCE_PHASE)
        {
            status = rhi::CreateComputePipeline(device,
                                                {pipelines.ReduceShader, pipelines.Layout},
                                                pipelines.ReducePipeline);
            isCreated = Accepted(status);
        }
        else
        {
            status = rhi::GetStatus(device, pipelines.TracePipeline);
            if (status == Status::Ready && pipelines.HasOpticalTrace == true)
            {
                status = rhi::GetStatus(device, pipelines.OpticalTracePipeline);
            }
            if (status == Status::Ready)
            {
                status = rhi::GetStatus(device, pipelines.ReducePipeline);
            }
            if (status == Status::Ready)
            {
                pipelines.Setup = Status::Ready;
                break;
            }
        }
        if (Accepted(status) == false)
        {
            pipelines.Setup = status;
            break;
        }
        // A creator may publish Pending: the phase advances once its output exists.
        if (isCreated == true)
        {
            ++pipelines.Phase;
        }
        if (status == Status::Pending)
        {
            return status;
        }
    }
    return pipelines.Setup;
}
void DestroyReferenceComputePipelines(rhi::DeviceHandle device, ReferenceComputePipelines& inoutPipelines) noexcept
{
    static_cast<void>(rhi::Destroy(device, inoutPipelines.TracePipeline));
    static_cast<void>(rhi::Destroy(device, inoutPipelines.OpticalTracePipeline));
    static_cast<void>(rhi::Destroy(device, inoutPipelines.ReducePipeline));
    static_cast<void>(rhi::Destroy(device, inoutPipelines.Layout));
    static_cast<void>(rhi::Destroy(device, inoutPipelines.TraceShader));
    static_cast<void>(rhi::Destroy(device, inoutPipelines.OpticalTraceShader));
    static_cast<void>(rhi::Destroy(device, inoutPipelines.ReduceShader));
    static_cast<void>(rhi::Destroy(device, inoutPipelines.LtcTable));
    static_cast<void>(rhi::Destroy(device, inoutPipelines.GgxAlbedoTable));
    inoutPipelines = {};
}
Status CreateReferenceComputeJob(const ReferenceComputeInputs& inputs, ReferenceJob& inoutJob) noexcept
{
    const rhi::DeviceHandle device = inoutJob.Device;
    const uint32 width = inoutJob.Description.Width;
    const uint32 height = inoutJob.Description.Height;
    const usize pixels = usize(width) * height;
    const usize sceneBytes = inputs.Scene.GetSize() * sizeof(math::Vector4);
    const usize texelBytes = inputs.Texels.GetSize() * sizeof(math::Vector4);
    usize accumulationBytes = 0;
    usize gpuBytes = 0;
    if (inputs.Parameters.GetSize() != sizeof(GpuPreviewUniform) || pixels > LUDUS_REFERENCE_INVALID_PIXEL ||
        TryMultiply(pixels, GetComputePixelBytes(inoutJob.StrandScene.Spans.IsEmpty() == false), accumulationBytes) ==
            false ||
        TryAdd(sceneBytes, texelBytes, gpuBytes) == false || TryAdd(gpuBytes, accumulationBytes, gpuBytes) == false ||
        TryAdd(gpuBytes, sizeof(ReferenceComputeParameters) + REFERENCE_COMPUTE_STATUS_BYTES, gpuBytes) == false ||
        inputs.Zeros.GetSize() < math::Max(accumulationBytes, REFERENCE_COMPUTE_STATUS_BYTES))
    {
        return Status::CapacityExceeded;
    }
    if (gpuBytes > inputs.GpuByteLimit)
    {
        return Status::CapacityExceeded;
    }
    rhi::ComputeCapabilities compute;
    rhi::LifetimeCapabilities lifetime;
    rhi::StorageUsage usage;
    rhi::DeviceInfo deviceInformation;
    Status status = rhi::GetComputeCapabilities(device, compute);
    if (status == Status::Ready)
    {
        status = rhi::GetLifetimeCapabilities(device, lifetime);
    }
    if (status == Status::Ready)
    {
        status = rhi::GetStorageUsage(device, usage);
    }
    if (status == Status::Ready && rhi::GetDeviceInfo(device, deviceInformation) != rhi::DeviceStatus::Ready)
    {
        status = Status::NotReady;
    }
    if (status != Status::Ready)
    {
        return status;
    }
    const uint32 bands = ChooseBandCount(inoutJob.Description, inoutJob.Info.GpuBandCount);
    const uint64 resourceBudget = deviceInformation.Profile.Storage.ResourceBytes;
    const uint64 resourceRemaining = resourceBudget - math::Min(resourceBudget, usage.ResourceBytes);
    if (gpuBytes > resourceRemaining ||
        math::Max(math::Max(sceneBytes, texelBytes), accumulationBytes) > compute.MaxStorageRange ||
        1 + (width - 1) / TRACE_GROUP_WIDTH > compute.MaxDispatch[0] ||
        1 + (height - 1) / bands > compute.MaxDispatch[1])
    {
        return Status::CapacityExceeded;
    }
    const usize chunkPixels = lifetime.TransferBytes / REFERENCE_COMPUTE_SUM_BYTES;
    const usize cpuBytes = sizeof(ReferenceComputeJob) + chunkPixels * REFERENCE_COMPUTE_SUM_BYTES;
    if (chunkPixels == 0 || cpuBytes > inputs.CpuByteLimit)
    {
        return chunkPixels == 0 ? Status::Unsupported : Status::CapacityExceeded;
    }
    ReferenceComputeJob* allocation = new (std::nothrow) ReferenceComputeJob;
    if (allocation == nullptr)
    {
        return Status::OutOfMemory;
    }
    core::UniquePtr<ReferenceComputeJob> job(allocation);
    job->Device = device;
    job->SceneBytes = sceneBytes;
    job->AccumulationBytes = accumulationBytes;
    job->TexelBytes = texelBytes;
    job->GpuBytes = gpuBytes;
    job->ChunkPixels = chunkPixels;
    if (job->Chunk.TryResize(chunkPixels * REFERENCE_COMPUTE_SUM_BYTES) == false)
    {
        return Status::OutOfMemory;
    }
    status = rhi::CreateBuffer(device,
                               {rhi::BufferRole::Storage, sceneBytes},
                               {reinterpret_cast<const uint8*>(inputs.Scene.GetDataOrNull()), sceneBytes},
                               job->Scene);
    if (Accepted(status) == true)
    {
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Storage, texelBytes},
                                   {reinterpret_cast<const uint8*>(inputs.Texels.GetDataOrNull()), texelBytes},
                                   job->Texels);
    }
    if (Accepted(status) == true)
    {
        inoutJob.Info.GpuBandCount = bands;
        std::memcpy(job->Uniform.Scene.GetData(), inputs.Parameters.GetDataOrNull(), inputs.Parameters.GetSize());
        job->Uniform.LensWord = inputs.LensWord;
        status = CreateBandParameters(inoutJob.Info, *job);
    }
    if (Accepted(status) == true)
    {
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Storage, accumulationBytes},
                                   {inputs.Zeros.GetDataOrNull(), accumulationBytes},
                                   job->Accumulation);
    }
    if (Accepted(status) == true)
    {
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Storage, REFERENCE_COMPUTE_STATUS_BYTES},
                                   {inputs.Zeros.GetDataOrNull(), REFERENCE_COMPUTE_STATUS_BYTES},
                                   job->Status);
    }
    if (Accepted(status) == false)
    {
        return status;
    }
    inoutJob.Info.CpuBytes += cpuBytes;
    inoutJob.Compute = core::Move(job);
    inoutJob.Stage = ReferenceStage::Setup;
    return Status::Pending;
}
Status AdvanceReferenceCompute(const ReferenceComputePipelines& pipelines,
                               rhi::SurfaceHandle surface,
                               ReferenceJob& inoutJob) noexcept
{
    if (inoutJob.Compute.Get() == nullptr)
    {
        return Fail(inoutJob, Status::InvalidState);
    }
    switch (inoutJob.Stage)
    {
        case ReferenceStage::Setup:
            return AdvanceSetup(pipelines, inoutJob);
        case ReferenceStage::Dispatch:
            return AdvanceDispatch(pipelines, surface, inoutJob);
        case ReferenceStage::WaitDispatch:
            return AdvanceWaitDispatch(inoutJob);
        case ReferenceStage::ReadStatus:
            return AdvanceReadStatus(inoutJob);
        case ReferenceStage::ReadPixels:
            return AdvanceReadPixels(inoutJob);
        case ReferenceStage::Complete:
            return Status::Ready;
        case ReferenceStage::Failed:
            return Status::Failed;
        default:
            return Fail(inoutJob, Status::InvalidState);
    }
}
Status ResumeReferenceCompute(ReferenceJob& inoutJob) noexcept
{
    ReferenceComputeJob& compute = *inoutJob.Compute;
    const bool isIdle = inoutJob.Stage == ReferenceStage::Complete || inoutJob.Stage == ReferenceStage::Failed ||
                        (inoutJob.Stage == ReferenceStage::Dispatch && compute.BandIndex == 0 &&
                         compute.Uniform.StrandDepth == 0 && compute.Uniform.StrandPixelOffset == 0);
    inoutJob.Info.Complete = false;
    if (isIdle == false)
    {
        return Status::Pending; // In-flight work compares the new target when its status arrives.
    }
    if (inoutJob.Stage == ReferenceStage::Complete &&
        inoutJob.Info.MinimumSamples >= inoutJob.Description.TargetSamples)
    {
        inoutJob.Info.Complete = true;
        return Status::Ready;
    }
    compute.Failure = Status::Ready;
    if (inoutJob.Info.MinimumSamples >= inoutJob.Description.TargetSamples)
    {
        // A lowered target may sit between readbacks: publish the committed sums first.
        compute.NextReadPixel = 0;
        compute.ReadPixels = 0;
        inoutJob.Stage = ReferenceStage::ReadPixels;
        return Status::Pending;
    }
    inoutJob.Stage = ReferenceStage::Dispatch;
    return Status::Pending;
}
} // namespace ludus::graphics::renderer::internal
