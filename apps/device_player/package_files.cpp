#include "package_files.h"

#include <dirent.h>
#include <sys/stat.h>

namespace ludus::device_player
{
using namespace foundation;
namespace
{
/// A package nests its payloads one directory deep; anything much deeper is not a package.
constexpr usize MAX_DEPTH = 8;

[[nodiscard]] bool TryJoin(std::string_view parent, std::string_view name, String& outPath) noexcept
{
    if (parent.empty() == true)
    {
        return outPath.TryAssign(name) == StringStatus::Ok;
    }
    return outPath.TryAssign(parent) == StringStatus::Ok && outPath.TryAppend("/") == StringStatus::Ok &&
           outPath.TryAppend(name) == StringStatus::Ok;
}

struct Listing final
{
    std::string_view Root;
    usize MaxEntries = 0;
    usize EntryCount = 0;
};

ListStatus
ListDirectory(Listing& inoutListing, std::string_view relative, usize depth, Array<String>& inoutPaths) noexcept
{
    String native;
    if (native.TryAssign(inoutListing.Root) != StringStatus::Ok ||
        (relative.empty() == false &&
         (native.TryAppend("/") != StringStatus::Ok || native.TryAppend(relative) != StringStatus::Ok)))
    {
        return ListStatus::OutOfMemory;
    }
    DIR* directoryOrNull = opendir(native.GetData());
    if (directoryOrNull == nullptr)
    {
        return ListStatus::Unreadable;
    }
    ListStatus status = ListStatus::Ok;
    for (const dirent* entryOrNull = readdir(directoryOrNull); entryOrNull != nullptr && status == ListStatus::Ok;
         entryOrNull = readdir(directoryOrNull))
    {
        const std::string_view name{static_cast<const char*>(entryOrNull->d_name)};
        if (name == "." || name == "..")
        {
            continue;
        }
        if (++inoutListing.EntryCount > inoutListing.MaxEntries || depth >= MAX_DEPTH)
        {
            status = ListStatus::TooMany;
            break;
        }
        String path;
        String file;
        if (TryJoin(relative, name, path) == false || TryJoin(native.GetView(), name, file) == false)
        {
            status = ListStatus::OutOfMemory;
            break;
        }
        struct stat information = {};
        if (lstat(file.GetData(), &information) != 0)
        {
            status = ListStatus::Unreadable;
        }
        else if (S_ISDIR(information.st_mode))
        {
            status = ListDirectory(inoutListing, path.GetView(), depth + 1, inoutPaths);
        }
        else
        {
            const bool isFile = S_ISREG(information.st_mode);
            status = inoutPaths.TryAdd(Move(path)) == false ? ListStatus::OutOfMemory
                     : isFile == true                       ? ListStatus::Ok
                                                            : ListStatus::NotAFile;
        }
    }
    static_cast<void>(closedir(directoryOrNull));
    return status;
}
} // namespace

ListStatus ListPackageFiles(std::string_view directory, usize maxEntries, Array<String>& outPaths) noexcept
{
    outPaths.Clear();
    Listing listing{ .Root = directory, .MaxEntries = maxEntries };
    return ListDirectory(listing, {}, 0, outPaths);
}
} // namespace ludus::device_player
