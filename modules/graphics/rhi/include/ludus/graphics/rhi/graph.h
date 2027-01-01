#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/lifetime.h>

namespace ludus::graphics::rhi
{
namespace internal
{
/// Private access to ordered graph identities.
struct GraphAccess;
} // namespace internal
/// Full-attachment initialization at a raster pass boundary.
enum class RasterLoad : ludus::foundation::uint8
{
    /// Initialize the complete attachment with the specified clear value.
    Clear,
    /// Preserve defined contents; undefined contents are an error.
    Load,
    /// Previous contents are undefined; partial draws do not initialize the image.
    Discard,
};
/// Attachment validity after a raster pass.
enum class RasterStore : ludus::foundation::uint8
{
    /// Preserve initialized contents for later passes or executions.
    Store,
    /// Contents become undefined even when the pass cleared them.
    Discard,
};
/// Semantic whole-color-image use, translated privately to backend synchronization.
enum class RasterTextureUse : ludus::foundation::uint8
{
    /// Newly allocated storage has no prior use or defined contents.
    Undefined,
    /// Read in the vertex shader.
    SampledVertex,
    /// Read in the fragment shader.
    SampledFragment,
    /// Read in either raster shader stage.
    SampledBoth,
    /// Unfiltered reads in a compute shader; ordered graphs track producer dependencies.
    SampledCompute,
    /// Read/write as a color attachment.
    ColorAttachment,
    /// Written through a Storage view by a fragment shader. Execution-internal: ordered
    /// graphs finish in the imported final use, so registry snapshots never report it.
    StorageFragment,
    /// Written through a Storage view by a compute shader; execution-internal like StorageFragment.
    StorageCompute,
};
/// Top-left physical-pixel rectangle with half-open edges; zero area clips every draw.
struct RasterRectangle final
{
    /// Left edge in physical pixels.
    ludus::foundation::uint32 X = 0;
    /// Top edge in physical pixels.
    ludus::foundation::uint32 Y = 0;
    /// Horizontal pixel count.
    ludus::foundation::uint32 Width = 0;
    /// Vertical pixel count.
    ludus::foundation::uint32 Height = 0;
    /// Compares position and size.
    [[nodiscard]] constexpr bool operator==(const RasterRectangle&) const noexcept = default;
};
/// One selected color attachment, with independent initialization and optional MSAA resolve.
struct RasterColorAttachment final
{
    /// Ready attachment view of exactly one mip/layer; retained through execution/completion.
    TextureViewHandle View{};
    /// Optional single-sample attachment view of matching extent/format. Source must be four-sample.
    /// Resolve initializes the destination even when source Store is Discard, provided source is defined.
    TextureViewHandle Resolve{};
    /// Full selected-subresource initialization, independent of viewport/scissor.
    RasterLoad Load = RasterLoad::Clear;
    /// Validity of the selected source subresource after the pass.
    RasterStore Store = RasterStore::Store;
    /// Linear clear RGBA, finite in [0,1].
    ludus::foundation::float32 Clear[4]{0, 0, 0, 1};
};
/// One raster pass: explicit color views or the legacy color/private-depth pair.
/// With empty Colors, null Color selects the single-sample acquired surface.
/// Explicit offscreen views select one mip/layer per attachment and optional color resolves.
struct RasterPassDescription final
{
    /// Owned attachment texture, or null for the acquired surface.
    TextureHandle Color{};
    /// Full-color initialization contract.
    RasterLoad ColorLoad = RasterLoad::Clear;
    /// Whether initialized color survives the pass.
    RasterStore ColorStore = RasterStore::Store;
    /// Linear clear RGBA values, each finite and in [0,1].
    ludus::foundation::float32 Clear[4]{0, 0, 0, 1};
    /// Full-depth initialization using ClearDepth; independent of viewport/scissor.
    RasterLoad DepthLoad = RasterLoad::Clear;
    /// Whether initialized depth survives for a later pass on this attachment.
    RasterStore DepthStore = RasterStore::Discard;
    /// Reject depth-writing pipelines; Load is required for read-only depth.
    bool DepthReadOnly = false;
    /// Finite canonical clear depth in [0,1]; zero pairs with reverse-Z comparisons.
    ludus::foundation::float32 ClearDepth = 1;
    /// Explicit viewport when UseViewport is true; must fit the actual attachment.
    RasterRectangle Viewport{};
    /// Explicit scissor when UseScissor is true; intersected with attachment bounds.
    RasterRectangle Scissor{};
    /// False selects the complete actual attachment, including after resize.
    bool UseViewport = false;
    /// False clips only against attachment bounds. An enabled empty scissor is a no-op.
    bool UseScissor = false;
    /// Borrowed offscreen color entries, consumed by BeginRasterPass or copied by AddGraphPass.
    /// Non-null when ColorCount is positive; zero count uses Color.
    /// Nonempty requires null Color. Depth/stencil belongs to the first view's selected
    /// mip/layer. All sources have matching extents/sample counts; allocations must
    /// be distinct (including resolves) under conservative whole-allocation hazards.
    const RasterColorAttachment* Colors = nullptr;
    /// Number of borrowed Colors entries; zero selects the legacy Color attachment.
    ludus::foundation::usize ColorCount = 0;
    /// Private stencil initialization; ignored for a depth-only allocation.
    RasterLoad StencilLoad = RasterLoad::Clear;
    /// Stencil validity after the pass; independent of color and depth.
    RasterStore StencilStore = RasterStore::Discard;
    /// Read-only stencil requires Load and rejects nonzero pipeline stencil writes.
    bool StencilReadOnly = false;
    /// Eight-bit clear stencil value.
    ludus::foundation::uint32 ClearStencil = 0;
};
/// Snapshot from the single RHI registry; describes accepted same-queue work,
/// including pending GPU uses, rather than presentation or CPU frame numbers.
struct RasterTextureState final
{
    /// Non-wrapping mutation revision; compare when importing into a graph.
    ludus::foundation::uint64 Revision = 0;
    /// Most recent accepted use; null means no submitted frame use.
    SubmissionToken Dependency{};
    /// Last semantic color use, including sampled bindings of direct draws.
    RasterTextureUse Use = RasterTextureUse::Undefined;
    /// Clear/upload followed by Store establishes full valid color contents.
    bool ColorDefined = false;
    /// Clear followed by Store establishes full valid private depth contents.
    bool DepthDefined = false;
    /// Every private stencil subresource is initialized and stored.
    bool StencilDefined = false;
};
/// Query an owned texture on the owner thread; failure preserves output.
[[nodiscard]] RasterStatus GetTextureState(DeviceHandle, TextureHandle, RasterTextureState&) noexcept;
/// Switch passes inside an open frame. Offscreen-only frames require owned texture attachments.
/// Validates load/feedback/state before
/// native calls; ends the previous pass and starts this one. Direct draws must
/// match its attachment format. Rejected calls preserve the current pass.
[[nodiscard]] RasterStatus BeginRasterPass(DeviceHandle, const RasterPassDescription&) noexcept;
/// Opaque graph identity, retaining copied packets and resource leases. Owner-thread
/// only; copies do not transfer ownership. Execute consumes it once encoding begins.
struct OrderedGraph final
{
private:
    ludus::foundation::uint64 Owner = 0;
    ludus::foundation::uint64 Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Grants the private compiler access to the graph incarnation.
    friend struct internal::GraphAccess;
};
/// Resource version scoped to one graph incarnation; zero-initialized is invalid.
struct GraphVersion final
{
private:
    ludus::foundation::uint64 Owner = 0;
    ludus::foundation::uint64 Generation = 0;
    ludus::foundation::uint32 Graph = 0;
    ludus::foundation::uint32 Resource = 0;
    ludus::foundation::uint32 Version = 0;
    /// Grants the private compiler access to resource/version provenance.
    friend struct internal::GraphAccess;
};
/// Actual use of a declared buffer range or complete color texture.
/// Values are append-only; existing enumerators keep their underlying values.
enum class GraphAccessMode : ludus::foundation::uint8
{
    /// Vertex stream read; range must cover the packet's slice.
    Vertex,
    /// Index read; range must cover every indexed byte.
    Index,
    /// Reflected uniform range read.
    Uniform,
    /// Reflected texture binding read, including inactive extra bindings.
    Sampled,
    /// Attachment write to a new version; Clear or Discard.
    ColorWrite,
    /// Attachment Load of the preceding version and write of a new version.
    ColorReadWrite,
    /// Read-only storage range in compute, vertex or fragment shaders.
    StorageRead,
    /// Read/write storage range in a compute or fragment shader, writing the next in-place version.
    StorageReadWrite,
    /// Indirect argument range read by a raster draw (every command of the packet) or by an
    /// indirect compute dispatch (R12a); requires a StorageIndirect buffer.
    Indirect,
    /// Shader writes to a complete Storage texture in a fragment or compute pass.
    /// A read/write storage binding can load texels from the same texture in compute.
    /// Texels the shader does not write keep the preceding version, so the use reads that
    /// defined version and writes the next one in place, like StorageReadWrite. Offset and
    /// Size are zero; the texture cannot also be an attachment or sampled in the same pass.
    StorageTextureWrite,
    /// R16a/R17a: compute-stage ray-query read of an imported native acceleration structure
    /// (ImportGraphRayScene). Every RayScene binding of a compute dispatch needs exactly this use
    /// of the bound scene, with zero Offset and Size and Compute visibility. Scenes are immutable,
    /// so the use always reads version zero and concurrent readers need no mutual ordering.
    AccelerationStructureRead,
    /// R16a: native build of an imported acceleration structure, reported only as the Source of the
    /// external ReadAfterWrite dependency before a scene's first graph read. Builds are RHI-owned
    /// asynchronous operations (CreateRayScene) in this immutable profile, so authored passes
    /// cannot declare this use; AddGraphPass rejects it.
    AccelerationStructureBuild,
};
/// One declared use; whole textures, whole acceleration structures and conservative whole-buffer hazards.
struct GraphUse final
{
    /// Read version, or newly reserved output version for attachment/storage writes.
    GraphVersion Resource{};
    /// Required resource role and access.
    GraphAccessMode Access = GraphAccessMode::Sampled;
    /// Buffer start in bytes; zero for textures and acceleration structures.
    ludus::foundation::usize Offset = 0;
    /// Nonzero buffer length; zero for textures and acceleration structures.
    ludus::foundation::usize Size = 0;
    /// Required stages for uniform/sample/storage/acceleration-structure uses. Compute passes require Compute.
    /// Raster storage reads accept Vertex, Fragment or Both; raster storage writes require Fragment.
    /// Vertex/index/indirect and attachment uses ignore it.
    RasterVisibility Visibility = RasterVisibility::Both;
};
/// Queue domain of an authored pass (R15b). Values are append-only.
enum class GraphQueue : ludus::foundation::uint8
{
    /// The direct queue: raster passes, transfers, presentation and every pass of a serial schedule.
    Direct,
    /// The session's asynchronous compute queue. Only ordinary compute dispatches may select it;
    /// it is honored only by GraphQueueSchedule::Asynchronous.
    AsyncCompute,
};
/// Queue schedule of one compiled graph (R15b). Values are append-only.
enum class GraphQueueSchedule : ludus::foundation::uint8
{
    /// Serial single-queue control: every live pass runs on the direct queue in authored order,
    /// whatever its authored GraphQueue. The same pass list compiles under both schedules.
    Serial,
    /// Passes run on their authored queue. Each cross-queue dependency is ordered by a native
    /// wait of the dependent queue on a signal of the other queue after the earlier pass. The
    /// asynchronous queue first waits for the direct queue's work submitted before the graph, and
    /// the direct queue joins the asynchronous queue's completion at the end of the graph, so the
    /// frame's SubmissionToken completes only after both queues. Requires
    /// DeviceFeatures::HasAsyncComputeQueue.
    Asynchronous,
};
/// Copied authored pass; no callbacks, lambdas or borrowed data survive AddGraphPass.
struct GraphPassDescription final
{
    /// Stable diagnostic name, 1..63 bytes; copied, not retained.
    const char* Name = nullptr;
    /// Optional source path, at most 127 bytes; copied for reports.
    const char* Source = nullptr;
    /// One-based source line, or zero when unavailable.
    ludus::foundation::uint32 Line = 0;
    /// Actual attachment/load/store state. Surface passes are present roots.
    RasterPassDescription Attachment;
    /// Complete use declarations; at most sixteen, unique physical resources.
    const GraphUse* Uses = nullptr;
    /// Number of Uses; pointer may be null only when zero.
    ludus::foundation::usize UseCount = 0;
    /// Complete immutable draws, copied/retained and preflighted before execution.
    const RasterDraw* Draws = nullptr;
    /// Number of Draws; graph total at most 256.
    ludus::foundation::usize DrawCount = 0;
    /// Observable work which must survive culling.
    bool SideEffect = false;
    /// Optional single compute dispatch. Non-null forbids raster attachments/draws;
    /// copied and retained before return. Null selects the existing raster pass.
    const ComputeDispatch* Dispatch = nullptr;
    /// Queue under GraphQueueSchedule::Asynchronous (R15b). AsyncCompute requires a Dispatch
    /// whose pipeline is not a native compute adapter; AddGraphPass rejects it otherwise with
    /// InvalidDescription. A serial schedule runs the pass on the direct queue.
    GraphQueue Queue = GraphQueue::Direct;
};
/// Resource roots observable after this execution.
enum class GraphRoot : ludus::foundation::uint8
{
    /// An external consumer will use this version.
    Export,
    /// Future-frame history write, even if unused by this frame.
    History,
    /// Readback consumer; scheduling/copy-out remains the R2 service's job.
    Readback,
};
/// Semantic dependency reason, independent of backend synchronization enums.
enum class GraphHazard : ludus::foundation::uint8
{
    /// Earlier writer must make data visible to this reader.
    ReadAfterWrite,
    /// Earlier reader must finish before this in-place overwrite.
    WriteAfterRead,
    /// Ordered in-place writes, even when contents are discarded.
    WriteAfterWrite,
};
/// Sentinel for an external pass or an unavailable pass/resource index; never an authored index.
inline constexpr ludus::foundation::uint32 GRAPH_EXTERNAL_INDEX = ~ludus::foundation::uint32{0};
/// Full diagnostic for one authored pass. Copied values own their bounded text.
struct GraphPassDiagnostic final
{
    /// Copied authored pass name, zero-terminated.
    char Name[64]{};
    /// Copied source path, zero-terminated; empty when not supplied.
    char Source[128]{};
    /// Authored source line, zero when not supplied.
    ludus::foundation::uint32 Line = 0;
    /// True when root analysis removed this pass.
    bool Culled = false;
    /// First pass in its raster group; GRAPH_EXTERNAL_INDEX for culled/compute passes.
    ludus::foundation::uint32 RasterGroup = GRAPH_EXTERNAL_INDEX;
    /// Queue the compiled schedule runs this pass on (R15b); Direct for culled passes and for
    /// every pass of a serial schedule.
    GraphQueue Queue = GraphQueue::Direct;
};
/// Full diagnostic for one logical graph resource.
struct GraphResourceDiagnostic final
{
    /// First live authored use, or GRAPH_EXTERNAL_INDEX when unused.
    ludus::foundation::uint32 FirstUse = GRAPH_EXTERNAL_INDEX;
    /// Last live authored use, or GRAPH_EXTERNAL_INDEX when unused.
    ludus::foundation::uint32 LastUse = GRAPH_EXTERNAL_INDEX;
    /// Queue of the first live use (R15b): the queue that first owns the resource in this graph.
    /// Direct when unused and under a serial schedule.
    GraphQueue FirstQueue = GraphQueue::Direct;
    /// Queue of the last live use (R15b). The completion join returns every resource to the
    /// direct queue's ordering after the graph.
    GraphQueue LastQueue = GraphQueue::Direct;
    /// Consecutive live uses in authored order that run on different queues (R15b). Each one
    /// is a queue handoff that a cross-queue wait orders.
    ludus::foundation::uint32 QueueHandoffs = 0;
};
/// One bounded report entry; pass indices are zero-based authored positions.
struct GraphDependency final
{
    /// Producer/reader pass, or GRAPH_EXTERNAL_INDEX for an external import.
    ludus::foundation::uint32 Before = GRAPH_EXTERNAL_INDEX;
    /// Dependent pass, or GRAPH_EXTERNAL_INDEX for the final external use.
    ludus::foundation::uint32 After = GRAPH_EXTERNAL_INDEX;
    /// Zero-based logical resource index.
    ludus::foundation::uint32 Resource = 0;
    /// RAW, WAR or WAW reason.
    GraphHazard Hazard = GraphHazard::ReadAfterWrite;
    /// Earlier semantic access.
    GraphAccessMode Source = GraphAccessMode::Sampled;
    /// Later semantic access.
    GraphAccessMode Destination = GraphAccessMode::Sampled;
};
/// One cross-queue dependency of an asynchronous schedule and the native wait that orders it (R15b).
/// A dependency on an import (GRAPH_EXTERNAL_INDEX Before) is ordered after the direct queue's work
/// submitted before the graph; a final external use (GRAPH_EXTERNAL_INDEX After) is ordered by the
/// completion join. A native wait orders every earlier pass of the signaling queue, so one encoded
/// wait can satisfy several dependencies.
struct GraphQueueWait final
{
    /// Index of the dependency behind this wait, in GetGraphDependency order.
    ludus::foundation::uint32 Dependency = 0;
    /// Pass after which SignalQueue signals; GRAPH_EXTERNAL_INDEX for the direct queue's work
    /// submitted before the graph.
    ludus::foundation::uint32 Signal = GRAPH_EXTERNAL_INDEX;
    /// Pass before which WaitQueue waits; GRAPH_EXTERNAL_INDEX for the completion join after the graph.
    ludus::foundation::uint32 Wait = GRAPH_EXTERNAL_INDEX;
    /// Queue that runs the earlier access and signals.
    GraphQueue SignalQueue = GraphQueue::Direct;
    /// Queue that runs the dependent access and waits.
    GraphQueue WaitQueue = GraphQueue::Direct;
    /// True when this entry's wait is encoded. False when an earlier encoded wait of WaitQueue on
    /// the same or a later signal of SignalQueue already orders the dependency.
    bool IsEncoded = false;
};
/// Owner-thread investigation controls; all schedules preserve authored draw order.
struct GraphCompileOptions final
{
    /// Keep every legal authored pass when false; initialization is still validated.
    bool CullPasses = true;
    /// Opt into conservative consecutive raster-pass merging. Equal attachment,
    /// read scopes and rectangles, Load/Store preservation between passes, and no
    /// side effects are required. An offscreen group may discard depth at its end.
    /// Compute and incompatible passes always retain their boundaries.
    bool MergeRasterPasses = false;
    /// Queue schedule (R15b). Serial is the single-queue control. Asynchronous requires the
    /// device's DeviceFeatures::HasAsyncComputeQueue; compilation otherwise returns Unsupported
    /// and preserves setup. Asynchronous with nonzero RecordingWorkers also returns Unsupported:
    /// worker recording is qualified on one queue only.
    GraphQueueSchedule Schedule = GraphQueueSchedule::Serial;
    /// Metal investigation schedule. Zero selects direct serial encoding. One or two
    /// workers record consecutive draws in each eligible physical raster pass on
    /// the same queue. Other backends return Unsupported for nonzero counts, and so
    /// does Metal on Apple's paravirtual device once a raster group qualifies.
    /// Larger counts return InvalidDescription. The owner joins before submission.
    ludus::foundation::uint32 RecordingWorkers = 0;
    /// Minimum draws per worker. Smaller groups and compute stay serial. Must
    /// be positive when worker recording is requested.
    ludus::foundation::uint32 MinimumDrawsPerWorker = 1;
};
/// Deterministic fixed-size summary copied without allocation. Totals cover the full plan.
/// Diagnostic arrays contain only prefixes, bounded by ReportedPasses/Resources/Dependencies.
/// Use the indexed diagnostic queries for larger plans; never index arrays by total counts.
struct GraphReport final
{
    /// Total authored passes admitted under the configured R6 limit.
    ludus::foundation::uint32 PassCount = 0;
    /// Total logical resources in import/transient creation order, including unused imports.
    ludus::foundation::uint32 ResourceCount = 0;
    /// Passes retained by roots, or all passes in reference mode.
    ludus::foundation::uint32 LivePasses = 0;
    /// Planned raster encoder/pass starts, excluding the facade's acquisition clear.
    ludus::foundation::uint32 RasterPasses = 0;
    /// Live compute dispatches; each retains a separate compute scope.
    ludus::foundation::uint32 ComputePasses = 0;
    /// Raster boundaries removed by the explicit merge option.
    ludus::foundation::uint32 MergedPasses = 0;
    /// Live direct and indirect draw packets; zero-instance indirect work still counts.
    ludus::foundation::uint32 DrawCount = 0;
    /// Owned graph control/payload bytes, including allocated slack; excludes shared table pages and compiler scratch.
    ludus::foundation::usize PlanStorageBytes = 0;
    /// Sum of imported buffer sizes, including unused imports; logical bytes, not driver allocation.
    ludus::foundation::uint64 BufferBytes = 0;
    /// Imported initialized mip texel bytes and private 32-bit depth bytes for attachments.
    /// Includes unused imports; excludes driver padding, staging, surface and pool slack.
    ludus::foundation::uint64 TextureBytes = 0;
    /// Total semantic dependencies, including entries beyond the copied prefix.
    ludus::foundation::uint32 DependencyCount = 0;
    /// Failing pass, or GRAPH_EXTERNAL_INDEX when not applicable.
    ludus::foundation::uint32 ErrorPass = GRAPH_EXTERNAL_INDEX;
    /// Failing resource, or GRAPH_EXTERNAL_INDEX when not applicable.
    ludus::foundation::uint32 ErrorResource = GRAPH_EXTERNAL_INDEX;
    /// Conservative whole-buffer tracking is always used in this initial profile.
    bool WholeBufferHazards = true;
    /// Compiled queue schedule (R15b).
    GraphQueueSchedule Schedule = GraphQueueSchedule::Serial;
    /// Live passes the schedule runs on the asynchronous compute queue (R15b).
    ludus::foundation::uint32 AsyncComputePasses = 0;
    /// Cross-queue dependencies, each reported by GetGraphQueueWait (R15b).
    ludus::foundation::uint32 QueueWaitCount = 0;
    /// Native cross-queue waits encoded per execution (R15b), including the asynchronous queue's
    /// wait for the direct queue's earlier work and the completion join.
    ludus::foundation::uint32 EncodedQueueWaits = 0;
    /// The direct queue joins the asynchronous queue at the end of the graph (R15b); true whenever
    /// AsyncComputePasses is nonzero. The frame's SubmissionToken then covers both queues.
    bool HasCompletionJoin = false;
    /// Adjacent live passes on the direct queue that switch between compute and raster work (R15b).
    /// Some drivers serialize at such a switch; compare the count of both schedules.
    ludus::foundation::uint32 DirectQueueKindSwitches = 0;
    /// Number of initialized entries in Names/Sources/Lines/Culled/RasterGroup, at most 32.
    ludus::foundation::uint32 ReportedPasses = 0;
    /// Number of initialized FirstUse/LastUse entries, at most 16.
    ludus::foundation::uint32 ReportedResources = 0;
    /// Number of initialized copied Dependencies entries, at most 512.
    ludus::foundation::uint32 ReportedDependencies = 0;
    /// True when any diagnostic prefix omits full-plan entries; indexed queries remain complete.
    bool DiagnosticsTruncated = false;
    /// Authored pass diagnostic names.
    char Names[32][64]{};
    /// Copied setup source locations.
    char Sources[32][128]{};
    /// Copied setup line numbers.
    ludus::foundation::uint32 Lines[32]{};
    /// True for passes removed by root analysis.
    bool Culled[32]{};
    /// Authored index of the first pass in this raster group; GRAPH_EXTERNAL_INDEX for culled/compute passes.
    ludus::foundation::uint32 RasterGroup[32]{};
    /// First live use for each resource, or GRAPH_EXTERNAL_INDEX if unused.
    ludus::foundation::uint32 FirstUse[16]{};
    /// Last live use for each resource, or GRAPH_EXTERNAL_INDEX if unused.
    ludus::foundation::uint32 LastUse[16]{};
    /// Semantic dependencies in stable pass/resource/hazard order.
    GraphDependency Dependencies[512]{};
};
/// Copy an authored pass diagnostic after a compile attempt; owner-thread only, no allocation.
/// NotReady before a compile attempt; InvalidDescription for an out-of-range authored index.
/// Admission failure and all rejected queries preserve output.
[[nodiscard]] RasterStatus
GetGraphPassDiagnostic(DeviceHandle, OrderedGraph, ludus::foundation::uint32, GraphPassDiagnostic&) noexcept;
/// Copy a resource lifetime diagnostic after a compile attempt; failures preserve output.
/// Resource indices refer to import order; owner-thread only, no allocation.
[[nodiscard]] RasterStatus
GetGraphResourceDiagnostic(DeviceHandle, OrderedGraph, ludus::foundation::uint32, GraphResourceDiagnostic&) noexcept;
/// Copy one full-plan dependency after a compile attempt; failures preserve output.
/// Index follows deterministic dependency order; owner-thread only, no allocation.
[[nodiscard]] RasterStatus
GetGraphDependency(DeviceHandle, OrderedGraph, ludus::foundation::uint32, GraphDependency&) noexcept;
/// Copy one cross-queue dependency after a compile attempt (R15b); failures preserve output.
/// Entries follow dependency order; owner-thread only, no allocation.
/// @param device Owner of the graph.
/// @param graph Graph whose report is copied.
/// @param index Zero-based entry below GraphReport::QueueWaitCount.
/// @param outWait Receives the entry on Ready.
/// @return Ready; NotReady before a compile attempt; InvalidDescription for an out-of-range index.
[[nodiscard]] RasterStatus GetGraphQueueWait(DeviceHandle device,
                                             OrderedGraph graph,
                                             ludus::foundation::uint32 index,
                                             GraphQueueWait& outWait) noexcept;
/// Reserve a graph under StorageLimits::Graphs; null output required, failure preserves it.
[[nodiscard]] RasterStatus CreateOrderedGraph(DeviceHandle, OrderedGraph&) noexcept;
/// Import current buffer contents and freeze their accepted revision, retaining the
/// physical record. Output version starts at zero. No duplicate physical imports;
/// resource count is bounded by StorageLimits::ResourcesPerGraph. Compute writes invalidate earlier frozen plans.
[[nodiscard]] RasterStatus ImportGraphBuffer(DeviceHandle, OrderedGraph, BufferHandle, GraphVersion&) noexcept;
/// Import a persistent texture using an exact registry snapshot. Stale snapshots
/// reject; final use must be a sampled stage or ColorAttachment. Same-queue pending
/// dependencies need no host wait. Pool textures cannot be imported by another graph.
[[nodiscard]] RasterStatus ImportGraphTexture(DeviceHandle,
                                              OrderedGraph,
                                              TextureHandle,
                                              const RasterTextureState&,
                                              RasterTextureUse finalUse,
                                              GraphVersion&) noexcept;
/// Import a native ray scene (TLAS, retained BLAS versions and opacity table) for compute-stage
/// ray queries declared with GraphAccessMode::AccelerationStructureRead (R16a/R17a).
/// The scene's build must already be Ready: its native completion and the backend's build-to-query
/// barrier precede every later submission, and compilation reports that ordering as an external
/// AccelerationStructureBuild-to-AccelerationStructureRead dependency at the first reader.
/// The import retains the exact scene incarnation and, through it, every BLAS incarnation, after
/// their public handles are destroyed. Execution keeps them until the frame's GPU completion; discard
/// or a failed setup releases them. Scenes are immutable: NextGraphVersion and AddGraphRoot reject
/// the returned version. Owner thread, between frames; counts toward StorageLimits::ResourcesPerGraph.
/// @param device Ready owner of the graph and scene.
/// @param graph Uncompiled graph in setup.
/// @param scene Ready scene from CreateRayScene; a duplicate import of the same scene is rejected.
/// @param outVersion Null version; receives version zero on success and is preserved on every failure.
/// @return Ready on import; Unsupported without the negotiated static-triangle inline-query profile;
/// NotReady while the scene build is Pending (the graph is unchanged and the import may be retried);
/// the scene's own failure status for a failed build; InvalidHandle for a stale or foreign scene;
/// InvalidDescription for a duplicate; InvalidState for a compiled graph or non-null output;
/// CapacityExceeded when the graph's resource limit is reached.
[[nodiscard]] RasterStatus
ImportGraphRayScene(DeviceHandle device, OrderedGraph graph, RaySceneHandle scene, GraphVersion& outVersion) noexcept;
/// Acquire a matching complete attachment object under StorageLimits::TransientTextures.
/// Reuse requires no other leases and actual GPU completion. Contents begin undefined.
/// Returned texture is borrowed from the graph/pool: Destroy rejects it; create views
/// and binding sets normally and destroy those owners to permit later pooling. A stale
/// borrowed texture cannot be used once its graph is discarded/consumed. No heap aliasing.
/// Allocation occurs during setup, before compilation or frame execution; Pending owns
/// both outputs and can be polled using GetStatus on the texture before setup continues.
[[nodiscard]] RasterStatus
CreateGraphTexture(DeviceHandle, OrderedGraph, const TextureDescription&, GraphVersion&, TextureHandle&) noexcept;
/// Reserve the next attachment, storage-buffer or Storage-texture version without new physical storage.
/// May reserve before its producer is added; compilation verifies authored ordering.
[[nodiscard]] RasterStatus NextGraphVersion(DeviceHandle, OrderedGraph, GraphVersion, GraphVersion&) noexcept;
/// Copy one ordered pass and retain its validated packets. Failure changes no graph
/// state. Uses/declarations are verified by CompileOrderedGraph before any GPU work.
[[nodiscard]] RasterStatus AddGraphPass(DeviceHandle, OrderedGraph, const GraphPassDescription&) noexcept;
/// Mark a version as externally observable. Transient pool resources cannot escape;
/// History/Export require persistent textures or buffers. Compilation rejects undefined roots.
[[nodiscard]] RasterStatus AddGraphRoot(DeviceHandle, OrderedGraph, GraphVersion, GraphRoot) noexcept;
/// Validate versions, actual packet uses, initialization, capacities and roots, then
/// report dependencies/lifetimes. Reference mode keeps all otherwise legal passes.
/// Failure preserves setup for repair/discard and writes its diagnostic report. Success
/// freezes setup; no execution occurs. Whole resources remain physically distinct.
[[nodiscard]] RasterStatus
CompileOrderedGraph(DeviceHandle, OrderedGraph, GraphReport&, bool reference = false) noexcept;
/// Compile with explicit culling, merging and recording controls, retaining the same validation,
/// failure, freeze and ownership contract as the compatibility overload above.
/// Reports logical passes/dependencies separately from planned raster groups.
/// Invalid or unsupported schedule requests preserve the output report. Eligible
/// worker groups reserve host storage and start reusable workers before freezing.
/// Resource failure leaves the graph available for serial retry or discard.
[[nodiscard]] RasterStatus
CompileOrderedGraph(DeviceHandle, OrderedGraph, GraphReport&, const GraphCompileOptions&) noexcept;
/// Preflight frozen imports/packets and backend pass objects, acquire a frame, encode
/// authored live order and submit once. Preflight/target skip preserves graph/token for
/// retry; once encoding begins graph is consumed even on failure. Partial backend work
/// faults the session. Success publishes GPU completion and commits the existing ledger.
[[nodiscard]] RasterStatus ExecuteOrderedGraph(DeviceHandle, SurfaceHandle, OrderedGraph&, SubmissionToken&) noexcept;
/// Encode a compiled graph into the device's acquired frame without submitting it.
/// The graph must have been built between frames; imports and packets are revalidated.
/// Consumes the graph once encoding starts, retaining all GPU uses in the current
/// frame ledger. The caller must EndFrame even after a partial failure and retain
/// outputs through its actual submission completion. Owner thread only; no waiting.
/// @param device Owned device with an acquired frame on surface.
/// @param surface Surface of that frame.
/// @param inoutGraph Compiled graph; cleared after accepted encoding, preserved on preflight rejection.
[[nodiscard]] RasterStatus
EncodeOrderedGraph(DeviceHandle device, SurfaceHandle surface, OrderedGraph& inoutGraph) noexcept;
/// Drop all graph packet/resource leases without GPU work; clears handle on success.
/// Invalid handle or open frame preserves it. Pool reuse still waits for completion.
[[nodiscard]] RasterStatus DiscardOrderedGraph(DeviceHandle, OrderedGraph&) noexcept;
} // namespace ludus::graphics::rhi
