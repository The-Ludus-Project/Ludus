#include "device_frame.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <cerrno>
#include <fcntl.h>
#include <span>
#include <sys/stat.h>
#include <unistd.h>

namespace ludus::device_player
{
using namespace foundation;
namespace
{
constexpr usize MAX_DESCRIPTION_BYTES = 1024;

[[nodiscard]] bool BuildFramePath(std::string_view directory, std::string_view name, String& outPath) noexcept
{
    String path;
    if (path.TryAppend(directory) != StringStatus::Ok || path.TryAppend("/") != StringStatus::Ok ||
        path.TryAppend(name) != StringStatus::Ok)
    {
        return false;
    }
    outPath = Move(path);
    return true;
}

[[nodiscard]] bool WriteWholeFile(const String& path, std::span<const uint8> bytes) noexcept
{
    const int file = open(path.GetData(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (file < 0)
    {
        return false;
    }
    bool isWritten = true;
    while (bytes.empty() == false && isWritten == true)
    {
        const isize count = write(file, bytes.data(), bytes.size());
        if (count > 0)
        {
            bytes = bytes.subspan(static_cast<usize>(count));
        }
        else
        {
            isWritten = count < 0 && errno == EINTR;
        }
    }
    return close(file) == 0 && isWritten == true;
}
} // namespace

bool WriteDeviceFrame(std::string_view directory, const DevicePackage& package, const DeviceFrame& frame) noexcept
{
    core::StaticArray<uint8, MAX_DESCRIPTION_BYTES> storage{};
    parsing::JsonWriter writer({storage.GetData(), storage.GetSize()});
    writer.Raw(R"({"format":"LudusDeviceFrame","version":)");
    writer.Integer(FRAME_VERSION);
    writer.Raw(R"(,"demo":)");
    writer.String(package.GetIdentity());
    writer.Raw(R"(,"graph":)");
    writer.String(package.GetGeneration());
    writer.Raw(R"(,"width":)");
    writer.Integer(frame.Width);
    writer.Raw(R"(,"height":)");
    writer.Integer(frame.Height);
    writer.Raw("}");
    std::span<const uint8> description;
    String pixelsPath;
    String descriptionPath;
    if (writer.Finish(description) != parsing::ParseStatus::Ok ||
        BuildFramePath(directory, FRAME_PIXELS_FILE, pixelsPath) == false ||
        BuildFramePath(directory, FRAME_DESCRIPTION_FILE, descriptionPath) == false)
    {
        return false;
    }
    // Remove the old description first, so a failed write never pairs it with new pixels.
    if (unlink(descriptionPath.GetData()) != 0 && errno != ENOENT)
    {
        return false;
    }
    return WriteWholeFile(pixelsPath, {frame.Pixels.GetData(), frame.Pixels.GetSize()}) == true &&
           WriteWholeFile(descriptionPath, description) == true;
}
} // namespace ludus::device_player
