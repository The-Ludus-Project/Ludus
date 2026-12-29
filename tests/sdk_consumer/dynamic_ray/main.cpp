#include "dynamic_replay.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/runtime/resources/scene.h>

int main(int count, char** arguments)
{
    using namespace ludus::foundation;
    logging::LogConfig settings;
    settings.Mode = logging::LogMode::Synchronous;
    settings.EnableFile = false;
    settings.EnableDebugger = false;
    static_cast<void>(logging::LogSystem::Initialize(settings));
    ludus::resources::SceneDefinition world;
    LUDUS_REQUIRE(count == 1 || count == 2);
    if (count == 2)
    {
        constexpr usize MAX_PACKET = 1024 * 1024;
        filesystem::Directory directory;
        filesystem::File file;
        Array<uint8> bytes;
        LUDUS_REQUIRE(directory.Open(arguments[1]).Succeeded() == true);
        LUDUS_REQUIRE(directory.OpenRead("scene.luscn", file).Succeeded() == true);
        LUDUS_REQUIRE(file.Size() <= MAX_PACKET && bytes.TryResize(static_cast<usize>(file.Size())) == true);
        const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
        LUDUS_REQUIRE(read.Outcome.Succeeded() == true && read.BytesRead == bytes.GetSize());
        LUDUS_REQUIRE(ludus::resources::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), world) ==
                      ludus::resources::Status::Ok);
    }
    const int32 result = ludus::testing::RunDynamicReplay(count == 2 ? &world : nullptr);
    logging::LogSystem::Shutdown();
    return result;
}
