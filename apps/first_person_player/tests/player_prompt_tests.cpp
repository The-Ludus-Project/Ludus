#include "../player_prompt.h"

#include <catch2/catch_test_macros.hpp>

#include <string_view>

using ludus::first_person::ControlsHint;
using ludus::first_person::DoorPrompt;
using ludus::first_person::TryFormatWindowTitle;
using ludus::first_person::WindowTitle;

TEST_CASE("A standalone game names its controls once it takes input", "[first-person][prompt]")
{
    WindowTitle title;
    REQUIRE(TryFormatWindowTitle(DoorPrompt::None, ControlsHint::Hidden, title) == true);
    CHECK(title.GetView() == std::string_view("Ludus First Person"));
    REQUIRE(TryFormatWindowTitle(DoorPrompt::None, ControlsHint::PointerFree, title) == true);
    CHECK(title.GetView() == std::string_view("Ludus First Person — WASD: Move, Space: Jump, Enter: Mouse look"));
    REQUIRE(TryFormatWindowTitle(DoorPrompt::None, ControlsHint::PointerCaptured, title) == true);
    CHECK(title.GetView() == std::string_view("Ludus First Person — WASD: Move, Space: Jump, Escape: Free pointer"));
}

TEST_CASE("A reachable action or repair replaces the controls in the title", "[first-person][prompt]")
{
    for (const ControlsHint hint : {ControlsHint::Hidden, ControlsHint::PointerFree, ControlsHint::PointerCaptured})
    {
        WindowTitle title;
        REQUIRE(TryFormatWindowTitle(DoorPrompt::Interact, hint, title) == true);
        CHECK(title.GetView() == std::string_view("Ludus First Person — E: Enter doorway"));
        REQUIRE(TryFormatWindowTitle(DoorPrompt::Pickup, hint, title) == true);
        CHECK(title.GetView() == std::string_view("Ludus First Person — E: Pick up"));
        REQUIRE(TryFormatWindowTitle(DoorPrompt::ToggleLight, hint, title) == true);
        CHECK(title.GetView() == std::string_view("Ludus First Person — E: Toggle light"));
        REQUIRE(TryFormatWindowTitle(DoorPrompt::UseBehavior, hint, title) == true);
        CHECK(title.GetView() == std::string_view("Ludus First Person — E: Use"));
        REQUIRE(TryFormatWindowTitle(DoorPrompt::Repair, hint, title) == true);
        CHECK(title.GetView() ==
              std::string_view("Cannot enter — check the prepared World and spawn, then press E to retry"));
    }
}
