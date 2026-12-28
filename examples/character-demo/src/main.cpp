#include "character_runs.h"

#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#ifndef LUDUS_CHARACTER_ASSETS
#    define LUDUS_CHARACTER_ASSETS "assets/neutral-human"
#endif

namespace
{
using namespace ludus::character_demo;
constexpr ludus::foundation::logging::LogCategory DEMO_LOG{"CharacterDemo"};
constexpr uint64 DECIMAL_BASE = 10;
constexpr uint64 MAXIMUM_FRAME_LIMIT = 1'000'000;

struct Options final
{
    std::string_view Assets = LUDUS_CHARACTER_ASSETS;
    std::string_view Build = "builds/neutral.json";
    RunOptions Run;
};
bool TryReadCount(std::string_view text, uint64& outValue) noexcept
{
    uint64 value = 0;
    for (const char digit : text)
    {
        if (digit < '0' || digit > '9' || value > MAXIMUM_FRAME_LIMIT)
        {
            return false;
        }
        value = value * DECIMAL_BASE + static_cast<uint64>(digit - '0');
    }
    if (text.empty() == true || value == 0 || value > MAXIMUM_FRAME_LIMIT)
    {
        return false;
    }
    outValue = value;
    return true;
}
bool TryReadOptions(int argumentCount, char** arguments, Options& inoutOptions) noexcept
{
    for (int index = 1; index < argumentCount; ++index)
    {
        const std::string_view flag(arguments[index]);
        const bool hasValue = index + 1 < argumentCount;
        const std::string_view value = hasValue == true ? std::string_view(arguments[index + 1]) : std::string_view();
        bool isAccepted = true;
        if (flag == "--script")
        {
            inoutOptions.Run.IsScripted = true;
            continue;
        }
        if (flag == "--assets")
        {
            inoutOptions.Assets = value;
        }
        else if (flag == "--build")
        {
            inoutOptions.Build = value;
        }
        else if (flag == "--capture")
        {
            inoutOptions.Run.CaptureDirectory = value;
        }
        else
        {
            isAccepted = flag == "--frames" && TryReadCount(value, inoutOptions.Run.FrameLimit) == true;
        }
        if (isAccepted == false || value.empty() == true)
        {
            LUDUS_LOG_ERROR(DEMO_LOG,
                            "Cannot use {} {}. Options: --assets DIRECTORY, --build builds/NAME.json, "
                            "--capture DIRECTORY, --script, --frames COUNT.",
                            flag,
                            value);
            return false;
        }
        ++index;
    }
    return true;
}
int Run(int argumentCount, char** arguments) noexcept
{
    Options options;
    CharacterAssets assets;
    CharacterMotion motion;
    if (TryReadOptions(argumentCount, arguments, options) == false ||
        TryLoadCharacter(options.Assets, options.Build, assets) == false ||
        motion.TryPrepare(ludus::foundation::Move(assets)) == false)
    {
        return 1;
    }
    return options.Run.CaptureDirectory.empty() == true ? RunWindow(motion, options.Run)
                                                        : RunCapture(motion, options.Run);
}
} // namespace

int main(int argumentCount, char** arguments)
{
    ludus::foundation::logging::LogConfig config;
    config.EnableConsole = true;
    config.EnableFile = false;
    ludus::foundation::logging::LogSystem::Initialize(config);
    const int result = Run(argumentCount, arguments);
    ludus::foundation::logging::LogSystem::Shutdown();
    return result;
}
