// Atomic replacement of a file luslc writes.
#pragma once

#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::tools::luslc
{
/// Publish `text` at native path `path`, replacing it atomically.
[[nodiscard]] bool WriteFile(std::string_view path, const ludus::foundation::Array<char>& text) noexcept;
} // namespace ludus::tools::luslc
