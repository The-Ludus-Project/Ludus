#pragma once

#include <signal.h>

// Thanks to Sentry Native 0.17.4, src/backends/sentry_backend_crashpad.cpp.
// PATH_MAX buffers in nested optimized request frames exhaust the 8 KiB
// fallback. Keep larger libc recommendations, including extended CPU state.
inline constexpr unsigned long WORLD_STACK_MINIMUM = 65536UL;
inline unsigned long GetWorldSignalStackSize() noexcept
{
    const long suggested = SIGSTKSZ;
    return suggested > static_cast<long>(WORLD_STACK_MINIMUM) ? static_cast<unsigned long>(suggested)
                                                              : WORLD_STACK_MINIMUM;
}
#if defined(LUDUS_CRASHPAD_STACK_OVERRIDE)
#    undef SIGSTKSZ
#    define SIGSTKSZ GetWorldSignalStackSize()
#endif
