#pragma once

// Host-owned RenderFrame snapshot slots (ADR 0028, "Snapshot interface and ownership" and
// "Reload, acceptance and presentation").
//
// The pool reserves three reusable CPU slots when the presenter starts. It lends one slot to the
// active module through a checked writer for the duration of one extraction, keeps at most one
// admitted snapshot waiting for submission, and reclaims a submitted slot only after the exact slot
// incarnation has both its producer completion and its consumer return. It owns every copied byte
// and never calls module code. All functions run on the host loop thread.
//
// docs/decisions/0028-hosted-world-presentation.md

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/runtime/game_api/render_frame.h>

namespace ludus::runtime::game_host
{
class RenderFramePool;
} // namespace ludus::runtime::game_host

namespace ludus::runtime::game_api
{
// The host's definition of the writer's opaque destination: the pool that lent the writer.
struct RenderFrameSink final
{
    game_host::RenderFramePool* PoolOrNull = nullptr;
};
} // namespace ludus::runtime::game_api

namespace ludus::runtime::game_host
{
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::uint8;

/// CPU snapshot slots of the first hosted World profile: the displayed image's snapshot, one in
/// flight and one waiting.
inline constexpr uint32 RENDER_FRAME_SLOT_COUNT = 3;
/// Slot index of a ticket that names no slot.
inline constexpr uint32 RENDER_FRAME_NO_SLOT = 0xFFFFFFFFU;
/// Byte written over the records of a reclaimed slot, so a use after reclaim is visible.
inline constexpr uint8 RENDER_FRAME_POISON_BYTE = 0xDD;

/// Identity of one extraction attempt. Sequence is nonzero and increases for the whole session.
struct RenderFrameIdentity final
{
    uint64 Session = 0;
    uint64 ModuleGeneration = 0;
    uint64 ContentGeneration = 0;
    uint64 Sequence = 0;

    [[nodiscard]] bool operator==(const RenderFrameIdentity&) const noexcept = default;
};

/// One occupant of one slot. A notification applies only to the occupant whose incarnation it names.
struct RenderFrameTicket final
{
    uint32 Slot = RENDER_FRAME_NO_SLOT;
    uint32 Incarnation = 0;

    [[nodiscard]] bool operator==(const RenderFrameTicket&) const noexcept = default;
};

enum class RenderFrameSlotState : uint8
{
    Free = 0,
    Writing = 1,  // Lent to the module's extraction call.
    Sealed = 2,   // Complete and immutable, offered to admission.
    Ready = 3,    // Admitted; waits for submission.
    Submitted = 4 // Drawn; waits for producer completion and consumer return.
};

enum class RenderFrameOffer : uint8
{
    Opened = 0,   // A slot is reserved and the writer is open.
    Deferred = 1, // No capacity. Extraction must not be invoked.
    Closed = 2    // The pool is unreserved or admission is closed for Stop.
};

enum class RenderFrameDeferral : uint8
{
    None = 0,
    ReadyOccupied = 1, // An admitted snapshot still waits for submission.
    SlotsOccupied = 2, // Every slot has an owner.
    AdmissionOpen = 3  // A sealed snapshot still waits for its admission outcome.
};

enum class RenderFrameLimitKind : uint8
{
    None = 0,
    Cameras = 1,
    Draws = 2,
    Lights = 3,
    Resources = 4,
    PayloadBytes = 5
};

/// Why the writer discarded an extraction. Requested and Allowed are counts, or bytes for PayloadBytes.
struct RenderFrameRejection final
{
    game_api::Status Status = game_api::Status::Ok;
    RenderFrameLimitKind Limit = RenderFrameLimitKind::None;
    uint64 Requested = 0;
    uint64 Allowed = 0;
    RenderFrameIdentity Identity;
};

/// A borrowed view of one sealed slot. The records stay valid and unchanged until the slot is reclaimed.
struct RenderFrameView final
{
    RenderFrameTicket Ticket;
    RenderFrameIdentity Identity;
    const game_api::RenderFrameCamera* CameraOrNull = nullptr;
    const game_api::RenderFrameDraw* DrawsOrNull = nullptr;
    const game_api::RenderFrameLight* LightsOrNull = nullptr;
    const game_api::RenderFrameResource* ResourcesOrNull = nullptr;
    uint32 DrawCount = 0;
    uint32 LightCount = 0;
    uint32 ResourceCount = 0;
    uint64 PayloadBytes = 0;
};

/// The hosted image a submitted snapshot was drawn into.
struct RenderFramePresentation final
{
    uint64 SurfaceGeneration = 0;
    uint64 FrameSequence = 0; // Nonzero and increasing for the session.
};

/// The last frame the viewport compositor submitted, and the snapshot it shows.
struct RenderFramePresented final
{
    bool IsValid = false;
    RenderFramePresentation Frame;
    RenderFrameIdentity Snapshot;
};

enum class RenderFrameNotice : uint8
{
    Applied = 0,
    Duplicate = 1, // The named occupant already recorded this notification.
    Stale = 2      // The ticket names no current occupant in a state that accepts it.
};

/// Receives the lease set of a slot whose admitted snapshot leaves the pool.
struct RenderFrameLeaseObserver final
{
    void* ContextOrNull = nullptr;
    void (*ReleaseOrNull)(void* contextOrNull,
                          const RenderFrameTicket& ticket,
                          const RenderFrameIdentity& identity,
                          uint64 leaseSet) noexcept = nullptr;
};

struct RenderFrameOccupancy final
{
    uint32 Slots = 0;
    uint32 LeaseSets = 0;
    uint64 PayloadBytes = 0;
};

class RenderFramePool final
{
public:
    RenderFramePool() noexcept = default;
    ~RenderFramePool() noexcept;

