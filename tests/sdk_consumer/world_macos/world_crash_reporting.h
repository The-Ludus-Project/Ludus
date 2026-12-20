#pragma once

#include "world_crash_config.h"

#include "internal/crash_capture.h"

namespace ludus::world_demo
{
/// Healthy startup only. The first player argument authorizes pending and new reports for this launch.
[[nodiscard]] bool StartWorldCrashReporting(bool canSubmit, editor::CrashPurpose purpose) noexcept;
#if LUDUS_WORLD_CRASH_QUALIFICATION
void TriggerWorldQualificationCrash() noexcept;
#endif
} // namespace ludus::world_demo
