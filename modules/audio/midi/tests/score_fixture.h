#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>

#include <initializer_list>

namespace midi_fixture
{
using namespace ludus::foundation;
using Bytes = Array<uint8>;

inline void Append(Bytes& inoutBytes, std::initializer_list<uint8> values)
{
    inoutBytes.AddRange({values.begin(), values.size()});
}

inline void AppendVariable(Bytes& inoutBytes, uint32 value)
{
    if (value >= 128)
    {
        AppendVariable(inoutBytes, value >> 7);
        inoutBytes.GetLast() |= 128;
    }
    inoutBytes.Add(static_cast<uint8>(value & 127));
}

inline void AppendTrack(Bytes& inoutFile, const Bytes& track)
{
    const usize length = track.GetSize();
    Append(inoutFile,
           {'M',
            'T',
            'r',
            'k',
            static_cast<uint8>(length >> 24),
            static_cast<uint8>(length >> 16),
            static_cast<uint8>(length >> 8),
            static_cast<uint8>(length)});
    inoutFile.AddRange(track);
}

inline Bytes MakeFile(const Bytes& track, uint16 division = 480)
{
    Bytes file;
    Append(
        file,
        {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, static_cast<uint8>(division >> 8), static_cast<uint8>(division)});
    AppendTrack(file, track);
    return file;
}

inline Bytes MakeTrack(std::initializer_list<uint8> events)
{
    Bytes track;
    Append(track, events);
    Append(track, {0, 0xff, 0x2f, 0});
    return track;
}
} // namespace midi_fixture