    RenderFramePool(const RenderFramePool&) = delete;
    RenderFramePool& operator=(const RenderFramePool&) = delete;

    // Allocate the three slots for one session. Each limit must be nonzero and at most its GameApi
    // maximum. Returns false, leaving the pool unreserved, for an invalid limit, a second
    // reservation or an allocation failure.
    [[nodiscard]] bool Reserve(const game_api::RenderFrameLimits& limits,
                               uint64 session,
                               const RenderFrameLeaseObserver& observer = {}) noexcept;
    // Release every lease set still held and free the storage. Outstanding tickets become stale.
    void Release() noexcept;

    [[nodiscard]] LUDUS_INLINE bool IsReserved() const noexcept
    {
        return mIsReserved;
    }
    [[nodiscard]] LUDUS_INLINE const game_api::RenderFrameLimits& GetLimits() const noexcept
    {
        return mLimits;
    }

    // Reserve a slot and open outWriter for one extraction call. Deferred and Closed leave outWriter
    // unchanged and store nothing; the caller must not invoke extraction.
    [[nodiscard]] RenderFrameOffer
    BeginExtraction(uint64 moduleGeneration, uint64 contentGeneration, game_api::RenderFrameWriter& outWriter) noexcept;
    // Close the writer. Returns Ok and the sealed view, or the first failure after discarding the
    // partial snapshot: the writer's latched status, the module's own status, or InvalidArgument
    // for a snapshot without a camera.
    [[nodiscard]] game_api::Status EndExtraction(game_api::Status extractionStatus, RenderFrameView& outFrame) noexcept;

    // Admission outcome of the sealed slot. Accept publishes the last accepted drawable and holds
    // leaseSet until the slot leaves the pool. Discard returns the slot; the admitter has already
    // released what it acquired.
    [[nodiscard]] bool AcceptSealed(const RenderFrameTicket& ticket, uint64 leaseSet) noexcept;
    [[nodiscard]] bool DiscardSealed(const RenderFrameTicket& ticket) noexcept;

    // True when an admitted snapshot waits and the previous submission has a viewport decision.
    [[nodiscard]] bool CanSubmit() const noexcept;
    [[nodiscard]] bool GetReady(RenderFrameView& outFrame) const noexcept;
    [[nodiscard]] bool MarkSubmitted(const RenderFrameTicket& ticket, const RenderFramePresentation& frame) noexcept;
    // Terminal discard of an admitted snapshot that was never submitted.
    [[nodiscard]] bool DiscardReady(const RenderFrameTicket& ticket) noexcept;

    // Notifications for a submitted slot.
    [[nodiscard]] RenderFrameNotice CompleteProducer(const RenderFrameTicket& ticket) noexcept;
    // The viewport compositor submitted a frame sampling this image. Advances the last presented frame.
    [[nodiscard]] RenderFrameNotice AcknowledgePresentation(const RenderFrameTicket& ticket) noexcept;
    // The viewport will never show this image.
    [[nodiscard]] RenderFrameNotice DiscardPresentation(const RenderFrameTicket& ticket) noexcept;
    // The consumer finished its last sampling use. Without an earlier acknowledgement this is also
    // the terminal discard.
    [[nodiscard]] RenderFrameNotice ReturnConsumer(const RenderFrameTicket& ticket) noexcept;

    // Reload commit: discard an admitted, unsubmitted snapshot of an older generation. Returns
    // whether one was discarded. Submitted frames finish their handoff.
    bool RevokeModule(uint64 activeGeneration) noexcept;
    // Stop: refuse further extraction and discard unsubmitted work.
    void CloseAdmission() noexcept;
    // Whether no slot has an owner.
    [[nodiscard]] bool IsDrained() const noexcept;

