#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

/// @file
/// Asynchronous, bounded copies of selected render graph results and their CPU reductions, for project render
/// scripts (RS3). See "Read GPU results with a render script" in docs/development/render-graph-authoring.md and
/// "Resource access and ownership" in docs/architecture/render-graph-authoring.md.
namespace ludus::graphics::renderer
{
class RenderGraph;

/// Copies in one coherent set. Each copy holds one RHI readback slice until delivery or cancellation.
inline constexpr foundation::uint32 MAX_READBACK_SOURCES = 4;
/// Typed values one set can deliver. Matches the 32 fields of a render script buffer layout.
inline constexpr foundation::uint32 MAX_READBACK_FIELDS = 32;
/// Sets in flight across all owners, streams and views of one service.
inline constexpr foundation::uint32 MAX_READBACK_SETS = 8;
/// Smallest interval of ReadbackCadence::EveryNRenders, matching the render script `{"every":N}` grant.
inline constexpr foundation::uint32 MIN_READBACK_INTERVAL = 2;
/// Largest interval of ReadbackCadence::EveryNRenders.
inline constexpr foundation::uint32 MAX_READBACK_INTERVAL = 65'535;

/// Outcome of a readback operation. Every rejection leaves outstanding sets and their outputs unchanged.
enum class ReadbackStatus : foundation::uint8
{
    Ready,          ///< Poll delivered one complete set.
    Pending,        ///< Request accepted, or Poll found copies still in flight. Poll on a later service turn.
    Idle,           ///< Nothing is outstanding. Poll issued no device work.
    Busy,           ///< This owner, stream and view already have a set in flight. Counted as a skipped request.
    Capacity,       ///< Bytes or copy slots are exhausted. Request a smaller range or a GPU summary.
    Unsupported,    ///< The source cannot be copied. Export an RGBA8Unorm result or read a Buffer summary.
    InvalidRequest, ///< Malformed identity, range, alignment or field layout. Repair the selection.
    Failed,         ///< The copy failed and its set was released. Request again.
    DeviceLost,     ///< The device ended with the set outstanding. Recreate the device and request again.
};

/// Who asked for a set and which render produced it. Copied unchanged to the result.
struct ReadbackIdentity
{
    foundation::uint64 Owner = 0;    ///< Nonzero caller activation key, such as a script generation. Cancel matches it.
    foundation::uint32 Stream = 0;   ///< Caller channel within the owner, such as a script attachment index.
    foundation::uint32 View = 0;     ///< Nonzero view. One set per owner, stream and view can be in flight.
    foundation::uint32 Frame = 0;    ///< Presentation serial of the producing render.
    foundation::uint32 Render = 0;   ///< Logical render serial of the producing view.
    foundation::uint32 Revision = 0; ///< Committed input revision the producer used.
    foundation::uint32 Epoch = 0;    ///< Accumulation epoch, zero when not accumulating.
    foundation::uint32 Sample = 0;   ///< Samples completed in that epoch when the copy was ordered.
    foundation::uint32 Request = 0;  ///< Nonzero caller request serial, unique among outstanding sets.
    /// Compare every field.
    bool operator==(const ReadbackIdentity&) const noexcept = default;
};

/// Kind of device storage a source copies.
enum class ReadbackSourceKind : foundation::uint8
{
    Buffer,  ///< A byte range of a ready buffer, such as a persistent graph buffer or an accumulation buffer.
    Texture, ///< A rectangle of one mip of an RGBA8 texture, such as a final graph export.
};

/// One borrowed device source. The handle need only stay valid during Request. The RHI retains the
/// copied incarnation until the copy completes, so a later destroy, resize or reuse cannot change it.
struct ReadbackSource
{
    ReadbackSourceKind Kind = ReadbackSourceKind::Buffer; ///< Selects the fields below.
    rhi::BufferHandle Buffer{};                           ///< Buffer: completed producer storage.
    foundation::usize Offset = 0;                         ///< Buffer: first byte, a multiple of four.
    foundation::usize Size = 0;   ///< Buffer: nonzero byte count, a multiple of four, at most one transfer slice.
    rhi::TextureHandle Texture{}; ///< Texture: Rgba8Unorm or Rgba8Srgb allocation.
    rhi::TextureRegion Region{};  ///< Texture: rectangle copied as tightly packed top-oriented rows.
};

/// Element type a field decodes. Texture sources hold four Unorm8 channels per texel.
enum class ReadbackElement : foundation::uint8
{
    Float32, ///< Little-endian binary32, widened exactly.
    Int32,   ///< Little-endian two's complement.
    UInt32,  ///< Little-endian unsigned.
    Unorm8,  ///< One byte divided by 255. sRGB textures report stored codes, not linear light.
};

/// How a field turns its elements into one value.
enum class ReadbackReduction : foundation::uint8
{
    Value, ///< Exactly one element.
    Sum,   ///< Neumaier compensated sum of Count elements in memory order.
};

/// One typed value computed from a copied source.
struct ReadbackField
{
    foundation::uint32 Source = 0;                          ///< Zero-based index into ReadbackRequest::Sources.
    ReadbackElement Element = ReadbackElement::Float32;     ///< Decoded type.
    ReadbackReduction Reduction = ReadbackReduction::Value; ///< One element or a sum.
    foundation::usize Offset = 0; ///< Byte of the first element in the copied source. 32-bit types align to four.
    foundation::usize Stride = 0; ///< Bytes between elements, at least the element size. 32-bit types align to four.
    foundation::uint32 Count = 1; ///< Elements, one for Value and at least one for Sum.
};

/// One coherent snapshot set. All borrowed views need only survive the Request call.
struct ReadbackRequest
{
    ReadbackIdentity Identity{};                                        ///< Provenance copied to the result.
    foundation::BorrowedView<const ReadbackSource> Sources{nullptr, 0}; ///< 1 to MAX_READBACK_SOURCES copies.
    foundation::BorrowedView<const ReadbackField> Fields{nullptr, 0};   ///< 1 to MAX_READBACK_FIELDS values.
};

/// One delivered set. Values follow ReadbackRequest::Fields order.
struct ReadbackResult
{
    ReadbackIdentity Identity{};                                             ///< The originating request.
    foundation::FixedArray<foundation::float64, MAX_READBACK_FIELDS> Values; ///< Empty for a failed set.
    foundation::usize CopiedBytes = 0;         ///< Device bytes this set copied, excluding staging row padding.
    foundation::uint64 LatencyNanoseconds = 0; ///< Monotonic time from accepted Request to this delivery.
    foundation::uint32 PendingPolls = 0;       ///< Polls that found this set incomplete before delivery.
};

/// Cumulative counters since Initialize. Owner thread only.
struct ReadbackReport
{
    foundation::uint64 RequestedSets = 0;      ///< Accepted requests.
    foundation::uint64 DeliveredSets = 0;      ///< Sets delivered Ready, each exactly once.
    foundation::uint64 FailedSets = 0;         ///< Sets delivered Failed or DeviceLost, each exactly once.
    foundation::uint64 CancelledSets = 0;      ///< Sets released by Cancel or Reset without delivery.
    foundation::uint64 SkippedRequests = 0;    ///< Requests refused Busy because their stream and view were in flight.
    foundation::uint64 CapacityRejections = 0; ///< Requests refused Capacity.
    foundation::uint64 CopiedBytes = 0;        ///< Device bytes ordered by accepted requests.
    foundation::uint64 PendingPolls = 0;       ///< Polls that found outstanding sets but delivered none.
    foundation::uint64 MaxLatencyNanoseconds = 0; ///< Longest request-to-delivery time of a Ready set.
    foundation::usize ReservedBytes = 0;          ///< Bytes held by outstanding sets.
    foundation::uint32 OutstandingSets = 0;       ///< Sets still owning RHI readback tickets.
};

/// Byte and set allowance of one service, shared by all of its owners and views.
struct ReadbackBudget
{
    foundation::usize Bytes = 0;                 ///< Zero selects TransferBytes × TransfersPerDirection of the device.
    foundation::uint32 Sets = MAX_READBACK_SETS; ///< 1 to MAX_READBACK_SETS outstanding sets.
};

/// Owner-thread service that orders copies of completed render results through the RHI readback ring and
/// delivers each complete set once, on a later service turn. It never waits for the GPU, never copies a
/// source it was not asked for and issues no device work while idle.
/// Call Request between frames after the producing render completed and before the next Render, for example
/// with a source from ResolveGraphReadback. The copy is submitted before return, ordered on the device queue
/// before any later write to the source, so the render loop continues while it is in flight.
class ResultReadback final
{
public:
    /// Starts uninitialized; Request reports InvalidRequest until Initialize succeeds.
    ResultReadback() noexcept = default;
    /// Release every outstanding ticket. The device must still be alive or already shut down.
    ~ResultReadback() noexcept;
    /// One owner per set of tickets.
    ResultReadback(const ResultReadback&) = delete;
    /// One owner per set of tickets.
    ResultReadback& operator=(const ResultReadback&) = delete;

