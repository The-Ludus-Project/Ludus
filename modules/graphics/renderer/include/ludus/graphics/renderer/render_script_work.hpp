#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/raster.h>

/// GPU side of project render-script writes and optional branches (RS4). The host stages and
/// validates values (Ludus::RenderScriptStaging); these owners turn a committed batch into ordered
/// graph passes on the same device and submission as its consumers, so no CPU round trip separates
/// them. See "Resource access and ownership" in docs/architecture/render-graph-authoring.md.
namespace ludus::graphics::renderer
{
/// Maximum staged segments applied to one destination buffer in one render.
inline constexpr foundation::usize RENDER_SCRIPT_MAX_SEGMENTS = 32;
/// Maximum staged payload bytes applied to one destination buffer in one render.
inline constexpr foundation::usize RENDER_SCRIPT_MAX_UPLOAD_BYTES = foundation::usize{64} * 1024;
/// Float32 elements one workgroup of the first sum level reads.
inline constexpr foundation::uint32 RENDER_SCRIPT_SUM_ELEMENTS_PER_GROUP = 1024;
/// Maximum first-level workgroups; the second level reduces them in one workgroup.
inline constexpr foundation::uint32 RENDER_SCRIPT_SUM_MAX_GROUPS = 65535;

/// One staged byte range of a destination buffer. Offset and size are multiples of four bytes.
struct RenderScriptSegment final
{
    foundation::usize Offset = 0;                            ///< Destination byte offset.
    foundation::BorrowedView<const foundation::uint8> Bytes; ///< Little-endian words, copied by Prepare.
};

/// Prepared pipelines of the installed renderer_script_writes and renderer_script_sum recipes.
/// One owner per device, on the device owner thread, between frames. Uploads and sums borrow it.
class RenderScriptPrograms final
{
public:
    RenderScriptPrograms() noexcept;                                       ///< Construct without a device.
    ~RenderScriptPrograms() noexcept;                                      ///< Destroy public owners.
    RenderScriptPrograms(const RenderScriptPrograms&) = delete;            ///< Unique pipelines.
    RenderScriptPrograms& operator=(const RenderScriptPrograms&) = delete; ///< Unique pipelines.
    /// Create both pipelines. Artifact storage must stay alive until Poll returns Ready.
    /// @param device Ready compute-capable device; outlives this owner.
    /// @param writes Cooked renderer_script_writes Compute artifact.
    /// @param sum Cooked renderer_script_sum Compute artifact.
    /// @return Ready or Pending; InvalidDescription when a reflected binding does not match its
    /// recipe; Unsupported without compute. Failure leaves the owner empty.
    [[nodiscard]] rhi::RasterStatus Initialize(rhi::DeviceHandle device,
                                               const rhi::RasterShaderDescription& writes,
                                               const rhi::RasterShaderDescription& sum) noexcept;
    /// Advance asynchronous pipeline preparation without waiting. NotReady when empty.
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    /// Release public owners. Encoded work keeps its leases until completion.
    void Reset() noexcept;

private:
    friend class RenderScriptUpload;
    friend class RenderScriptSum;
    /// One compiled kernel and the layout its binding sets use.
    struct Program final
    {
        rhi::RasterShaderHandle Shader{};      ///< Compute shader from the recipe.
        rhi::BindingLayoutHandle Layout{};     ///< Reflected binding layout.
        rhi::ComputePipelineHandle Pipeline{}; ///< Pipeline over Shader and Layout.
    };
    [[nodiscard]] rhi::RasterStatus pollProgram(Program& inoutProgram) noexcept;
    void destroyProgram(Program& inoutProgram) noexcept;
    rhi::DeviceHandle mDevice{};
    Program mWrites{};
    Program mSum{};
    rhi::RasterStatus mStatus = rhi::RasterStatus::NotReady;
};

/// Staged writes of one render into one persistent buffer. Prepare between frames, then Append
/// the pass before the buffer's first consumer. A render without writes needs no upload at all.
class RenderScriptUpload final
{
public:
    RenderScriptUpload() noexcept;                                     ///< Construct empty.
    ~RenderScriptUpload() noexcept;                                    ///< Destroy public owners.
    RenderScriptUpload(const RenderScriptUpload&) = delete;            ///< Unique staging storage.
    RenderScriptUpload& operator=(const RenderScriptUpload&) = delete; ///< Unique staging storage.
    /// Copy segments into a new read-only staging buffer and bind it with the destination.
    /// Replaces any earlier preparation; graphs that already appended it keep their leases.
    /// @param programs Ready programs on the destination's device; outlives this upload.
    /// @param destination Ready Storage buffer that the graph imports. Never destroyed here.
    /// @param destinationBytes Bound byte range of destination, a positive multiple of four.
    /// @param segments 1..RENDER_SCRIPT_MAX_SEGMENTS disjoint ranges inside destinationBytes,
    /// totalling at most RENDER_SCRIPT_MAX_UPLOAD_BYTES. Borrowed only during the call.
    /// @return Ready or Pending; NotReady for unready programs; InvalidDescription for misaligned,
    /// overlapping or out-of-range segments; CapacityExceeded above the byte bound. Failure leaves
    /// the upload empty.
    [[nodiscard]] rhi::RasterStatus Prepare(const RenderScriptPrograms& programs,
                                            rhi::BufferHandle destination,
                                            foundation::usize destinationBytes,
                                            foundation::BorrowedView<const RenderScriptSegment> segments) noexcept;
    /// Advance staging buffer and binding preparation without waiting. NotReady when empty.
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    /// Add one compute pass that reads `destination` and writes its next version.
    /// @param graph Uncompiled graph that imported the destination buffer.
    /// @param destination Current version of the destination in that graph.
    /// @param outDestination New version for consumers, written only on Ready.
    [[nodiscard]] rhi::RasterStatus
    Append(rhi::OrderedGraph graph, rhi::GraphVersion destination, rhi::GraphVersion& outDestination) const noexcept;
    /// Bytes of the staging buffer, including its segment table; zero when empty.
    [[nodiscard]] foundation::usize GetStagedBytes() const noexcept;
    /// Release public owners. Appended graphs keep their leases until completion.
    void Reset() noexcept;

private:
    rhi::DeviceHandle mDevice{};
    rhi::BindingLayoutHandle mLayout{};
    rhi::ComputePipelineHandle mPipeline{};
    rhi::BufferHandle mDestination{};
    rhi::BufferHandle mStaged{};
    rhi::BindingSetHandle mBindings{};
    foundation::Array<foundation::uint32> mWords;
    foundation::usize mDestinationBytes = 0;
    foundation::uint32 mGroups = 0;
    rhi::RasterStatus mStatus = rhi::RasterStatus::NotReady;
};

/// Optional Float32 sum over a persistent buffer: tiles to partials, then one record, in two passes
/// of the caller's ordered graph. Root the result to request it; an unrooted branch is culled and
/// dispatches nothing. Read the single result record after completion.
class RenderScriptSum final
{
public:
    RenderScriptSum() noexcept;                                  ///< Construct empty.
    ~RenderScriptSum() noexcept;                                 ///< Destroy public owners.
    RenderScriptSum(const RenderScriptSum&) = delete;            ///< Unique storage.
    RenderScriptSum& operator=(const RenderScriptSum&) = delete; ///< Unique storage.
    /// Allocate partials, result and parameters, and bind them with the source.
    /// @param programs Ready programs on the source's device; outlives this sum.
    /// @param source Ready Storage buffer of Float32 elements from byte zero. Never destroyed here.
    /// @param elementCount 1..RENDER_SCRIPT_SUM_ELEMENTS_PER_GROUP * RENDER_SCRIPT_SUM_MAX_GROUPS.
    /// @return Ready or Pending; NotReady for unready programs; CapacityExceeded for too many elements.
    [[nodiscard]] rhi::RasterStatus Initialize(const RenderScriptPrograms& programs,
                                               rhi::BufferHandle source,
                                               foundation::uint32 elementCount) noexcept;
    /// Advance preparation without waiting. NotReady when empty.
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    /// Import the private buffers and add both passes after the source version.
    /// @param graph Uncompiled graph that imported the source buffer.
    /// @param source Version the sum reads, usually the consumer's output.
    /// @param outResult Final version of the one-record result, written only on Ready. Root it as
    /// GraphRoot::Readback to dispatch the branch in this execution.
    [[nodiscard]] rhi::RasterStatus
    Append(rhi::OrderedGraph graph, rhi::GraphVersion source, rhi::GraphVersion& outResult) const noexcept;
    /// Borrow the one-record Float32 result buffer for a readback after completion.
    [[nodiscard]] rhi::RasterStatus GetResult(rhi::BufferHandle& outBuffer) const noexcept;
    /// First-level workgroups; zero when empty.
    [[nodiscard]] foundation::uint32 GetGroupCount() const noexcept;
    /// Release public owners. Appended graphs keep their leases until completion.
    void Reset() noexcept;

private:
    rhi::DeviceHandle mDevice{};
    rhi::BindingLayoutHandle mLayout{};
    rhi::ComputePipelineHandle mPipeline{};
    rhi::BufferHandle mSource{};
    rhi::BufferHandle mPartials{};
    rhi::BufferHandle mResult{};
    rhi::BufferHandle mTileParameters{};
    rhi::BufferHandle mFinalParameters{};
    rhi::BindingSetHandle mTileBindings{};
    rhi::BindingSetHandle mFinalBindings{};
    foundation::uint32 mElements = 0;
    foundation::uint32 mGroups = 0;
    rhi::RasterStatus mStatus = rhi::RasterStatus::NotReady;
};
} // namespace ludus::graphics::renderer
