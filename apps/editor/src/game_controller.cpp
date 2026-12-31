#include "internal/game_controller.h"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::editor
{
using namespace foundation;

namespace
{
/// A held direction repeats after a pause that tells a hold from a press, then steadily.
constexpr int64 REPEAT_DELAY_MILLISECONDS = 400;
constexpr int64 REPEAT_INTERVAL_MILLISECONDS = 120;
constexpr usize DIRECTION_COUNT = 4;
constexpr StaticArray<ControllerButton, DIRECTION_COUNT> DIRECTIONS{
    {ControllerButton::Up, ControllerButton::Down, ControllerButton::Left, ControllerButton::Right}};
} // namespace

ControllerButtons ControllerPresses::Advance(const ControllerState& state, int64 elapsedMilliseconds)
{
    if (state.IsConnected == false)
    {
        Reset();
        return {};
    }
    if (mHasReading == false)
    {
        mHasReading = true;
        mDown = state.Down;
        // Until a release, a held direction does not repeat either.
        mUntilRepeatMilliseconds = INT64_MAX;
        return {};
    }
    ControllerButtons pressed = state.Down.Without(mDown);
    ControllerButtons held;
    for (const ControllerButton direction : DIRECTIONS)
    {
        held.Set(direction, state.Down.Has(direction) == true && mDown.Has(direction) == true);
        if (pressed.Has(direction) == true)
        {
            mUntilRepeatMilliseconds = REPEAT_DELAY_MILLISECONDS;
        }
    }
    if (pressed.IsEmpty() == true && held.IsEmpty() == false && mUntilRepeatMilliseconds != INT64_MAX)
    {
        mUntilRepeatMilliseconds -= elapsedMilliseconds;
        if (mUntilRepeatMilliseconds <= 0)
        {
            mUntilRepeatMilliseconds = REPEAT_INTERVAL_MILLISECONDS;
            pressed = held;
        }
    }
    mDown = state.Down;
    return pressed;
}

void ControllerPresses::Reset() noexcept
{
    mDown = {};
    mUntilRepeatMilliseconds = 0;
    mHasReading = false;
}

#if !defined(LUDUS_PLATFORM_MACOS)
ControllerState ReadGameController()
{
    return {};
}
#endif
} // namespace ludus::editor