    /// Bind a ready device and budget and allocate the decode scratch once. Cancels any outstanding sets first.
    /// @return Ready on success; InvalidRequest for a set budget outside 1 to MAX_READBACK_SETS; Capacity when the
    /// scratch cannot be allocated; DeviceLost or Failed when the device is not ready, leaving the service unbound.
    [[nodiscard]] ReadbackStatus Initialize(rhi::DeviceHandle device, const ReadbackBudget& budget = {}) noexcept;
    /// Validate a request and compute its device bytes without any device work.
    /// @param request Sources and fields to validate; borrowed for the call only.
    /// @param outBytes Device bytes the set would copy, written only on Ready.
    /// @return Ready, InvalidRequest or Unsupported (a source kind or element this service cannot decode).
    [[nodiscard]] static ReadbackStatus Measure(const ReadbackRequest& request, foundation::usize& outBytes) noexcept;
    /// Reserve bytes and slots and order every copy of the set, or none of them.
    /// @return Pending when accepted; Busy when the owner, stream and view already have a set in flight;
    /// Capacity with nothing issued when bytes, sets or RHI slices are exhausted; Unsupported for a texture
    /// that is not Rgba8Unorm/Rgba8Srgb or that the backend cannot read back; InvalidRequest for malformed
    /// identity or layout, a duplicate request serial or an uninitialized service; DeviceLost after loss.
    [[nodiscard]] ReadbackStatus Request(const ReadbackRequest& request) noexcept;
    /// Poll outstanding sets without waiting, oldest first, and deliver at most one.
    /// A Ready set is decoded and reduced, then its tickets are released before return.
    /// A failed set is released and delivered once with its identity and no values.
    /// @param outResult Written only on Ready, Failed and DeviceLost.
    /// @return Ready, Failed or DeviceLost with a result; Pending while copies are in flight; Idle when empty.
    [[nodiscard]] ReadbackStatus Poll(ReadbackResult& outResult) noexcept;
    /// Release outstanding sets of an owner without delivering them, for cancellation, retirement, resize or
    /// an input change. Late completions of released sets are never delivered.
    /// @param owner Nonzero owner from ReadbackIdentity::Owner.
    /// @param view Zero for every view of the owner, otherwise one view.
    /// @return Number of sets released.
    foundation::uint32 Cancel(foundation::uint64 owner, foundation::uint32 view = 0) noexcept;
    /// Release every outstanding set and unbind the device. Use before the device is destroyed.
    void Reset() noexcept;
    /// Copy the cumulative counters.
    [[nodiscard]] ReadbackReport GetReport() const noexcept;
    /// Whether this owner, stream and view have a set in flight.
    [[nodiscard]] bool
    HasOutstanding(foundation::uint64 owner, foundation::uint32 stream, foundation::uint32 view) const noexcept;

private:
    /// One requested set: its identity, outstanding RHI copies and the fields reduced on delivery.
    struct Set
    {
        ReadbackIdentity Identity{}; ///< Provenance returned with the result.
        /// One RHI readback per source, released on delivery, failure or cancellation.
        foundation::FixedArray<rhi::ReadbackTicket, MAX_READBACK_SOURCES> Tickets;
        foundation::FixedArray<foundation::usize, MAX_READBACK_SOURCES> Bytes; ///< Copied bytes per source.
        foundation::FixedArray<ReadbackField, MAX_READBACK_FIELDS> Fields;     ///< Fields in result order.
        foundation::usize CopiedBytes = 0;                                     ///< Sum of Bytes.
        foundation::uint64 StartNanoseconds = 0; ///< Request time for the latency measurement.
        foundation::uint32 PendingPolls = 0;     ///< Polls that found this set incomplete.
    };

