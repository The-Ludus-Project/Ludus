#pragma once

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::first_person::sky_control
{
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

inline constexpr char COMMAND_FILE[] = "sky-command";
inline constexpr char PRESENTED_FILE[] = "sky-presented";
/// Created by the Editor only after the hosted World reaches Controllable.
inline constexpr char VISIBLE_FILE[] = "world-visible";
inline constexpr uint64 SPEED_PERCENT = 100;
inline constexpr foundation::int64 J2000_UNIX_MILLISECONDS = 946728000000;
inline constexpr foundation::int64 MILLISECONDS_PER_DAY = 86400000;
inline constexpr usize COMMAND_WORDS = 3;
inline constexpr usize PRESENTED_WORDS = 9;
/// Written before PRESENTED_FILE for the same frame, only in a World with weather. It is a file of its own so that an
/// Editor and a player from SDK versions with and without it still understand each other.
inline constexpr char WEATHER_FILE[] = "weather-presented";
inline constexpr usize WEATHER_WORDS = 6;
inline constexpr foundation::int64 MICROMETRES_PER_METRE = 1'000'000;
inline constexpr foundation::int64 MILLIMETRES_PER_METRE = 1'000;

/// Single-writer command. Argument is J2000 milliseconds for Scrub or a percent of authored speed.
enum class Command : uint8
{
    Pause = 1,
    Resume,
    Step,
    Scrub,
    Speed,
    Reset,
};

// A private, launch-scoped protocol. Command words are serial, command and argument. Presented words
// are acknowledged serial, UTC milliseconds since J2000, speed percent, pause flag, gameplay tick,
// elapsed simulation nanoseconds and the eye coordinates in signed micrometres. Weather words are the gameplay tick,
// the World wind at the eye in signed millimetres per second (X, Y, Z) and the distance the cloud wind has carried the
// clouds in signed millimetres (X, Z).
template <usize WordCount>
using Record = foundation::StaticArray<uint64, WordCount>;

template <usize WordCount>
using Bytes = foundation::StaticArray<uint8, WordCount * sizeof(uint64)>;

template <usize WordCount>
[[nodiscard]] Bytes<WordCount> Encode(const Record<WordCount>& record) noexcept
{
    Bytes<WordCount> bytes;
    for (usize i = 0; i < WordCount; ++i)
    {
        static_cast<void>(
            foundation::TryWriteLittleEndian(record[i], {bytes.GetData() + i * sizeof(uint64), sizeof(uint64)}));
    }
    return bytes;
}

template <usize WordCount>
[[nodiscard]] bool Decode(foundation::BorrowedView<const uint8> bytes, Record<WordCount>& outRecord) noexcept
{
    if (bytes.IsValid() == false || bytes.GetSize() != WordCount * sizeof(uint64))
    {
        return false;
    }
    for (usize i = 0; i < WordCount; ++i)
    {
        static_cast<void>(foundation::TryReadLittleEndian({bytes.GetDataOrNull() + i * sizeof(uint64), sizeof(uint64)},
                                                          outRecord[i]));
    }
    return true;
}
} // namespace ludus::first_person::sky_control
