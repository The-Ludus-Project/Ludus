#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>

#include <ludus/graphics/renderer/external_input.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/render_script_staging/world_record.hpp>
#include <ludus/runtime/render_variables/schedule.hpp>
#include <ludus/runtime/world_data_publication/snapshot.hpp>

namespace ludus::graphics::renderer
{
/// A row-wise preparation joins two World collections, typically local geometry and presented poses.
inline constexpr foundation::usize WORLD_PREPARATION_READS = 2;

/// One stream in the preparation graph. Use the layout of the selected shader target.
struct WorldPreparationPort final
{
    foundation::usize Stream = 0;   ///< Snapshot index for reads. Reserve a distinct index after the inputs for output.
    foundation::uint32 Binding = 0; ///< Reflected storage slot from the compiled compute shader.
    runtime::render_script_staging::WorldRecordKey Key{}; ///< Expected record identity.
    foundation::usize Stride = 0; ///< Whole words per record expressed in bytes, excluding the publication header.
};

/// One target-owned compute subgraph. The only admitted schedule is Target / InputsChanged.
/// The kernel reads two arrays with identical ordered entity keys and writes every active row once.
/// Bindings include the four-word publication header. Leave the output header intact and guard padded lanes.
struct WorldPreparationDescription final
{
    runtime::variables::Scope Scope = runtime::variables::Scope::Target;            ///< One World activation.
    runtime::variables::Trigger When = runtime::variables::Trigger::InputsChanged;  ///< First use and version changes.
    foundation::StaticArray<WorldPreparationPort, WORLD_PREPARATION_READS> Reads{}; ///< Read-only snapshot streams.
    WorldPreparationPort Output{};  ///< Sole writer, using the generated external input layout.
    foundation::usize Capacity = 0; ///< Common maximum row count. All three arrays must fit the storage profile.
    bool IsPersistent = false;      ///< Required. Graph-local storage cannot escape to other views or captures.
    bool HasReadback = false;       ///< Declare a readback root. A separate request starts each asynchronous copy.
    rhi::RasterShaderDescription Shader{}; ///< Borrowed until Initialize returns. One-dimensional groups only.
};

/// Work since initialization, excluding snapshot staging and consumer renders.
struct WorldPreparationCounters final
{
    foundation::uint64 Dispatches = 0;          ///< Submitted compute passes. An empty collection needs none.
    foundation::uint64 Workgroups = 0;          ///< Submitted groups including the padded tail.
    foundation::uint64 InitializationBytes = 0; ///< Output storage initialized on the host, including headers.
    foundation::uint64 ReadbackBytes = 0;       ///< Bytes explicitly requested through RequestReadback.
};

/// Schedule a reusable World Data publication before admitting dependent graphs.
/// Use one owner per World activation and publisher, on the device thread between frames.
/// Destroy before the device. Copies of GetPublication survive replacement and destruction.
class WorldPreparation final
{
public:
    /// Construct an inactive producer.
    WorldPreparation() noexcept;
    /// Release preparation resources. The RHI retains submitted uses through completion.
    ~WorldPreparation() noexcept;
    /// One scheduler owns the writer.
    WorldPreparation(const WorldPreparation&) = delete;
    /// One scheduler owns the writer.
    WorldPreparation& operator=(const WorldPreparation&) = delete;

    /// Declare the producer once. Returns Ready after accepting setup, InvalidDescription for a conflicting
    /// layout, cycle, transient output or schedule, or the device error. Failure leaves an inactive owner reusable.
    [[nodiscard]] rhi::RasterStatus Initialize(rhi::DeviceHandle device,
                                               const WorldPreparationDescription& description) noexcept;
    /// Prepare the latest complete snapshot on the given offscreen surface. Call again while Pending or NotReady.
    /// A newer request first advances the frozen dispatch. Ready alone admits the requested render.
    /// InvalidDescription rejects stale snapshots, mismatched rows, layouts and input/output aliases.
    /// CapacityExceeded can mean too many retained publications. Release old captures and retry.
    /// Pending or failure never exposes unfinished writes. Pass the same snapshot throughout an exact capture.
    [[nodiscard]] rhi::RasterStatus
    Prepare(rhi::SurfaceHandle surface,
            const foundation::SharedPtr<const runtime::world_data::WorldDataSnapshot>& snapshot) noexcept;
    /// Last complete immutable result, empty before first success. Bind by its revision to each consuming graph.
    [[nodiscard]] RenderGraphExternalInput GetPublication() const noexcept;
    /// World revision represented by the last complete result, including reuse. Zero before first success.
    [[nodiscard]] foundation::uint64 GetWorldRevision() const noexcept;
    /// Copy the last publication's active records without the header. Requires HasReadback and a nonempty result.
    /// Pending transfers ticket ownership to the caller. Poll, copy and release through RHI. Failure preserves it.
    [[nodiscard]] rhi::RasterStatus RequestReadback(rhi::ReadbackTicket& outTicket) noexcept;
    /// Return aggregate work counters without requesting a host copy.
    [[nodiscard]] WorldPreparationCounters GetCounters() const noexcept;

private:
    struct State;
    foundation::core::UniquePtr<State> mState;
};
} // namespace ludus::graphics::renderer
