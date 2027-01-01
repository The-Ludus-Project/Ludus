#include "internal/game_controller_macos.h"

#include "internal/game_controller_mapping.h"

namespace ludus::editor
{
ControllerState ReadControllerProfile(GCExtendedGamepad* gamepad)
{
    ControllerState state;
    state.IsConnected = true;
    const auto set = [&state](ControllerButton button, bool isDown) { state.Down.Set(button, isDown); };
    set(ControllerButton::Up, gamepad.dpad.up.pressed == YES);
    set(ControllerButton::Down, gamepad.dpad.down.pressed == YES);
    set(ControllerButton::Left, gamepad.dpad.left.pressed == YES);
    set(ControllerButton::Right, gamepad.dpad.right.pressed == YES);
    set(ControllerButton::South, gamepad.buttonA.pressed == YES);
    set(ControllerButton::East, gamepad.buttonB.pressed == YES);
    set(ControllerButton::West, gamepad.buttonX.pressed == YES);
    set(ControllerButton::North, gamepad.buttonY.pressed == YES);
    set(ControllerButton::LeftShoulder, gamepad.leftShoulder.pressed == YES);
    set(ControllerButton::RightShoulder, gamepad.rightShoulder.pressed == YES);
    set(ControllerButton::LeftTrigger, gamepad.leftTrigger.pressed == YES);
    set(ControllerButton::RightTrigger, gamepad.rightTrigger.pressed == YES);
    // Controllers without an Options button answer nil, which reads as not pressed.
    set(ControllerButton::Options, gamepad.buttonOptions.pressed == YES);
    set(ControllerButton::Menu, gamepad.buttonMenu.pressed == YES);
    AddControllerStick(state.Down,
                       {
                           .Rightward = gamepad.leftThumbstick.xAxis.value,
                           .Upward = gamepad.leftThumbstick.yAxis.value,
                       });
    return state;
}

ControllerState ReadGameController()
{
    @autoreleasepool
    {
        // The controller used last, or the first connected one that has the usual buttons.
        if (GCController.current.extendedGamepad != nil)
        {
            return ReadControllerProfile(GCController.current.extendedGamepad);
        }
        for (GCController* controller in GCController.controllers)
        {
            if (controller.extendedGamepad != nil)
            {
                return ReadControllerProfile(controller.extendedGamepad);
            }
        }
    }
    return {};
}
} // namespace ludus::editor
