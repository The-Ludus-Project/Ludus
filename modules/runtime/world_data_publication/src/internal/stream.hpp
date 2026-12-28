#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>

#include <ludus/content/identity_records/world_query.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/world_data/session.hpp>
#include <ludus/runtime/world_data_publication/publisher.hpp>

#include "buffer_pool.hpp"
#include "row_ranges.hpp"

namespace ludus::runtime::world_data::internal
{
/// Which version some bytes hold.
struct RecordsIdentity final
{
    /// Zero when the bytes match no complete version.
    uint64 Version = 0;
    uint64 Activation = 0;
    render_script_staging::WorldRecordKey LayoutKey;
    usize Stride = 0;
    usize Capacity = 0;
    usize ActiveCount = 0;

    /// Whether rows of both can be compared, so ChangedRows applies.
    [[nodiscard]] bool HasSameRows(const RecordsIdentity& other) const noexcept;
    [[nodiscard]] bool operator==(const RecordsIdentity&) const noexcept = default;
};
[[nodiscard]] RecordsIdentity GetIdentity(const WorldDataRecords& records) noexcept;
/// Header and active records.
[[nodiscard]] usize GetActiveBytes(const RecordsIdentity& identity) noexcept;

/// Row identities, shared by every version until they change.
struct RowMembers final
{
    foundation::Array<content::identity_records::WorldQueryMember> Members;
    bool IsExpanded = false;
    foundation::Array<WorldElementRow> Elements;
};

/// Buffer and identities of one published version. It pins the buffer.
struct StreamLease final
{
    StreamLease(const foundation::SharedPtr<BufferPool>& pool,
                usize entry,
                const RecordsIdentity& identity,
                const foundation::SharedPtr<const RowMembers>& members) noexcept;
    ~StreamLease() noexcept;
    StreamLease(const StreamLease&) = delete;
    StreamLease& operator=(const StreamLease&) = delete;

    foundation::SharedPtr<BufferPool> Pool;
    usize Entry = 0;
    RecordsIdentity Identity;
    foundation::SharedPtr<const RowMembers> Members;
};
using LeaseOwner = foundation::SharedPtr<const StreamLease>;

/// What the streams of one publisher share.
struct UploadContext final
{
    graphics::rhi::DeviceHandle Device;
    foundation::SharedPtr<BufferPool> Pool;
    WorldDataPublisherDescription Description;
    /// Largest transfer.
    usize TransferBytes = 0;
    /// Largest storage buffer.
    usize MaxStorageBytes = 0;
    usize TransfersInFlight = 0;
    WorldDataPublicationCounters Counters;
    /// Reused contents of new buffers.
    foundation::Array<uint8> Contents;
};

struct StreamOutcome final
{
    WorldDataPublicationWait Wait = WorldDataPublicationWait::Nothing;
    WorldDataPublicationCause Cause = WorldDataPublicationCause::None;
    uint64 RequiredBytes = 0;
    uint64 AllowedBytes = 0;

    [[nodiscard]] bool IsReady() const noexcept
    {
        return Wait == WorldDataPublicationWait::Nothing && Cause == WorldDataPublicationCause::None;
    }
};

/// Host copies, buffers and the current upload of one record array.
///
/// Every replica of the rows (two host copies and each buffer) tracks the rows that changed since the version it
/// holds. A replica any number of versions behind therefore catches up from the newest copy, without a version log.
class PublicationStream final
{
public:
    /// Note a version that the session published. Ignores one that was already observed.
    /// @return False when memory is exhausted. The next call then treats every row as changed.
    [[nodiscard]] bool Observe(const WorldDataRecords& records) noexcept;
    /// Copy the observed records into the waiting copy.
    [[nodiscard]] bool TryCapture(const WorldDataRecords& records) noexcept;
    /// Make the waiting copy the one to upload. The other copy starts to wait for the next capture.
    void Freeze() noexcept;
    [[nodiscard]] const RecordsIdentity& GetWaiting() const noexcept;
    [[nodiscard]] const RecordsIdentity& GetFrozen() const noexcept;

    /// Continue publishing the frozen copy.
    /// @param inoutContext Shared upload state.
    /// @param drawable This stream's part of the drawable snapshot, or null.
    [[nodiscard]] StreamOutcome Advance(UploadContext& inoutContext, const LeaseOwner& drawable) noexcept;
    /// Published version of the frozen copy, or null until Advance reports it ready.
    [[nodiscard]] const LeaseOwner& GetLease() const noexcept;
    /// Drop the current upload and lease.
    void Cancel(UploadContext& inoutContext) noexcept;
    /// Forget every buffer of a lost device.
    void Abandon() noexcept;
    /// Give up the buffers. Leased ones survive in the pool.
    void Release(UploadContext& inoutContext) noexcept;

private:
    /// Header and rows of one version.
    struct Copy final
    {
        RecordsIdentity Identity;
        foundation::SharedPtr<const RowMembers> Members;
        foundation::Array<uint8> Bytes;
        RowRanges Changed;
    };
    struct Backing final
    {
        bool IsOccupied = false;
        usize Entry = 0;
        /// Version zero while contents are mixed.
        RecordsIdentity Contents;
        RowRanges Changed;
    };
    enum class Phase : uint8
    {
        Idle,
        Creating,
        Writing,
    };
    struct Transfer final
    {
        Phase State = Phase::Idle;
        usize Target = 0;
        /// Rows that the target lacked when the upload started.
        RowRanges Taken;
        /// Bytes before the cursor are written or being written.
        usize Cursor = 0;
        graphics::rhi::TransferTicket Ticket;
        bool IsInFlight = false;
    };
    struct ByteSpan final
    {
        usize Begin = 0;
        usize End = 0;
    };
    void markAll() noexcept;
    [[nodiscard]] ByteSpan findSpan(const RowRanges& rows, usize cursor, const UploadContext& context) const noexcept;
    [[nodiscard]] usize measure(const RowRanges& rows, const UploadContext& context) const noexcept;
    [[nodiscard]] bool tryReuse(UploadContext& inoutContext, const LeaseOwner& drawable) noexcept;
    [[nodiscard]] bool tryLease(const UploadContext& context, const Backing& backing) noexcept;
    [[nodiscard]] StreamOutcome start(UploadContext& inoutContext, const LeaseOwner& drawable) noexcept;
    [[nodiscard]] StreamOutcome create(UploadContext& inoutContext, const LeaseOwner& drawable) noexcept;
    [[nodiscard]] StreamOutcome pollCreation(UploadContext& inoutContext) noexcept;
    [[nodiscard]] StreamOutcome write(UploadContext& inoutContext) noexcept;
    [[nodiscard]] StreamOutcome finish(UploadContext& inoutContext) noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus
    requestTransfer(UploadContext& inoutContext, const Backing& target, const ByteSpan& span) noexcept;
    [[nodiscard]] StreamOutcome waitForBacking(UploadContext& inoutContext) const noexcept;
    [[nodiscard]] StreamOutcome fail(UploadContext& inoutContext, graphics::rhi::RasterStatus status) noexcept;
    void discard(UploadContext& inoutContext, Backing& inoutBacking) noexcept;

    RecordsIdentity mObserved;
    foundation::SharedPtr<const RowMembers> mMembers;
    foundation::StaticArray<Copy, 2> mCopies{};
    usize mWaiting = 0;
    foundation::StaticArray<Backing, MAX_BACKINGS_PER_STREAM> mBackings{};
    Transfer mTransfer;
    LeaseOwner mLease;
};
} // namespace ludus::runtime::world_data::internal
