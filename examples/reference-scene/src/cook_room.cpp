#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#include <ludus/content/scene_cook/scene_cook.h>

#include <string_view>

namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_ROOM, "ReferenceRoom");
}

// Accept the same cook-materials command as the source-tree developer tool.
// Keep the installed scene producer independent of the renderer executable.
int main(int argc, char** argv)
{
    namespace cook = ludus::content::scene_cook;
    constexpr int ARGUMENT_COUNT = 4;
    constexpr int OUTPUT_ARGUMENT = ARGUMENT_COUNT - 1;
    constexpr int COOK_FAILED_STEP = 19;
    if (argc != ARGUMENT_COUNT || std::string_view(argv[1]) != "cook-materials")
    {
        return 1;
    }
    cook::CookResult result;
    cook::CookError error;
    if (cook::CookMaterials(argv[2], result, error) == false ||
        cook::WriteCook(argv[OUTPUT_ARGUMENT], result, error) == false)
    {
        using namespace ludus::foundation::logging;
        LogConfig config;
        config.EnableFile = false;
        config.EnableDebugger = false;
        LogSystem::Initialize(config);
        LUDUS_LOG_ERROR(LOG_ROOM, "Check the room source and output directory. {}", error.Message.View());
        LogSystem::Shutdown();
        return COOK_FAILED_STEP;
    }
    return 0;
}
