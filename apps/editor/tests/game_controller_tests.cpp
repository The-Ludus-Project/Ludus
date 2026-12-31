#include "internal/game_controller_mapping.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

#include <initializer_list>

namespace ludus::editor
{
using namespace foundation;

namespace
{
constexpr int64 READING_MILLISECONDS = 16;

[[nodiscard]] ControllerButtons MakeButtons(std::initializer_list<ControllerButton> buttons)
{
    ControllerButtons result;
    for (const ControllerButton button : buttons)
    {
        result.Set(button, true);
    }
    return result;
}

/// Presses that a panel gets when a reading follows an idle one.
[[nodiscard]] ControllerButtons Press(const ControllerState& idle, const ControllerState& reading)
{
    ControllerPresses presses;
    CHECK(presses.Advance(idle, READING_MILLISECONDS).IsEmpty() == true);
    return presses.Advance(reading, READING_MILLISECONDS);
}

void PressLinuxKey(LinuxControllerReading& inoutReading, usize key)
{
    inoutReading.Keys[key / LINUX_WORD_BITS] |= uint64{1} << (key % LINUX_WORD_BITS);
}

void SetLinuxAxis(LinuxControllerReading& inoutReading, LinuxAxis axis, LinuxAxisReading value)
{
    inoutReading.Axes[static_cast<usize>(axis)] = value;
}

/// An idle Xbox controller as the xpad driver reports it.
[[nodiscard]] LinuxControllerReading MakeXboxReading()
{
    LinuxControllerReading reading{ .HasLabelledFaceButtons = true };
    for (const LinuxAxis axis : {LinuxAxis::X, LinuxAxis::Y, LinuxAxis::Rx})
    {
        SetLinuxAxis(reading, axis, { .Value = 0, .Minimum = -32768, .Maximum = 32767 });
    }
    for (const LinuxAxis axis : {LinuxAxis::Z, LinuxAxis::Rz})
    {
        SetLinuxAxis(reading, axis, { .Value = 0, .Minimum = 0, .Maximum = 255 });
    }
    for (const LinuxAxis axis : {LinuxAxis::Hat0X, LinuxAxis::Hat0Y})
    {
        SetLinuxAxis(reading, axis, { .Value = 0, .Minimum = -1, .Maximum = 1 });
    }
    return reading;
}

/// An idle DualSense as the hid-playstation driver reports it. Its sticks rest at 128.
[[nodiscard]] LinuxControllerReading MakePlayStationReading()
{
    LinuxControllerReading reading = MakeXboxReading();
    reading.HasLabelledFaceButtons = false;
    for (const LinuxAxis axis : {LinuxAxis::X, LinuxAxis::Y, LinuxAxis::Rx})
    {
        SetLinuxAxis(reading, axis, { .Value = 128, .Minimum = 0, .Maximum = 255 });
    }
    return reading;
}
} // namespace

TEST_CASE("XInput buttons map by position", "[editor][controller]")
{
    struct Row final
    {
        uint16 Bit;
        ControllerButton Button;
    };
    constexpr StaticArray<Row, 12> ROWS{{{XINPUT_BIT_UP, ControllerButton::Up},
                                         {XINPUT_BIT_DOWN, ControllerButton::Down},
                                         {XINPUT_BIT_LEFT, ControllerButton::Left},
                                         {XINPUT_BIT_RIGHT, ControllerButton::Right},
                                         {XINPUT_BIT_A, ControllerButton::South},
                                         {XINPUT_BIT_B, ControllerButton::East},
                                         {XINPUT_BIT_X, ControllerButton::West},
                                         {XINPUT_BIT_Y, ControllerButton::North},
                                         {XINPUT_BIT_LEFT_SHOULDER, ControllerButton::LeftShoulder},
                                         {XINPUT_BIT_RIGHT_SHOULDER, ControllerButton::RightShoulder},
                                         {XINPUT_BIT_VIEW, ControllerButton::Options},
                                         {XINPUT_BIT_MENU, ControllerButton::Menu}}};
    const ControllerState idle = MapXInputReading({});
    CHECK(idle.IsConnected == true);
    CHECK(idle.Down.IsEmpty() == true);
    for (const Row& row : ROWS)
    {
        CHECK(Press(idle, MapXInputReading({ .Buttons = row.Bit })) == MakeButtons({row.Button}));
    }
    // XInput calls a trigger pressed above 30 of 255. The left stick counts from half way.
    CHECK(MapXInputReading({ .LeftTrigger = 30, .RightTrigger = 30 }).Down.IsEmpty() == true);
    CHECK(MapXInputReading({ .LeftTrigger = 31 }).Down == MakeButtons({ControllerButton::LeftTrigger}));
    CHECK(MapXInputReading({ .RightTrigger = 255 }).Down == MakeButtons({ControllerButton::RightTrigger}));
    CHECK(MapXInputReading({ .LeftStickX = 7849, .LeftStickY = -7849 }).Down.IsEmpty() == true);
    CHECK(MapXInputReading({ .LeftStickX = -32768 }).Down == MakeButtons({ControllerButton::Left}));
    CHECK(MapXInputReading({ .LeftStickX = 32767 }).Down == MakeButtons({ControllerButton::Right}));
    CHECK(MapXInputReading({ .LeftStickY = 32767 }).Down == MakeButtons({ControllerButton::Up}));
    CHECK(MapXInputReading({ .LeftStickY = -32768 }).Down == MakeButtons({ControllerButton::Down}));
    // A resting stick does not release the direction pad.
    CHECK(MapXInputReading(
    {
        .Buttons = XINPUT_BIT_UP,
        .LeftStickY = -100,
    })
              .Down == MakeButtons({ControllerButton::Up}));
}

TEST_CASE("A browser's standard gamepad maps by position", "[editor][controller]")
{
    // Buttons 10 and 11 press the sticks.
    constexpr usize LEFT_STICK_PRESS = 10;
    constexpr usize RIGHT_STICK_PRESS = 11;
    constexpr StaticArray<ControllerButton, STANDARD_GAMEPAD_BUTTON_COUNT> EXPECTED{{ControllerButton::South,
                                                                                     ControllerButton::East,
                                                                                     ControllerButton::West,
                                                                                     ControllerButton::North,
                                                                                     ControllerButton::LeftShoulder,
                                                                                     ControllerButton::RightShoulder,
                                                                                     ControllerButton::LeftTrigger,
                                                                                     ControllerButton::RightTrigger,
                                                                                     ControllerButton::Options,
                                                                                     ControllerButton::Menu,
                                                                                     ControllerButton::Menu,
                                                                                     ControllerButton::Menu,
                                                                                     ControllerButton::Up,
                                                                                     ControllerButton::Down,
                                                                                     ControllerButton::Left,
                                                                                     ControllerButton::Right}};
    const StandardGamepadReading resting{ .Mapping = "standard", .LeftStickX = 0.1, .LeftStickY = -0.1 };
    const ControllerState idle = MapStandardGamepad(resting);
    CHECK(idle.IsConnected == true);
    CHECK(idle.Down.IsEmpty() == true);
    for (usize i = 0; i < STANDARD_GAMEPAD_BUTTON_COUNT; ++i)
    {
        StandardGamepadReading reading = resting;
        reading.IsPressed[i] = true;
        const bool isStick = i == LEFT_STICK_PRESS || i == RIGHT_STICK_PRESS;
        CHECK(Press(idle, MapStandardGamepad(reading)) ==
              (isStick == true ? ControllerButtons{} : MakeButtons({EXPECTED[i]})));
    }
    // The vertical axis points down.
    CHECK(MapStandardGamepad(
    {
        .Mapping = "standard",
        .LeftStickY = -1.0,
    })
              .Down == MakeButtons({ControllerButton::Up}));
    CHECK(MapStandardGamepad(
    {
        .Mapping = "standard",
        .LeftStickY = 1.0,
    })
              .Down == MakeButtons({ControllerButton::Down}));
    CHECK(MapStandardGamepad({ .Mapping = "standard", .LeftStickX = -1.0 }).Down ==
          MakeButtons({ControllerButton::Left}));

    // Without a known layout a button could mean anything, so nothing is read.
    StandardGamepadReading unknown;
    unknown.IsPressed[0] = true;
    CHECK(MapStandardGamepad(unknown).IsConnected == false);
    CHECK(MapStandardGamepad(unknown).Down.IsEmpty() == true);
}

TEST_CASE("Linux controllers map by position whatever the driver names them", "[editor][controller]")
{
    struct Row final
    {
        usize Key;
        ControllerButton PlayStation;
        ControllerButton Xbox;
    };
    // BTN_X is the code of the top button, but Xbox controllers send it for X, on the left.
    constexpr StaticArray<Row, 14> ROWS{
        {{LINUX_KEY_SOUTH, ControllerButton::South, ControllerButton::South},
         {LINUX_KEY_EAST, ControllerButton::East, ControllerButton::East},
         {LINUX_KEY_NORTH, ControllerButton::North, ControllerButton::West},
         {LINUX_KEY_WEST, ControllerButton::West, ControllerButton::North},
         {LINUX_KEY_LEFT_SHOULDER, ControllerButton::LeftShoulder, ControllerButton::LeftShoulder},
         {LINUX_KEY_RIGHT_SHOULDER, ControllerButton::RightShoulder, ControllerButton::RightShoulder},
         {LINUX_KEY_LEFT_TRIGGER, ControllerButton::LeftTrigger, ControllerButton::LeftTrigger},
         {LINUX_KEY_RIGHT_TRIGGER, ControllerButton::RightTrigger, ControllerButton::RightTrigger},
         {LINUX_KEY_SELECT, ControllerButton::Options, ControllerButton::Options},
         {LINUX_KEY_START, ControllerButton::Menu, ControllerButton::Menu},
         {LINUX_KEY_UP, ControllerButton::Up, ControllerButton::Up},
         {LINUX_KEY_DOWN, ControllerButton::Down, ControllerButton::Down},
         {LINUX_KEY_LEFT, ControllerButton::Left, ControllerButton::Left},
         {LINUX_KEY_RIGHT, ControllerButton::Right, ControllerButton::Right}}};
    const ControllerState idle = MapLinuxController(MakePlayStationReading());
    CHECK(idle.IsConnected == true);
    CHECK(idle.Down.IsEmpty() == true);
    CHECK(MapLinuxController(MakeXboxReading()).Down.IsEmpty() == true);
    for (const Row& row : ROWS)
    {
        LinuxControllerReading playStation = MakePlayStationReading();
        PressLinuxKey(playStation, row.Key);
        CHECK(Press(idle, MapLinuxController(playStation)) == MakeButtons({row.PlayStation}));
        LinuxControllerReading xbox = MakeXboxReading();
        PressLinuxKey(xbox, row.Key);
        CHECK(Press(idle, MapLinuxController(xbox)) == MakeButtons({row.Xbox}));
    }
}

TEST_CASE("Linux axes stand for the direction pad and the triggers", "[editor][controller]")
{
    struct Row final
    {
        LinuxAxis Axis;
        LinuxAxisReading Value;
        ControllerButton Button;
    };
    constexpr StaticArray<Row, 10> ROWS{
        {{LinuxAxis::Hat0X, { .Value = -1, .Minimum = -1, .Maximum = 1 }, ControllerButton::Left},
         {LinuxAxis::Hat0X, { .Value = 1, .Minimum = -1, .Maximum = 1 }, ControllerButton::Right},
         {LinuxAxis::Hat0Y, { .Value = -1, .Minimum = -1, .Maximum = 1 }, ControllerButton::Up},
         {LinuxAxis::Hat0Y, { .Value = 1, .Minimum = -1, .Maximum = 1 }, ControllerButton::Down},
         {LinuxAxis::X, { .Value = -32768, .Minimum = -32768, .Maximum = 32767 }, ControllerButton::Left},
         {LinuxAxis::Y, { .Value = -32768, .Minimum = -32768, .Maximum = 32767 }, ControllerButton::Up},
         {LinuxAxis::Z, { .Value = 31, .Minimum = 0, .Maximum = 255 }, ControllerButton::LeftTrigger},
         {LinuxAxis::Rz, { .Value = 1023, .Minimum = 0, .Maximum = 1023 }, ControllerButton::RightTrigger},
         {LinuxAxis::Brake, { .Value = 1023, .Minimum = 0, .Maximum = 1023 }, ControllerButton::LeftTrigger},
         {LinuxAxis::Gas, { .Value = 1023, .Minimum = 0, .Maximum = 1023 }, ControllerButton::RightTrigger}}};
    for (const Row& row : ROWS)
    {
        LinuxControllerReading reading = MakeXboxReading();
        SetLinuxAxis(reading, row.Axis, row.Value);
        CHECK(MapLinuxController(reading).Down == MakeButtons({row.Button}));
    }
    LinuxControllerReading resting = MakeXboxReading();
    SetLinuxAxis(resting, LinuxAxis::Z, { .Value = 30, .Minimum = 0, .Maximum = 255 });
    CHECK(MapLinuxController(resting).Down.IsEmpty() == true);

    // Without Rx the right stick is on Z and Rz, where it rests half way and pulls no trigger.
    LinuxControllerReading generic = MakeXboxReading();
    SetLinuxAxis(generic, LinuxAxis::Rx, {});
    SetLinuxAxis(generic, LinuxAxis::Z, { .Value = 128, .Minimum = 0, .Maximum = 255 });
    SetLinuxAxis(generic, LinuxAxis::Rz, { .Value = 255, .Minimum = 0, .Maximum = 255 });
    CHECK(MapLinuxController(generic).Down.IsEmpty() == true);
}

TEST_CASE("Linux controllers are recognized from sysfs", "[editor][controller]")
{
    // BTN_GAMEPAD is bit 48 of the fifth word. The xpad driver also serves other makers' controllers.
    constexpr std::string_view GAMEPAD_KEYS = "7cdb000000000000 0 0 0 0\n";
    constexpr std::string_view GAMEPAD_AXES = "3003f\n";
    CHECK(DescribeLinuxController(
              { .Keys = GAMEPAD_KEYS, .Axes = GAMEPAD_AXES, .Vendor = "054c\n", .Driver = "playstation" }) ==
          LinuxControllerDescription{ .IsController = true, .HasLabelledFaceButtons = false, .AxisBits = 0x3003F });
    CHECK(DescribeLinuxController({ .Keys = GAMEPAD_KEYS, .Axes = GAMEPAD_AXES, .Vendor = "0e6f\n", .Driver = "xpad" })
              .HasLabelledFaceButtons == true);
    CHECK(DescribeLinuxController(
    {
        .Keys = GAMEPAD_KEYS,
        .Axes = GAMEPAD_AXES,
        .Vendor = "045e\n",
        .Driver = "microsoft",
    })
              .HasLabelledFaceButtons == true);

    // A keyboard, the touchpad of a controller, and text that is no bitmap.
    CHECK(DescribeLinuxController(
              { .Keys = "120013 0 0 fffffffffffffffe\n", .Axes = "0\n", .Vendor = "05ac\n", .Driver = "" }) ==
          LinuxControllerDescription{});
    CHECK(DescribeLinuxController(
    {
        .Keys = "2420 10000 0 0 0 0\n",
        .Axes = "260800000000003\n",
        .Vendor = "054c\n",
        .Driver = "playstation",
    }) == LinuxControllerDescription{});
    CHECK(DescribeLinuxController({ .Keys = "", .Axes = "", .Vendor = "", .Driver = "" }) ==
          LinuxControllerDescription{});
    CHECK(DescribeLinuxController({ .Keys = GAMEPAD_KEYS, .Axes = "x", .Vendor = "054c\n", .Driver = "" }) ==
          LinuxControllerDescription{});
    CHECK(DescribeLinuxController(
              { .Keys = "17cdb000000000000 0 0 0 0\n", .Axes = GAMEPAD_AXES, .Vendor = "054c\n", .Driver = "" }) ==
          LinuxControllerDescription{});
    CHECK(DescribeLinuxController(
    {
        .Keys = "1 0 0 0 0 0 0 0 7cdb000000000000 0 0 0 0\n",
        .Axes = GAMEPAD_AXES,
        .Vendor = "054c\n",
        .Driver = "",
    }) == LinuxControllerDescription{});
}

TEST_CASE("The controller used last is the one in use", "[editor][controller]")
{
    const ControllerState idle{ .IsConnected = true, .Down = {} };
    const ControllerState pressed{ .IsConnected = true, .Down = MakeButtons({ControllerButton::South}) };
    const ControllerState stick{ .IsConnected = true, .Down = MakeButtons({ControllerButton::Left}) };
    StaticArray<ControllerState, 3> states{};
    ControllerSelection selection;
    CHECK(selection.Choose(states).IsConnected == false);

    states[1] = idle;
    states[2] = idle;
    CHECK(selection.Choose(states).IsConnected == true);
    states[2] = pressed;
    CHECK(selection.Choose(states).Down == pressed.Down);
    // It stays in use after the release, until another one is pressed.
    states[2] = idle;
    CHECK(selection.Choose(states).Down.IsEmpty() == true);
    states[2] = pressed;
    CHECK(selection.Choose(states).Down == pressed.Down);
    states[1] = stick;
    CHECK(selection.Choose(states).Down == stick.Down);
    CHECK(selection.Choose(states).Down == stick.Down);
    // Unplugging it hands over to one that is still connected.
    states[1] = {};
    CHECK(selection.Choose(states).Down == pressed.Down);
    states[2] = {};
    CHECK(selection.Choose(states).IsConnected == false);
}
} // namespace ludus::editor
