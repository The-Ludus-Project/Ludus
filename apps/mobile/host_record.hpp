#pragma once

#include "session.hpp"

namespace ludus::mobile
{
[[nodiscard]] uint64 ReadWallMilliseconds() noexcept;
void ReportEvent(const Event& event) noexcept;
void ReportShell() noexcept;
} // namespace ludus::mobile
