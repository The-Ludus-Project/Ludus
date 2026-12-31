#include "internal/game_controller_mapping.h"

#include <ludus/foundation/base/assert.hpp>

namespace ludus::editor
{
using namespace foundation;

namespace
{
[[nodiscard]] bool HasLinuxKey(const LinuxKeyBits& bits, usize key) noexcept
{
    return ((bits[key / LINUX_WORD_BITS] >> (key % LINUX_WORD_BITS)) & 1U) != 0;
}

/// Read a sysfs bitmap: hexadecimal words separated by spaces, the highest first and without leading zero words.
[[nodiscard]] bool TryReadBitmap(std::string_view text, LinuxKeyBits& outBits) noexcept
{
    constexpr uint64 HEXADECIMAL_BASE = 16;
    constexpr uint64 DECIMAL_BASE = 10;
    constexpr usize DIGITS_PER_WORD = 16;
    LinuxKeyBits bits{};
    usize digitCount = 0;
    usize wordCount = 0;
    for (const char character : text)
    {
        if (character == ' ' || character == '\n')
        {
            digitCount = 0;
            continue;
        }
        uint64 digit = HEXADECIMAL_BASE;
        if (character >= '0' && character <= '9')
        {
            digit = static_cast<uint64>(character - '0');
        }
        else if (character >= 'a' && character <= 'f')
        {
            digit = static_cast<uint64>(character - 'a') + DECIMAL_BASE;
        }
        if (digit == HEXADECIMAL_BASE || digitCount == DIGITS_PER_WORD)
        {
            return false;
        }
        if (digitCount == 0)
        {
            // Another word follows, so those before it are higher.
            if (wordCount == LINUX_KEY_WORD_COUNT)
            {
                return false;
            }
            for (usize i = LINUX_KEY_WORD_COUNT - 1; i > 0; --i)
            {
                bits[i] = bits[i - 1];
            }
            bits[0] = 0;
            ++wordCount;
        }
        bits[0] = bits[0] * HEXADECIMAL_BASE + digit;
        ++digitCount;
    }
    if (wordCount == 0)
    {
        return false;
    }
    outBits = bits;
    return true;
}

[[nodiscard]] std::string_view TrimLineEnd(std::string_view text) noexcept
{
    return text.ends_with('\n') == true ? text.substr(0, text.size() - 1) : text;
}

[[nodiscard]] const LinuxAxisReading& GetAxis(const LinuxControllerReading& reading, LinuxAxis axis) noexcept
{
    return reading.Axes[static_cast<usize>(axis)];
}

[[nodiscard]] bool HasAxis(const LinuxControllerReading& reading, LinuxAxis axis) noexcept
{
    return GetAxis(reading, axis).Maximum > GetAxis(reading, axis).Minimum;
}

/// Position in the range from 0 to 1, or 0 for an axis that the controller lacks.
[[nodiscard]] float32 GetTravel(const LinuxControllerReading& reading, LinuxAxis axis) noexcept
{
    if (HasAxis(reading, axis) == false)
    {
        return 0.0F;
    }
    const LinuxAxisReading& value = GetAxis(reading, axis);
    const float64 range = static_cast<float64>(value.Maximum) - static_cast<float64>(value.Minimum);
    return static_cast<float32>((static_cast<float64>(value.Value) - static_cast<float64>(value.Minimum)) / range);
}

/// Position from -1 to 1, or 0 for an axis that the controller lacks.
[[nodiscard]] float32 GetDeflection(const LinuxControllerReading& reading, LinuxAxis axis) noexcept
{
    return HasAxis(reading, axis) == true ? GetTravel(reading, axis) * 2.0F - 1.0F : 0.0F;
}

[[nodiscard]] bool IsPulled(const LinuxControllerReading& reading, LinuxAxis axis) noexcept
{
    return GetTravel(reading, axis) > CONTROLLER_TRIGGER_THRESHOLD;
}
} // namespace

void AddControllerStick(ControllerButtons& inoutDown, const ControllerStick& stick) noexcept
{
    const auto add = [&inoutDown](ControllerButton button, bool isDown) {
        inoutDown.Set(button, inoutDown.Has(button) == true || isDown == true);
    };
    add(ControllerButton::Up, stick.Upward > CONTROLLER_STICK_THRESHOLD);
    add(ControllerButton::Down, stick.Upward < -CONTROLLER_STICK_THRESHOLD);
    add(ControllerButton::Left, stick.Rightward < -CONTROLLER_STICK_THRESHOLD);
    add(ControllerButton::Right, stick.Rightward > CONTROLLER_STICK_THRESHOLD);
}

ControllerState ControllerSelection::Choose(BorrowedView<const ControllerState> states) noexcept
{
    LUDUS_ASSERT(states.GetSize() <= MAX_CONTROLLERS);
    usize firstConnected = states.GetSize();
    for (usize i = 0; i < states.GetSize(); ++i)
    {
        if (states[i].IsConnected == true && firstConnected == states.GetSize())
        {
            firstConnected = i;
        }
        if (states[i].Down.Without(mDown[i]).IsEmpty() == false)
        {
            mCurrent = i;
        }
        mDown[i] = states[i].Down;
    }
    if (mCurrent >= states.GetSize() || states[mCurrent].IsConnected == false)
    {
        mCurrent = firstConnected;
    }
    return mCurrent < states.GetSize() ? states[mCurrent] : ControllerState{};
}

ControllerState MapXInputReading(const XInputReading& reading) noexcept
{
    constexpr float32 STICK_RANGE = 32767.0F;
    constexpr float32 TRIGGER_RANGE = 255.0F;
    ControllerState state;
    state.IsConnected = true;
    const auto set = [&](ControllerButton button, uint16 bit) { state.Down.Set(button, (reading.Buttons & bit) != 0); };
    set(ControllerButton::Up, XINPUT_BIT_UP);
    set(ControllerButton::Down, XINPUT_BIT_DOWN);
    set(ControllerButton::Left, XINPUT_BIT_LEFT);
    set(ControllerButton::Right, XINPUT_BIT_RIGHT);
    set(ControllerButton::South, XINPUT_BIT_A);
    set(ControllerButton::East, XINPUT_BIT_B);
    set(ControllerButton::West, XINPUT_BIT_X);
    set(ControllerButton::North, XINPUT_BIT_Y);
    set(ControllerButton::LeftShoulder, XINPUT_BIT_LEFT_SHOULDER);
    set(ControllerButton::RightShoulder, XINPUT_BIT_RIGHT_SHOULDER);
    set(ControllerButton::Options, XINPUT_BIT_VIEW);
    set(ControllerButton::Menu, XINPUT_BIT_MENU);
    state.Down.Set(ControllerButton::LeftTrigger,
                   static_cast<float32>(reading.LeftTrigger) / TRIGGER_RANGE > CONTROLLER_TRIGGER_THRESHOLD);
    state.Down.Set(ControllerButton::RightTrigger,
                   static_cast<float32>(reading.RightTrigger) / TRIGGER_RANGE > CONTROLLER_TRIGGER_THRESHOLD);
    AddControllerStick(state.Down,
                       {
                           .Rightward = static_cast<float32>(reading.LeftStickX) / STICK_RANGE,
                           .Upward = static_cast<float32>(reading.LeftStickY) / STICK_RANGE,
                       });
    return state;
}

ControllerState MapStandardGamepad(const StandardGamepadReading& reading) noexcept
{
    // Thanks to the editors of the W3C "Gamepad" specification (https://www.w3.org/TR/gamepad/), "Remapping", for the
    // order of a standard gamepad's buttons. Buttons 10 and 11 press the sticks, which no command uses.
    constexpr usize LEFT_CLUSTER_START = 12;
    constexpr usize FRONT_AND_FACE_COUNT = 10;
    constexpr StaticArray<ControllerButton, FRONT_AND_FACE_COUNT> FRONT_AND_FACE{{ControllerButton::South,
                                                                                  ControllerButton::East,
                                                                                  ControllerButton::West,
                                                                                  ControllerButton::North,
                                                                                  ControllerButton::LeftShoulder,
                                                                                  ControllerButton::RightShoulder,
                                                                                  ControllerButton::LeftTrigger,
                                                                                  ControllerButton::RightTrigger,
                                                                                  ControllerButton::Options,
                                                                                  ControllerButton::Menu}};
    constexpr usize LEFT_CLUSTER_COUNT = STANDARD_GAMEPAD_BUTTON_COUNT - LEFT_CLUSTER_START;
    constexpr StaticArray<ControllerButton, LEFT_CLUSTER_COUNT> LEFT_CLUSTER{
        {ControllerButton::Up, ControllerButton::Down, ControllerButton::Left, ControllerButton::Right}};
    if (reading.Mapping != "standard")
    {
        return {};
    }
    ControllerState state;
    state.IsConnected = true;
    for (usize i = 0; i < FRONT_AND_FACE_COUNT; ++i)
    {
        state.Down.Set(FRONT_AND_FACE[i], reading.IsPressed[i]);
    }
    for (usize i = 0; i < LEFT_CLUSTER_COUNT; ++i)
    {
        state.Down.Set(LEFT_CLUSTER[i], reading.IsPressed[LEFT_CLUSTER_START + i]);
    }
    AddControllerStick(
        state.Down,
        { .Rightward = static_cast<float32>(reading.LeftStickX), .Upward = -static_cast<float32>(reading.LeftStickY) });
    return state;
}

LinuxControllerDescription DescribeLinuxController(const LinuxDeviceAttributes& attributes) noexcept
{
    // Thanks to the Linux kernel documentation, "Linux Gamepad Specification"
    // (https://docs.kernel.org/input/gamepad.html): a gamepad is a device that has BTN_GAMEPAD, which is BTN_SOUTH.
    LinuxKeyBits keyBits{};
    LinuxKeyBits axisBits{};
    if (TryReadBitmap(attributes.Keys, keyBits) == false || TryReadBitmap(attributes.Axes, axisBits) == false ||
        HasLinuxKey(keyBits, LINUX_KEY_SOUTH) == false)
    {
        return {};
    }
    // The specification names the face buttons by position. The xpad driver reports X as BTN_X and Y as BTN_Y instead,
    // which are the codes of the top and the left button (drivers/input/joystick/xpad.c, xpad360_process_packet).
    // Microsoft's controllers send the same codes over Bluetooth, where another driver serves them.
    return
    {
        .IsController = true,
        .HasLabelledFaceButtons = attributes.Driver == "xpad" || TrimLineEnd(attributes.Vendor) == "045e",
        .AxisBits = axisBits[0],
    };
}

ControllerState MapLinuxController(const LinuxControllerReading& reading) noexcept
{
    ControllerState state;
    state.IsConnected = true;
    const auto set = [&](ControllerButton button, usize key) {
        state.Down.Set(button, HasLinuxKey(reading.Keys, key));
    };
    set(ControllerButton::Up, LINUX_KEY_UP);
    set(ControllerButton::Down, LINUX_KEY_DOWN);
    set(ControllerButton::Left, LINUX_KEY_LEFT);
    set(ControllerButton::Right, LINUX_KEY_RIGHT);
    set(ControllerButton::South, LINUX_KEY_SOUTH);
    set(ControllerButton::East, LINUX_KEY_EAST);
    set(ControllerButton::West, reading.HasLabelledFaceButtons == true ? LINUX_KEY_NORTH : LINUX_KEY_WEST);
    set(ControllerButton::North, reading.HasLabelledFaceButtons == true ? LINUX_KEY_WEST : LINUX_KEY_NORTH);
    set(ControllerButton::LeftShoulder, LINUX_KEY_LEFT_SHOULDER);
    set(ControllerButton::RightShoulder, LINUX_KEY_RIGHT_SHOULDER);
    set(ControllerButton::Options, LINUX_KEY_SELECT);
    set(ControllerButton::Menu, LINUX_KEY_START);
    // Drivers report the lower triggers as buttons, as axes or as both. Z and Rz are triggers only beside a right stick
    // on Rx: controllers without a driver of their own report that stick on Z and Rz, where it rests half way.
    const bool hasStickOnRx = HasAxis(reading, LinuxAxis::Rx);
    state.Down.Set(ControllerButton::LeftTrigger,
                   HasLinuxKey(reading.Keys, LINUX_KEY_LEFT_TRIGGER) == true ||
                       (hasStickOnRx == true && IsPulled(reading, LinuxAxis::Z) == true) ||
                       IsPulled(reading, LinuxAxis::Brake) == true || IsPulled(reading, LinuxAxis::Hat2Y) == true);
    state.Down.Set(ControllerButton::RightTrigger,
                   HasLinuxKey(reading.Keys, LINUX_KEY_RIGHT_TRIGGER) == true ||
                       (hasStickOnRx == true && IsPulled(reading, LinuxAxis::Rz) == true) ||
                       IsPulled(reading, LinuxAxis::Gas) == true || IsPulled(reading, LinuxAxis::Hat2X) == true);
    // Most drivers report the direction pad as an axis pair with the values -1, 0 and 1. Negative is left and up.
    AddControllerStick(
        state.Down,
        { .Rightward = GetDeflection(reading, LinuxAxis::Hat0X), .Upward = -GetDeflection(reading, LinuxAxis::Hat0Y) });
    AddControllerStick(
        state.Down,
        { .Rightward = GetDeflection(reading, LinuxAxis::X), .Upward = -GetDeflection(reading, LinuxAxis::Y) });
    return state;
}
} // namespace ludus::editor
