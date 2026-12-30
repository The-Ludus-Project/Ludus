#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace midi_fixture
{
// Original two-track "Arc" test cue. Conductor changes tempo at tick 480,
// marks tick 720 and rests to tick 960. Channel 3 holds the pedal across a release.
inline constexpr ludus::foundation::usize ARC_SIZE = 96;
inline constexpr ludus::foundation::StaticArray<ludus::foundation::uint8, ARC_SIZE> ARC{{
    'M',  'T',  'h', 'd',  0,    0,    0,    6,    0,    1,    0,    2,    1,    0xe0, 'M',  'T',
    'r',  'k',  0,   0,    0,    34,   0,    0xff, 3,    3,    'A',  'r',  'c',  0,    0xff, 0x58,
    4,    3,    2,   24,   8,    0x83, 0x60, 0xff, 0x51, 3,    0x0b, 0x71, 0xb0, 0x81, 0x70, 0xff,
    6,    1,    'X', 0x81, 0x70, 0xff, 0x2f, 0,    'M',  'T',  'r',  'k',  0,    0,    0,    32,
    0,    0xc2, 41,  0,    0x92, 65,   72,   0x83, 0x60, 0xb2, 64,   127,  0,    0x92, 70,   49,
    0x81, 0x70, 65,  0,    0,    0xb2, 64,   0,    0,    0x82, 70,   27,   120,  0xff, 0x2f, 0,
}};

// Format 0 with a fractional number of frames per tick and a final rest.
inline constexpr ludus::foundation::usize PULSE_SIZE = 38;
inline constexpr ludus::foundation::StaticArray<ludus::foundation::uint8, PULSE_SIZE> PULSE{{
    'M', 'T', 'h', 'd', 0,    0,    0, 6, 0,    0,    0, 1,    3,  0xc0, 'M',  'T',  'r',  'k',  0,
    0,   0,   16,  0,   0xff, 0x51, 3, 7, 0xa1, 0x21, 1, 0x90, 60, 47,   0x87, 0x3f, 0xff, 0x2f, 0,
}};
} // namespace midi_fixture
