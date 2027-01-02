#include "../player_failure.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

using ludus::first_person::FailureMessage;
using ludus::first_person::IsPackagedExecutable;
using ludus::first_person::IsPackagedFailure;
using ludus::first_person::MAX_FAILURE_NAME_BYTES;
using ludus::first_person::PlayerFailure;
using ludus::first_person::PlayerRun;
using ludus::first_person::ShouldShowFailure;
using ludus::first_person::TryFormatFailure;
using ludus::foundation::usize;

namespace
{
constexpr PlayerFailure FAILURES[] = {PlayerFailure::Files,
                                      PlayerFailure::Path,
                                      PlayerFailure::World,
                                      PlayerFailure::Graph,
                                      PlayerFailure::Memory,
                                      PlayerFailure::Window,
                                      PlayerFailure::Device,
                                      PlayerFailure::Drawing,
                                      PlayerFailure::Stopped};
constexpr PlayerRun FAILED_DESKTOP_RUN{ .IsPackaged = true, .IsDesktopLaunch = true, .HasFailed = true };
} // namespace

TEST_CASE("A packaged World that fails after a desktop launch shows a message", "[first-person][failure]")
{
    CHECK(IsPackagedFailure(FAILED_DESKTOP_RUN) == true);
    CHECK(ShouldShowFailure(FAILED_DESKTOP_RUN) == true);
}

TEST_CASE("A normal quit and a requested stop show no message", "[first-person][failure]")
{
    PlayerRun quit = FAILED_DESKTOP_RUN;
    quit.HasFailed = false;
    CHECK(IsPackagedFailure(quit) == false);
    CHECK(ShouldShowFailure(quit) == false);
    PlayerRun stopped = FAILED_DESKTOP_RUN;
    stopped.IsStopRequested = true;
    CHECK(IsPackagedFailure(stopped) == false);
    CHECK(ShouldShowFailure(stopped) == false);
}

TEST_CASE("Editor Play, fixtures and command lines never wait for a click", "[first-person][failure]")
{
    // The macOS Editor bundles the player in its own app, so Play is told apart by the World path it passes.
    PlayerRun play = FAILED_DESKTOP_RUN;
    play.HasArguments = true;
    CHECK(IsPackagedFailure(play) == false);
    CHECK(ShouldShowFailure(play) == false);
    PlayerRun unpackaged = FAILED_DESKTOP_RUN;
    unpackaged.IsPackaged = false;
    CHECK(IsPackagedFailure(unpackaged) == false);
    CHECK(ShouldShowFailure(unpackaged) == false);
    // An author who starts the packaged executable from a terminal reads the same text in the log.
    PlayerRun terminal = FAILED_DESKTOP_RUN;
    terminal.IsDesktopLaunch = false;
    CHECK(IsPackagedFailure(terminal) == true);
    CHECK(ShouldShowFailure(terminal) == false);
}

TEST_CASE("Only an executable inside an app bundle is a packaged World", "[first-person][failure]")
{
    CHECK(IsPackagedExecutable("/Applications/Ludus World.app/Contents/MacOS/ludus_first_person_player") == true);
    CHECK(IsPackagedExecutable("/Applications/Renamed.app/Contents/MacOS/ludus_first_person_player") == true);
    CHECK(IsPackagedExecutable("/sdk/share/Ludus/players/ludus_first_person_player") == false);
    CHECK(IsPackagedExecutable("") == false);
}

TEST_CASE("Every failure names the game, the problem and a step for the player", "[first-person][failure]")
{
    for (const PlayerFailure failure : FAILURES)
    {
        FailureMessage message;
        REQUIRE(TryFormatFailure(failure, "Courtyard", message) == true);
        CHECK(message.Title.GetView().starts_with("“Courtyard” ") == true);
        CHECK(message.Title.GetView().ends_with(".") == true);
        CHECK(message.Advice.GetView().ends_with(".") == true);
        // These steps belong to the author and stay in the log.
        for (const std::string_view authorStep : {"prepare", "Prepare", "Cook", "cook", "Editor", "Play"})
        {
            CHECK(message.Title.GetView().find(authorStep) == std::string_view::npos);
            CHECK(message.Advice.GetView().find(authorStep) == std::string_view::npos);
        }
    }
}

TEST_CASE("A damaged package asks the player to extract the download again", "[first-person][failure]")
{
    FailureMessage message;
    REQUIRE(TryFormatFailure(PlayerFailure::Files, "Courtyard", message) == true);
    CHECK(message.Title.GetView() ==
          std::string_view("“Courtyard” can’t start because some of its files are missing or damaged."));
    CHECK(message.Advice.GetView().starts_with("Extract the download again and open the new copy.") == true);
    REQUIRE(TryFormatFailure(PlayerFailure::Graph, "Courtyard", message) == true);
    CHECK(message.Title.GetView() ==
          std::string_view("“Courtyard” can’t start because its graphics files can’t be used."));
    CHECK(message.Advice.GetView().starts_with("Extract the download again and open the new copy.") == true);
}

TEST_CASE("A missing or overlong app name still gives a complete message", "[first-person][failure]")
{
    constexpr usize OVERLONG_BYTES = MAX_FAILURE_NAME_BYTES + 1;
    char name[OVERLONG_BYTES];
    for (char& byte : name)
    {
        byte = 'n';
    }
    for (const PlayerFailure failure : FAILURES)
    {
        FailureMessage message;
        REQUIRE(TryFormatFailure(failure, {name, MAX_FAILURE_NAME_BYTES}, message) == true);
        CHECK(message.Title.GetView().starts_with("“nnn") == true);
        REQUIRE(TryFormatFailure(failure, {name, OVERLONG_BYTES}, message) == true);
        CHECK(message.Title.GetView().starts_with("This game ") == true);
        REQUIRE(TryFormatFailure(failure, {}, message) == true);
        CHECK(message.Title.GetView().starts_with("This game ") == true);
    }
}
