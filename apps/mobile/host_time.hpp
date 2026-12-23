#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::mobile
{
// Wall time correlates a launcher observation with diagnostics. Gameplay uses
// Foundation's monotonic clock exclusively.
[[nodiscard]] foundation::uint64 ReadWallMilliseconds() noexcept;
} // namespace ludus::mobile
