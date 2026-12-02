#include "internal/observation.hpp"

// Thanks to the Perfetto heapprofd team for order-aware allocation tracking.
// See docs/architecture/memory-profiling-gems-review.md#modern-primary-source-cross-check.
// Ludus sequences detail publication and pointer lifetimes under one mutex
// with a fixed journal that is detached at a domain-wide safe point.
namespace ludus::foundation::memory_internal
{
namespace
{
constinit thread_local bool isInsideObservation = false;
}

Observation::Observation(const ObservationConfig& config, ReadMetadata readMetadata) noexcept
    : mSlots(config.LiveSlots), mSiteCount(config.SiteCount), mHasProvenBaseline(config.hasProvenBaseline),
      mReadMetadata(readMetadata)
{
}

void Observation::Attach(const AllocationDomain& domain, AllocationDomainId id, Observation& inoutObservation) noexcept
{
    domain.mObservationDomain = id;
    domain.mObservationOrNull = &inoutObservation;
}

void Observation::Detach(const AllocationDomain& domain) noexcept
{
    domain.mObservationOrNull = nullptr;
}

usize Observation::getHome(uintptr address) const noexcept
{
    // Mix away the predictable alignment bits before taking a bounded index.
    constexpr usize ALIGNMENT_SHIFT = 4;
    constexpr usize MIX_SHIFT = 11;
    return ((address >> ALIGNMENT_SHIFT) ^ (address >> MIX_SHIFT)) % mSlots;
}

usize Observation::getNext(usize index) const noexcept
{
    return index + 1 == mSlots ? 0 : index + 1;
}

usize Observation::getDistance(usize home, usize index) const noexcept
{
    return index >= home ? index - home : mSlots - home + index;
}

usize Observation::findSlot(uintptr address) const noexcept
{
    usize index = getHome(address);
    while (mTable[index].Address != 0 && mTable[index].Address != address)
    {
        index = getNext(index);
    }
    return index;
}

void Observation::removeSlot(usize index) noexcept
{
    usize hole = index;
    for (usize candidate = getNext(hole); mTable[candidate].Address != 0; candidate = getNext(candidate))
    {
        const usize home = getHome(mTable[candidate].Address);
        if (getDistance(home, hole) < getDistance(home, candidate))
        {
            mTable[hole] = mTable[candidate];
            hole = candidate;
        }
    }
    mTable[hole] = {};
    --mLiveCount;
}

void Observation::BeginJournal(ActivityJournal& inoutJournal) noexcept
{
    mJournalOrNull = &inoutJournal;
}

void Observation::EndJournal() noexcept
{
    if (mHasReentry.load(std::memory_order_relaxed) == true)
    {
        mJournalOrNull->Loss = ActivityLoss::Reentry;
        mJournalOrNull->FirstLostOperation = 0;
    }
    mJournalOrNull = nullptr;
}

void Observation::loseJournal(ActivityLoss loss) noexcept
{
    if (mJournalOrNull != nullptr && mJournalOrNull->Loss == ActivityLoss::None)
    {
        mJournalOrNull->Loss = loss;
        mJournalOrNull->FirstLostOperation = loss == ActivityLoss::SequenceExhausted ? 0 : mSequence;
    }
}

void Observation::loseTable(ActivityLoss loss) noexcept
{
    mTableLoss = loss;
    loseJournal(loss);
}

bool Observation::updateLive(ActivityEvent& inoutEvent) noexcept
{
    const usize index = findSlot(inoutEvent.Address);
    ActivityEvent& origin = mTable[index];
    if (inoutEvent.Kind == ActivityKind::Allocate)
    {
        if (origin.Address != 0)
        {
            loseTable(ActivityLoss::InvalidOwnership);
            return false;
        }
        if (mLiveCount == mSlots / 2)
        {
            loseTable(ActivityLoss::TableFull);
            return false;
        }
        inoutEvent.Lifetime = mSequence;
        origin = inoutEvent;
        ++mLiveCount;
        return true;
    }
    if (inoutEvent.Bytes == 0 || inoutEvent.Alignment == 0 ||
        (inoutEvent.Alignment & (inoutEvent.Alignment - 1)) != 0 || (origin.Address == 0 && mHasProvenBaseline == true))
    {
        loseTable(ActivityLoss::InvalidOwnership);
        return false;
    }
    if (origin.Address != 0)
    {
        if (origin.Domain != inoutEvent.Domain || origin.Bytes != inoutEvent.Bytes ||
            origin.Alignment != inoutEvent.Alignment)
        {
            loseTable(ActivityLoss::InvalidOwnership);
            return false;
        }
        inoutEvent.Lifetime = origin.Lifetime;
        inoutEvent.Site = origin.Site;
        inoutEvent.Owner = origin.Owner;
        removeSlot(index);
    }
    return true;
}

void Observation::Record(ActivityKind kind,
                         AllocationDomainId domain,
                         void* pointerOrNull,
                         usize bytes,
                         usize alignment,
                         AllocationSiteId site,
                         AllocationOwner owner) noexcept
{
    const ActivityMetadata metadata = mReadMetadata();
    const std::lock_guard<std::mutex> lock(mMutex);
    if (mHasReentry.load(std::memory_order_relaxed) == true)
    {
        return;
    }
    constexpr uint64 SEQUENCE_LIMIT = static_cast<uint64>(-1);
    if (mSequence == SEQUENCE_LIMIT)
    {
        loseTable(ActivityLoss::SequenceExhausted);
        return;
    }
    ++mSequence;
    const bool isSelected = mJournalOrNull != nullptr && (mJournalOrNull->Selection & GetDomainBit(domain)) != 0;
    if (isSelected == true && mJournalOrNull->Count == mJournalOrNull->Limit)
    {
        loseJournal(ActivityLoss::JournalFull);
    }
    if (mTableLoss != ActivityLoss::None ||
        (mHasProvenBaseline == false && (mJournalOrNull == nullptr || mJournalOrNull->Loss != ActivityLoss::None)))
    {
        return;
    }
    if ((owner.Id <= PROCESS_LIFETIME_ALLOCATION_OWNER.Id) != (owner.Generation == 0) || kind == ActivityKind::Failure)
    {
        owner = {};
    }
    ActivityEvent event =
    {
        .Metadata = metadata,
        .Address = reinterpret_cast<uintptr>(pointerOrNull),
        .Bytes = bytes,
        .Alignment = alignment,
        .Lifetime = 0,
        .Domain = domain,
        .Site = site <= mSiteCount ? site : 0,
        .Kind = kind,
        .Owner = owner,
        .Sequence = mSequence,
    };
    if (kind != ActivityKind::Failure && updateLive(event) == false)
    {
        return;
    }
    if (isSelected == true && mJournalOrNull->Loss == ActivityLoss::None)
    {
        mJournalOrNull->Events[mJournalOrNull->Count++] = event;
    }
}

void Observation::MarkReentry() noexcept
{
    mHasReentry.store(true, std::memory_order_relaxed);
}

uint64 Observation::GetSequence() const noexcept
{
    return mSequence;
}

ActivityLoss Observation::GetTableLoss() const noexcept
{
    return mHasReentry.load(std::memory_order_relaxed) == true ? ActivityLoss::Reentry : mTableLoss;
}

usize Observation::CopyLive(DomainSelection selection, ActivityEvent (&outEntries)[MAX_LIVE_ENTRIES]) const noexcept
{
    usize count = 0;
    for (usize index = 0; index < mSlots; ++index)
    {
        const ActivityEvent& entry = mTable[index];
        if (entry.Address != 0 && (GetDomainBit(entry.Domain) & selection) != 0)
        {
            outEntries[count++] = entry;
        }
    }
    return count;
}

ObservationScope::ObservationScope(Observation& inoutObservation) noexcept : mIsOutermost(isInsideObservation == false)
{
    if (mIsOutermost == true)
    {
        isInsideObservation = true;
    }
    else
    {
        inoutObservation.MarkReentry();
    }
}

ObservationScope::~ObservationScope() noexcept
{
    if (mIsOutermost == true)
    {
        isInsideObservation = false;
    }
}

bool ObservationScope::IsOutermost() const noexcept
{
    return mIsOutermost;
}
} // namespace ludus::foundation::memory_internal
