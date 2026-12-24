#include "player_prompt.h"

#import <AppKit/AppKit.h>

namespace ludus::first_person
{
void ShowDoorPrompt(const platform::NativeWindowInfo& window, DoorPrompt prompt) noexcept
{
    NSWindow* cocoaWindowOrNull = (__bridge NSWindow*)window.CocoaWindow;
    if (cocoaWindowOrNull == nil)
    {
        return;
    }
    switch (prompt)
    {
        case DoorPrompt::None:
            cocoaWindowOrNull.title = @"Ludus First Person";
            break;
        case DoorPrompt::Interact:
            cocoaWindowOrNull.title = @"Ludus First Person — E: Enter doorway";
            break;
        case DoorPrompt::Pickup:
            cocoaWindowOrNull.title = @"Ludus First Person — E: Pick up";
            break;
        case DoorPrompt::ToggleLight:
            cocoaWindowOrNull.title = @"Ludus First Person — E: Toggle light";
            break;
        case DoorPrompt::UseBehavior:
            cocoaWindowOrNull.title = @"Ludus First Person — E: Use";
            break;
        case DoorPrompt::Repair:
            cocoaWindowOrNull.title = @"Cannot enter — check the prepared World and spawn, then press E to retry";
            break;
    }
}
} // namespace ludus::first_person
