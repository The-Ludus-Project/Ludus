#include <ludus/input/touch_actions.h>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::input
{
using foundation::math::Clamp;
using foundation::math::IsFinite;

bool TouchRectangle::Contains(TouchPosition positionPixel) const noexcept
{
    return Left <= positionPixel.X && positionPixel.X < Right && Top <= positionPixel.Y && positionPixel.Y < Bottom;
}

bool TouchActions::SetRegions(BorrowedView<const TouchActionRegion> regions) noexcept
{
    if (regions.IsValid() == false || regions.GetSize() > mControls.GetSize())
    {
        return false;
    }
    for (const TouchActionRegion& region : regions)
    {
        const TouchRectangle& bounds = region.Bounds;
        if (IsFinite(bounds.Left) == false || IsFinite(bounds.Top) == false ||
            IsFinite(bounds.Right - bounds.Left) == false || IsFinite(bounds.Bottom) == false ||
            bounds.Left >= bounds.Right || bounds.Top >= bounds.Bottom || region.Kind > ActionKind::Axis1D ||
            (region.Kind == ActionKind::Axis1D && region.ShouldConfirmOnRelease == true))
        {
            return false;
        }
    }
    mCount = regions.GetSize();
    for (usize index = 0; index < mCount; ++index)
    {
        mControls[index] = {regions[index], {regions[index].Kind}};
    }
    return true;
}

void TouchActions::BeginStep() noexcept
{
    for (usize index = 0; index < mCount; ++index)
    {
        Control& control = mControls[index];
        control.State.Pressed = false;
        control.State.Released = false;
        control.State.Cancelled = false;
        control.Confirmations = 0;
    }
}

void TouchActions::Apply(const TouchEvent& event) noexcept
{
    if (event.Id == 0)
    {
        return;
    }
    for (usize index = 0; index < mCount; ++index)
    {
        Control& control = mControls[index];
        if (event.Phase == TouchPhase::Began && control.Region.Bounds.Contains(event.PositionPixel) == true)
        {
            if (control.Owner == 0)
            {
                control.Owner = event.Id;
                if (control.Region.Kind == ActionKind::Button && control.Region.ShouldConfirmOnRelease == false)
                {
                    control.State.Value = 1;
                    control.State.Pressed = true;
                    ++control.Confirmations;
                }
            }
            return;
        }
        if (control.Owner != event.Id)
        {
            continue;
        }

        ActionState& state = control.State;
        if (event.Phase == TouchPhase::Moved && control.Region.Kind == ActionKind::Axis1D)
        {
            const float32 widthPixel = control.Region.Bounds.Right - control.Region.Bounds.Left;
            const float32 value = Clamp((event.PositionPixel.X - event.StartPixel.X) / widthPixel, -1.0F, 1.0F);
            state.Pressed = state.Pressed == true || (value != 0 && state.Value == 0);
            state.Released = state.Released == true || (value == 0 && state.Value != 0);
            state.Value = value;
        }
        else if (event.Phase == TouchPhase::Ended || event.Phase == TouchPhase::Cancelled)
        {
            if (event.Phase == TouchPhase::Cancelled)
            {
                state.Cancelled = true;
            }
            else if (control.Region.ShouldConfirmOnRelease == true)
            {
                if (control.Region.Bounds.Contains(event.PositionPixel) == true)
                {
                    state.Pressed = true;
                    state.Released = true;
                    ++control.Confirmations;
                }
            }
            else if (state.Value != 0)
            {
                state.Released = true;
            }
            state.Value = 0;
            control.Owner = 0;
        }
        return;
    }
}

ActionState TouchActions::GetAction(ActionId action) const noexcept
{
    return action < mCount ? mControls[action].State : ActionState{};
}

usize TouchActions::GetConfirmationCount(ActionId action) const noexcept
{
    return action < mCount ? mControls[action].Confirmations : 0;
}

TouchId TouchActions::GetOwner(ActionId action) const noexcept
{
    return action < mCount ? mControls[action].Owner : 0;
}
} // namespace ludus::input
