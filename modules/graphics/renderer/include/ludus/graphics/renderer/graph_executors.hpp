#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/hash/sha256.hpp>

#include <ludus/content/render_graph_format/cpu_artifact.h>
#include <ludus/content/render_graph_format/plan.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/ray.h>

namespace ludus::graphics::renderer
{
/// One local host plus the independent owners allowed by R14.
inline constexpr foundation::usize MAX_GRAPH_EXECUTORS = 1 + rhi::MAX_DEVICE_OWNERS;

/// One row per logical pass, including exports and fused operations. Mirrors graph.MAX_PASSES.
inline constexpr foundation::usize MAX_GRAPH_OPERATIONS = 256;

/// Requirements shared by the entire configuration or added by one reachable pass.
struct GraphRequirements final
{
    bool CanRunOnCpu = false;             ///< Passed host feature and layout checks for this host profile.
    foundation::uint32 TargetMask = 0;    ///< Allowed GPU profiles, bit positions from ShaderTarget.
    bool IsFloat64Required = false;       ///< Require native binary64 on the executing device.
    bool IsInlineQueryRequired = false;   ///< Require native inline ray queries.
    bool IsRayPipelineRequired = false;   ///< Require native ray stages.
    foundation::uint32 TextureExtent = 0; ///< Largest resolved texture axis, in texels.
    foundation::uint64 StorageBytes = 0;  ///< Largest single storage binding, in bytes.
    foundation::uint32 Bindings = 0;      ///< Largest binding layout, in entries.
    bool IsDeferredRequired = false;      ///< Require the clustered deferred targets, storage and formats.
    bool IsHdrTargetRequired = false;     ///< Require rendering to RGBA16Float.
    bool IsDenoisingRequired = false;     ///< Require the optional GPU denoiser in this build.
    foundation::uint32 SampleCount = 1;   ///< Samples per texel of the color target.
};

/// Execution unit for capability selection. A raster pair always travels together.
enum class GraphOperation : foundation::uint8
{
    Raster,         ///< Vertex and fragment stages with fixed function state.
    Compute,        ///< Linked scene compute kernel.
    RayPipeline,    ///< Native ray stages.
    MetalFxSpatial, ///< Device-specific spatial upscale.
    BuiltIn,        ///< Engine operation, with implementation support in GraphRequirements.
    Present,        ///< Requires the borrowed presentation surface.
};

/// X, Y and Z counts for a compute launch.
using GraphDispatchDimensions =
    foundation::StaticArray<foundation::uint32, content::render_graph_format::CPU_GROUP_RANGE_DIMENSIONS>;

/// Limits from the stages compiled for one GPU target.
struct GraphShaderLayout final
{
    foundation::uint32 BindingSpan = 0;     ///< One past the highest occupied group-zero slot.
    foundation::uint32 StorageBindings = 0; ///< Largest per-kernel storage buffer descriptor count.
    bool HasRayScene = false;               ///< The compiled kernel binds an acceleration structure.
};

/// One selected pass in the same order as the portable plan. Artifact flags are
/// set only after matching all required stages to the trusted generation.
struct GraphPassRequirements final
{
    GraphRequirements Requirements{};                   ///< Additional restrictions for this pass.
    GraphOperation Operation = GraphOperation::BuiltIn; ///< Whole operation to execute.
    bool HasCpuArtifact = false;                        ///< All host stages admitted for this exact plan and ABI.
    foundation::uint32 ArtifactMask = 0;                ///< Complete GPU stage sets indexed by ShaderTarget.
    GraphDispatchDimensions GroupSize{1, 1, 1};         ///< Local compute dimensions, one along unused axes.
    GraphDispatchDimensions LaunchSize{1, 1, 1};        ///< Resolved image launch dimensions in threads.
    foundation::uint32 WorkItems = 0;                   ///< Nonzero for a buffer launch instead of an image.
    /// Per-target reflection in ShaderTarget order, independent of the CPU interface.
    foundation::StaticArray<GraphShaderLayout, content::render_graph_format::SHADER_TARGET_COUNT> Layouts{};
};

/// Frozen eligibility inputs for a selected configuration. Keep the pass table alive through admission.
struct GraphExecutorPlan final
{
    foundation::Sha256Digest Identity{}; ///< Nonzero digest of requirements, sources, settings and admitted artifacts.
    GraphRequirements Configuration{};   ///< Hard restrictions applied independently to every candidate.
    foundation::BorrowedView<const GraphPassRequirements> Passes{nullptr, 0}; ///< Live operations only.
};

/// Allowed devices only. No discovery, device creation or implicit host fallback.
/// The caller keeps the borrowed owners and surface alive and revalidates before use.
struct GraphExecutorRequest final
{
    bool IsCpuAllowed = false; ///< Include the host profile used to cook the plan as the first executor.
    bool HasCpuFloat64 = true; ///< Host profile enables native binary64.
    foundation::BorrowedView<const rhi::DeviceHandle> Devices{nullptr, 0}; ///< Unique sessions, in caller order.
    rhi::SurfaceHandle Presentation{};                                     ///< Optional surface on one allowed device.
};

/// Enabled session data, copied on the RHI owner thread. The opaque device
/// identity is also its generation and is never reused after restart.
struct GraphExecutor final
{
    bool IsCpu = false;                                ///< Host executor, with no RHI session.
    bool HasMetalFxSpatial = false;                    ///< Native spatial reconstruction is enabled.
    bool HasPresentation = false;                      ///< This session owns the selected live surface.
    rhi::DeviceHandle Device{};                        ///< Borrowed generation, empty for CPU.
    rhi::AdapterIdentity Adapter{};                    ///< Physical identity when reported, independent of the session.
    rhi::AdapterKind Kind = rhi::AdapterKind::Unknown; ///< Software and virtual adapters are not physical evidence.
    rhi::Backend Backend = rhi::Backend::Vulkan;       ///< Actual API for a GPU session, ignored for CPU.
    rhi::DeviceFeatures Enabled{}; ///< Enabled features only. For CPU only HasShaderFloat64 is used.
    rhi::DeviceProfile Profile{};  ///< Enabled GPU limits, including storage budgets.
    rhi::RayCapabilities Rays{};   ///< Enabled GPU ray operations.
};

/// Relationship between two executors, independent of the number of RHI owners.
enum class GraphAdapterRelation : foundation::uint8
{
    Unknown,  ///< Missing or incomparable identities, or no evidence of physical devices.
    Same,     ///< Same backend and adapter bytes, even with different drivers.
    Distinct, ///< Different known physical adapters within one backend.
};

/// Compare reported identities without querying devices or counting owners as GPUs.
[[nodiscard]] GraphAdapterRelation CompareGraphAdapters(const GraphExecutor& first,
                                                        const GraphExecutor& second) noexcept;

/// First reason a pass cannot run on one candidate.
enum class GraphExclusion : foundation::uint8
{
    None,          ///< Candidate satisfies the selected plan.
    Configuration, ///< Excluded by configuration-wide restrictions.
    Operation,     ///< Missing pass implementation or target profile.
    Float64,       ///< Missing native binary64.
    InlineQueries, ///< Missing hardware query capability.
    RayPipeline,   ///< Missing native ray stages.
    Limit,         ///< Workgroup, texture, storage or binding limit exceeded.
    Artifact,      ///< Missing one or more admitted stages for this target.
    Presentation,  ///< Candidate does not own the surface.
};

/// Per-executor decisions in request order.
using GraphCandidateRow = foundation::StaticArray<GraphExclusion, MAX_GRAPH_EXECUTORS>;

/// Bounded result. Only entries below ExecutorCount and PassCount are populated.
struct GraphEligibility final
{
    foundation::Sha256Digest Identity{};                                          ///< Plan identity for revalidation.
    rhi::SurfaceHandle Presentation{};                                            ///< Borrowed presentation generation.
    foundation::usize ExecutorCount = 0;                                          ///< Length of Executors and each row.
    foundation::usize PassCount = 0;                                              ///< Number of decision rows.
    foundation::StaticArray<GraphExecutor, MAX_GRAPH_EXECUTORS> Executors{};      ///< Frozen profiles.
    foundation::StaticArray<GraphOperation, MAX_GRAPH_OPERATIONS> Operations{};   ///< Selected operation per pass.
    foundation::StaticArray<GraphCandidateRow, MAX_GRAPH_OPERATIONS> Decisions{}; ///< Indexed by pass then executor.
};

/// Outcome of whole-configuration eligibility analysis.
enum class GraphEligibilityStatus : foundation::uint8
{
    Ready,          ///< Every pass has at least one candidate. Placement and transfer admission remain separate.
    InvalidRequest, ///< Empty, duplicate or over-capacity input, or invalid plan.
    StaleOwner,     ///< A device or surface is unavailable or outside the allowed set.
    NoCandidate,    ///< Inspect the returned rows for every exclusion.
};

/// Snapshot the allowed owners and check every live pass without submitting work.
/// Call between frames on the RHI owner thread. Ready and NoCandidate replace
/// outEligibility, other failures preserve it. Does not retain input views.
[[nodiscard]] GraphEligibilityStatus DescribeGraphExecutors(const GraphExecutorPlan& plan,
                                                            const GraphExecutorRequest& request,
                                                            GraphEligibility& outEligibility) noexcept;

/// On the owner thread, check the plan digest and each borrowed generation before reuse.
/// False requires fresh admission. This never recreates a lost owner.
[[nodiscard]] bool IsGraphInventoryCurrent(const GraphEligibility& eligibility,
                                           const foundation::Sha256Digest& identity) noexcept;
} // namespace ludus::graphics::renderer