    void release(Set& inoutSet) noexcept;
    void remove(foundation::usize index) noexcept;
    ReadbackStatus finish(Set& inoutSet, ReadbackResult& outResult) noexcept;

    rhi::DeviceHandle mDevice{};
    ReadbackBudget mBudget{};
    foundation::usize mByteLimit = 0;
    foundation::usize mSliceBytes = 0;
    foundation::FixedArray<Set, MAX_READBACK_SETS> mSets;
    foundation::Array<foundation::uint8> mScratch;
    ReadbackReport mReport{};
    bool mIsInitialized = false;
};

/// When a stream reads its results. Matches the render script read cadences.
enum class ReadbackCadence : foundation::uint8
{
    OnDemand,          ///< Only after Demand. Duplicate demands while armed or in flight collapse.
    AfterAccumulation, ///< Once per completed accumulation epoch.
    EveryRender,       ///< After each successful logical render, coalesced while a set is in flight.
    EveryNRenders,     ///< After every Interval successful logical renders, coalesced likewise.
};

/// One service turn of a view, after its render was accepted or while it is idle.
struct ReadbackOpportunity
{
    bool HasRendered = false;     ///< A successful logical render was submitted since the last turn.
    foundation::uint32 Epoch = 0; ///< Current accumulation epoch, zero when not accumulating.
    bool IsEpochComplete = false; ///< The final sample of Epoch has been submitted.
    bool IsInFlight = false;      ///< The stream and view already own a set (ResultReadback::HasOutstanding).
};

/// Per stream and view cadence state. Decides when to request a set, latches accumulation once per epoch and
/// counts periodic reads skipped while a previous set was in flight. Owner thread only.
class ReadbackSchedule final
{
public:
    /// Select a cadence. Interval is used only by EveryNRenders and must be MIN_READBACK_INTERVAL to
    /// MAX_READBACK_INTERVAL. Resets counters and any armed demand.
    /// @return Ready, or InvalidRequest preserving the previous cadence.
    [[nodiscard]] ReadbackStatus Configure(ReadbackCadence cadence, foundation::uint32 interval = 0) noexcept;
    /// Arm one OnDemand read. A manual run on an idle view may need one render before it is due.
    /// @return Pending when armed; Busy when a read is already armed or in flight; Unsupported for other cadences.
    [[nodiscard]] ReadbackStatus Demand(bool isInFlight) noexcept;
    /// Decide whether to request a set now. True consumes the due read; the caller requests exactly once.
    [[nodiscard]] bool ShouldRead(const ReadbackOpportunity& opportunity) noexcept;
    /// Periodic reads that became due while a set was in flight and were coalesced to a later render.
    [[nodiscard]] foundation::uint64 GetSkippedReads() const noexcept;

private:
    ReadbackCadence mCadence = ReadbackCadence::OnDemand;
    foundation::uint32 mInterval = 0;
    foundation::uint32 mRenders = 0;
    foundation::uint32 mLatchedEpoch = 0;
    foundation::uint64 mSkipped = 0;
    bool mIsDue = false;
};

// Inline: a script host decides its reads without linking the GPU service.
inline ReadbackStatus ReadbackSchedule::Configure(ReadbackCadence cadence, foundation::uint32 interval) noexcept
{
    if (cadence > ReadbackCadence::EveryNRenders ||
        (cadence == ReadbackCadence::EveryNRenders &&
         (interval < MIN_READBACK_INTERVAL || interval > MAX_READBACK_INTERVAL)))
    {
        return ReadbackStatus::InvalidRequest;
    }
    *this = {};
    mCadence = cadence;
    mInterval = cadence == ReadbackCadence::EveryNRenders ? interval : 0;
    return ReadbackStatus::Ready;
}

inline ReadbackStatus ReadbackSchedule::Demand(bool isInFlight) noexcept
{
    if (mCadence != ReadbackCadence::OnDemand)
    {
        return ReadbackStatus::Unsupported;
    }
    if (mIsDue == true || isInFlight == true)
    {
        return ReadbackStatus::Busy;
    }
    mIsDue = true;
    return ReadbackStatus::Pending;
}

inline bool ReadbackSchedule::ShouldRead(const ReadbackOpportunity& opportunity) noexcept
{
    if (mCadence == ReadbackCadence::AfterAccumulation)
    {
        // Latch only when the read is issued, so an epoch completing while a set is in flight still reads once.
        if (opportunity.IsEpochComplete == false || opportunity.Epoch == 0 || opportunity.Epoch == mLatchedEpoch ||
            opportunity.IsInFlight == true)
        {
            return false;
        }
        mLatchedEpoch = opportunity.Epoch;
        return true;
    }
    if (mCadence != ReadbackCadence::OnDemand && opportunity.HasRendered == true)
    {
        bool isDue = mCadence == ReadbackCadence::EveryRender;
        if (mCadence == ReadbackCadence::EveryNRenders)
        {
            ++mRenders;
            isDue = mRenders >= mInterval;
            mRenders = isDue == true ? 0 : mRenders;
        }
        if (isDue == true)
        {
            // A newer due render replaces one still waiting for the in-flight set: coalesce to the latest.
            mSkipped += mIsDue == true ? 1 : 0;
            mIsDue = true;
        }
    }
    if (mIsDue == false || opportunity.IsInFlight == true)
    {
        return false;
    }
    mIsDue = false;
    return true;
}

inline foundation::uint64 ReadbackSchedule::GetSkippedReads() const noexcept
{
    return mSkipped;
}

/// Graph result kinds a script may read. Transient attachments are not readable: export them first.
enum class GraphReadbackKind : foundation::uint8
{
    PersistentBuffer, ///< RenderGraph::GetPersistentBuffer resource.
    Accumulation,     ///< RenderGraph::GetAccumulation of a ray pass.
    Export,           ///< RenderGraph::GetExport final texture.
};

/// One graph result selection.
struct GraphReadbackSelection
{
    GraphReadbackKind Kind = GraphReadbackKind::PersistentBuffer; ///< Result kind.
    foundation::uint32 Index = 0; ///< Resource index, or the pass index for Accumulation.
    foundation::usize Offset = 0; ///< Buffer kinds: first byte.
    foundation::usize Size = 0;   ///< Buffer kinds: byte count.
    rhi::TextureRegion Region{};  ///< Export: rectangle.
};

/// Resolve a selection against a graph's completed output. Call between frames on the graph's owner thread.
/// @param graph Graph whose last completed render owns the result; borrowed for the call only.
/// @param selection Result kind, index and range or rectangle to resolve.
/// @param outSource Written only on Ready.
/// @return Ready; Pending while no completed producer exists; Unsupported for a depth export, an unexported
/// resource (export it first), a texture resource read as a buffer or an accumulation the pass does not keep;
/// InvalidRequest for an index outside the plan, a pass that is not a ray pass or a range outside the buffer.
[[nodiscard]] ReadbackStatus ResolveGraphReadback(const RenderGraph& graph,
                                                  const GraphReadbackSelection& selection,
                                                  ReadbackSource& outSource) noexcept;
} // namespace ludus::graphics::renderer
