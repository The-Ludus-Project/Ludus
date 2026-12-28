#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <string_view>

namespace ludus::runtime::world_data::internal
{
/// View schema text without its optional terminator.
/// @pre The view is valid.
[[nodiscard]] LUDUS_INLINE std::string_view GetText(foundation::BorrowedView<const char> text) noexcept
{
    const foundation::usize size = text.GetSize();
    const foundation::usize length = size != 0 && text[size - 1] == '\0' ? size - 1 : size;
    return {text.GetDataOrNull(), length};
}
} // namespace ludus::runtime::world_data::internal
