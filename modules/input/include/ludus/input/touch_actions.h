#pragma once

#include <ludus/input/actions.h>
#include <ludus/input/touch.h>

namespace ludus::input
{
/// Half-open rectangle in the same drawable pixels as the contact.
struct TouchRectangle final
{
    float32 Left = 0;   ///< Inclusive left edge.
    float32 Top = 0;    ///< Inclusive top edge.
    float32 Right = 0;  ///< Exclusive right edge.
    float32 Bottom = 0; ///< Exclusive bottom edge.

    /// Returns whether the drawable position lies inside the rectangle.
    [[nodiscard]] bool Contains(TouchPosition positionPixel) const noexcept;
};

/// Geometry and activation policy for one action, indexed by ActionId in the map.
struct TouchActionRegion final
{
    TouchRectangle Bounds{};              ///< Region that captures a new contact.
    ActionKind Kind = ActionKind::Button; ///< Axis1D measures horizontal displacement from the starting point.
    bool ShouldConfirmOnRelease = false;  ///< For buttons, require a normal lift inside the region.
};

/// Maximum number of touch regions in one map.
inline constexpr usize TOUCH_ACTION_CAPACITY = 8;

/// Maps normalized events to the existing action vocabulary on the game loop thread.
/// A region owns at most one contact, and a contact can own only its first matching region.
class TouchActions final
{
public:
    /// Copies a bounded map and clears every capture. Invalid input preserves the current map.
    /// The caller cancels old contacts through the reducer before admitting input for the new layout.
    [[nodiscard]] bool SetRegions(BorrowedView<const TouchActionRegion> regions) noexcept;
    /// Clears this step's edges and confirmation counts while keeping captured contacts.
    void BeginStep() noexcept;
    /// Applies an ordered event. A button confirms on press, or on an admitted release when configured.
    void Apply(const TouchEvent& event) noexcept;
    /// Reads the current action state. An invalid action returns a neutral button.
    [[nodiscard]] ActionState GetAction(ActionId action) const noexcept;
    /// Returns the number of accepted button actions in this step, including repeated activations.
    [[nodiscard]] usize GetConfirmationCount(ActionId action) const noexcept;
    /// Returns the current contact capturing this region, or zero.
    [[nodiscard]] TouchId GetOwner(ActionId action) const noexcept;

private:
    /// @cond INTERNAL
    struct Control final
    {
        TouchActionRegion Region{};
        ActionState State{};
        TouchId Owner = 0;
        usize Confirmations = 0;
    };
    /// @endcond

    foundation::core::StaticArray<Control, TOUCH_ACTION_CAPACITY> mControls{};
    usize mCount = 0;
};
} // namespace ludus::input
