#pragma once

#include "session.hpp"

namespace ludus::mobile
{
#if LUDUS_MOBILE_WITHHOLD_READY
inline constexpr BootMode MOBILE_BOOT_MODE = BootMode::WithholdReady;
#else
inline constexpr BootMode MOBILE_BOOT_MODE = BootMode::Normal;
#endif
} // namespace ludus::mobile
