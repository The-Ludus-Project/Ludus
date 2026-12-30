#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::audio::midi::internal
{
enum class Controller : foundation::uint8
{
    BankHigh = 0,
    Volume = 7,
    Pan = 10,
    Expression = 11,
    BankLow = 32,
    Sustain = 64,
    Silence = 120,
    ReleaseAll = 123
};
} // namespace ludus::audio::midi::internal
