#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/threading/jobs.hpp>

#include <ludus/content/render_graph_format/cpu_artifact.h>

#include <ludus/graphics/render_graph_cpu/kernel.hpp>
#include <ludus/graphics/render_graph_cpu/resource_store.hpp>
#include <ludus/graphics/render_graph_cpu/status.hpp>
#include <ludus/graphics/render_graph_cpu/texture.hpp>

namespace ludus::graphics::render_graph_cpu
{
/// @brief Resource, versions and range bound to one kernel parameter.
///
/// Bindings follow the kernel's parameter order. A read-only or constant parameter names ReadVersion. A read/write
/// parameter names the WriteVersion it produces, and either the ReadVersion whose contents it starts from or
/// CPU_NO_VERSION for zeroed contents. A sampler parameter uses only Sampler.
struct CpuPassBinding final
{
    CpuResource Resource = {};                        ///< Bound resource; default for a sampler.
    foundation::uint32 ReadVersion = CPU_NO_VERSION;  ///< Contents visible when the pass starts.
    foundation::uint32 WriteVersion = CPU_NO_VERSION; ///< Version that the pass produces.
    foundation::usize ByteOffset = 0;   ///< Buffer range start, a multiple of CPU_BINDING_ALIGNMENT; zero for textures.
    foundation::usize ByteExtent = 0;   ///< Buffer range size; zero selects the rest of the buffer.
    CpuSamplerDescription Sampler = {}; ///< State of a sampler parameter.
};

/// @brief One compute dispatch in an ordered plan.
struct CpuPass final
{
    const CpuKernel* KernelOrNull = nullptr; ///< Prepared kernel; required, and borrowed until Execute returns.
    /// Versions, half-open group range, binding count and expected layout digest.
    content::render_graph_format::CpuDispatchRecord Dispatch = {};
    // Omittable in designated initialization, which -Wmissing-designated-field-initializers checks.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const CpuPassBinding> Bindings = {}; ///< One binding per kernel parameter.
};

/// @brief Cooperative cancellation polled between group ranges.
struct CpuCancellation final
{
    /// Return true to stop. Every worker may call it at the same time.
    bool (*IsRequestedOrNull)(void* contextOrNull) noexcept = nullptr;
    void* ContextOrNull = nullptr; ///< Borrowed until Execute returns.
};

/// @brief Inputs of one plan execution. Every view and pointer is borrowed until Execute returns.
struct CpuPlan final
{
    // Omittable in designated initialization, which -Wmissing-designated-field-initializers checks.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const CpuPass> Passes = {}; ///< Passes in execution order.
    // Omittable in designated initialization, which -Wmissing-designated-field-initializers checks.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const CpuResourceVersion> Exports = {}; ///< Versions of this plan that the caller keeps;
                                                                     ///< each entry is one caller lease on success.
    /// Workers for independent group ranges. Null runs the deterministic reference schedule on the calling thread.
    foundation::threading::JobSystem* JobSystemOrNull = nullptr;
    CpuCancellation Cancellation = {}; ///< Optional cancellation request.
};

/// @brief Largest accepted CpuExecutorLimits::MaxPasses.
inline constexpr foundation::uint32 MAX_CPU_PASSES = 4096;
/// @brief Default pass capacity of a plan.
inline constexpr foundation::uint32 DEFAULT_CPU_PASS_CAPACITY = 256;
/// @brief Default workgroup limit of one dispatch, 2^26.
inline constexpr foundation::uint64 DEFAULT_CPU_GROUP_LIMIT = 67108864;
/// @brief Default workgroups in one range: enough work to hide the cost of claiming it.
inline constexpr foundation::uint32 DEFAULT_CPU_GROUPS_PER_RANGE = 16;

/// @brief Fixed limits of one executor.
struct CpuExecutorLimits final
{
    foundation::uint32 MaxPasses = DEFAULT_CPU_PASS_CAPACITY;      ///< Passes in one plan, 1 to MAX_CPU_PASSES.
    foundation::uint64 MaxGroupsPerPass = DEFAULT_CPU_GROUP_LIMIT; ///< Workgroups in one dispatch.
    /// Most groups in one range. Cancellation and failure latency are bounded by one range per worker.
    foundation::uint32 GroupsPerRange = DEFAULT_CPU_GROUPS_PER_RANGE;
};

/// @brief Binding or pass index that names nothing.
inline constexpr foundation::uint32 CPU_NO_INDEX = static_cast<foundation::uint32>(-1);

/// @brief Diagnostics of one Execute call, also written on failure.
/// After a failure or cancellation the counters depend on which other ranges had started.
struct CpuExecutionReport final
{
    foundation::uint32 CompletedPassCount = 0;       ///< Passes whose outputs became available to later passes.
    foundation::uint32 FailedPass = CPU_NO_INDEX;    ///< Pass that failed validation or execution.
    foundation::uint32 FailedBinding = CPU_NO_INDEX; ///< Rejected binding of FailedPass, when one is known.
    /// Lowest range that recorded an access or operation failure. It does not depend on the worker count.
    content::render_graph_format::CpuGroupRange FailedGroups = {};
    foundation::uint64 CompletedGroupCount = 0;       ///< Workgroups that returned, over all passes.
    foundation::uint64 RangeCount = 0;                ///< Group ranges that returned, over all passes.
    foundation::uint64 AccessFailureCount = 0;        ///< Checked accesses outside a buffer or fixed array.
    foundation::uint64 UnsupportedOperationCount = 0; ///< Texture calls without a CPU definition.
    /// Texel loads and stores outside a texture. They return zero or are discarded, as on a GPU, and do not fail.
    foundation::uint64 OutsideTexelCount = 0;
    foundation::uint32 MaxJobCount = 0; ///< Most concurrent jobs submitted for one pass.
};

/// @brief Executes ordered compute passes over CpuResourceStore versions without an RHI device.
///
/// The whole plan is validated before any kernel runs. Passes run in order: every group range of a pass returns
/// before the next pass starts, so a reader sees complete producer output. Within a pass, group ranges run in any
/// order on the job system. Shaders whose groups write disjoint elements therefore produce the same bytes for every
/// worker count; order-dependent atomic results vary as they do on a GPU.
///
/// On any failure the plan publishes nothing: versions it wrote are removed, their numbers become available again,
/// and versions leased by the caller keep their contents. A new version takes over the storage of the version it
/// starts from only when no other use or caller lease of that version remains.
class CpuGraphExecutor final
{
public:
    /// @brief Construct an executor without allocating.
    CpuGraphExecutor() noexcept = default;
    /// @brief Executors own a reusable job graph and cannot be copied.
    CpuGraphExecutor(const CpuGraphExecutor&) = delete;
    /// @brief Executors cannot be copied.
    CpuGraphExecutor& operator=(const CpuGraphExecutor&) = delete;
    /// @brief Executors cannot move.
    CpuGraphExecutor(CpuGraphExecutor&&) = delete;
    /// @brief Executors cannot move.
    CpuGraphExecutor& operator=(CpuGraphExecutor&&) = delete;
    /// @brief Release the job graph.
    ~CpuGraphExecutor() noexcept = default;

