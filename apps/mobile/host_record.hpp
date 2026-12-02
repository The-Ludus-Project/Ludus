#pragma once

#include "session.hpp"

#include "fixture.hpp"

namespace ludus::mobile
{
[[nodiscard]] uint64 ReadWallMilliseconds() noexcept;
void ReportEvent(const Event& event) noexcept;
void ReportShell() noexcept;
void WriteGraphicsRecord(const graphics::rhi::mobile::GraphicsEvent& event, uint64 host) noexcept;
} // namespace ludus::mobile
