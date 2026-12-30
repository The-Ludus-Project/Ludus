#include "player_prompt.h"

#include "player_bindings.h"

#include <ludus/input/key.h>

#include <string_view>

namespace ludus::first_person
{
namespace
{
using namespace foundation;

/// A key's label without the "Key" that DebugLabel puts before letters.
[[nodiscard]] std::string_view GetKeyLabel(input::Key key) noexcept
{
    constexpr std::string_view LETTER_PREFIX = "Key";
    const std::string_view label = input::DebugLabel(key);
    return label.starts_with(LETTER_PREFIX) == true ? label.substr(LETTER_PREFIX.size()) : label;
}

[[nodiscard]] std::string_view GetPromptText(DoorPrompt prompt) noexcept
{
    switch (prompt)
    {
        case DoorPrompt::None:
        case DoorPrompt::Repair:
            return {};
        case DoorPrompt::Interact:
            return "E: Enter doorway";
        case DoorPrompt::Pickup:
            return "E: Pick up";
        case DoorPrompt::ToggleLight:
            return "E: Toggle light";
        case DoorPrompt::UseBehavior:
            return "E: Use";
    }
    return {};
}
} // namespace

bool TryFormatWindowTitle(DoorPrompt prompt, ControlsHint hint, WindowTitle& outTitle) noexcept
{
    constexpr std::string_view APPLICATION_NAME = "Ludus First Person";
    constexpr std::string_view SEPARATOR = " — ";
    WindowTitle title;
    bool hasRoom = true;
    const auto append = [&title, &hasRoom](std::string_view text) {
        hasRoom = hasRoom == true && title.TryAppend(text) == StringStatus::Ok;
    };
    if (prompt == DoorPrompt::Repair)
    {
        append("Cannot enter — check the prepared World and spawn, then press E to retry");
    }
    else
    {
        append(APPLICATION_NAME);
        if (prompt != DoorPrompt::None)
        {
            append(SEPARATOR);
            append(GetPromptText(prompt));
        }
        else if (hint != ControlsHint::Hidden)
        {
            const bool isPointerCaptured = hint == ControlsHint::PointerCaptured;
            append(SEPARATOR);
            append(GetKeyLabel(bindings::FORWARD));
            append(GetKeyLabel(bindings::LEFT));
            append(GetKeyLabel(bindings::BACKWARD));
            append(GetKeyLabel(bindings::RIGHT));
            append(": Move, ");
            append(GetKeyLabel(bindings::JUMP));
            append(": Jump, ");
            append(GetKeyLabel(isPointerCaptured == true ? bindings::RELEASE : bindings::CAPTURE));
            append(isPointerCaptured == true ? ": Free pointer" : ": Mouse look");
        }
    }
    if (hasRoom == true)
    {
        outTitle = title;
    }
    return hasRoom;
}
} // namespace ludus::first_person
