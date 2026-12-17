#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::s7
{
/// Requests and requested bytes through the aligned, nothrow allocation boundary while counting.
struct Allocations
{
    foundation::uint64 Requests = 0;
    foundation::uint64 RequestedBytes = 0;
};
/// @brief Test-owned live-byte ledger of the same boundary.
///
/// It charges each block's requested bytes from allocation to release, which is the byte definition the provider's
/// VM accounting uses, so its high water can cross-check LuauProvider::PeakLiveBytes during a batch.
struct Ledger
{
    foundation::uint64 LiveBytes = 0;
    foundation::uint64 PeakBytes = 0;
    /// The ledger table filled; its counts are then incomplete.
    bool IsOverflowed = false;
};
#if defined(LUDUS_S7_ALLOCATION_PROBE)
inline constexpr bool HAS_LEDGER = true;
void BeginAllocations() noexcept;
[[nodiscard]] Allocations EndAllocations() noexcept;
/// Starts a new ledger high-water interval at the current live bytes.
void ResetLedgerPeak() noexcept;
[[nodiscard]] Ledger GetLedger() noexcept;
#else
inline constexpr bool HAS_LEDGER = false;
inline void BeginAllocations() noexcept {}
[[nodiscard]] inline Allocations EndAllocations() noexcept
{
    return {};
}
inline void ResetLedgerPeak() noexcept {}
[[nodiscard]] inline Ledger GetLedger() noexcept
{
    return {};
}
#endif
} // namespace ludus::s7
