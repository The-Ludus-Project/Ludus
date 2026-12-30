#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/platform/native_window.h>

namespace ludus::first_person
{
enum class DoorPrompt : foundation::uint8
{
    None,
    Interact,
    Pickup,
    ToggleLight,
    UseBehavior,
    Repair
};

/// The movement controls a standalone window names while no prompt needs the title.
enum class ControlsHint : foundation::uint8
{
    /// The game does not take input yet.
    Hidden,
    /// The pointer is free, so the hint says how to start mouse look.
    PointerFree,
    /// Mouse look holds the pointer, so the hint says how to get it back.
    PointerCaptured
};

inline constexpr foundation::usize MAX_WINDOW_TITLE_BYTES = 127;
using WindowTitle = foundation::StaticString<MAX_WINDOW_TITLE_BYTES>;

/// Compose the standalone window's title. A prompt replaces the controls while it applies.
/// The controls come from player_bindings.h, so they name the keys the player reads.
/// @return False, leaving outTitle unchanged, if the text does not fit.
[[nodiscard]] bool TryFormatWindowTitle(DoorPrompt prompt, ControlsHint hint, WindowTitle& outTitle) noexcept;

/// Keeps a standalone window's title on the current prompt or controls. A hosted game has no Cocoa
/// window, and the Editor names its controls in the Play notice.
class PlayerPrompt final
{
public:
    /// Show a prompt, or the controls again after DoorPrompt::None. Call on the window's thread.
    void Show(const platform::NativeWindowInfo& window, DoorPrompt prompt) noexcept;
    /// Follow the pointer once the game takes input. Repeated calls with the same state do nothing.
    void ShowControls(const platform::NativeWindowInfo& window, bool isPointerCaptured) noexcept;

private:
    void present(const platform::NativeWindowInfo& window) const noexcept;

    DoorPrompt mPrompt = DoorPrompt::None;
    ControlsHint mHint = ControlsHint::Hidden;
};
} // namespace ludus::first_person
