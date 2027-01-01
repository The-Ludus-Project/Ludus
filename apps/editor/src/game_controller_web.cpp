#include "internal/game_controller_mapping.h"

#include <emscripten/html5.h>

namespace ludus::editor
{
using namespace foundation;

namespace
{
[[nodiscard]] ControllerState ReadGamepad(int32 index)
{
    EmscriptenGamepadEvent gamepad{};
    if (emscripten_get_gamepad_status(index, &gamepad) != EMSCRIPTEN_RESULT_SUCCESS || gamepad.connected == false)
    {
        return {};
    }
    // Entries that the gamepad lacks keep their zero.
    StandardGamepadReading reading
    {
        .Mapping = gamepad.mapping,
        .LeftStickX = gamepad.axis[0],
        .LeftStickY = gamepad.axis[1],
    };
    for (usize i = 0; i < STANDARD_GAMEPAD_BUTTON_COUNT; ++i)
    {
        reading.IsPressed[i] = gamepad.digitalButton[i];
    }
    return MapStandardGamepad(reading);
}
} // namespace

ControllerState ReadGameController()
{
    // A browser lists a controller only after one of its buttons was pressed while the page was in front. A page that
    // may not read controllers, for example in a frame without that permission, is answered with an error here.
    static ControllerSelection selection;
    StaticArray<ControllerState, MAX_CONTROLLERS> states{};
    if (emscripten_sample_gamepad_data() == EMSCRIPTEN_RESULT_SUCCESS)
    {
        const int32 count = emscripten_get_num_gamepads();
        for (int32 i = 0; i < count && i < static_cast<int32>(MAX_CONTROLLERS); ++i)
        {
            states[static_cast<usize>(i)] = ReadGamepad(i);
        }
    }
    return selection.Choose(states);
}
} // namespace ludus::editor
