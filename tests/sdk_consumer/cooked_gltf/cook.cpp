#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#include <span>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace cook = ludus::content::scene_cook;
namespace content = ludus::content;
LUDUS_DEFINE_LOG_CATEGORY(LOG_COOK, "gltf-delivery-cook");

bool Prepare(std::string_view root, std::string_view input, std::string_view output, bool shouldImport) noexcept
{
    cook::AssetError error;
    Array<uint8> level;
    content::Bytes projected;
    std::span<const uint8> bytes;
    if (shouldImport == true)
    {
        // A controlled UUID sequence makes the same fixture's logical identities
        // comparable across independent cooks. Real project imports use entropy.
        uint8 sequence = 0;
        const cook::UuidSource uuids{
            [](void* context, uint8(&outBytes)[identity::UUID_BYTE_COUNT]) noexcept {
                for (uint8& byte : outBytes)
                {
                    byte = 0;
                }
                outBytes[sizeof(outBytes) - 1] = ++*static_cast<uint8*>(context);
            },
            &sequence,
        };
        cook::AssetOptions options;
        options.UuidsOrNull = &uuids;
        options.SourceEntry = "scene.gltf";
        options.SourceOrigin = "fixture:cc0-gltf-maps-v1";
        if (cook::CreateLevel("glTF maps", options, level, error) == false ||
            cook::ImportScene(root, input, {level.GetData(), level.GetSize()}, options, level, error) == false)
        {
            LUDUS_LOG_ERROR(LOG_COOK, "Import failed: {}", error.Message.View());
            return false;
        }
        bytes = {level.GetData(), level.GetSize()};
    }
    else
    {
        const usize filename = input.rfind('/');
        if (filename == std::string_view::npos || content::ReadFile(input.substr(0, filename),
                                                                    input.substr(filename + 1),
                                                                    cook::MAX_METADATA_BYTES,
                                                                    projected) != content::Status::Ok)
        {
            LUDUS_LOG_ERROR(LOG_COOK, "Cannot read the saved World's projected level {}", input);
            return false;
        }
        bytes = projected.Data();
    }
    Array<uint8> manifest;
    if (cook::PublishLevel(root, bytes, output, cook::DumpLayout::Canonical, manifest, error) == false)
    {
        LUDUS_LOG_ERROR(LOG_COOK, "Scene closure failed: {}", error.Message.View());
        return false;
    }
    return true;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    logging::LogConfig configuration;
    configuration.EnableFile = false;
    logging::LogSystem::Initialize(configuration);
    constexpr int REQUIRED_ARGUMENTS = 5;
    const bool isSuccessful =
        argumentCount == REQUIRED_ARGUMENTS &&
        Prepare(arguments[1], arguments[2], arguments[3], std::string_view(arguments[4]) == "import");
    logging::LogSystem::Shutdown();
    return isSuccessful == true ? 0 : 1;
}
