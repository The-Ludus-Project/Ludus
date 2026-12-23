#include "host_time.hpp"

#include <ludus/foundation/time/time.hpp>

#include <time.h>

namespace ludus::mobile
{
using foundation::uint64;
uint64 ReadWallMilliseconds() noexcept
{
    timespec sample{};
    if (clock_gettime(CLOCK_REALTIME, &sample) != 0)
    {
        return 0;
    }
    constexpr uint64 MILLISECONDS_PER_SECOND =
        foundation::time::NANOSECONDS_PER_SECOND / foundation::time::NANOSECONDS_PER_MILLISECOND;
    return static_cast<uint64>(sample.tv_sec) * MILLISECONDS_PER_SECOND +
           static_cast<uint64>(sample.tv_nsec) / foundation::time::NANOSECONDS_PER_MILLISECOND;
}
} // namespace ludus::mobile
