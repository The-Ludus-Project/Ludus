#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/memory/allocation_statistics.hpp>

#include <atomic>
#include <climits>
#include <mutex>

namespace ludus::foundation::memory_internal
{
inline constexpr usize MAX_ACTIVITY_LIVE_SLOTS = 8192;
inline constexpr usize MAX_LIVE_ENTRIES = MAX_ACTIVITY_LIVE_SLOTS / 2;
inline constexpr usize MAX_ACTIVITY_EVENTS = 16384;

enum class ActivityKind : uint8
{
    Allocate,
    Free,
    Failure,
};

enum class ActivityLoss : uint8
{
    None,
    JournalFull,
    TableFull,
    InvalidOwnership,
    Reentry,
    SequenceExhausted,
};

struct ActivityMetadata
{
    uint64 Ticks;
    uint64 Thread;
};

struct ActivityEvent
{
    ActivityMetadata Metadata;
    uintptr Address;
    usize Bytes;
    usize Alignment;
    uint64 Lifetime;
    AllocationDomainId Domain;
    AllocationSiteId Site;
    ActivityKind Kind;
    AllocationOwner Owner;
    uint64 Sequence;
};

using DomainSelection = uint64;
static_assert(MAX_ALLOCATION_DOMAINS <= sizeof(DomainSelection) * CHAR_BIT);

[[nodiscard]] constexpr DomainSelection GetDomainBit(AllocationDomainId domain) noexcept
{
    return DomainSelection{1} << (domain - 1);
}

struct ActivityJournal
{
    DomainSelection Selection = 0;
    uint64 FirstLostOperation = 0;
    usize Limit = 0;
    usize Count = 0;
    ActivityLoss Loss = ActivityLoss::None;
    ActivityEvent Events[MAX_ACTIVITY_EVENTS];
};

struct ObservationConfig
{
    usize LiveSlots;
    AllocationSiteId SiteCount;
    bool hasProvenBaseline;
};

// Private FoundationMemory/Profiling seam. Only the coordinator attaches a
// route, after joining whole operations on every selected domain.
class Observation final
{
public:
    using ReadMetadata = ActivityMetadata (*)() noexcept;

    Observation(const ObservationConfig& config, ReadMetadata readMetadata) noexcept;

    static void Attach(const AllocationDomain& domain, AllocationDomainId id, Observation& inoutObservation) noexcept;
    static void Detach(const AllocationDomain& domain) noexcept;

    void BeginJournal(ActivityJournal& inoutJournal) noexcept;
    void EndJournal() noexcept;

    void Record(ActivityKind kind,
                AllocationDomainId domain,
                void* pointerOrNull,
                usize bytes,
                usize alignment,
                AllocationSiteId site = 0,
                AllocationOwner owner = {}) noexcept;
    void MarkReentry() noexcept;

    [[nodiscard]] uint64 GetSequence() const noexcept;
    [[nodiscard]] ActivityLoss GetTableLoss() const noexcept;
    [[nodiscard]] usize CopyLive(DomainSelection selection,
                                 ActivityEvent (&outEntries)[MAX_LIVE_ENTRIES]) const noexcept;

private:
    void loseTable(ActivityLoss loss) noexcept;
    void loseJournal(ActivityLoss loss) noexcept;
    [[nodiscard]] bool updateLive(ActivityEvent& inoutEvent) noexcept;

    [[nodiscard]] usize findSlot(uintptr address) const noexcept;
    [[nodiscard]] usize getHome(uintptr address) const noexcept;
    [[nodiscard]] usize getDistance(usize home, usize index) const noexcept;
    [[nodiscard]] usize getNext(usize index) const noexcept;
    void removeSlot(usize index) noexcept;

    const usize mSlots;
    const AllocationSiteId mSiteCount;
    const bool mHasProvenBaseline;
    const ReadMetadata mReadMetadata;
    std::mutex mMutex;
    std::atomic<bool> mHasReentry{false};
    ActivityLoss mTableLoss = ActivityLoss::None;
    ActivityJournal* mJournalOrNull = nullptr;
    uint64 mSequence = 0;
    usize mLiveCount = 0;
    // Memory depends only on Base. These arrays are never resized and their
    // storage is obtained before any route is published.
    ActivityEvent mTable[MAX_ACTIVITY_LIVE_SLOTS]{};
};

// A recursion guard spans backend calls, accounting and detail publication.
// It owns no route and is never loaded on a counters-only operation.
class ObservationScope final
{
public:
    explicit ObservationScope(Observation& inoutObservation) noexcept;
    ~ObservationScope() noexcept;
    ObservationScope(const ObservationScope&) = delete;
    ObservationScope& operator=(const ObservationScope&) = delete;

    [[nodiscard]] bool IsOutermost() const noexcept;

private:
    bool mIsOutermost;
};

[[nodiscard]] const AllocationDomain& GetCaptureStorageDomain() noexcept;
} // namespace ludus::foundation::memory_internal
