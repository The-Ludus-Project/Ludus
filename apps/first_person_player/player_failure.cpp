#include "player_failure.h"

namespace ludus::first_person
{
namespace
{
using namespace foundation;

/// The two halves of a message. Problem continues a sentence that starts with the app's name.
struct FailureText final
{
    std::string_view Problem;
    std::string_view Advice;
};

[[nodiscard]] FailureText GetFailureText(PlayerFailure failure) noexcept
{
    switch (failure)
    {
        case PlayerFailure::Files:
            return {" can’t start because some of its files are missing or damaged.",
                    "Extract the download again and open the new copy. If that doesn’t help, ask the person who sent "
                    "you the game for a new download."};
        case PlayerFailure::Path:
            return {" can’t start because its folder path is too long.",
                    "Move the app to another folder, such as Applications, and open it again."};
        case PlayerFailure::World:
            return {" can’t start because of a problem in the game itself.",
                    "Ask the person who sent you the game for a repaired version."};
        case PlayerFailure::Graph:
            return {" can’t start because its graphics files can’t be used.",
                    "Extract the download again and open the new copy. If that doesn’t help, ask the person who sent "
                    "you the game for a new download."};
        case PlayerFailure::Memory:
            return {" can’t start because there isn’t enough free memory.",
                    "Close other apps and open the game again."};
        case PlayerFailure::Window:
            return {" can’t start because its window couldn’t open.",
                    "Check that a display is connected and open the game again."};
        case PlayerFailure::Device:
            return {" can’t start because it can’t use this Mac’s graphics.",
                    "Restart your Mac and open the game again. If that doesn’t help, ask the person who sent you the "
                    "game which Macs it supports."};
        case PlayerFailure::Drawing:
            return {" can’t start because this Mac couldn’t draw it.",
                    "Close other apps and open the game again. If that doesn’t help, tell the person who sent you the "
                    "game which Mac and macOS version you have."};
        case PlayerFailure::Stopped:
            return {" stopped because of a problem.",
                    "Open the game again. If it stops again, tell the person who sent it to you what you were doing."};
    }
    return {};
}
} // namespace

bool IsPackagedExecutable(std::string_view executablePath) noexcept
{
    return executablePath.ends_with(PACKAGED_EXECUTABLE_SUFFIX);
}

bool IsPackagedFailure(const PlayerRun& run) noexcept
{
    return run.HasFailed == true && run.IsPackaged == true && run.HasArguments == false && run.IsStopRequested == false;
}

bool ShouldShowFailure(const PlayerRun& run) noexcept
{
    return IsPackagedFailure(run) == true && run.IsDesktopLaunch == true;
}

bool TryFormatFailure(PlayerFailure failure, std::string_view applicationName, FailureMessage& outMessage) noexcept
{
    const FailureText text = GetFailureText(failure);
    const bool hasName = applicationName.empty() == false && applicationName.size() <= MAX_FAILURE_NAME_BYTES;
    FailureMessage message;
    if ((hasName == true && message.Title.TryAppend("“") != StringStatus::Ok) ||
        message.Title.TryAppend(hasName == true ? applicationName : std::string_view{"This game"}) !=
            StringStatus::Ok ||
        (hasName == true && message.Title.TryAppend("”") != StringStatus::Ok) ||
        message.Title.TryAppend(text.Problem) != StringStatus::Ok ||
        message.Advice.TryAssign(text.Advice) != StringStatus::Ok)
    {
        return false;
    }
    outMessage = message;
    return true;
}
} // namespace ludus::first_person
