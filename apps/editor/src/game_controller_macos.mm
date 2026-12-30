#include "internal/game_controller_macos.h"

namespace ludus::editor
{
using namespace foundation;

namespace
{
/// Stick deflection that counts as a direction: past half way, so that a resting stick never moves anything.
constexpr float32 STICK_THRESHOLD = 0.5F;
} // namespace

ControllerState ReadControllerProfile(GCExtendedGamepad* gamepad)
{
    ControllerState state;
    state.IsConnected = true;
    const float32 stickX = gamepad.leftThumbstick.xAxis.value;
    const float32 stickY = gamepad.leftThumbstick.yAxis.value;
    const auto set = [&state](ControllerButton button, bool isDown) { state.Down.Set(button, isDown); };
    set(ControllerButton::Up, gamepad.dpad.up.pressed == YES || stickY > STICK_THRESHOLD);
    set(ControllerButton::Down, gamepad.dpad.down.pressed == YES || stickY < -STICK_THRESHOLD);
    set(ControllerButton::Left, gamepad.dpad.left.pressed == YES || stickX < -STICK_THRESHOLD);
    set(ControllerButton::Right, gamepad.dpad.right.pressed == YES || stickX > STICK_THRESHOLD);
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
