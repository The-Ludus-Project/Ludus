#include "internal/memory_capture.hpp"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/profiling/clock.hpp>

namespace ludus::foundation::profiling::internal
{
namespace
{
struct LiveTotals
{
    usize Bytes = 0;
    usize Blocks = 0;
    bool hasOverflow = false;
};
} // namespace

bool SampleMemoryCheckpoint(const memory_internal::Observation& recorder,
                            memory_internal::DomainSelection selection,
                            BorrowedView<const CapturedDomain> domains,
                            memory_internal::DomainSelection& inoutMismatchedDomains,
                            MemoryCheckpoint& outCheckpoint) noexcept
{
    using memory_internal::ActivityEvent;
    using memory_internal::ActivityLoss;
    outCheckpoint.Ticks = NowTicks();
    outCheckpoint.Sequence = recorder.GetSequence();
    outCheckpoint.TableLoss = recorder.GetTableLoss();
    outCheckpoint.EntryCount = 0;
    if (outCheckpoint.TableLoss == ActivityLoss::None)
    {
        outCheckpoint.EntryCount = recorder.CopyLive(selection, outCheckpoint.Entries.mData);
    }

    StaticArray<LiveTotals, MAX_ALLOCATION_DOMAINS> totals{};
    for (usize index = 0; index < outCheckpoint.EntryCount; ++index)
    {
        const ActivityEvent& entry = outCheckpoint.Entries[index];
        LiveTotals& total = totals[entry.Domain - 1];
        total.hasOverflow = TryAdd(total.Bytes, entry.Bytes, total.Bytes) == false || total.hasOverflow == true;
        ++total.Blocks;
    }

    bool isExact = true;
    memory_internal::DomainSelection exactDomains = 0;
    for (usize index = 0; index < domains.GetSize(); ++index)
    {
        const RegisteredAllocationDomain& domain = domains[index].Definition;
        const LiveTotals& total = totals[domain.Id - 1];
        const memory_internal::DomainSelection bit = memory_internal::GetDomainBit(domain.Id);
        CheckpointDomain& sample = outCheckpoint.Domains[index];
        sample.Counters = GetAllocationStatistics(*domain.DomainOrNull);
        if (outCheckpoint.TableLoss != ActivityLoss::None)
        {
            sample.Validity = CheckpointValidity::TableLost;
        }
        else if (sample.Counters.Validity != AccountingValidity::Valid)
        {
            sample.Validity = CheckpointValidity::InvalidCounters;
        }
        else if ((inoutMismatchedDomains & bit) != 0 || total.hasOverflow == true ||
                 total.Bytes != sample.Counters.LiveRequestedBytes || total.Blocks != sample.Counters.LiveBlocks)
        {
            sample.Validity = CheckpointValidity::CounterMismatch;
            inoutMismatchedDomains |= bit;
        }
        else
        {
            sample.Validity = CheckpointValidity::Exact;
            exactDomains |= bit;
            continue;
        }
        isExact = false;
    }

    if (isExact == false)
    {
        usize retained = 0;
        for (usize index = 0; index < outCheckpoint.EntryCount; ++index)
        {
            const ActivityEvent& entry = outCheckpoint.Entries[index];
            if ((memory_internal::GetDomainBit(entry.Domain) & exactDomains) != 0)
            {
                outCheckpoint.Entries[retained++] = entry;
            }
        }
        outCheckpoint.EntryCount = retained;
    }
    return isExact;
}
} // namespace ludus::foundation::profiling::internal
