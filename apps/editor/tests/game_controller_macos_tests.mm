#include "internal/game_controller_macos.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
using foundation::float32;

TEST_CASE("The macOS controller reader maps buttons and the stick by position", "[editor][human][controller]")
{
    @autoreleasepool
    {
        // A snapshot controller has the layout of a connected one and takes values from the test.
        GCController* controller = [GCController controllerWithExtendedGamepad];
        GCExtendedGamepad* gamepad = controller.extendedGamepad;
        REQUIRE(gamepad != nil);
        ControllerState state = ReadControllerProfile(gamepad);
        CHECK(state.IsConnected == true);
        CHECK(state.Down.IsEmpty() == true);

        [gamepad.buttonA setValue:1.0F];
        [gamepad.leftShoulder setValue:1.0F];
        [gamepad.dpad setValueForXAxis:0.0F yAxis:1.0F];
        ControllerButtons expected;
        expected.Set(ControllerButton::South, true);
        expected.Set(ControllerButton::LeftShoulder, true);
        expected.Set(ControllerButton::Up, true);
        state = ReadControllerProfile(gamepad);
        CHECK(state.Down == expected);

        // A resting stick is never exactly centered; a pushed one counts as the direction pad.
        constexpr float32 RESTING = 0.1F;
        constexpr float32 PUSHED = 0.9F;
        [gamepad.buttonA setValue:0.0F];
        [gamepad.leftShoulder setValue:0.0F];
        [gamepad.dpad setValueForXAxis:0.0F yAxis:0.0F];
        [gamepad.leftThumbstick setValueForXAxis:RESTING yAxis:-RESTING];
        CHECK(ReadControllerProfile(gamepad).Down.IsEmpty() == true);
        [gamepad.leftThumbstick setValueForXAxis:-PUSHED yAxis:RESTING];
        expected = {};
        expected.Set(ControllerButton::Left, true);
        state = ReadControllerProfile(gamepad);
        CHECK(state.Down == expected);
    }
}
} // namespace ludus::editor
