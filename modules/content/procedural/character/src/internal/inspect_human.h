#pragma once

#include <ludus/content/procedural/character/human_body.h>

// Shared by the sources of the ludus_inspect_human command.

namespace ludus::content::procedural::human
{
/// Name the option that selects the rig mode.
inline constexpr const char* RIG_OPTION = "--rig";

/// Log a rejected body cook with its cause and repair.
void ReportBodyFailure(GenerationStatus status, const HumanBodyReport& report) noexcept;
/// Cook and log a rig, and evaluate a motion on it when a path is given. Returns the process exit code.
int InspectRig(const char* directory, const char* recipePath, const char* motionPathOrNull) noexcept;
} // namespace ludus::content::procedural::human
