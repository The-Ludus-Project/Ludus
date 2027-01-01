#pragma once

#include <ludus/foundation/base/pointer.hpp>

#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/hash/sha256.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/device.h>

#include <string_view>

/// @file
/// RG3 runtime generations and atomic activation of cooked render graphs.
/// See docs/architecture/render-graph-authoring.md, "Editor interaction,
/// diagnostics and hot reload", for the staging/activation contract.
namespace ludus::graphics::renderer
{
/// Independently reported browser graph requirements. A configuration can miss several at once.
struct RenderGraphMissingCapabilities final
{
    bool IsComputeDispatchMissing = false;       ///< The graph needs compute dispatch and the device lacks it.
    bool IsWritableStorageMissing = false;       ///< The graph needs writable shader storage and the device lacks it.
    bool IsRgba16FloatAttachmentMissing = false; ///< The graph needs a renderable RGBA16F color attachment.
    bool IsCookedShaderMissing = false;     ///< At least one required stage has no artifact for the admitted backend.
    bool IsMetalFxSpatialMissing = false;   ///< The graph needs MetalFX Spatial.
    bool IsNativeRayTracingMissing = false; ///< The graph needs native ray queries or pipeline execution.
    /// Whether admission found any unsatisfied requirement.
    [[nodiscard]] bool IsUnsupported() const noexcept;
};

/// Result of decoding a `.lurgrt` runtime generation.
enum class RenderGraphPackageStatus : foundation::uint8
{
    Ready,              ///< The package decoded and owns copies of every record and artifact.
    Malformed,          ///< Truncated, trailing, out-of-range or inconsistent records.
    UnsupportedVersion, ///< Unknown magic or layout version; never guessed.
    CapacityExceeded,   ///< Counts or byte sizes exceed the runtime format bounds.
    OutOfMemory,        ///< Owned storage could not be allocated.
    InvalidState,       ///< Decode was called on a package that already holds a generation.
};
/// One Metal library a host Mac compiled offline from a cooked stage's MSL.
struct RenderGraphMetalLibrary final
{
    foundation::Sha256Digest SourceSha256;                   ///< Digest of the exact MSL text it was compiled from.
    std::string_view EntryName;                              ///< Entry function of that stage.
    foundation::BorrowedView<const foundation::uint8> Bytes; ///< Complete `.metallib` file image.
};
/// One SPIR-V stage that a device package's manifest names, by the module it was admitted with.
struct RenderGraphSpirvModule final
{
    foundation::Sha256Digest Sha256; ///< Digest of the complete little-endian SPIR-V module.
    std::string_view EntryName;      ///< Entry point of that stage.
};
/// Immutable decoded runtime generation. Decode copies the input bytes, so the
/// caller (for example an unloadable game module) may release its buffer as soon
/// as Decode returns. Borrowed plan/program views stay valid until Reset or
/// destruction. Not thread-safe; read-only queries may run on any thread once
/// no thread mutates the package. Allocates only inside Decode.
class RenderGraphPackage final
{
public:
    RenderGraphPackage() noexcept;                                     ///< Construct an empty package.
    ~RenderGraphPackage() noexcept;                                    ///< Release owned storage.
    RenderGraphPackage(const RenderGraphPackage&) = delete;            ///< Ownership is noncopyable.
    RenderGraphPackage& operator=(const RenderGraphPackage&) = delete; ///< Ownership is nonassignable.
    /// Decode and copy a little-endian runtime generation into owned storage.
    /// @param bytes Complete file image; need only be valid during the call.
    /// @return Ready on success. Any failure leaves the package empty. A package
    /// that already holds a generation returns InvalidState and is unchanged.
    [[nodiscard]] RenderGraphPackageStatus Decode(foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
    /// Decode an editor-only diagnostic ray path capture generation
    /// (content::render_graph_format::RAY_PATH_CAPTURE_PACKAGE_MAGIC). The layout and copy
    /// semantics are Decode's; GetPrograms then sets RenderGraphPrograms::HasRayPathCapture, so the
    /// programs initialize only a separate diagnostic RenderGraph. RenderGraphActivation refuses
    /// such a package. A runtime package's magic is rejected here, as this magic is by Decode.
    /// @param bytes Complete file image; need only be valid during the call.
    /// @return Ready on success; UnsupportedVersion for another magic or an unknown layout version;
    /// otherwise Decode's failures. Any failure leaves the package empty.
    [[nodiscard]] RenderGraphPackageStatus
    DecodeRayPathCapture(foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
    /// Decode a frame capture profile generation (content::render_graph_format::CAPTURE_PROFILE_PACKAGE_MAGIC),
    /// whose ray kernels carry the technique's capture shadow-query budget. The layout and copy semantics are
    /// Decode's; only a frame capture's private graph (RenderGraphCapture) should run its programs, and
    /// RenderGraphActivation refuses such a package. A runtime package's magic is rejected here.
    /// @param bytes Complete file image; need only be valid during the call.
    /// @return Ready on success; UnsupportedVersion for another magic or an unknown layout version;
    /// otherwise Decode's failures. Any failure leaves the package empty.
    [[nodiscard]] RenderGraphPackageStatus
    DecodeCaptureProfile(foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
    /// Whether a decoded generation is held.
    [[nodiscard]] bool IsLoaded() const noexcept;
    /// Whether the held generation was decoded by DecodeRayPathCapture; false when empty.
    [[nodiscard]] bool IsRayPathCapture() const noexcept;
    /// Whether the held generation was decoded by DecodeCaptureProfile; false when empty.
    [[nodiscard]] bool IsCaptureProfile() const noexcept;
    /// Borrow the numeric plan; empty when no generation is held. Valid until Reset.
    [[nodiscard]] RenderGraphPlan GetPlan() const noexcept;
    /// Inspect browser requirements using only the cooked plan, stage table and the ready RHI snapshot.
    /// @param information Ready WebGPU or WebGL 2 device information from rhi::GetDeviceInfo.
    /// @return Missing capabilities for this package. Inspect only successfully decoded runtime packages.
    [[nodiscard]] RenderGraphMissingCapabilities
    GetMissingBrowserCapabilities(const rhi::DeviceInfo& information) const noexcept;
    /// Bypass every Denoise operation exactly as a disabled Denoise node cooks: each ray pass
    /// presents its accumulated color unfiltered. For hosts that would rather show an unfiltered
    /// image than have Initialize reject the graph when IsDenoisingAvailable is false.
    /// Call before staging; graphs already initialized from this package are unaffected.
    void BypassDenoising() noexcept;
    /// Draw every Metal stage from a library compiled offline instead of compiling its MSL at run time, for a
    /// target that ships no graph shader source to its driver's compiler (Play on Device).
    /// Call before GetPrograms; graphs already initialized from this package are unaffected.
    /// @param libraries Offline libraries, matched to a stage by the SHA-256 of its MSL and its entry name. The
    /// table is read during the call; each library's Bytes are borrowed until the package is reset and every
    /// RenderGraph initialized from it has reached Ready.
    /// @return False, leaving every stage unchanged, when the package is empty, carries no Metal stage, or has a
    /// Metal stage without a nonempty matching library.
    [[nodiscard]] bool UseMetalLibraries(foundation::BorrowedView<const RenderGraphMetalLibrary> libraries) noexcept;
    /// Whether the package's SPIR-V stages are the named modules and no others, for a target whose manifest admitted
    /// each module before deployment (Play on Device). A module may serve several stages.
    /// @param modules Modules matched to a stage by SHA-256 and entry name; read only during the call.
    /// @return False when the package is empty, carries no SPIR-V stage, or a stage or module has no counterpart.
    [[nodiscard]] bool
    HasOnlySpirvModules(foundation::BorrowedView<const RenderGraphSpirvModule> modules) const noexcept;
    /// Whether this package requires externally supplied trained encoder/decoder setup.
    /// False for an empty package; no allocation or model loading occurs.
    [[nodiscard]] bool HasLightTransformer() const noexcept;
    /// Describe the cooked stages, borrowing owned artifacts and the caller's composite recipes.
    /// The composite descriptions are copied by value; their artifact storage must outlive use.
    /// A role the generation carries no stage for (for example DepthOnly in a color-only graph)
    /// stays a default description, exactly as the matching compiled header leaves it.
    /// @param compositeVertex Built-in composite vertex recipe, borrowed until GPU setup copies it.
    /// @param compositeFragment Built-in composite fragment recipe, with the same source lifetime.
    /// @param shouldPrepareAsynchronously Queue native driver preparation for these stages
    /// and the composite pair. Activation selects true; one-shot consumers may keep false.
    [[nodiscard]] RenderGraphPrograms GetPrograms(const rhi::RasterShaderDescription& compositeVertex,
                                                  const rhi::RasterShaderDescription& compositeFragment,
                                                  bool shouldPrepareAsynchronously = false) const noexcept;
    /// SHA-256 of the CPU-visible vertex/instance interface; empty when not loaded.
    [[nodiscard]] foundation::BorrowedView<const foundation::uint8> GetInterfaceIdentity() const noexcept;
    /// Immutable RG1 generation identity this runtime package was cooked from; empty when not loaded.
    [[nodiscard]] foundation::BorrowedView<const foundation::uint8> GetGenerationIdentity() const noexcept;
    /// SHA-256 of the same CPU-visible interface without per-draw uniform schemas; empty when not loaded.
    /// Equals GetInterfaceIdentity for a package without uniform values and for any package cooked before
    /// content::render_graph_format::NAMED_UNIFORM_PACKAGE_VERSION.
    [[nodiscard]] foundation::BorrowedView<const foundation::uint8> GetVertexInterfaceIdentity() const noexcept;
    /// Release the generation. Any RenderGraph initialized from it must have reached Ready first.
    void Reset() noexcept;

private:
    struct State;
    [[nodiscard]] RenderGraphPackageStatus decode(foundation::BorrowedView<const foundation::uint8> bytes,
                                                  foundation::uint32 magic) noexcept;
    foundation::core::UniquePtr<State> mState;
};

/// One authored choice for a browser app. The name and package are borrowed for admission.
struct RenderGraphBrowserConfiguration final
{
    foundation::BorrowedView<const char> Name;               ///< Nonempty authored configuration ID.
    foundation::core::UniquePtr<RenderGraphPackage> Package; ///< Owned, successfully decoded runtime package.
};
/// Device admission result. The first entry is the requested configuration and subsequent entries
/// are the author's raster fallback list, in preference order.
struct RenderGraphBrowserSelection final
{
    rhi::Backend Backend = rhi::Backend::WebGPU;         ///< The backend selected by RHI, including after Auto.
    foundation::BorrowedView<const char> RequestedName;  ///< Borrowed authored name of the first entry.
    foundation::BorrowedView<const char> EffectiveName;  ///< Borrowed selected name; empty on rejection.
    foundation::usize EffectiveIndex = NO_CONFIGURATION; ///< Index in the input list, or NO_CONFIGURATION.
    RenderGraphMissingCapabilities RequestedMissing;     ///< Reasons the requested configuration could not run.
    RenderGraphMissingCapabilities FallbacksMissing;     ///< Requirements missing across the attempted fallbacks.
    /// Sentinel for an empty effective selection.
    static constexpr foundation::usize NO_CONFIGURATION = ~foundation::usize{0};
};
/// Select a cooked configuration without allocating, preparing GPU resources or editing authored state.
/// A compatible request wins on either browser backend. WebGL 2 otherwise takes the first compatible
/// raster fallback, in the order explicitly supplied by the author. An empty fallback list disables fallback.
/// @param device Ready WebGPU or WebGL 2 device, on its owner thread.
/// @param configurations Requested configuration first, followed by explicitly preferred raster fallbacks.
/// The source graph's declaration order is independent of this list. The caller retains all packages.
/// Name storage must outlive any use of the returned names.
/// @param outSelection Written on Ready or when the browser lacks a compatible configuration.
/// @return Ready with an effective index, Unsupported with no compatible choice, or an operational error.
[[nodiscard]] rhi::RasterStatus
SelectRenderGraphBrowserConfiguration(rhi::DeviceHandle device,
                                      foundation::BorrowedView<const RenderGraphBrowserConfiguration> configurations,
                                      RenderGraphBrowserSelection& outSelection) noexcept;
/// Lifecycle of the most recently staged candidate generation.
enum class RenderGraphCandidateState : foundation::uint8
{
    None,            ///< No candidate is staged, or the last one was activated.
    Preparing,       ///< Pipelines or the candidate scene are pending; the active generation keeps drawing.
    NeedsUpdate,     ///< Pipelines are Ready; call Update with the current extraction before activation.
    Failed,          ///< Setup, coverage or device rejection; the active generation and its pixels remain.
    RestartRequired, ///< The CPU interface differs from the host's compiled interface; nothing was staged.
};
/// RG4 attachment allocation of every generation staged through one activation.
enum class RenderGraphAllocation : foundation::uint8
{
    /// Reuse transient attachments across generations through one owned RenderGraphAttachmentPool:
    /// an exact descriptor match whose last frame use has completed. Exports are never pooled.
    ExactPool,
    /// Diagnostic serial control: every generation creates and destroys all of its attachments,
    /// exactly as before RG4. Encodes the same commands as ExactPool.
    SerialControl,
};
/// Application renderer preference; uses the traversal explicitly authored in the selected package.
enum class RenderGraphPreference : foundation::uint8
{
    Automatic,   ///< Prefer an authored ray graph whose explicit native/software profile the device admits.
    ForceRaster, ///< Use the authored raster graph even on a hardware ray device.
};
/// Execution model selected for one complete authored graph.
enum class RenderGraphRenderer : foundation::uint8
{
    Raster,             ///< Raster passes; no raytracing is dispatched.
    HardwareRayTracing, ///< Native acceleration structures and hardware ray queries.
    ComputeRayTracing,  ///< GPU compute intersects World triangles without requiring native ray support.
};
/// Whether a validated plan contains a pass requiring native ray queries. No allocation or GPU work.
[[nodiscard]] bool RequiresHardwareRayTracing(const RenderGraphPlan& plan) noexcept;
/// True when any ray pass requests native stage/function-table execution, requiring RayCapabilities::RayPipelines.
/// Compute invocations with inline queries return false. Performs no allocation or device access.
[[nodiscard]] bool RequiresNativeRayPipeline(const RenderGraphPlan& plan) noexcept;
/// Whether a validated plan contains any software or native triangle ray pass. No allocation or GPU work.
[[nodiscard]] bool UsesRayTracing(const RenderGraphPlan& plan) noexcept;
/// Whether a validated plan denoises any ray pass (an authored Denoise node). No allocation or GPU work.
[[nodiscard]] bool RequiresDenoising(const RenderGraphPlan& plan) noexcept;
/// Whether this renderer build includes the optional OIDN denoiser (LUDUS_ENABLE_OIDN). Without it,
/// RenderGraph::Initialize rejects any plan for which RequiresDenoising is true with Unsupported.
[[nodiscard]] bool IsDenoisingAvailable() noexcept;
/// Select using the current logical device's enabled native ray and compute capabilities.
/// Unsupported ray/compute APIs select Raster with Ready, including browser backends.
/// ForceRaster also selects Raster; it never enables ray features or submits GPU work.
/// @param device Live RHI device; call on its owner thread between frames.
/// @param preference Automatic or ForceRaster; an unknown value is InvalidDescription.
/// @param outRenderer Written only on Ready; invalid/lost devices preserve it.
/// @return Ready after selection, or the device/capability query's operational failure.
/// This selects capability, not artifact availability; StageSelected also requires an authored ray graph.
[[nodiscard]] rhi::RasterStatus SelectRenderGraphRenderer(rhi::DeviceHandle device,
                                                          RenderGraphPreference preference,
                                                          RenderGraphRenderer& outRenderer) noexcept;
/// Copied activation status, independent of the active graph's scene reports.
struct RenderGraphActivationReport final
{
    foundation::uint64 ActiveGeneration = 0;    ///< Activation serial of the drawing generation; 0 when none.
    foundation::uint64 CandidateGeneration = 0; ///< Serial of the last staged candidate; 0 when none was staged.
    RenderGraphCandidateState Candidate = RenderGraphCandidateState::None; ///< Candidate lifecycle.
    rhi::RasterStatus LastFailure = rhi::RasterStatus::Ready;              ///< Status that failed the last candidate.
    foundation::uint64 LatestSceneRevision = 0; ///< Revision of the last accepted Update call.
    RenderGraphRenderer ActiveRenderer =
        RenderGraphRenderer::Raster; ///< Drawing model; meaningful with ActiveGeneration.
    RenderGraphRenderer CandidateRenderer =
        RenderGraphRenderer::Raster;     ///< Last staged model; meaningful with CandidateGeneration.
    RenderGraphReport CandidateReport{}; ///< Latest candidate extraction diagnostics, retained after rejection
                                         ///< independently of the active graph.
    /// Scene-level cause of the candidate's latest extraction rejection (see RenderGraph::GetLastRejection);
    /// None once the candidate accepts an extraction and when a new candidate is staged.
    RenderGraphSceneRejection CandidateRejection = RenderGraphSceneRejection::None;
    /// Step at which the last candidate failed: Setup or Resize for this object's own calls, otherwise the candidate
    /// graph's GetLastFailureStage from the failing Poll or Update. Meaningful while Candidate is Failed; None when a
    /// new candidate is staged and when the failing graph could not attribute a step.
    RenderGraphFailureStage CandidateFailureStage = RenderGraphFailureStage::None;
    /// Input and cause when the candidate's latest Update had no compatible publication for an external input
    /// (RenderGraphFailureStage::ExternalInputs); None once it accepts an extraction or a new candidate is staged.
    RenderGraphExternalInputRejection CandidateExternalInput{};
    /// True after Poll has observed the staged graph's initial preparation finish, while that graph
    /// still awaits scene data or publication. False when no candidate remains.
    bool IsCandidateSetupReady = false;
};
/// What Update does with an external input that has no publication (RenderGraphActivation::SetExternalInput).
enum class RenderGraphMissingExternalInput : foundation::uint8
{
    Reject, ///< Reject the extraction and name the input, for a host that produces every declared input.
    /// Bind RenderGraph::BindEmptyExternalInputs' placeholder, for a preview or a host without a producer. While a
    /// candidate is staged, a drawing generation whose input is empty also stays empty when it refuses the retained
    /// records, so the candidate that declares their layout still receives its scene.
    UseEmpty
};
/// Separate item tables for the drawing generation and the candidate, for a host whose generations
/// lay out RenderGraphItem::Uniforms differently (see RenderGraphActivation::AdmitNamedUniforms).
/// Both tables describe the same instances in the same order; only their per-draw values may differ.
/// Each table is borrowed for the duration of one Update call.
struct RenderGraphGenerationItems final
{
    /// Items packed for the drawing generation's uniform schemas; unused while no generation is active.
    foundation::BorrowedView<const RenderGraphItem> Active;
    /// Items packed for the candidate's uniform schemas; unused while no candidate's pipelines are Ready.
    foundation::BorrowedView<const RenderGraphItem> Candidate;
};
/// Stage a complete graph + shader + plan generation and publish it atomically
/// between frames. The active generation keeps rendering while a candidate
/// prepares; a failed or rejected candidate never replaces it, so its last
/// pixels and output revision remain. Activation happens only inside Poll, when
/// the candidate's pipelines are Ready and it has prepared the latest accepted
/// extraction. The replaced generation is Reset at that boundary: its GPU uses
/// retire through RHI completion, independently of any game-module quiescence.
/// Packages are owned here, so no plan retains pointers into caller memory.
/// All calls use the RHI owner thread between frames, except the active graph's
/// own Encode contract. The device and composite artifact storage outlive this object.
class RenderGraphActivation final
{
public:
    RenderGraphActivation() noexcept;                                        ///< Construct without GPU work.
    ~RenderGraphActivation() noexcept;                                       ///< Reset every generation.
    RenderGraphActivation(const RenderGraphActivation&) = delete;            ///< Ownership is noncopyable.
    RenderGraphActivation& operator=(const RenderGraphActivation&) = delete; ///< Ownership is nonassignable.
    /// Bind the device, the host's compiled CPU interface identity and composite recipes.
    /// @param device Owned device; must outlive this object and every staged generation.
    /// @param interfaceIdentity IDENTITY_BYTES digest from the host's generated header; copied.
    /// @param compositeVertex Installed renderer_composite vertex recipe; its artifact storage outlives this object.
    /// @param compositeFragment Installed renderer_composite fragment recipe; same lifetime as compositeVertex.
    /// @param allocation ExactPool (default) shares one attachment pool across generations;
    /// SerialControl is the non-pooled diagnostic control.
    /// @return InvalidState when already initialized; InvalidDescription for a wrong identity width
    /// or an unknown allocation; the pool's device admission status when it cannot be bound.
    [[nodiscard]] rhi::RasterStatus
    Initialize(rhi::DeviceHandle device,
               foundation::BorrowedView<const foundation::uint8> interfaceIdentity,
               const rhi::RasterShaderDescription& compositeVertex,
               const rhi::RasterShaderDescription& compositeFragment,
               RenderGraphAllocation allocation = RenderGraphAllocation::ExactPool) noexcept;
    /// Also admit generations whose per-draw uniform schemas differ from the host's, for a host that fills
    /// RenderGraphItem::Uniforms by field name from each generation's names sidecar rather than from compiled
    /// UNIFORM_VALUE_* offsets. Stage then accepts a package whose interface identity differs when its
    /// RenderGraphPackage::GetVertexInterfaceIdentity equals vertexIdentity; any other difference still requires a
    /// restart. RenderGraph::Update still rejects items without exactly UniformValueCount values, so such a host
    /// packs each generation's items separately through the RenderGraphGenerationItems overload of Update.
    /// @param vertexIdentity IDENTITY_BYTES VERTEX_INTERFACE_IDENTITY digest from the host's generated header; copied.
    /// @return InvalidState before Initialize; InvalidDescription for a wrong identity width; otherwise Ready.
    [[nodiscard]] rhi::RasterStatus
    AdmitNamedUniforms(foundation::BorrowedView<const foundation::uint8> vertexIdentity) noexcept;
    /// Take ownership of a decoded package and begin preparing it as the candidate.
    /// Native shader/driver pipeline work is queued; owner-thread calls never wait
    /// for it. Queue admission/allocation may fail, preserving the active graph.
    /// An earlier unactivated candidate is discarded. A CPU interface mismatch (see AdmitNamedUniforms)
    /// returns Unsupported with RestartRequired; setup failure returns its status
    /// with Failed. Neither changes the active generation. Pending/Ready is accepted.
    /// A diagnostic ray path capture package (RenderGraphPackage::IsRayPathCapture) or a frame capture profile
    /// (RenderGraphPackage::IsCaptureProfile) returns InvalidDescription without staging: it never becomes a
    /// drawing generation.
    /// @param package Owned cooked candidate; ownership is consumed by this call, including on failure.
    /// @param modelOrNull Optional trained model setup, required by Light Transformer packages;
    /// assets are consumed/copied during this call, encoder artifact storage survives Poll.
    [[nodiscard]] rhi::RasterStatus Stage(foundation::core::UniquePtr<RenderGraphPackage> package,
                                          const LightTransformerModelDescription* modelOrNull = nullptr) noexcept;
    /// Stage a candidate at its own drawable reference size, leaving the active graph and the reference for
    /// subsequent Stage calls unchanged. A later Resize applies to both graphs. Ownership and status follow Stage.
    /// @param package Cooked candidate consumed even on failure.
    /// @param referenceWidth Candidate reference width in physical pixels, positive for relative resources.
    /// @param referenceHeight Candidate reference height in physical pixels, positive for relative resources.
    /// @param modelOrNull Optional model setup with the same lifetime as for Stage.
    [[nodiscard]] rhi::RasterStatus StageAtSize(foundation::core::UniquePtr<RenderGraphPackage> package,
                                                foundation::uint32 referenceWidth,
                                                foundation::uint32 referenceHeight,
                                                const LightTransformerModelDescription* modelOrNull = nullptr) noexcept;
    /// Select and stage an authored renderer, taking ownership of both packages.
    /// @param rasterPackage Loaded raster-only graph; mandatory on every device.
    /// @param rayPackageOrNull Optional loaded graph containing software or native triangle ray passes.
    /// @param preference Automatic stages a software-only ray package through ordinary compute. Native
    /// packages require enabled native traversal and compute. ForceRaster always stages rasterPackage.
    /// @return Stage's result for the selected package. Invalid packages/preferences or device
    /// query failures preserve both active and candidate generations. An unsupported ray API
    /// selects raster before preparing shaders or acceleration structures. Unselected packages
    /// are released. Shader, scene or allocation failures are reported through normal activation;
    /// they never change the authored traversal strategy. Re-stage fresh packages to change the preference.
    [[nodiscard]] rhi::RasterStatus
    StageSelected(foundation::core::UniquePtr<RenderGraphPackage> rasterPackage,
                  foundation::core::UniquePtr<RenderGraphPackage> rayPackageOrNull,
                  RenderGraphPreference preference = RenderGraphPreference::Automatic) noexcept;
    /// Select a browser configuration with SelectRenderGraphBrowserConfiguration and stage the effective package.
    /// @param inoutConfigurations Authored request and ordered fallbacks; only the effective package is consumed.
    /// @param outSelection Device admission result, including the effective index even if preparation fails.
    /// @return The admission or staging result. A valid unsupported request supersedes any earlier candidate.
    /// The active drawable generation survives both admission and preparation failure.
    [[nodiscard]] rhi::RasterStatus
    StageBrowserConfiguration(foundation::BorrowedView<RenderGraphBrowserConfiguration> inoutConfigurations,
                              RenderGraphBrowserSelection& outSelection) noexcept;
    /// Set this activation's drawable reference size, including before Stage. Relative packages
    /// require a positive reference before staging; fixed packages ignore it. For an active or
    /// staged graph, follows RenderGraph::Resize's consumer, Update and publication contract.
    /// A minimized (zero) request returns NotReady and preserves the prior reference/output.
    /// No shader artifacts or pipeline contexts are recreated. Independent activations keep
    /// independent references. Failure preserves the active drawable generation.
    [[nodiscard]] rhi::RasterStatus Resize(foundation::uint32 referenceWidth,
                                           foundation::uint32 referenceHeight) noexcept;
    /// Advance the active graph and the candidate; activate a complete candidate.
    /// Returns the active graph's Poll status, or the candidate's while no generation is active.
    /// Export consumers of the active generation must have completed before a Poll that may activate.
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    /// Apply RenderGraph::SetInputRetention to the drawing and candidate graphs and every later generation.
    /// Requires Initialize; a retention without both callbacks removes it. Owner thread only.
    void SetInputRetention(const RenderGraphInputRetention& retention) noexcept;
    /// Select the recording path (RenderGraph::SetExecution) of the drawing generation and of every later
    /// generation when it activates, so a host compares the serial OrderedGraph control with the
    /// MergedOrderedGraph candidate on one live World across resize and reload. The request is retained when
    /// the drawing generation rejects it; a generation whose plan is outside the ordered profile records
    /// Direct, which its RenderGraph::GetExecutionReport names. Call between frames. Owner thread only.
    /// @param execution Recording path of the drawing and later generations.
    /// @return The drawing generation's SetExecution status, or Ready when none is active; InvalidState before
    /// Initialize; InvalidDescription for an unknown mode, which leaves the request unchanged.
    [[nodiscard]] rhi::RasterStatus SetExecution(RenderGraphExecution execution) noexcept;
    /// The recording path last requested through SetExecution; Direct before the first request.
    [[nodiscard]] RenderGraphExecution GetExecution() const noexcept;
    /// Publish one named external input to the drawing and later generations. The activation shares ownership of the
    /// publication and binds it, by name and record layout, before each Update that follows; a generation that does
    /// not declare the name ignores it. Publications of one name with different layouts are kept side by side, so a
    /// host can supply a candidate's new layout while the drawing generation keeps its own.
    /// @param name Qualified resource name, such as "Main/edges", with or without a terminator; copied.
    /// @param publication Published records; Ready or still validating.
    /// @param expectedRevision Nonzero revision the caller's extraction was built with.
    /// @return Ready when retained. InvalidState before Initialize; InvalidDescription for an invalid name, an empty
    /// owner or another revision. InvalidHandle for another device. CapacityExceeded when every retained publication
    /// is still declared by a live generation. Failure keeps the previous publication.
    [[nodiscard]] rhi::RasterStatus SetExternalInput(foundation::BorrowedView<const char> name,
                                                     const RenderGraphExternalInput& publication,
                                                     foundation::uint64 expectedRevision) noexcept;
    /// Drop every publication this activation retains. Accepted frames keep the records they were prepared with; the
    /// generations then treat their inputs as missing.
    void ClearExternalInputs() noexcept;
    /// Choose what a missing external input does from the next Update on; Reject before the first call.
    void SetMissingExternalInput(RenderGraphMissingExternalInput policy) noexcept;
    /// Forward one extraction to the active graph and to a candidate whose pipelines are Ready.
    /// outReport describes the active graph (or the candidate when none is active). A candidate that
    /// rejects an extraction the active generation accepts becomes Failed. Inputs need only survive the call
    /// unless SetInputRetention retains them.
    /// @param meshes Borrowed static geometry table, copied during a full extraction.
    /// @param items Borrowed instances, transforms, material bindings and per-draw values.
    /// @param cameras Complete generation-local camera table; consumed before return.
    /// @param sceneRevision Nonzero identity for the requested drawable scene/view publication.
    /// @param policy Whether unsupported coverage rejects or receives diagnostic color.
    /// @param outReport Latest candidate diagnostics, independent of the retained drawable output.
    /// Preflight rejection preserves it; coverage/preparation results replace it.
    /// @param sceneInputsOrNull Optional borrowed material/light/environment inputs for a full extraction.
    /// @param contentRevision Optional nonzero identity for all non-camera inputs. Reusing it promises
    /// unchanged geometry, transforms, materials, lights, uniforms and coverage policy; only cameras
    /// and sceneRevision may change. This reuses scene/acceleration buffers and resets camera history.
    /// Zero always prepares a complete extraction. Resize and new generations also prepare in full.
    [[nodiscard]] rhi::RasterStatus Update(foundation::BorrowedView<const RenderGraphMesh> meshes,
                                           foundation::BorrowedView<const RenderGraphItem> items,
                                           foundation::BorrowedView<const ViewDescription> cameras,
                                           foundation::uint64 sceneRevision,
                                           RenderGraphCoveragePolicy policy,
                                           RenderGraphReport& outReport,
                                           const SceneShaderInputs* sceneInputsOrNull = nullptr,
                                           foundation::uint64 contentRevision = 0) noexcept;
    /// Forward one extraction whose per-draw values are packed separately for each generation.
    /// Behaves as the single-table Update, except that the drawing generation receives items.Active and the
    /// candidate receives items.Candidate. A candidate that rejects its table while the drawing generation
    /// accepts its own becomes Failed.
    /// @return InvalidDescription, before either graph is updated, when the two tables differ in size or
    /// order of SourceId; otherwise as the single-table Update.
    [[nodiscard]] rhi::RasterStatus Update(foundation::BorrowedView<const RenderGraphMesh> meshes,
                                           const RenderGraphGenerationItems& items,
                                           foundation::BorrowedView<const ViewDescription> cameras,
                                           foundation::uint64 sceneRevision,
                                           RenderGraphCoveragePolicy policy,
                                           RenderGraphReport& outReport,
                                           const SceneShaderInputs* sceneInputsOrNull = nullptr,
                                           foundation::uint64 contentRevision = 0) noexcept;
    /// Borrow the drawing generation's graph for Render/Encode/exports; null when none is active.
    /// The pointer changes when ActiveGeneration changes; never retain it across Poll.
    [[nodiscard]] RenderGraph* GetActiveOrNull() noexcept;
    /// How much of a World feature the prepared candidate generation draws, so a caller can pack the candidate items
    /// of RenderGraphGenerationItems for it. See RenderGraph::GetWorldFeatureSupport.
    /// @param feature The feature.
    /// @return NotRendered without a candidate whose setup is ready.
    [[nodiscard]] WorldFeatureSupport GetCandidateWorldFeatureSupport(WorldFeature feature) const noexcept;
    /// Copy the activation status.
    [[nodiscard]] RenderGraphActivationReport GetReport() const noexcept;
    /// Copy the owned pool's counters; SerialControl and an uninitialized activation report zeros.
    [[nodiscard]] RenderGraphPoolReport GetPoolReport() const noexcept;
    /// Copy the owned program cache's counters. Every generation staged through this activation shares the
    /// cache, so an active and a candidate generation with equal composite stages share one bilinear upscale
    /// dependency set and native pipeline. An uninitialized activation reports zeros.
    [[nodiscard]] RenderGraphProgramCacheReport GetProgramCacheReport() const noexcept;
    /// Destroy idle pooled attachments between frames, for example under memory pressure.
    /// Attachments of the active and candidate generations are unaffected.
    void TrimPool() noexcept;
    /// Release every generation; no open frame or outstanding export consumer is permitted.
    void Reset() noexcept;

private:
    struct State;
    foundation::core::UniquePtr<State> mState;
};
} // namespace ludus::graphics::renderer
