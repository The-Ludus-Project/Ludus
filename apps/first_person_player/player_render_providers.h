#pragma once

#include "player_render_logic.h"

namespace ludus::first_person
{
/// Render code this executable can run: the Luau provider when it was built with the Behavior component, and the
/// C++ callbacks of one project plan when LUDUS_PLAYER_CALLBACKS_PROJECT linked them.
[[nodiscard]] RenderLogicProviders GetBuiltRenderLogicProviders() noexcept;
} // namespace ludus::first_person
