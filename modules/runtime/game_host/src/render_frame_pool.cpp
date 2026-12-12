// Host-owned RenderFrame snapshot slots (ADR 0028). See internal/render_frame_pool.h for the contract.
#include "internal/render_frame_pool.h"

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/borrowed_view.hpp>

#include <cstring>

namespace ludus::runtime::game_host
{
namespace
{
using game_api::Status;
using ludus::foundation::usize;

[[nodiscard]] bool IsLimitInRange(uint64 value, uint64 maximum) noexcept
{
    return value != 0 && value <= maximum;
}

[[nodiscard]] bool AreLimitsValid(const game_api::RenderFrameLimits& limits) noexcept
{
    return IsLimitInRange(limits.Cameras, game_api::MAX_RENDER_FRAME_CAMERAS) &&
           IsLimitInRange(limits.Draws, game_api::MAX_RENDER_FRAME_DRAWS) &&
           IsLimitInRange(limits.Lights, game_api::MAX_RENDER_FRAME_LIGHTS) &&
           IsLimitInRange(limits.Resources, game_api::MAX_RENDER_FRAME_RESOURCES) &&
           IsLimitInRange(limits.PayloadBytes, game_api::MAX_RENDER_FRAME_PAYLOAD_BYTES);
}

template <typename RecordType>
[[nodiscard]] bool ReserveRecords(foundation::Array<RecordType>& inoutRecords, uint32 count) noexcept
{
    inoutRecords.Clear();
    return inoutRecords.TryEnsureCapacity(count);
}

// Overwrite every reserved record byte, so a reader holding a reclaimed view sees poison, not old values.
template <typename RecordType>
void PoisonRecords(foundation::Array<RecordType>& inoutRecords) noexcept
{
    inoutRecords.Clear();
    if (inoutRecords.GetCapacity() != 0)
    {
        std::memset(static_cast<void*>(inoutRecords.GetData()),
                    RENDER_FRAME_POISON_BYTE,
                    inoutRecords.GetCapacity() * sizeof(RecordType));
    }
}

template <typename RecordType>
void FreeRecords(foundation::Array<RecordType>& inoutRecords) noexcept
{
    foundation::Array<RecordType> empty;
    inoutRecords.Swap(empty);
}
} // namespace

RenderFramePool::~RenderFramePool() noexcept
{
    Release();
}

bool RenderFramePool::Reserve(const game_api::RenderFrameLimits& limits,
                              uint64 session,
                              const RenderFrameLeaseObserver& observer) noexcept
{
    if (mIsReserved == true || session == 0 || AreLimitsValid(limits) == false)
    {
        return false;
    }
    for (Slot& slot : mSlots)
    {
        if (ReserveRecords(slot.Draws, limits.Draws) == false || ReserveRecords(slot.Lights, limits.Lights) == false ||
            ReserveRecords(slot.Resources, limits.Resources) == false)
        {
            for (Slot& reserved : mSlots)
            {
                FreeRecords(reserved.Draws);
                FreeRecords(reserved.Lights);
                FreeRecords(reserved.Resources);
            }
            return false;
        }
    }
    mLimits = limits;
    mObserver = observer;
    mSession = session;
    mSink.PoolOrNull = this;
    mIsReserved = true;
    mIsClosed = false;
    return true;
}

void RenderFramePool::Release() noexcept
{
    if (mIsReserved == false)
    {
        return;
    }
    mOpenToken = 0;
    mOpenSlot = RENDER_FRAME_NO_SLOT;
    for (uint32 i = 0; i < RENDER_FRAME_SLOT_COUNT; ++i)
    {
        if (mSlots[i].State != RenderFrameSlotState::Free)
        {
            freeSlot(i);
        }
        FreeRecords(mSlots[i].Draws);
        FreeRecords(mSlots[i].Lights);
        FreeRecords(mSlots[i].Resources);
    }
    mSink.PoolOrNull = nullptr;
    mIsReserved = false;
    mIsClosed = true;
}

RenderFrameOffer RenderFramePool::BeginExtraction(uint64 moduleGeneration,
                                                  uint64 contentGeneration,
                                                  game_api::RenderFrameWriter& outWriter) noexcept
{
    if (mIsReserved == false || mIsClosed == true)
    {
        return RenderFrameOffer::Closed;
    }
    RenderFrameDeferral deferral = RenderFrameDeferral::None;
    uint32 freeIndex = RENDER_FRAME_NO_SLOT;
    for (uint32 i = 0; i < RENDER_FRAME_SLOT_COUNT; ++i)
    {
        const RenderFrameSlotState state = mSlots[i].State;
        if (state == RenderFrameSlotState::Writing || state == RenderFrameSlotState::Sealed)
        {
            deferral = RenderFrameDeferral::AdmissionOpen;
        }
        else if (state == RenderFrameSlotState::Ready && deferral == RenderFrameDeferral::None)
        {
            deferral = RenderFrameDeferral::ReadyOccupied;
        }
        else if (state == RenderFrameSlotState::Free && freeIndex == RENDER_FRAME_NO_SLOT)
        {
            freeIndex = i;
        }
    }
    if (deferral == RenderFrameDeferral::None && freeIndex == RENDER_FRAME_NO_SLOT)
    {
        deferral = RenderFrameDeferral::SlotsOccupied;
    }
    if (deferral != RenderFrameDeferral::None)
    {
        mLastDeferral = deferral;
        ++mDeferredCount;
        return RenderFrameOffer::Deferred;
    }

    Slot& slot = mSlots[freeIndex];
    slot.State = RenderFrameSlotState::Writing;
    slot.Incarnation = mNextIncarnation++;
    slot.Identity =
    {
        .Session = mSession,
        .ModuleGeneration = moduleGeneration,
        .ContentGeneration = contentGeneration,
        .Sequence = mNextSequence++,
    };
    slot.Frame = {};
    slot.LeaseSet = 0;
    slot.PayloadBytes = 0;
    slot.DrawCount = 0;
    slot.LightCount = 0;
    slot.ResourceCount = 0;
    slot.HasCamera = false;
    slot.HasLeaseSet = false;
    slot.IsProducerComplete = false;
    slot.HasDecision = false;
    slot.IsConsumerReturned = false;
    slot.Camera = {};
    slot.Draws.Clear();
    slot.Lights.Clear();
    slot.Resources.Clear();

    mOpenSlot = freeIndex;
    mOpenToken = mNextToken++;
    mLatched = { .Identity = slot.Identity };
    mLastDeferral = RenderFrameDeferral::None;
    recordPeak();

    outWriter = {};
    outWriter.StructSize = static_cast<uint32>(sizeof(game_api::RenderFrameWriter));
    outWriter.Version = game_api::RENDER_FRAME_VERSION;
    outWriter.SinkOrNull = &mSink;
    outWriter.Token = mOpenToken;
    outWriter.ContentGeneration = contentGeneration;
    outWriter.Limits = mLimits;
    outWriter.SetCamera = &RenderFramePool::writeCamera;
    outWriter.AppendResources = &RenderFramePool::appendResources;
    outWriter.AppendDraws = &RenderFramePool::appendDraws;
    outWriter.AppendLights = &RenderFramePool::appendLights;
    return RenderFrameOffer::Opened;
}

Status RenderFramePool::EndExtraction(Status extractionStatus, RenderFrameView& outFrame) noexcept
{
    if (mOpenToken == 0 || mOpenSlot == RENDER_FRAME_NO_SLOT)
    {
        return Status::StaleRevision;
    }
    const uint32 index = mOpenSlot;
    // Close the writer before anything else, so no later call with this token can reach the slot.
    mOpenToken = 0;
    mOpenSlot = RENDER_FRAME_NO_SLOT;

    Slot& slot = mSlots[index];
    RenderFrameRejection rejection = mLatched;
    if (rejection.Status == Status::Ok && extractionStatus != Status::Ok)
    {
        rejection.Status = extractionStatus;
    }
    if (rejection.Status == Status::Ok && slot.HasCamera == false)
    {
        rejection.Status = Status::InvalidArgument;
        rejection.Limit = RenderFrameLimitKind::Cameras;
        rejection.Requested = 0;
        rejection.Allowed = mLimits.Cameras;
    }
    if (rejection.Status != Status::Ok)
    {
        rejection.Identity = slot.Identity;
        mLastRejection = rejection;
        freeSlot(index);
        return rejection.Status;
    }
    slot.State = RenderFrameSlotState::Sealed;
    recordPeak();
    fillView(index, outFrame);
    return Status::Ok;
}

bool RenderFramePool::AcceptSealed(const RenderFrameTicket& ticket, uint64 leaseSet) noexcept
{
    Slot* slotOrNull = findOccupant(ticket, RenderFrameSlotState::Sealed);
    if (slotOrNull == nullptr)
    {
        return false;
    }
    slotOrNull->State = RenderFrameSlotState::Ready;
    slotOrNull->LeaseSet = leaseSet;
    slotOrNull->HasLeaseSet = true;
    // All bytes and leases are owned now, so this snapshot is the last accepted drawable.
    mLastAccepted = slotOrNull->Identity;
    recordPeak();
    return true;
}

bool RenderFramePool::DiscardSealed(const RenderFrameTicket& ticket) noexcept
{
    if (findOccupant(ticket, RenderFrameSlotState::Sealed) == nullptr)
    {
        return false;
    }
    freeSlot(ticket.Slot);
    return true;
}

bool RenderFramePool::CanSubmit() const noexcept
{
    if (mIsClosed == true)
    {
        return false;
    }
    bool hasReady = false;
    for (const Slot& slot : mSlots)
    {
        hasReady = hasReady || slot.State == RenderFrameSlotState::Ready;
    }
    if (hasReady == false)
    {
        return false;
    }
    // The previous submission must have its viewport decision, or have left the pool entirely.
    const Slot* previousOrNull = findOccupant(mLastSubmitted, RenderFrameSlotState::Submitted);
    return previousOrNull == nullptr || previousOrNull->HasDecision == true;
}

bool RenderFramePool::GetReady(RenderFrameView& outFrame) const noexcept
{
    for (uint32 i = 0; i < RENDER_FRAME_SLOT_COUNT; ++i)
    {
        if (mSlots[i].State == RenderFrameSlotState::Ready)
        {
            fillView(i, outFrame);
            return true;
        }
    }
    return false;
}

bool RenderFramePool::MarkSubmitted(const RenderFrameTicket& ticket, const RenderFramePresentation& frame) noexcept
{
    Slot* slotOrNull = findOccupant(ticket, RenderFrameSlotState::Ready);
    if (slotOrNull == nullptr || CanSubmit() == false || frame.FrameSequence <= mLastFrameSequence)
    {
        return false;
    }
    slotOrNull->State = RenderFrameSlotState::Submitted;
    slotOrNull->Frame = frame;
    mLastFrameSequence = frame.FrameSequence;
    mLastSubmitted = ticket;
    return true;
}

bool RenderFramePool::DiscardReady(const RenderFrameTicket& ticket) noexcept
{
    if (findOccupant(ticket, RenderFrameSlotState::Ready) == nullptr)
    {
        return false;
    }
    freeSlot(ticket.Slot);
    return true;
}

RenderFrameNotice RenderFramePool::CompleteProducer(const RenderFrameTicket& ticket) noexcept
{
    Slot* slotOrNull = findOccupant(ticket, RenderFrameSlotState::Submitted);
    if (slotOrNull == nullptr)
    {
        return RenderFrameNotice::Stale;
    }
    if (slotOrNull->IsProducerComplete == true)
    {
        return RenderFrameNotice::Duplicate;
    }
    slotOrNull->IsProducerComplete = true;
    reclaimIfReturned(ticket.Slot);
    return RenderFrameNotice::Applied;
}

RenderFrameNotice RenderFramePool::AcknowledgePresentation(const RenderFrameTicket& ticket) noexcept
{
    Slot* slotOrNull = findOccupant(ticket, RenderFrameSlotState::Submitted);
    if (slotOrNull == nullptr || slotOrNull->IsConsumerReturned == true)
    {
        return RenderFrameNotice::Stale;
    }
    if (slotOrNull->HasDecision == true)
    {
        return RenderFrameNotice::Duplicate;
    }
    slotOrNull->HasDecision = true;
    // Only a compositor submission advances the last presented frame, and never backwards.
    if (mLastPresented.IsValid == false || slotOrNull->Frame.FrameSequence > mLastPresented.Frame.FrameSequence)
    {
        mLastPresented = { .IsValid = true, .Frame = slotOrNull->Frame, .Snapshot = slotOrNull->Identity };
    }
    return RenderFrameNotice::Applied;
}

RenderFrameNotice RenderFramePool::DiscardPresentation(const RenderFrameTicket& ticket) noexcept
{
    Slot* slotOrNull = findOccupant(ticket, RenderFrameSlotState::Submitted);
    if (slotOrNull == nullptr || slotOrNull->IsConsumerReturned == true)
    {
        return RenderFrameNotice::Stale;
    }
    if (slotOrNull->HasDecision == true)
    {
        return RenderFrameNotice::Duplicate;
    }
    slotOrNull->HasDecision = true;
    return RenderFrameNotice::Applied;
}

RenderFrameNotice RenderFramePool::ReturnConsumer(const RenderFrameTicket& ticket) noexcept
{
    Slot* slotOrNull = findOccupant(ticket, RenderFrameSlotState::Submitted);
    if (slotOrNull == nullptr)
    {
        return RenderFrameNotice::Stale;
    }
    if (slotOrNull->IsConsumerReturned == true)
    {
        return RenderFrameNotice::Duplicate;
    }
    slotOrNull->IsConsumerReturned = true;
    slotOrNull->HasDecision = true;
    reclaimIfReturned(ticket.Slot);
    return RenderFrameNotice::Applied;
}

bool RenderFramePool::RevokeModule(uint64 activeGeneration) noexcept
{
    bool hasDiscarded = false;
    for (uint32 i = 0; i < RENDER_FRAME_SLOT_COUNT; ++i)
    {
        const Slot& slot = mSlots[i];
        if (slot.State == RenderFrameSlotState::Ready && slot.Identity.ModuleGeneration < activeGeneration)
        {
            freeSlot(i);
            hasDiscarded = true;
        }
    }
    return hasDiscarded;
}

void RenderFramePool::CloseAdmission() noexcept
{
    if (mIsReserved == false)
    {
        return;
    }
    mIsClosed = true;
    mOpenToken = 0;
    mOpenSlot = RENDER_FRAME_NO_SLOT;
    for (uint32 i = 0; i < RENDER_FRAME_SLOT_COUNT; ++i)
    {
        if (mSlots[i].State != RenderFrameSlotState::Free && mSlots[i].State != RenderFrameSlotState::Submitted)
        {
            freeSlot(i);
        }
    }
}

bool RenderFramePool::IsDrained() const noexcept
{
    for (const Slot& slot : mSlots)
    {
        if (slot.State != RenderFrameSlotState::Free)
        {
            return false;
        }
    }
    return true;
}

RenderFrameSlotState RenderFramePool::GetState(uint32 slot) const noexcept
{
    return slot < RENDER_FRAME_SLOT_COUNT ? mSlots[slot].State : RenderFrameSlotState::Free;
}

bool RenderFramePool::GetView(const RenderFrameTicket& ticket, RenderFrameView& outFrame) const noexcept
{
    if (ticket.Slot >= RENDER_FRAME_SLOT_COUNT)
    {
        return false;
    }
    const Slot& slot = mSlots[ticket.Slot];
    if (slot.Incarnation != ticket.Incarnation || slot.State == RenderFrameSlotState::Free ||
        slot.State == RenderFrameSlotState::Writing)
    {
        return false;
    }
    fillView(ticket.Slot, outFrame);
    return true;
}

RenderFrameOccupancy RenderFramePool::GetOccupancy() const noexcept
{
    RenderFrameOccupancy occupancy;
    for (const Slot& slot : mSlots)
    {
        if (slot.State == RenderFrameSlotState::Free)
        {
            continue;
        }
        ++occupancy.Slots;
        occupancy.LeaseSets += slot.HasLeaseSet == true ? 1 : 0;
        occupancy.PayloadBytes += slot.PayloadBytes;
    }
    return occupancy;
}

Status RenderFramePool::writeCamera(game_api::RenderFrameSink* sink,
                                    uint64 token,
                                    const game_api::RenderFrameCamera* camera,
                                    uint32 recordBytes) noexcept
{
    RenderFramePool* poolOrNull = sink != nullptr ? sink->PoolOrNull : nullptr;
    Slot* slotOrNull = poolOrNull != nullptr ? poolOrNull->findOpenSlot(token) : nullptr;
    if (slotOrNull == nullptr)
    {
        return Status::StaleRevision;
    }
    RenderFramePool& pool = *poolOrNull;
    if (pool.mLatched.Status != Status::Ok)
    {
        return pool.mLatched.Status;
    }
    if (slotOrNull->HasCamera == true)
    {
        return pool.latch(
        {
            .Status = Status::InvalidArgument,
            .Limit = RenderFrameLimitKind::Cameras,
            .Requested = 2,
            .Allowed = pool.mLimits.Cameras,
        });
    }
    const Status admitted = pool.admitRecords(*slotOrNull,
                                              {
                                                  .HasRecords = camera != nullptr,
                                                  .RecordBytes = recordBytes,
                                                  .ExpectedRecordBytes = sizeof(game_api::RenderFrameCamera),
                                                  .CurrentCount = 0,
                                                  .Count = 1,
                                                  .Limit = pool.mLimits.Cameras,
                                                  .Kind = RenderFrameLimitKind::Cameras,
                                              });
    if (admitted != Status::Ok)
    {
        return admitted;
    }
    std::memcpy(&slotOrNull->Camera, camera, sizeof(game_api::RenderFrameCamera));
    slotOrNull->HasCamera = true;
    slotOrNull->PayloadBytes += sizeof(game_api::RenderFrameCamera);
    return Status::Ok;
}

Status RenderFramePool::appendResources(game_api::RenderFrameSink* sink,
                                        uint64 token,
                                        const game_api::RenderFrameResource* resources,
                                        uint32 count,
                                        uint32 recordBytes,
                                        uint32* outFirstIndex) noexcept
{
    RenderFramePool* poolOrNull = sink != nullptr ? sink->PoolOrNull : nullptr;
    Slot* slotOrNull = poolOrNull != nullptr ? poolOrNull->findOpenSlot(token) : nullptr;
    if (slotOrNull == nullptr)
    {
        return Status::StaleRevision;
    }
    RenderFramePool& pool = *poolOrNull;
    if (pool.mLatched.Status != Status::Ok)
    {
        return pool.mLatched.Status;
    }
    if (outFirstIndex == nullptr)
    {
        return pool.latch({ .Status = Status::InvalidArgument });
    }
    const Status admitted = pool.admitRecords(*slotOrNull,
                                              {
                                                  .HasRecords = resources != nullptr,
                                                  .RecordBytes = recordBytes,
                                                  .ExpectedRecordBytes = sizeof(game_api::RenderFrameResource),
                                                  .CurrentCount = slotOrNull->ResourceCount,
                                                  .Count = count,
                                                  .Limit = pool.mLimits.Resources,
                                                  .Kind = RenderFrameLimitKind::Resources,
                                              });
    if (admitted != Status::Ok)
    {
        return admitted;
    }
    *outFirstIndex = slotOrNull->ResourceCount;
    if (count != 0)
    {
        static_cast<void>(slotOrNull->Resources.TryAddRange({resources, count}));
    }
    slotOrNull->ResourceCount += count;
    slotOrNull->PayloadBytes += uint64{count} * sizeof(game_api::RenderFrameResource);
    return Status::Ok;
}

Status RenderFramePool::appendDraws(game_api::RenderFrameSink* sink,
                                    uint64 token,
                                    const game_api::RenderFrameDraw* draws,
                                    uint32 count,
                                    uint32 recordBytes) noexcept
{
    RenderFramePool* poolOrNull = sink != nullptr ? sink->PoolOrNull : nullptr;
    Slot* slotOrNull = poolOrNull != nullptr ? poolOrNull->findOpenSlot(token) : nullptr;
    if (slotOrNull == nullptr)
    {
        return Status::StaleRevision;
    }
    RenderFramePool& pool = *poolOrNull;
    if (pool.mLatched.Status != Status::Ok)
    {
        return pool.mLatched.Status;
    }
    const Status admitted = pool.admitRecords(*slotOrNull,
                                              {
                                                  .HasRecords = draws != nullptr,
                                                  .RecordBytes = recordBytes,
                                                  .ExpectedRecordBytes = sizeof(game_api::RenderFrameDraw),
                                                  .CurrentCount = slotOrNull->DrawCount,
                                                  .Count = count,
                                                  .Limit = pool.mLimits.Draws,
                                                  .Kind = RenderFrameLimitKind::Draws,
                                              });
    if (admitted != Status::Ok)
    {
        return admitted;
    }
    if (count != 0)
    {
        static_cast<void>(slotOrNull->Draws.TryAddRange({draws, count}));
    }
    slotOrNull->DrawCount += count;
    slotOrNull->PayloadBytes += uint64{count} * sizeof(game_api::RenderFrameDraw);
    return Status::Ok;
}

Status RenderFramePool::appendLights(game_api::RenderFrameSink* sink,
                                     uint64 token,
                                     const game_api::RenderFrameLight* lights,
                                     uint32 count,
                                     uint32 recordBytes) noexcept
{
    RenderFramePool* poolOrNull = sink != nullptr ? sink->PoolOrNull : nullptr;
    Slot* slotOrNull = poolOrNull != nullptr ? poolOrNull->findOpenSlot(token) : nullptr;
    if (slotOrNull == nullptr)
    {
        return Status::StaleRevision;
    }
    RenderFramePool& pool = *poolOrNull;
    if (pool.mLatched.Status != Status::Ok)
    {
        return pool.mLatched.Status;
    }
    const Status admitted = pool.admitRecords(*slotOrNull,
                                              {
                                                  .HasRecords = lights != nullptr,
                                                  .RecordBytes = recordBytes,
                                                  .ExpectedRecordBytes = sizeof(game_api::RenderFrameLight),
                                                  .CurrentCount = slotOrNull->LightCount,
                                                  .Count = count,
                                                  .Limit = pool.mLimits.Lights,
                                                  .Kind = RenderFrameLimitKind::Lights,
                                              });
    if (admitted != Status::Ok)
    {
        return admitted;
    }
    if (count != 0)
    {
        static_cast<void>(slotOrNull->Lights.TryAddRange({lights, count}));
    }
    slotOrNull->LightCount += count;
    slotOrNull->PayloadBytes += uint64{count} * sizeof(game_api::RenderFrameLight);
    return Status::Ok;
}

RenderFramePool::Slot* RenderFramePool::findOpenSlot(uint64 token) noexcept
{
    if (mOpenToken == 0 || token != mOpenToken || mOpenSlot >= RENDER_FRAME_SLOT_COUNT)
    {
        return nullptr;
    }
    Slot& slot = mSlots[mOpenSlot];
    return slot.State == RenderFrameSlotState::Writing ? &slot : nullptr;
}

RenderFramePool::Slot* RenderFramePool::findOccupant(const RenderFrameTicket& ticket,
                                                     RenderFrameSlotState state) noexcept
{
    if (ticket.Slot >= RENDER_FRAME_SLOT_COUNT || ticket.Incarnation == 0)
    {
        return nullptr;
    }
    Slot& slot = mSlots[ticket.Slot];
    return slot.Incarnation == ticket.Incarnation && slot.State == state ? &slot : nullptr;
}

const RenderFramePool::Slot* RenderFramePool::findOccupant(const RenderFrameTicket& ticket,
                                                           RenderFrameSlotState state) const noexcept
{
    if (ticket.Slot >= RENDER_FRAME_SLOT_COUNT || ticket.Incarnation == 0)
    {
        return nullptr;
    }
    const Slot& slot = mSlots[ticket.Slot];
    return slot.Incarnation == ticket.Incarnation && slot.State == state ? &slot : nullptr;
}

Status RenderFramePool::latch(const WriterFailure& failure) noexcept
{
    if (mLatched.Status == Status::Ok)
    {
        mLatched.Status = failure.Status;
        mLatched.Limit = failure.Limit;
        mLatched.Requested = failure.Requested;
        mLatched.Allowed = failure.Allowed;
    }
    return mLatched.Status;
}

Status RenderFramePool::admitRecords(const Slot& slot, const RecordAppend& append) noexcept
{
    if (append.RecordBytes != append.ExpectedRecordBytes)
    {
        return latch(
        {
            .Status = Status::IncompatibleAbi,
            .Requested = append.RecordBytes,
            .Allowed = append.ExpectedRecordBytes,
        });
    }
    if (append.HasRecords == false && append.Count != 0)
    {
        return latch({ .Status = Status::InvalidArgument });
    }
    // Every operand is at most 32 bits wide, so these 64-bit sums and products cannot wrap.
    const uint64 requestedCount = append.CurrentCount + append.Count;
    if (requestedCount > append.Limit)
    {
        return latch(
        {
            .Status = Status::OutOfRange,
            .Limit = append.Kind,
            .Requested = requestedCount,
            .Allowed = append.Limit,
        });
    }
    const uint64 requestedBytes = slot.PayloadBytes + (uint64{append.Count} * append.ExpectedRecordBytes);
    if (requestedBytes > mLimits.PayloadBytes)
    {
        return latch(
        {
            .Status = Status::OutOfRange,
            .Limit = RenderFrameLimitKind::PayloadBytes,
            .Requested = requestedBytes,
            .Allowed = mLimits.PayloadBytes,
        });
    }
    return Status::Ok;
}

void RenderFramePool::fillView(uint32 index, RenderFrameView& outFrame) const noexcept
{
    const Slot& slot = mSlots[index];
    outFrame =
    {
        .Ticket = { .Slot = index, .Incarnation = slot.Incarnation },
        .Identity = slot.Identity,
        .CameraOrNull = slot.HasCamera == true ? &slot.Camera : nullptr,
        .DrawsOrNull = slot.Draws.GetData(),
        .LightsOrNull = slot.Lights.GetData(),
        .ResourcesOrNull = slot.Resources.GetData(),
        .DrawCount = slot.DrawCount,
        .LightCount = slot.LightCount,
        .ResourceCount = slot.ResourceCount,
        .PayloadBytes = slot.PayloadBytes,
    };
}

void RenderFramePool::freeSlot(uint32 index) noexcept
{
    Slot& slot = mSlots[index];
    if (slot.HasLeaseSet == true && mObserver.ReleaseOrNull != nullptr)
    {
        const RenderFrameTicket ticket = { .Slot = index, .Incarnation = slot.Incarnation };
        mObserver.ReleaseOrNull(mObserver.ContextOrNull, ticket, slot.Identity, slot.LeaseSet);
    }
    PoisonRecords(slot.Draws);
    PoisonRecords(slot.Lights);
    PoisonRecords(slot.Resources);
    std::memset(static_cast<void*>(&slot.Camera), RENDER_FRAME_POISON_BYTE, sizeof(slot.Camera));
    slot.State = RenderFrameSlotState::Free;
    slot.LeaseSet = 0;
    slot.HasLeaseSet = false;
    slot.HasCamera = false;
    slot.PayloadBytes = 0;
    slot.DrawCount = 0;
    slot.LightCount = 0;
    slot.ResourceCount = 0;
    // Incarnation stays, so a late ticket for the old occupant keeps failing until the slot is reused,
    // and afterwards names an incarnation the new occupant does not have.
}

void RenderFramePool::reclaimIfReturned(uint32 index) noexcept
{
    const Slot& slot = mSlots[index];
    if (slot.State == RenderFrameSlotState::Submitted && slot.IsProducerComplete == true &&
        slot.IsConsumerReturned == true)
    {
        freeSlot(index);
    }
}

void RenderFramePool::recordPeak() noexcept
{
    const RenderFrameOccupancy occupancy = GetOccupancy();
    mPeak.Slots = occupancy.Slots > mPeak.Slots ? occupancy.Slots : mPeak.Slots;
    mPeak.LeaseSets = occupancy.LeaseSets > mPeak.LeaseSets ? occupancy.LeaseSets : mPeak.LeaseSets;
    mPeak.PayloadBytes = occupancy.PayloadBytes > mPeak.PayloadBytes ? occupancy.PayloadBytes : mPeak.PayloadBytes;
}
} // namespace ludus::runtime::game_host
