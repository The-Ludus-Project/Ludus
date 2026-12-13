#pragma once

#include <ludus/foundation/base/core.h>

namespace ludus::editor
{
/// @brief Register the World Demo sample's editor services with the Editor (WorldDemoSupport).
///
/// The sample's legacy level import, World-demo viewport scene, World validation and Scatter tab reach the Editor
/// only through this registration; an Editor built with LUDUS_EDITOR_WORLD_DEMO=OFF does not link this library.
/// Call once on the GUI thread before the first World opens. The services live until the process exits.
void RegisterWorldDemoSupport() noexcept;
} // namespace ludus::editor
