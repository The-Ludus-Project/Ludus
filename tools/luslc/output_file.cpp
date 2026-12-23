#include "output_file.hpp"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/tooling/shader_compiler/compiler.hpp>

#include "support.hpp"

#include <span>
#include <string_view>

namespace ludus::tools::luslc
{
bool WriteFile(std::string_view path, const Array<char>& text) noexcept
{
    usize slash = path.rfind('/');
#if defined(LUDUS_PLATFORM_WINDOWS)
    const usize backslash = path.rfind('\\');
    if (backslash != std::string_view::npos && (slash == std::string_view::npos || backslash > slash))
    {
        slash = backslash;
    }
#endif
    const std::string_view directory = slash == std::string_view::npos ? std::string_view(".") : path.substr(0, slash);
    const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    filesystem::WriteDirectory output;
    if (output.Open(directory.empty() == true ? std::string_view("/") : directory).Succeeded() == false)
    {
        return false;
    }
    filesystem::WriteOptions options;
    options.MaxBytes = compiler::MAX_SOURCE_BYTES;
    options.Sync = filesystem::SyncPolicy::PublishOnly;
    const filesystem::PublicationResult published =
        output.Publish(name,
                       std::span<const uint8>(reinterpret_cast<const uint8*>(text.GetData()), text.GetSize()),
                       options);
    return published.Published == true;
}
} // namespace ludus::tools::luslc
