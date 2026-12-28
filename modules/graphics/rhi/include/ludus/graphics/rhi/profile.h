#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::graphics::rhi
{
/// Allocation/sampled-view dimensionality; cube faces use +X,-X,+Y,-Y,+Z,-Z order.
enum class TextureDimension : ludus::foundation::uint8
{
    /// One two-dimensional image.
    D2,
    /// Fixed array of two-dimensional images; layers do not shrink with mips.
    D2Array,
    /// Six square two-dimensional faces.
    Cube,
    /// Volume; depth shrinks with each mip and cannot be selected as array layers.
    D3,
};
/// Original sampled color/data formats; dimensions and uses are independently negotiated.
enum class RasterFormat : ludus::foundation::uint8
{
    /// Four unsigned normalized channels, interpreted as linear light.
    Rgba8Unorm,
    /// Four unsigned normalized channels; RGB decodes sRGB during sampling, alpha remains linear.
    Rgba8Srgb,
    /// Single unsigned normalized coverage/data channel; sampled only, never an attachment.
    R8Unorm,
    /// Two normalized linear data channels; sampled only, never an attachment.
    Rg8Unorm,
    /// Linear binary16 sampled RGBA; attachment/filter/blend support is capability-gated.
    /// Original binary16 upload bits are accepted without conversion; attachment use remains separately enabled.
    Rgba16Float,
    /// BC1 RGBA normalized 4x4 blocks (8 bytes), sampled when enabled; no automatic compression.
    Bc1RgbaUnorm,
    /// BC3 RGBA normalized 4x4 blocks (16 bytes), sampled when enabled; no automatic compression.
    Bc3RgbaUnorm,
    /// BC5 RG unsigned normalized 4x4 blocks (16 bytes); sampling returns (R,G,0,1).
    /// Requires enabled compression support; no normal reconstruction, conversion or compression.
    Bc5RgUnorm,
};
/// Number of known formats; profile tables are indexed by RasterFormat.
inline constexpr ludus::foundation::usize RASTER_FORMAT_COUNT =
    static_cast<ludus::foundation::usize>(RasterFormat::Bc5RgUnorm) + 1;
/// Group-zero binding slots for graphics stages and dynamic offset tables.
inline constexpr ludus::foundation::usize RASTER_BINDING_COUNT = 16;
/// Group-zero binding slots for compute stages. Slots from RASTER_BINDING_COUNT accept sampled color textures and
/// read-only storage buffers without dynamic offsets.
/// Enabled per-stage descriptor counts may be lower; query DeviceProfile before authoring layouts.
inline constexpr ludus::foundation::usize RASTER_COMPUTE_BINDING_COUNT = 20;
/// Reserved uniform binding for an RHI-owned immutable runtime table length.
/// Runtime layouts reserve this slot; callers never supply or mutate its buffer.
inline constexpr ludus::foundation::uint32 RUNTIME_BINDING_LENGTH_SLOT = RASTER_BINDING_COUNT - 2;
/// Vulkan's variable-count sampled table occupies the last graphics binding and must be last in its layout.
inline constexpr ludus::foundation::uint32 RUNTIME_BINDING_ARRAY_SLOT = RASTER_BINDING_COUNT - 1;
/// One uint4 constant-buffer record; its first word is the allocated table length.
inline constexpr ludus::foundation::usize RUNTIME_BINDING_LENGTH_WORDS = 4;
/// Native shader bytes of the immutable length record, excluding allocation padding.
inline constexpr ludus::foundation::usize RUNTIME_BINDING_LENGTH_BYTES =
    sizeof(ludus::foundation::uint32) * RUNTIME_BINDING_LENGTH_WORDS;
/// Default logical resource ceiling for an ordered plan, including ordered ray invocations.
/// This is an admission limit; graph metadata remains lazily allocated under HostBytes.
inline constexpr foundation::uint32 DEFAULT_GRAPH_RESOURCE_COUNT = 64;
/// Default complete portable model dispatch schedule capacity; metadata is allocated lazily.
inline constexpr foundation::uint32 DEFAULT_GRAPH_PASS_COUNT = 512;
/// Default accepted packets in one plan, including a complete neural encoder.
inline constexpr foundation::uint32 DEFAULT_GRAPH_PACKET_COUNT = 512;
/// Default binding descriptors across overlapping scene/model generations.
inline constexpr foundation::uint32 DEFAULT_BINDING_DESCRIPTOR_COUNT = 4096;
/// Default semantic dependency capacity, including read/write edges of every model dispatch.
inline constexpr foundation::uint32 DEFAULT_GRAPH_DEPENDENCY_COUNT = 2048;
/// Default per-kind record admission for overlapping multi-pass resource generations.
inline constexpr ludus::foundation::uint32 DEFAULT_RESOURCE_RECORD_COUNT = 1024;

/// Copied R6 storage maxima and explicit byte budgets. Configure before startup.
/// Counts are limits, not reservations; creation may fail under byte/allocation pressure.
/// Defaults admit overlapping multi-pass generations. The fullscreen facade is separate.
/// Counts must be nonzero and below UINT32_MAX; byte budgets must be nonzero.
/// Stable metadata pages persist across device restart; startup rejects a host budget
/// smaller than already committed metadata. Native resources still retire on shutdown.
struct StorageLimits final
{
    /// Maximum live/pending/retained records of each general raster/compute resource kind.
    ludus::foundation::uint32 ResourcesPerKind = DEFAULT_RESOURCE_RECORD_COUNT;
    /// Maximum allocated binding descriptors across live, pending and retained snapshots.
    /// Independent of set-record capacity; exhausted creation publishes no ownership.
    ludus::foundation::uint32 BindingDescriptors = DEFAULT_BINDING_DESCRIPTOR_COUNT;
    /// Requested maximum allocated descriptors per snapshot, backend-clamped at admission.
    /// Payload storage grows only during creation and consumes HostBytes; no draw allocation.
    ludus::foundation::uint32 DescriptorsPerSet = 256;
    /// Maximum live/pending/retained records of each optional RT0 resource kind.
    /// Native metadata uses stable budgeted pages, independent of raster resource counts.
    ludus::foundation::uint32 RayResourcesPerKind = 64;
    /// Requested maximum static TLAS instances; RayCapabilities reports the backend-clamped limit.
    /// Instance inputs, opacity metadata, structures and scratch also require explicit byte budgets.
    ludus::foundation::uint32 RayInstances = 256;
    /// Maximum accepted direct/indirect packets in one frame.
    ludus::foundation::uint32 DrawsPerFrame = 1024;
    /// Maximum independently retained command batches.
    ludus::foundation::uint32 Batches = 4;
    /// Maximum packets per batch or graph, including culled packets.
    ludus::foundation::uint32 DrawsPerPlan = DEFAULT_GRAPH_PACKET_COUNT;
    /// Maximum independently owned graph plans.
    ludus::foundation::uint32 Graphs = 4;
    /// Maximum imported/transient logical resources per graph.
    ludus::foundation::uint32 ResourcesPerGraph = DEFAULT_GRAPH_RESOURCE_COUNT;
    /// Maximum authored passes and resource versions per graph.
    ludus::foundation::uint32 PassesPerGraph = DEFAULT_GRAPH_PASS_COUNT;
    /// Maximum semantic dependency entries per graph.
    ludus::foundation::uint32 DependenciesPerGraph = DEFAULT_GRAPH_DEPENDENCY_COUNT;
    /// Maximum retained transient texture-pool entries.
    ludus::foundation::uint32 TransientTextures = 8;
    /// Maximum cached format/load/store/depth render-pass combinations on Vulkan.
    /// Other backends encode this state directly and do not consume these records.
    ludus::foundation::uint32 RasterPassStates = 192;
    /// Maximum simultaneous submission completion records on callback backends.
    ludus::foundation::uint32 Submissions = 64;
    /// R8 simultaneous requests per transfer direction, including cancelled in-flight slices; 1..4.
    ludus::foundation::uint32 TransferSlices = 4;
    /// R8 bytes per staging slice; four-byte aligned, 256..256 KiB. Separate from ResourceBytes.
    ludus::foundation::usize TransferBytes = ludus::foundation::usize{256} * 1024;
    /// Host storage budget in bytes: registry/backend metadata, plans, scratch and index copies.
    /// Includes retained page slack and growth overlap; excludes allocator overhead and driver allocations.
    ludus::foundation::usize HostBytes = ludus::foundation::usize{64} * 1024 * 1024;
    /// Logical buffer/texture byte budget, including pending/detached records and private depth.
    /// Excludes native padding, driver allocation metadata, facade targets and transfer-ring staging.
    ludus::foundation::uint64 ResourceBytes = ludus::foundation::uint64{512} * 1024 * 1024;
};
/// Enabled bounded raster profile, published only for a ready device.
struct RasterCapabilities final
{
    /// Maximum bytes per buffer; zero when unavailable.
    ludus::foundation::usize MaxBufferSize = 0;
    /// Enabled device/context width/height ceiling in texels; individual formats/uses may be lower.
    /// Does not reserve memory or override upload/resource byte budgets.
    ludus::foundation::uint32 MaxTextureDimension2D = 0;
    /// Uniform range offset alignment in bytes.
    ludus::foundation::usize UniformOffsetAlignment = 0;
    /// Maximum bound uniform range in bytes.
    ludus::foundation::usize MaxUniformRange = 0;
    /// Maximum records of each resource kind, including retained/detached records.
    ludus::foundation::uint32 ResourcesPerKind = 0;
    /// Maximum accepted draws in a frame; exhaustion rejects before native work.
    ludus::foundation::uint32 DrawsPerFrame = 0;
    /// Enabled attribute locations, bounded at sixteen; L4 requires all sixteen.
    ludus::foundation::uint32 MaxVertexAttributes = 0;
    /// RGBA16F attachment supports sampling, linear filtering and blending.
    /// False selects the authored linear RGBA8 fallback; no automatic backend switch.
    bool HdrColor = false;
    /// Maximum complete creation-upload blob in bytes, including row/slice padding.
    /// Independent of transfer-ring slice size; bounded by backend staging/address limits.
    /// Creation separately consumes the configured ResourceBytes budget.
    ludus::foundation::usize MaxTextureUploadBytes = 0;
    /// Raster pipelines accept RasterFillMode::Lines. Native Metal and Direct3D 12 always do, Vulkan when the
    /// device enabled fillModeNonSolid; WebGPU and WebGL have no line fill mode.
    bool HasLineFill = false;
};
/// Bounded single-queue buffer compute profile; zero fields mean unavailable.
/// Compute storage textures are reported by RasterStorageCapabilities and indirect dispatch
/// by IndirectCapabilities; atomics between queues are deferred.
/// Layouts obey enabled MaxStorageBindings and Interface.MaxBindings independently.
struct ComputeCapabilities final
{
    /// Maximum storage binding range in bytes.
    ludus::foundation::usize MaxStorageRange = 0;
    /// Storage binding offset alignment in bytes.
    ludus::foundation::usize StorageOffsetAlignment = 0;
    /// Maximum local threads along each axis.
    ludus::foundation::uint32 MaxWorkgroupSize[3]{};
    /// Maximum product of local workgroup dimensions.
    ludus::foundation::uint32 MaxWorkgroupInvocations = 0;
    /// Maximum dispatched workgroups along each axis.
    ludus::foundation::uint32 MaxDispatch[3]{};
    /// Maximum storage buffer descriptors in a compute layout, including array elements; zero disables storage.
    ludus::foundation::uint32 MaxStorageBindings = 0;
};
/// Implemented texture operations; native support alone never enables an engine API.
/// Copy flags describe bounded R8 RGBA8Unorm D2 operations.
struct TextureUses final
{
    /// Original-format sampled views in the enabled dimensions.
    bool Sampled = false;
    /// Linear filtering of sampled texels.
    bool Filterable = false;
    /// Single color attachment with private depth, also usable for sampling.
    bool ColorAttachment = false;
    /// Premultiplied-alpha blending into that color attachment.
    bool Blendable = false;
    /// Write-only D2 shader storage through TextureDescription::IsStorage allocations and
    /// Storage views (R12b). Enabled for RGBA8Unorm and RGBA16Float only when a fragment
    /// or compute stage admits storage textures; read/write storage texture access is excluded.
    bool Storage = false;
    /// General texture-copy source; readback of the frame does not imply this use.
    bool CopySource = false;
    /// General texture-copy destination; creation uploads do not imply this use.
    bool CopyDestination = false;
};
/// Enabled format capabilities, bounded by both the engine and negotiated backend.
/// Zero means unavailable. Dimensions are pixels; counts are not reservations.
struct FormatCapabilities final
{
    /// Supported operations for this format.
    TextureUses Uses;
    /// Maximum sampled width/height for this format's complete mip chain.
    ludus::foundation::uint32 MaxSampledDimension2D = 0;
    /// Maximum attachment width/height, including its private depth allocation.
    ludus::foundation::uint32 MaxAttachmentDimension2D = 0;
    /// Maximum sampled mip count, additionally bounded by spatial extents (including volume depth).
    ludus::foundation::uint32 MaxMipLevels = 0;
    /// Attachment sample counts as a bit mask: bit value 1 means one sample, 4 means four.
    /// Enabled counts are one and optionally four; zero when no attachment is supported.
    ludus::foundation::uint32 SampleCounts = 0;
    /// Maximum enabled sampled array layers; one means D2 only.
    ludus::foundation::uint32 MaxArrayLayers = 0;
    /// Maximum enabled cubemap face extent; zero means unsupported.
    ludus::foundation::uint32 MaxCubeDimension = 0;
    /// Maximum enabled volume extent along every axis; zero means unsupported.
    ludus::foundation::uint32 MaxDimension3D = 0;
    /// Selected mip/layer color views are implemented for this format.
    bool PartialViews = false;
    /// Maximum allocated attachment mip levels; one disables nonzero mip selections.
    ludus::foundation::uint32 MaxAttachmentMipLevels = 0;
    /// Maximum enabled cubemap color-attachment face extent; zero disables cube attachments.
    ludus::foundation::uint32 MaxAttachmentCubeDimension = 0;
    /// Maximum allocated attachment array layers/cube faces; one selects D2 only.
    ludus::foundation::uint32 MaxAttachmentLayers = 0;
    /// Single-mip/layer writable color views, including array/cube layers.
    bool AttachmentViews = false;
    /// Private depth aspect permits scalar float loads through a D2 view.
    bool DepthSampled = false;
    /// Private eight-bit stencil can be allocated and tested/written by raster pipelines.
    bool StencilAttachment = false;
    /// Private stencil aspect permits scalar unsigned loads through a D2 view.
    bool StencilSampled = false;
    /// Compressed base width/height may end inside a block; uploaded edge blocks remain complete.
    /// False on the pinned WebGPU compressed profile; no implicit padding/resizing is performed.
    bool HasUnalignedBlockExtents = false;
};
/// Enabled public raster interface bounds, intersected with implemented metadata capacities.
struct RasterInterfaceCapabilities final
{
    /// Maximum group-zero binding entries.
    ludus::foundation::uint32 MaxBindings = 0;
    /// Maximum vertex/instance streams.
    ludus::foundation::uint32 MaxVertexBuffers = 0;
    /// Maximum float vertex attributes.
    ludus::foundation::uint32 MaxVertexAttributes = 0;
    /// Maximum four-byte-aligned vertex stride in bytes; 252 on WebGL 2, 256 elsewhere.
    ludus::foundation::uint32 MaxVertexStride = 0;
    /// Maximum color attachments in one raster pass.
    ludus::foundation::uint32 MaxColorAttachments = 0;
    /// Maximum enabled texture array layers across supported formats.
    ludus::foundation::uint32 MaxTextureLayers = 0;
};
/// Enabled R11 binding operations; arrays and indexing are independent capabilities.
/// Counts are bounded engine limits, not reservations or a raw adapter catalog.
struct BindingCapabilities final
{
    /// Maximum dynamic uniform bindings per pipeline layout; zero means unavailable.
    ludus::foundation::uint32 MaxDynamicUniformBuffers = 0;
    /// Maximum dynamic storage bindings per compute pipeline layout.
    ludus::foundation::uint32 MaxDynamicStorageBuffers = 0;
    /// Maximum sampled color texture descriptors per binding; one means scalar only.
    /// Runtime allocation remains separately negotiated.
    ludus::foundation::uint32 MaxTextureArrayElements = 0;
    /// Maximum allocated descriptors in one snapshot, including buffers/samplers
    /// and fallback-filled logical holes.
    ludus::foundation::uint32 MaxDescriptorsPerSet = 0;
    /// Dynamically uniform selection of fixed sampled texture arrays is enabled.
    bool HasUniformTextureIndexing = false;
    /// Non-uniform selection of fixed sampled texture arrays was explicitly requested
    /// and enabled. Every populated element must be declared reachable.
    /// Does not independently enable runtime-sized arrays or native descriptor mutation.
    bool HasBindlessTextureIndexing = false;
    /// Maximum group-zero entries; binding numbers must also be below this bound.
    ludus::foundation::uint32 MaxBindings = 0;
    /// Maximum uniform buffer descriptors visible to any one shader stage.
    ludus::foundation::uint32 MaxUniformBuffersPerStage = 0;
    /// Maximum sampled texture descriptors visible to any one raster stage, including array elements.
    ludus::foundation::uint32 MaxSampledTexturesPerStage = 0;
    /// Maximum sampler descriptors visible to any one raster stage.
    ludus::foundation::uint32 MaxSamplersPerStage = 0;
    /// Maximum uniform descriptors across every stage in one group-zero layout.
    ludus::foundation::uint32 MaxUniformBuffersPerSet = 0;
    /// Maximum sampler descriptors across every stage in one group-zero layout.
    ludus::foundation::uint32 MaxSamplersPerSet = 0;
    /// Fixed uniform/compute-storage descriptor arrays with constant selection.
    /// Dynamic offsets and non-constant buffer array indices are excluded.
    bool HasBufferDescriptorArrays = false;
    /// Fixed sampler descriptor arrays with constant selection.
    bool HasSamplerDescriptorArrays = false;
    /// Explicitly requested native unsized sampled color arrays with bounded
    /// per-snapshot allocation. Independent of non-uniform descriptor indexing.
    bool HasRuntimeTextureArrays = false;
    /// Logical holes in native descriptor arrays use a retained element-zero
    /// fallback. Physical descriptor budgets include every hole; no sparse-memory
    /// or native partially-bound descriptor feature is implied.
    bool HasPartiallyBoundArrays = false;
};
/// Enabled R12b raster-stage storage profile; zero/false fields mean unavailable.
/// Counts bound descriptors (including array elements) visible to one stage, independently
/// of ComputeCapabilities::MaxStorageBindings. Writes are admitted only through ordered-graph
/// declarations. WebGL 2 reports zero; other backends report only what their device enabled.
struct RasterStorageCapabilities final
{
    /// Maximum read-only storage buffer descriptors visible to the vertex stage.
    ludus::foundation::uint32 MaxVertexStorageBuffers = 0;
    /// Maximum read-only and writable storage buffer descriptors visible to the fragment stage.
    ludus::foundation::uint32 MaxFragmentStorageBuffers = 0;
    /// Fragment shaders may write StorageReadWrite buffers; vertex-stage writes are never admitted.
    bool HasFragmentStorageWrites = false;
    /// Maximum write-only storage texture descriptors visible to the fragment stage.
    ludus::foundation::uint32 MaxFragmentStorageTextures = 0;
    /// Maximum write-only storage texture descriptors visible to the compute stage.
    ludus::foundation::uint32 MaxComputeStorageTextures = 0;
};
/// Enabled R12a indirect command profile; zero/false fields mean unavailable. Present only
/// with DeviceFeatures::IndirectRendering, so WebGL 2 reports zero and keeps its authored
/// CPU/direct alternative. Every field describes engine operations validated before native
/// work; GPU-written argument values remain kernel obligations and are never read back.
struct IndirectCapabilities final
{
    /// Required byte alignment of command offsets and nonzero strides; zero when unavailable.
    ludus::foundation::usize ArgumentAlignment = 0;
    /// Maximum consecutive commands one RasterDraw issues, as ordered native single-command
    /// calls. Native multi-draw and GPU-provided draw counts are not part of this profile.
    ludus::foundation::uint32 MaxCommandsPerDraw = 0;
    /// Non-indexed DrawIndirectArguments packets (RasterDraw with Indirect and no Indices).
    bool HasNonIndexedDraws = false;
    /// GPU-written nonzero FirstIndex, BaseVertex and FirstVertex values are honored.
    bool HasDrawOffsets = false;
    /// GPU-written nonzero FirstInstance values are honored. Vulkan requires the enabled
    /// drawIndirectFirstInstance feature; WebGPU requires the indirect-first-instance feature.
    bool HasFirstInstance = false;
    /// ComputeDispatch::Indirect reads DispatchIndirectArguments on the GPU.
    bool HasIndirectDispatch = false;
};
/// How the asynchronous compute queue of a session relates to its direct queue (R15b).
/// Values are append-only.
enum class QueueTopology : ludus::foundation::uint8
{
    /// No asynchronous compute queue is enabled; ordered graphs keep the serial schedule.
    Unavailable,
    /// A second native queue of an API without queue families (Metal command queues).
    /// Resources need no ownership transfer between the two queues.
    SeparateQueue,
    /// A second queue of the direct queue's family (Vulkan). Resources need no queue
    /// family ownership transfer; semaphores still order the two queues.
    SameFamily,
    /// A queue of a different family (Vulkan). Exclusively shared resources crossing the
    /// two queues need matching release and acquire barriers.
    SeparateFamily,
};
/// One native queue of the session (R15b). Zero/false when the queue was not created.
struct QueueInfo final
{
    /// The session created this queue and may submit work to it.
    bool IsCreated = false;
    /// Vulkan queue family index; zero on backends without queue families.
    ludus::foundation::uint32 Family = 0;
    /// Queue index within Family; zero on backends without queue families.
    ludus::foundation::uint32 Index = 0;
    /// The queue accepts raster work.
    bool HasGraphics = false;
    /// The queue accepts compute dispatches.
    bool HasCompute = false;
    /// The queue accepts copy work.
    bool HasTransfer = false;
};
/// Queue domains the session created and the topology the adapter could expose (R15b).
/// The adapter fields record what the native API reports even when the session does not
/// use it, so a qualification run can name the topologies a device cannot expose.
struct QueueCapabilities final
{
    /// Relationship of AsyncCompute to Direct; Unavailable unless the session enabled
    /// DeviceFeatures::HasAsyncComputeQueue.
    QueueTopology AsyncComputeTopology = QueueTopology::Unavailable;
    /// The queue that runs raster passes, transfers, presentation and serial graphs.
    QueueInfo Direct;
    /// The queue that runs asynchronous compute passes of an asynchronous graph schedule.
    QueueInfo AsyncCompute;
    /// Vulkan: queue families the adapter reports; zero on backends without families.
    ludus::foundation::uint32 AdapterFamilyCount = 0;
    /// Vulkan: queues the adapter reports in the direct queue's family; zero elsewhere.
    /// Two or more allow a same-family asynchronous queue.
    ludus::foundation::uint32 DirectFamilyQueueCount = 0;
    /// Vulkan: the adapter reports a compute-capable family without graphics, which allows
    /// a separate-family asynchronous queue.
    bool HasComputeOnlyFamily = false;
    /// Resources are created with exclusive queue sharing (Vulkan VK_SHARING_MODE_EXCLUSIVE),
    /// so crossing separate families requires ownership transfers. False on Metal.
    bool HasExclusiveSharing = false;
};
/// Immutable effective profile snapshot while the device is ready; zero otherwise.
/// Formats are indexed by RasterFormat's underlying value, in declaration order.
/// This describes enabled engine operations, not an unbounded raw adapter catalog.
struct DeviceProfile final
{
    /// Negotiated bounded resource/draw limits.
    RasterCapabilities Raster;
    /// Public interface limits; zero if portable raster is unavailable.
    RasterInterfaceCapabilities Interface;
    /// Negotiated bounded buffer-compute limits; zero if unavailable.
    ComputeCapabilities Compute;
    /// Independently enabled descriptor arrays, dynamic offsets and optional indexing.
    BindingCapabilities Binding;
    /// Raster-stage storage buffers and storage textures (R12b); zero if unavailable.
    RasterStorageCapabilities RasterStorage;
    /// Indirect draw/dispatch arguments, offsets and command counts (R12a); zero if unavailable.
    IndirectCapabilities Indirect;
    /// Created queues and the adapter's queue topology (R15b).
    QueueCapabilities Queues;
    /// Immutable configured resource/plan/staging maxima and budgets; all zero outside Ready.
    StorageLimits Storage
    {
        .ResourcesPerKind = 0,
        .BindingDescriptors = 0,
        .DescriptorsPerSet = 0,
        .RayResourcesPerKind = 0,
        .RayInstances = 0,
        .DrawsPerFrame = 0,
        .Batches = 0,
        .DrawsPerPlan = 0,
        .Graphs = 0,
        .ResourcesPerGraph = 0,
        .PassesPerGraph = 0,
        .DependenciesPerGraph = 0,
        .TransientTextures = 0,
        .RasterPassStates = 0,
        .Submissions = 0,
        .TransferSlices = 0,
        .TransferBytes = 0,
        .HostBytes = 0,
        .ResourceBytes = 0,
    };
    /// Known format entries indexed by RasterFormat, including unsupported uses.
    ludus::foundation::StaticArray<FormatCapabilities, RASTER_FORMAT_COUNT> Formats{};
};
/// Raster admission constraints; zero fields impose no additional requirement.
/// Nonzero fields imply required portable raster for required profile admission.
struct RasterRequirements final
{
    /// Minimum allocation size in bytes that the profile must accept.
    ludus::foundation::usize MinBufferSize = 0;
    /// Minimum sampled texture width/height in pixels.
    ludus::foundation::uint32 MinTextureDimension2D = 0;
    /// Largest acceptable uniform offset alignment in bytes, not a minimum.
    ludus::foundation::usize MaxUniformOffsetAlignment = 0;
    /// Minimum uniform binding range in bytes.
    ludus::foundation::usize MinUniformRange = 0;
    /// Minimum total records per kind, including retained records.
    ludus::foundation::uint32 MinResourcesPerKind = 0;
    /// Minimum accepted draws per frame.
    ludus::foundation::uint32 MinDrawsPerFrame = 0;
    /// Minimum group-zero binding entries.
    ludus::foundation::uint32 MinBindings = 0;
    /// Minimum vertex/instance streams.
    ludus::foundation::uint32 MinVertexBuffers = 0;
    /// Minimum vertex attributes.
    ludus::foundation::uint32 MinVertexAttributes = 0;
    /// Minimum accepted vertex stride in bytes.
    ludus::foundation::uint32 MinVertexStride = 0;
    /// Minimum color attachments per pass.
    ludus::foundation::uint32 MinColorAttachments = 0;
    /// Minimum texture array layers.
    ludus::foundation::uint32 MinTextureLayers = 0;
    /// Minimum complete texture creation-upload blob size in bytes.
    ludus::foundation::usize MinTextureUploadBytes = 0;
    /// Minimum uniform descriptors visible to one stage.
    ludus::foundation::uint32 MinUniformBindings = 0;
    /// Minimum sampled texture descriptors visible to one raster stage.
    ludus::foundation::uint32 MinTextureBindings = 0;
    /// Minimum sampler descriptors visible to one raster stage.
    ludus::foundation::uint32 MinSamplerBindings = 0;
    /// Minimum total uniform descriptors across stages in one layout.
    ludus::foundation::uint32 MinUniformBindingsPerSet = 0;
    /// Minimum total sampler descriptors across stages in one layout.
    ludus::foundation::uint32 MinSamplerBindingsPerSet = 0;
};
/// Compute admission constraints; zero fields impose no additional requirement.
/// Nonzero fields imply required compute for required profile admission.
struct ComputeRequirements final
{
    /// Minimum storage binding range in bytes.
    ludus::foundation::usize MinStorageRange = 0;
    /// Largest acceptable storage offset alignment in bytes.
    ludus::foundation::usize MaxStorageOffsetAlignment = 0;
    /// Minimum supported local dimension on each axis; not one combined workgroup.
    ludus::foundation::uint32 MinWorkgroupSize[3]{};
    /// Minimum supported product of local dimensions.
    ludus::foundation::uint32 MinWorkgroupInvocations = 0;
    /// Minimum supported dispatched group count along each axis.
    ludus::foundation::uint32 MinDispatch[3]{};
    /// Minimum compute storage descriptors in one layout.
    ludus::foundation::uint32 MinStorageBindings = 0;
};
/// Required or preferred use of one known format. Uses are checked together.
struct FormatRequirement final
{
    /// Format identity; malformed values reject before any backend request.
    RasterFormat Format = RasterFormat::Rgba8Unorm;
    /// Requested implemented uses; at least one must be selected.
    TextureUses Uses;
    /// Minimum width/height in pixels for every selected sampled/attachment use.
    ludus::foundation::uint32 MinDimension2D = 0;
    /// Minimum mip count for selected uses; multisampled attachments require one.
    ludus::foundation::uint32 MinMipLevels = 1;
    /// Required attachment sample count; a power of two, 1..64. No MSAA is implied.
    ludus::foundation::uint32 SampleCount = 1;
    /// Required allocation dimension; attachments exclude D3.
    TextureDimension Dimension = TextureDimension::D2;
    /// Minimum array layer count or volume depth; zero adds no count constraint.
    ludus::foundation::uint32 MinDepthOrLayers = 0;
    /// Require implemented sampled mip/layer subrange views of this format.
    bool PartialViews = false;
    /// Require enabled single-mip/layer writable color views.
    bool AttachmentViews = false;
    /// Require enabled private depth aspect loads.
    bool DepthSampled = false;
    /// Require private stencil allocation and raster testing/writes.
    bool StencilAttachment = false;
    /// Require enabled unsigned private stencil aspect loads.
    bool StencilSampled = false;
    /// Require compressed base dimensions not divisible by block width/height; sampled BC formats only.
    bool RequiresUnalignedBlockExtents = false;
};
/// Copied bounded required/preferred profile constraints. Unused array entries are ignored.
/// Required constraints reject before Ready; preferred constraints only produce diagnostics.
struct DeviceProfileRequirements final
{
    /// Additional raster limits.
    RasterRequirements Raster;
    /// Additional compute limits.
    ComputeRequirements Compute;
    /// At most RASTER_FORMAT_COUNT unique known format requests; unused entries are ignored.
    ludus::foundation::StaticArray<FormatRequirement, RASTER_FORMAT_COUNT> Formats{};
    /// Number of valid entries in Formats; larger counts or duplicates are malformed.
    ludus::foundation::uint32 FormatCount = 0;
};
/// First unmet constraint, in raster-field order, compute-field order, then format array order.
enum class ProfileRequirement : ludus::foundation::uint8
{
    /// Every requested constraint was met, or no diagnostic is available yet.
    None,
    /// Buffer allocation size is insufficient.
    BufferSize,
    /// General sampled texture dimension is insufficient.
    TextureDimension,
    /// Uniform offsets require a larger alignment than accepted.
    UniformAlignment,
    /// Uniform binding range is insufficient.
    UniformRange,
    /// Total resource records per kind are insufficient.
    ResourceCount,
    /// Draw capacity is insufficient.
    DrawCount,
    /// Binding entry capacity is insufficient.
    BindingCount,
    /// Vertex stream capacity is insufficient.
    VertexBufferCount,
    /// Vertex attribute capacity is insufficient.
    VertexAttributeCount,
    /// Vertex stride bound is insufficient.
    VertexStride,
    /// Color attachment capacity is insufficient.
    ColorAttachmentCount,
    /// Texture layer capacity is insufficient.
    TextureLayerCount,
    /// Storage binding range is insufficient or compute is unavailable.
    StorageRange,
    /// Storage offsets require a larger alignment than accepted.
    StorageAlignment,
    /// A local workgroup axis bound is insufficient.
    WorkgroupSize,
    /// Workgroup invocation capacity is insufficient.
    WorkgroupInvocations,
    /// A dispatch axis bound is insufficient.
    DispatchCount,
    /// Sampled use is unavailable.
    Sampled,
    /// Requested original-format sampled subrange views are disabled.
    PartialViews,
    /// Writable mip/layer attachment views are unavailable.
    AttachmentViews,
    /// Private depth sampling is unavailable.
    DepthSampled,
    /// Stencil allocation/testing is unavailable.
    StencilAttachment,
    /// Private stencil sampling is unavailable.
    StencilSampled,
    /// Linear filtering is unavailable.
    Filterable,
    /// Color attachment use is unavailable.
    ColorAttachment,
    /// Attachment blending is unavailable.
    Blendable,
    /// Storage texture use is unavailable.
    Storage,
    /// General texture-copy source use is unavailable.
    CopySource,
    /// General texture-copy destination use is unavailable.
    CopyDestination,
    /// The format's requested dimensions exceed its selected-use bound.
    FormatDimension,
    /// The format's mip count is insufficient for the requested use.
    MipCount,
    /// The format's attachment sample count is unsupported.
    SampleCount,
    /// Compressed base extents must be block-aligned on the enabled profile.
    UnalignedBlockExtents,
    /// Complete texture creation-upload byte limit is insufficient.
    TextureUploadBytes,
    /// Per-stage uniform descriptor limit is insufficient.
    UniformBindings,
    /// Per-stage sampled texture descriptor limit is insufficient.
    TextureBindings,
    /// Per-stage sampler descriptor limit is insufficient.
    SamplerBindings,
    /// Compute storage descriptor limit is insufficient.
    StorageBindings,
    /// Set-wide uniform descriptor limit is insufficient.
    UniformBindingsPerSet,
    /// Set-wide sampler descriptor limit is insufficient.
    SamplerBindingsPerSet,
};
/// Bounded negotiation diagnostic; no strings or borrowed request data.
struct ProfileDiagnostic final
{
    /// First unmet constraint; None means the other fields have no diagnostic meaning.
    ProfileRequirement Requirement = ProfileRequirement::None;
    /// Format identity for format constraints; otherwise unused.
    RasterFormat Format = RasterFormat::Rgba8Unorm;
    /// Zero-based X/Y/Z axis for WorkgroupSize or DispatchCount; otherwise unused.
    ludus::foundation::uint32 Axis = 0;
    /// Requested threshold/count; use flags report 1. Sizes/alignments are bytes.
    ludus::foundation::uint64 Requested = 0;
    /// Effective bound; use flags report 0. SampleCount reports the supported count mask.
    ludus::foundation::uint64 Available = 0;
};
} // namespace ludus::graphics::rhi
