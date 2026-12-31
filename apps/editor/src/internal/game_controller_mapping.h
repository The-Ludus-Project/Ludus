#pragma once

#include "internal/game_controller.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

// What each platform reports about a controller, as plain values, and the buttons they mean. Nothing here includes a
// platform header, so every test host checks all mappings without a controller. The readers fill these values in.

namespace ludus::editor
{
/// Stick deflection that counts as a direction, as a share of the way from the center: past half way, so that a
/// resting stick never moves anything.
inline constexpr foundation::float32 CONTROLLER_STICK_THRESHOLD = 0.5F;
/// Pull that counts as a pressed trigger, as a share of its whole travel. Thanks to Microsoft, "Getting Started With
/// XInput" (https://learn.microsoft.com/windows/win32/xinput/getting-started-with-xinput), "Dead Zone":
/// XINPUT_GAMEPAD_TRIGGER_THRESHOLD is 30 of 255. Linux triggers use the same share.
inline constexpr foundation::float32 CONTROLLER_TRIGGER_THRESHOLD = 30.0F / 255.0F;

/// Deflection of a stick from its center.
struct ControllerStick final
{
    foundation::float32 Rightward = 0.0F; ///< From -1, left, to 1, right.
    foundation::float32 Upward = 0.0F;    ///< From -1, down, to 1, up.
};
/// Press the direction pad for a deflected stick. Directions that are already down stay down.
void AddControllerStick(ControllerButtons& inoutDown, const ControllerStick& stick) noexcept;

/// The most controllers that a reader follows at once.
inline constexpr foundation::usize MAX_CONTROLLERS = 8;

/// Picks one of several connected controllers: the one on which a button was pressed last.
class ControllerSelection final
{
public:
    /// @param states Readings of at most MAX_CONTROLLERS controllers. A controller keeps its place while connected.
    /// @return The reading of the controller in use, or of the first connected one. Not connected if there is none.
    [[nodiscard]] ControllerState Choose(foundation::BorrowedView<const ControllerState> states) noexcept;

private:
    foundation::StaticArray<ControllerButtons, MAX_CONTROLLERS> mDown{};
    foundation::usize mCurrent = 0;
};

/// XINPUT_GAMEPAD without the right stick, which no command uses.
struct XInputReading final
{
    foundation::uint16 Buttons = 0;
    foundation::uint8 LeftTrigger = 0;
    foundation::uint8 RightTrigger = 0;
    foundation::int16 LeftStickX = 0;
    foundation::int16 LeftStickY = 0; ///< Positive is up.
};
/// Bits of XInputReading::Buttons.
inline constexpr foundation::uint16 XINPUT_BIT_UP = 0x0001;
inline constexpr foundation::uint16 XINPUT_BIT_DOWN = 0x0002;
inline constexpr foundation::uint16 XINPUT_BIT_LEFT = 0x0004;
inline constexpr foundation::uint16 XINPUT_BIT_RIGHT = 0x0008;
inline constexpr foundation::uint16 XINPUT_BIT_MENU = 0x0010;
inline constexpr foundation::uint16 XINPUT_BIT_VIEW = 0x0020;
inline constexpr foundation::uint16 XINPUT_BIT_LEFT_SHOULDER = 0x0100;
inline constexpr foundation::uint16 XINPUT_BIT_RIGHT_SHOULDER = 0x0200;
inline constexpr foundation::uint16 XINPUT_BIT_A = 0x1000;
inline constexpr foundation::uint16 XINPUT_BIT_B = 0x2000;
inline constexpr foundation::uint16 XINPUT_BIT_X = 0x4000;
inline constexpr foundation::uint16 XINPUT_BIT_Y = 0x8000;
[[nodiscard]] ControllerState MapXInputReading(const XInputReading& reading) noexcept;

/// A gamepad of the W3C Gamepad API, up to the last button and axis that a command uses.
inline constexpr foundation::usize STANDARD_GAMEPAD_BUTTON_COUNT = 16;
struct StandardGamepadReading final
{
    /// Gamepad.mapping. Only "standard" says where the buttons are.
    std::string_view Mapping;
    /// GamepadButton.pressed by index. Buttons that the gamepad lacks are false.
    foundation::StaticArray<bool, STANDARD_GAMEPAD_BUTTON_COUNT> IsPressed{};
    foundation::float64 LeftStickX = 0.0;
    foundation::float64 LeftStickY = 0.0; ///< Positive is down.
};
/// @return Not connected unless the browser knows the layout.
[[nodiscard]] ControllerState MapStandardGamepad(const StandardGamepadReading& reading) noexcept;

/// Bits in one word of the kernel's bitmaps on the 64-bit systems that the Editor supports.
inline constexpr foundation::usize LINUX_WORD_BITS = 64;
/// Key codes of the Linux input layer, up to KEY_MAX.
inline constexpr foundation::usize LINUX_KEY_COUNT = 0x300;
inline constexpr foundation::usize LINUX_KEY_WORD_COUNT = LINUX_KEY_COUNT / LINUX_WORD_BITS;
using LinuxKeyBits = foundation::StaticArray<foundation::uint64, LINUX_KEY_WORD_COUNT>;
/// Codes of the buttons that the kernel's gamepad protocol defines.
inline constexpr foundation::usize LINUX_KEY_SOUTH = 0x130;
inline constexpr foundation::usize LINUX_KEY_EAST = 0x131;
inline constexpr foundation::usize LINUX_KEY_NORTH = 0x133; ///< Also BTN_X.
inline constexpr foundation::usize LINUX_KEY_WEST = 0x134;  ///< Also BTN_Y.
inline constexpr foundation::usize LINUX_KEY_LEFT_SHOULDER = 0x136;
inline constexpr foundation::usize LINUX_KEY_RIGHT_SHOULDER = 0x137;
inline constexpr foundation::usize LINUX_KEY_LEFT_TRIGGER = 0x138;
inline constexpr foundation::usize LINUX_KEY_RIGHT_TRIGGER = 0x139;
inline constexpr foundation::usize LINUX_KEY_SELECT = 0x13A;
inline constexpr foundation::usize LINUX_KEY_START = 0x13B;
inline constexpr foundation::usize LINUX_KEY_UP = 0x220;
inline constexpr foundation::usize LINUX_KEY_DOWN = 0x221;
inline constexpr foundation::usize LINUX_KEY_LEFT = 0x222;
inline constexpr foundation::usize LINUX_KEY_RIGHT = 0x223;

/// Axes that a reading holds.
enum class LinuxAxis : foundation::uint8
{
    X,
    Y,
    Z,
    Rx,
    Rz,
    Gas,
    Brake,
    Hat0X,
    Hat0Y,
    Hat2X,
    Hat2Y,
};
inline constexpr foundation::usize LINUX_AXIS_COUNT = 11;
/// The kernel's code of each LinuxAxis, in order.
inline constexpr foundation::StaticArray<foundation::uint8, LINUX_AXIS_COUNT> LINUX_AXIS_CODES{
    {0x00, 0x01, 0x02, 0x03, 0x05, 0x09, 0x0A, 0x10, 0x11, 0x14, 0x15}};
/// Value and range of one axis. An axis that the controller lacks has an empty range.
struct LinuxAxisReading final
{
    foundation::int32 Value = 0;
    foundation::int32 Minimum = 0;
    foundation::int32 Maximum = 0;
};

/// What sysfs says about an input device.
struct LinuxControllerDescription final
{
    /// Whether the device follows the kernel's gamepad protocol. Keyboards, mice, and the motion sensors and touchpad
    /// of a controller do not.
    bool IsController = false;
    /// Whether the driver names X and Y by their labels, so that X on the left arrives as LINUX_KEY_NORTH.
    bool HasLabelledFaceButtons = false;
    /// Bits of the axes that the device has, by the kernel's code.
    foundation::uint64 AxisBits = 0;
    [[nodiscard]] bool operator==(const LinuxControllerDescription& other) const noexcept = default;
};
/// Contents of files below /sys/class/input/event<N>/device.
struct LinuxDeviceAttributes final
{
    std::string_view Keys;   ///< capabilities/key.
    std::string_view Axes;   ///< capabilities/abs.
    std::string_view Vendor; ///< id/vendor.
    std::string_view Driver; ///< Name of the driver that device/driver points to, or empty.
};
/// Tell controllers from other input devices without opening any.
/// @return Not a controller if a bitmap cannot be read.
[[nodiscard]] LinuxControllerDescription DescribeLinuxController(const LinuxDeviceAttributes& attributes) noexcept;

/// State of an evdev device.
struct LinuxControllerReading final
{
    LinuxKeyBits Keys{};
    foundation::StaticArray<LinuxAxisReading, LINUX_AXIS_COUNT> Axes{};
    bool HasLabelledFaceButtons = false;
};
[[nodiscard]] ControllerState MapLinuxController(const LinuxControllerReading& reading) noexcept;
} // namespace ludus::editor
