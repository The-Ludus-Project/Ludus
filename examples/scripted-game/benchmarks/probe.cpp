// Measurement executable only: the actual FoundationMemory fallible boundary.
// This is linked into a separate counting executable, never the timed player,
// SDK or game module. No failure injection or extra allocation headers; the
// live-byte ledger keeps block sizes in a fixed table outside the heap.
//
// Thanks to Grzegorz Czajkowski and Thorsten von Eicken, "JRes: A Resource
// Accounting Interface for Java", OOPSLA 1998, "Accounting for Heap Memory"
// (https://www.cs.cornell.edu/slk/papers/oopsla98.pdf), for separating live
// heap at a resource owner from allocation traffic. The ledger keeps the live
// bytes; the request counters keep the traffic.
#include "probe.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <cstdlib>
#include <new>

namespace
{
using ludus::foundation::usize;
ludus::s7::Allocations totals;
bool isCounting = false;

/// Live blocks the ledger can track; the reference workload stays far below it.
constexpr usize LEDGER_CAPACITY = usize{1} << 17;
constexpr usize LEDGER_MASK = LEDGER_CAPACITY - 1;
/// Fibonacci hashing multiplier (2^64 divided by the golden ratio).
constexpr ludus::foundation::uint64 FIBONACCI_MULTIPLIER = 11400714819323198485ULL;
constexpr unsigned LEDGER_SHIFT = 64 - 17;
static_assert((usize{1} << (64 - LEDGER_SHIFT)) == LEDGER_CAPACITY);
struct LedgerEntry
{
    void* BlockOrNull = nullptr;
    usize Bytes = 0;
};
ludus::foundation::StaticArray<LedgerEntry, LEDGER_CAPACITY> entries = {};
ludus::s7::Ledger ledger;

usize GetHome(const void* block) noexcept
{
    return static_cast<usize>((reinterpret_cast<usize>(block) * FIBONACCI_MULTIPLIER) >> LEDGER_SHIFT);
}
void RecordBlock(void* block, usize bytes) noexcept
{
    usize slot = GetHome(block);
    for (usize probe = 0; probe < LEDGER_CAPACITY; ++probe)
    {
        if (entries[slot].BlockOrNull == nullptr)
        {
            entries[slot] = { .BlockOrNull = block, .Bytes = bytes };
            ledger.LiveBytes += bytes;
            if (ledger.LiveBytes > ledger.PeakBytes)
            {
                ledger.PeakBytes = ledger.LiveBytes;
            }
            return;
        }
        slot = (slot + 1) & LEDGER_MASK;
    }
    ledger.IsOverflowed = true;
}
// Linear probing with backward-shift deletion keeps every remaining entry
// reachable from its home slot without tombstones.
void ReleaseBlock(const void* block) noexcept
{
    usize slot = GetHome(block);
    for (usize probe = 0; probe < LEDGER_CAPACITY && entries[slot].BlockOrNull != nullptr; ++probe)
    {
        if (entries[slot].BlockOrNull == block)
        {
            ledger.LiveBytes -= entries[slot].Bytes;
            usize hole = slot;
            usize next = (hole + 1) & LEDGER_MASK;
            while (entries[next].BlockOrNull != nullptr)
            {
                const usize home = GetHome(entries[next].BlockOrNull);
                const bool isHomeBetween = hole <= next ? (hole < home && home <= next) : (hole < home || home <= next);
                if (isHomeBetween == false)
                {
                    entries[hole] = entries[next];
                    hole = next;
                }
                next = (next + 1) & LEDGER_MASK;
            }
            entries[hole] = {};
            return;
        }
        slot = (slot + 1) & LEDGER_MASK;
    }
    // A block the table never held means the ledger cannot vouch for its counts.
    ledger.IsOverflowed = true;
}
} // namespace
namespace ludus::s7
{
void BeginAllocations() noexcept
{
    totals = {};
    isCounting = true;
}
Allocations EndAllocations() noexcept
{
    isCounting = false;
    return totals;
}
void ResetLedgerPeak() noexcept
{
    ledger.PeakBytes = ledger.LiveBytes;
}
Ledger GetLedger() noexcept
{
    return ledger;
}
} // namespace ludus::s7
void* operator new(ludus::foundation::usize bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    if (isCounting == true)
    {
        ++totals.Requests;
        totals.RequestedBytes += bytes;
    }
    const usize requested = bytes;
    const auto align = static_cast<ludus::foundation::usize>(alignment);
    if (bytes == 0)
    {
        bytes = 1;
    }
    if (bytes > ~ludus::foundation::usize{0} - (align - 1))
    {
        return nullptr;
    }
    void* blockOrNull = std::aligned_alloc(align, (bytes + align - 1) & ~(align - 1));
    if (blockOrNull != nullptr)
    {
        RecordBlock(blockOrNull, requested);
    }
    return blockOrNull;
}
void operator delete(void* block, std::align_val_t) noexcept
{
    if (block != nullptr)
    {
        ReleaseBlock(block);
    }
    std::free(block);
}
