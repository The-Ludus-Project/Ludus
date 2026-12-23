#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <string_view>

namespace ludus::device_player
{
/// Listing outcome; see ListPackageFiles.
enum class ListStatus : foundation::uint8
{
    Ok,
    Unreadable,  ///< A directory could not be read.
    NotAFile,    ///< An entry is a link or a special file; outPaths ends with it.
    TooMany,     ///< More entries or a deeper tree than a package may hold.
    OutOfMemory, ///< Storage could not be allocated.
};
/// List every regular file below a native directory as '/'-separated relative paths, in no particular order.
/// Links are never followed.
/// @param maxEntries Files and directories admitted in total.
[[nodiscard]] ListStatus ListPackageFiles(std::string_view directory,
                                          foundation::usize maxEntries,
                                          foundation::Array<foundation::String>& outPaths) noexcept;
} // namespace ludus::device_player
