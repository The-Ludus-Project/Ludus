#include <ludus/foundation/time/time.hpp>

#include <ludus/foundation/base/checked_integer.hpp>

#include <chrono>

// Thanks to the ISO C++ committee (WG21), "Class steady_clock", [time.clock.steady],
// https://eel.is/c++draft/time.clock.steady: the steady/non-decreasing contract
// supports interval timing. Preserve Ludus's existing backend and epoch.

namespace ludus::foundation::time
{
uint64 NowTicks() noexcept
{
    static_assert(std::chrono::steady_clock::is_steady);
    const std::chrono::steady_clock::duration now = std::chrono::steady_clock::now().time_since_epoch();
    // A pre-zero epoch maps to zero instead of wrapping to a large unsigned
    // timestamp. The supported Linux clock has a non-negative epoch.
    uint64 ticks = 0;
    using Nanoseconds = std::chrono::duration<int64, std::nano>;
    (void)core::TryIntegerCast(std::chrono::duration_cast<Nanoseconds>(now).count(), ticks);
    return ticks;
}
} // namespace ludus::foundation::time
