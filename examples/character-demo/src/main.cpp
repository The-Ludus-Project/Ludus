#include "character_runs.h"

#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>

#ifndef LUDUS_CHARACTER_ASSETS
#    define LUDUS_CHARACTER_ASSETS "assets/neutral-human"
#endif

namespace
{
using namespace ludus::character_demo;
namespace math = ludus::foundation::math;
constexpr ludus::foundation::logging::LogCategory DEMO_LOG{"CharacterDemo"};
constexpr uint64 DECIMAL_BASE = 10;
constexpr uint64 MAXIMUM_FRAME_LIMIT = 1'000'000;

struct Options final
{
    std::string_view Assets = LUDUS_CHARACTER_ASSETS;
    std::string_view Build = "builds/neutral.json";
    std::string_view Project;
    bool ShouldInspect = false;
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
        if (flag == "--compute-skinning" || flag == "--raster-skinning")
        {
            inoutOptions.Run.ShouldComputeSkinning = flag == "--compute-skinning";
            continue;
        }
        if (flag == "--formation")
        {
            inoutOptions.Run.HasFormation = true;
            continue;
        }
        if (flag == "--inspect-animation")
        {
            inoutOptions.ShouldInspect = true;
            continue;
        }
        if (flag == "--animation")
        {
            inoutOptions.Project = value;
        }
        else if (flag == "--assets")
        {
            inoutOptions.Assets = value;
        }
        else if (flag == "--build")
        {
            inoutOptions.Build = value;
        }
        else if (flag == "--capture" || flag == "--profile-skinning")
        {
            isAccepted = inoutOptions.Run.CaptureDirectory.empty();
            inoutOptions.Run.ShouldProfileSkinning = flag == "--profile-skinning";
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
                            "--capture DIRECTORY or --profile-skinning DIRECTORY, --script, --frames COUNT, "
                            "--animation PROJECT [--inspect-animation], --compute-skinning or --raster-skinning, "
                            "--formation with --profile-skinning.",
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
    if (options.Run.HasFormation == true && options.Run.ShouldProfileSkinning == false)
    {
        LUDUS_LOG_ERROR(DEMO_LOG, "Use --formation with --profile-skinning DIRECTORY.");
        return 1;
    }
    if (options.Run.ShouldProfileSkinning == true &&
        (options.Project.empty() == false || options.Build != "builds/neutral.json" || options.Run.IsScripted == true ||
         options.Run.FrameLimit != 0))
    {
        LUDUS_LOG_ERROR(DEMO_LOG, "Use --profile-skinning DIRECTORY alone with the neutral A5 assets.");
        return 1;
    }
    if (options.Project.empty() == false)
    {
        AnimationEdit edit;
        ludus::content::Digest digest;
        if (options.Build != "builds/neutral.json" ||
            ReadAnimationEdit(options.Project, edit, digest) != ludus::content::Status::Ok ||
            motion.TryPlayEdit(edit) == false)
        {
            LUDUS_LOG_ERROR(
                DEMO_LOG,
                "Open Animation in the project, save a valid character-animation.json and use the neutral build.");
            return 1;
        }
        if (options.ShouldInspect == true)
        {
            constexpr float64 OFF_KEY_SECONDS = 0.007;
            const float64 left = edit.PeakSeconds - edit.HalfWindowSeconds;
            const float64 right = edit.PeakSeconds + edit.HalfWindowSeconds;
            for (const float64 time : {math::Max(0.0, left - OFF_KEY_SECONDS),
                                       left,
                                       edit.PeakSeconds,
                                       right,
                                       math::Min(CLIP_SECONDS, right + OFF_KEY_SECONDS)})
            {
                EditSample sample;
                if (motion.TrySeekEdit(time, sample) == false)
                {
                    return 1;
                }
                LUDUS_LOG_INFO(DEMO_LOG,
                               "{} s wrist {} {} {} sole {} {} {}",
                               time,
                               sample.WristWorld.X,
                               sample.WristWorld.Y,
                               sample.WristWorld.Z,
                               sample.SoleWorld.X,
                               sample.SoleWorld.Y,
                               sample.SoleWorld.Z);
            }
            return 0;
        }
    }
    else if (options.ShouldInspect == true)
    {
        LUDUS_LOG_ERROR(DEMO_LOG, "Pass --animation PROJECT with --inspect-animation.");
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
