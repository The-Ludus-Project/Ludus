#pragma once

#include "internal/game_controller.h"

#import <GameController/GameController.h>

namespace ludus::editor
{
/// Read a controller's buttons from its extended profile.
[[nodiscard]] ControllerState ReadControllerProfile(GCExtendedGamepad* gamepad);
} // namespace ludus::editor
