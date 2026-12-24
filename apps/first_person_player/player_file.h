#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>

#include <string_view>

namespace ludus::first_person
{
/// Read a nonempty player input up to limit bytes. Preserve outBytes on failure.
[[nodiscard]] bool
ReadPlayerFile(std::string_view path, foundation::usize limit, foundation::Array<foundation::uint8>& outBytes) noexcept;
} // namespace ludus::first_person
