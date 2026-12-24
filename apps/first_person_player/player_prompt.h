#pragma once

#include <ludus/foundation/base/types.h>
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

void ShowDoorPrompt(const platform::NativeWindowInfo& window, DoorPrompt prompt) noexcept;
} // namespace ludus::first_person