    [[nodiscard]] RenderFrameSlotState GetState(uint32 slot) const noexcept;
    [[nodiscard]] bool GetView(const RenderFrameTicket& ticket, RenderFrameView& outFrame) const noexcept;
    [[nodiscard]] RenderFrameOccupancy GetOccupancy() const noexcept;
    [[nodiscard]] LUDUS_INLINE const RenderFrameOccupancy& GetPeakOccupancy() const noexcept
    {
        return mPeak;
    }
    [[nodiscard]] LUDUS_INLINE RenderFrameDeferral GetLastDeferral() const noexcept
    {
        return mLastDeferral;
    }
    [[nodiscard]] LUDUS_INLINE uint64 GetDeferredCount() const noexcept
    {
        return mDeferredCount;
    }
    [[nodiscard]] LUDUS_INLINE const RenderFrameRejection& GetLastRejection() const noexcept
    {
        return mLastRejection;
    }
    [[nodiscard]] LUDUS_INLINE const RenderFrameIdentity& GetLastAccepted() const noexcept
    {
        return mLastAccepted;
    }
    [[nodiscard]] LUDUS_INLINE const RenderFramePresented& GetLastPresented() const noexcept
    {
        return mLastPresented;
    }

private:
    struct Slot final
    {
        RenderFrameSlotState State = RenderFrameSlotState::Free;
        uint32 Incarnation = 0;
        RenderFrameIdentity Identity;
        RenderFramePresentation Frame;
        uint64 LeaseSet = 0;
        uint64 PayloadBytes = 0;
        uint32 DrawCount = 0;
        uint32 LightCount = 0;
        uint32 ResourceCount = 0;
        bool HasCamera = false;
        bool HasLeaseSet = false;
        bool IsProducerComplete = false;
        bool HasDecision = false;
        bool IsConsumerReturned = false;
        game_api::RenderFrameCamera Camera;
        foundation::Array<game_api::RenderFrameDraw> Draws;
        foundation::Array<game_api::RenderFrameLight> Lights;
        foundation::Array<game_api::RenderFrameResource> Resources;
    };

    static game_api::Status writeCamera(game_api::RenderFrameSink* sink,
                                        uint64 token,
                                        const game_api::RenderFrameCamera* camera,
                                        uint32 recordBytes) noexcept;
    static game_api::Status appendResources(game_api::RenderFrameSink* sink,
                                            uint64 token,
                                            const game_api::RenderFrameResource* resources,
                                            uint32 count,
                                            uint32 recordBytes,
                                            uint32* outFirstIndex) noexcept;
    static game_api::Status appendDraws(game_api::RenderFrameSink* sink,
                                        uint64 token,
                                        const game_api::RenderFrameDraw* draws,
                                        uint32 count,
                                        uint32 recordBytes) noexcept;
    static game_api::Status appendLights(game_api::RenderFrameSink* sink,
                                         uint64 token,
                                         const game_api::RenderFrameLight* lights,
                                         uint32 count,
                                         uint32 recordBytes) noexcept;

    // The slot an open token writes, or null for a token that is not open.
    [[nodiscard]] Slot* findOpenSlot(uint64 token) noexcept;
    [[nodiscard]] Slot* findOccupant(const RenderFrameTicket& ticket, RenderFrameSlotState state) noexcept;
    [[nodiscard]] const Slot* findOccupant(const RenderFrameTicket& ticket, RenderFrameSlotState state) const noexcept;
    // One append as the module offered it, against the table it appends to.
    struct RecordAppend final
    {
        bool HasRecords = false;
        uint32 RecordBytes = 0;
        uint64 ExpectedRecordBytes = 0;
        uint64 CurrentCount = 0;
        uint32 Count = 0;
        uint32 Limit = 0;
        RenderFrameLimitKind Kind = RenderFrameLimitKind::None;
    };

    // A writer failure, before the pool attaches the extraction's identity.
    struct WriterFailure final
    {
        game_api::Status Status = game_api::Status::Ok;
        RenderFrameLimitKind Limit = RenderFrameLimitKind::None;
        uint64 Requested = 0;
        uint64 Allowed = 0;
    };

    // Keep the first failure of this extraction; later failures return it unchanged.
    [[nodiscard]] game_api::Status latch(const WriterFailure& failure) noexcept;
    // Check one append against its record size, pointer, count limit and the payload limit.
    [[nodiscard]] game_api::Status admitRecords(const Slot& slot, const RecordAppend& append) noexcept;
    void fillView(uint32 index, RenderFrameView& outFrame) const noexcept;
    // Release the slot's lease set, poison its records and mark it Free.
    void freeSlot(uint32 index) noexcept;
    void reclaimIfReturned(uint32 index) noexcept;
    void recordPeak() noexcept;

    foundation::StaticArray<Slot, RENDER_FRAME_SLOT_COUNT> mSlots{};
    game_api::RenderFrameLimits mLimits;
    RenderFrameLeaseObserver mObserver;
    RenderFrameRejection mLastRejection;
    RenderFrameRejection mLatched;
    RenderFrameIdentity mLastAccepted;
    RenderFramePresented mLastPresented;
    RenderFrameOccupancy mPeak;
    uint64 mSession = 0;
    uint64 mNextSequence = 1;
    uint64 mNextToken = 1;
    uint64 mOpenToken = 0;
    uint64 mLastFrameSequence = 0;
    uint64 mDeferredCount = 0;
    uint32 mOpenSlot = RENDER_FRAME_NO_SLOT;
    uint32 mNextIncarnation = 1;
    RenderFrameTicket mLastSubmitted;
    game_api::RenderFrameSink mSink;
    RenderFrameDeferral mLastDeferral = RenderFrameDeferral::None;
    bool mIsReserved = false;
    bool mIsClosed = false;
};
} // namespace ludus::runtime::game_host