    /// @brief Allocate the reusable job graph.
    /// @param limits Plan and dispatch limits.
    /// @return Success, InvalidArgument, AlreadyInitialized or OutOfMemory.
    [[nodiscard]] CpuGraphStatus Initialize(const CpuExecutorLimits& limits = {}) noexcept;

    /// @brief Validate and run a plan, then publish its exports.
    /// @param inoutStore Initialized store that owns every bound version. No other thread may use it meanwhile.
    /// @param plan Passes, exports and optional workers. The job system must be idle; the calling thread helps it.
    /// @param outReport Diagnostics, replaced on every call.
    /// @return Success, or the first failure. JobSystemUnavailable also covers a call from inside a job.
    [[nodiscard]] CpuGraphStatus
    Execute(CpuResourceStore& inoutStore, const CpuPlan& plan, CpuExecutionReport& outReport) noexcept;

private:
    [[nodiscard]] CpuGraphStatus executePass(CpuResourceStore& inoutStore,
                                             const CpuPlan& plan,
                                             const CpuPass& pass,
                                             CpuExecutionReport& inoutReport) noexcept;

    foundation::threading::JobGraph mJobGraph;
    CpuExecutorLimits mLimits;
    bool mIsInitialized = false;
};
} // namespace ludus::graphics::render_graph_cpu
