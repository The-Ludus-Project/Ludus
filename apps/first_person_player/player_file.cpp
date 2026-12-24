#include "player_file.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/filesystem/filesystem.hpp>

namespace ludus::first_person
{
using namespace foundation;

bool ReadPlayerFile(std::string_view path, usize limit, Array<uint8>& outBytes) noexcept
{
    const usize slash = path.rfind('/');
    const std::string_view root = slash == path.npos ? "." : slash == 0 ? "/" : path.substr(0, slash);
    filesystem::Directory directory;
    filesystem::File file;
    Array<uint8> bytes;
    if (directory.Open(root).Succeeded() == false ||
        directory.OpenRead(path.substr(slash + 1), file).Succeeded() == false || file.Size() == 0 ||
        file.Size() > limit || bytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return false;
    }
    const filesystem::ReadResult read = file.ReadAt(0, {bytes.GetData(), bytes.GetSize()});
    if (read.Outcome.Succeeded() == false || read.BytesRead != bytes.GetSize())
    {
        return false;
    }
    outBytes = Move(bytes);
    return true;
}
} // namespace ludus::first_person
