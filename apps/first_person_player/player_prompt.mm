#include "player_prompt.h"

#import <AppKit/AppKit.h>

namespace ludus::first_person
{
void PlayerPrompt::Show(const platform::NativeWindowInfo& window, DoorPrompt prompt) noexcept
{
    mPrompt = prompt;
    present(window);
}

void PlayerPrompt::ShowControls(const platform::NativeWindowInfo& window, bool isPointerCaptured) noexcept
{
    const ControlsHint hint = isPointerCaptured == true ? ControlsHint::PointerCaptured : ControlsHint::PointerFree;
    if (hint != mHint)
    {
        mHint = hint;
        present(window);
    }
}

void PlayerPrompt::present(const platform::NativeWindowInfo& window) const noexcept
{
    NSWindow* cocoaWindowOrNull = (__bridge NSWindow*)window.CocoaWindow;
    WindowTitle title;
    if (cocoaWindowOrNull == nil || TryFormatWindowTitle(mPrompt, mHint, title) == false)
    {
        return;
    }
    NSString* textOrNull = [NSString stringWithUTF8String:title.GetData()];
    if (textOrNull != nil)
    {
        cocoaWindowOrNull.title = textOrNull;
    }
}
} // namespace ludus::first_person
