#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

// Buttons of a connected game controller for Editor panels that can be used without a pointer. Each platform has one
// reader: Apple's Game Controller framework on macOS, XInput on Windows, evdev on Linux and the Gamepad API in a
// browser. They stay in the Editor: a panel needs a snapshot while it is in front, not the ordered events that
// Ludus::Input owns.

namespace ludus::editor
{
/// Controls by position, so that every make of controller works alike.
enum class ControllerButton : foundation::uint8
{
    Up,
    Down,
    Left,
    Right,
    South, ///< A on Xbox controllers, Cross on PlayStation ones.
    East,  ///< B, or Circle.
    West,  ///< X, or Square.
    North, ///< Y, or Triangle.
    LeftShoulder,
    RightShoulder,
    LeftTrigger,
    RightTrigger,
    Options, ///< View, Create or Share.
    Menu,
};
inline constexpr foundation::usize CONTROLLER_BUTTON_COUNT = 14;

/// A set of buttons.
class ControllerButtons final
{
public:
    [[nodiscard]] LUDUS_INLINE bool Has(ControllerButton button) const noexcept
    {
        return (mBits & getBit(button)) != 0;
    }
    LUDUS_INLINE void Set(ControllerButton button, bool isDown) noexcept
    {
        mBits = isDown == true ? mBits | getBit(button) : mBits & ~getBit(button);
    }
    /// The buttons of this set that the other one lacks.
    [[nodiscard]] LUDUS_INLINE ControllerButtons Without(ControllerButtons other) const noexcept
    {
        ControllerButtons result;
        result.mBits = mBits & ~other.mBits;
        return result;
    }
    [[nodiscard]] LUDUS_INLINE bool IsEmpty() const noexcept
    {
        return mBits == 0;
    }
    [[nodiscard]] bool operator==(const ControllerButtons& other) const noexcept = default;

private:
    [[nodiscard]] static LUDUS_INLINE foundation::uint32 getBit(ControllerButton button) noexcept
    {
        return foundation::uint32{1} << static_cast<foundation::uint32>(button);
    }
    foundation::uint32 mBits = 0;
};

/// One reading of the controller in use.
struct ControllerState final
{
    bool IsConnected = false;
    /// Buttons that are down. The left stick counts as the direction pad.
    ControllerButtons Down;
};
/// Read the controller in use: the one used last, or the first connected one. GUI thread only.
/// Windows and Linux answer whichever window is in front, so call this only while the asking window has the input
/// focus.
[[nodiscard]] ControllerState ReadGameController();

/// Turns successive readings into presses. A direction that stays down repeats.
class ControllerPresses final
{
public:
    /// Take a reading.
    /// @param elapsedMilliseconds Time since the previous reading.
    /// @return Buttons pressed by it. A button that was already down at the first reading after Reset counts only once
    /// it
    ///         has been released.
    [[nodiscard]] ControllerButtons Advance(const ControllerState& state, foundation::int64 elapsedMilliseconds);
    /// Forget what is down, for example when another window takes the input.
    void Reset() noexcept;

private:
    ControllerButtons mDown;
    foundation::int64 mUntilRepeatMilliseconds = 0;
    bool mHasReading = false;
};
} // namespace ludus::editor
