#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

namespace ludus::first_person
{
/// Where the player's executable sits inside a packaged World app.
inline constexpr std::string_view PACKAGED_EXECUTABLE_SUFFIX = ".app/Contents/MacOS/ludus_first_person_player";

/// Why the player ended, in terms that the person who opened a packaged World can act on. The log keeps the
/// detail for the author.
enum class PlayerFailure : foundation::uint8
{
    /// A packaged file is missing, damaged or unreadable.
    Files,
    /// The app's own path is longer than the player can resolve.
    Path,
    /// The World was read, but only its author can make it start.
    World,
    /// The bound render graph or its scripts are missing, damaged or not usable by this player.
    Graph,
    /// Too little memory to prepare the World.
    Memory,
    /// No game window could open.
    Window,
    /// No graphics device could be created.
    Device,
    /// The World's resources or first frame could not be drawn.
    Drawing,
    /// The game had already shown a frame when it stopped.
    Stopped
};

inline constexpr foundation::usize MAX_FAILURE_TITLE_BYTES = 255;
inline constexpr foundation::usize MAX_FAILURE_ADVICE_BYTES = 255;
/// A longer name would not read well in an alert, so the message says "This game" instead.
inline constexpr foundation::usize MAX_FAILURE_NAME_BYTES = 120;

struct FailureMessage final
{
    /// What failed.
    foundation::StaticString<MAX_FAILURE_TITLE_BYTES> Title;
    /// What the player can do.
    foundation::StaticString<MAX_FAILURE_ADVICE_BYTES> Advice;
};

/// How one run of the player was launched and how it ended.
struct PlayerRun final
{
    /// The executable is inside a packaged World app.
    bool IsPackaged = false;
    /// The launch passed options or a World path, as fixtures, the Editor and authors do.
    bool HasArguments = false;
    /// Finder, the Dock or `open` launched the app, so nobody sees its console.
    bool IsDesktopLaunch = false;
    /// SIGTERM asked the player to stop.
    bool IsStopRequested = false;
    bool HasFailed = false;
};

[[nodiscard]] bool IsPackagedExecutable(std::string_view executablePath) noexcept;

/// Whether a run ended in a failure that a packaged World has to explain to its player.
[[nodiscard]] bool IsPackagedFailure(const PlayerRun& run) noexcept;

/// Whether to open the native message, which waits for a click. Only a desktop launch has someone to click it.
[[nodiscard]] bool ShouldShowFailure(const PlayerRun& run) noexcept;

/// Compose the message for a failure.
/// @param applicationName The app's display name. An empty or overlong name becomes "This game".
/// @return False, leaving outMessage unchanged, if the text does not fit.
[[nodiscard]] bool
TryFormatFailure(PlayerFailure failure, std::string_view applicationName, FailureMessage& outMessage) noexcept;

/// Describe a packaged failure for this app, and show it if `run` calls for that. The text also goes to the
/// log, so an author who starts the app from a terminal reads what a player would see.
/// Call on the main thread after the game window has closed. Returns once the player closes the message.
void ReportPackagedFailure(const PlayerRun& run, PlayerFailure failure) noexcept;
} // namespace ludus::first_person
