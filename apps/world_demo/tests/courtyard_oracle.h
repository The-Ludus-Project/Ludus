#pragma once

#include "building/courtyard.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace ludus::world_demo::building::oracle
{
// Enumerated independently of the authored room rectangles and their order.
inline constexpr foundation::StaticArray<std::string_view, ROWS> MASK{{
    "0000000110000000",
    "2222222222222222",
    "2222222222222222",
    "0033330000444444",
    "0033330000444444",
    "3333330000444444",
    "5555555555555566",
    "5555555555555566",
}};

} // namespace ludus::world_demo::building::oracle
