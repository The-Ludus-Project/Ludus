#pragma once

// Minimal in-memory WAV fixture builder for audio tests. Produces a canonical
// 16-bit PCM WAV (mono or stereo) that the pinned miniaudio decoder accepts.
// Test-only; not part of the engine.

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <cmath>
#include <cstring>

namespace ludus::audio::test
{
using ludus::foundation::Array;
using ludus::foundation::uint16;
using ludus::foundation::uint32;
using ludus::foundation::uint8;

// A RIFF/WAVE file whose format chunk claims 0xFFFFFFFF bytes. miniaudio before 0.11.26 converted the
// remainder to a negative seek and parsed the same chunks forever (CVE-2026-150624). Thanks to the
// reporter of mackron/miniaudio issue 1151, "Infinite loop in ma_dr_wav_init__internal from a 69-byte
// WAV with a forged chunk size", for the sample: https://github.com/mackron/miniaudio/issues/1151
inline constexpr foundation::usize FORGED_WAV_BYTES = 69;
inline constexpr foundation::StaticArray<uint8, FORGED_WAV_BYTES> FORGED_FORMAT_SIZE_WAV = {{
    0x52, 0x49, 0x46, 0x46, 0x24, 0x77, 0x01, 0x00, 0x57, 0x41, 0x56, 0x45, 0x66, 0x6D, 0x74, 0x20, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0x08, 0x00, 0x10, 0x00, 0x00, 0x00, 0x01, 0x00, 0x47, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x27, 0x00, 0x00, 0x02, 0x00, 0x01, 0x00, 0x10, 0x20, 0x64, 0x61, 0x74, 0x61, 0x00, 0x56, 0x56, 0x56, 0x56,
    0x2F, 0xFF, 0xFF, 0xFF, 0x6F, 0x2D, 0x00, 0x80, 0x58, 0xAD, 0xFF, 0xA6, 0x60, 0x04, 0x00,
}};

inline void PutU32(Array<uint8>& b, uint32 v)
{
    b.Add(static_cast<uint8>(v & 0xFF));
    b.Add(static_cast<uint8>((v >> 8) & 0xFF));
    b.Add(static_cast<uint8>((v >> 16) & 0xFF));
    b.Add(static_cast<uint8>((v >> 24) & 0xFF));
}

inline void PutU16(Array<uint8>& b, uint16 v)
{
    b.Add(static_cast<uint8>(v & 0xFF));
    b.Add(static_cast<uint8>((v >> 8) & 0xFF));
}

// Build a sine-tone 16-bit PCM WAV. channels 1 or 2; frames samples per channel.
// test-only fixture builder; convertible params are intentional here.
inline Array<uint8> MakeSineWav(uint32 sampleRate, // NOLINT(bugprone-easily-swappable-parameters)
                                uint16 channels,
                                uint32 frames,
                                double freqHz = 440.0,
                                double amplitude = 0.5)
{
    const uint16 bitsPerSample = 16;
    const uint16 blockAlign = static_cast<uint16>(channels * (bitsPerSample / 8));
    const uint32 byteRate = sampleRate * blockAlign;
    const uint32 dataBytes = frames * blockAlign;

    Array<uint8> b;
    b.EnsureCapacity(44 + dataBytes);
    // RIFF header
    const uint8 riff[4] = {'R', 'I', 'F', 'F'};
    b.AddRange(foundation::BorrowedView<const uint8>(riff, 4));
    PutU32(b, 36 + dataBytes);
    const uint8 wave[4] = {'W', 'A', 'V', 'E'};
    b.AddRange(foundation::BorrowedView<const uint8>(wave, 4));
    // fmt chunk
    const uint8 fmt[4] = {'f', 'm', 't', ' '};
    b.AddRange(foundation::BorrowedView<const uint8>(fmt, 4));
    PutU32(b, 16);
    PutU16(b, 1); // PCM
    PutU16(b, channels);
    PutU32(b, sampleRate);
    PutU32(b, byteRate);
    PutU16(b, blockAlign);
    PutU16(b, bitsPerSample);
    // data chunk
    const uint8 data[4] = {'d', 'a', 't', 'a'};
    b.AddRange(foundation::BorrowedView<const uint8>(data, 4));
    PutU32(b, dataBytes);
    for (uint32 f = 0; f < frames; ++f)
    {
        const double t = static_cast<double>(f) / static_cast<double>(sampleRate);
        const double s = amplitude * std::sin(2.0 * 3.14159265358979323846 * freqHz * t);
        const auto sample = static_cast<int16_t>(s * 32767.0);
        for (uint16 c = 0; c < channels; ++c)
        {
            b.Add(static_cast<uint8>(static_cast<uint16>(sample) & 0xFF));
            b.Add(static_cast<uint8>((static_cast<uint16>(sample) >> 8) & 0xFF));
        }
    }
    return b;
}

// Distinct left/right constant WAV (for L/R adapter parity tests, A2).
// test-only fixture builder; convertible params are intentional here.
inline Array<uint8> MakeLrWav(uint32 sampleRate, // NOLINT(bugprone-easily-swappable-parameters)
                              uint32 frames,
                              int16_t left,
                              int16_t right)
{
    Array<uint8> b;
    const uint16 channels = 2;
    const uint16 bitsPerSample = 16;
    const uint16 blockAlign = static_cast<uint16>(channels * (bitsPerSample / 8));
    const uint32 byteRate = sampleRate * blockAlign;
    const uint32 dataBytes = frames * blockAlign;
    const uint8 riff[4] = {'R', 'I', 'F', 'F'};
    b.AddRange(foundation::BorrowedView<const uint8>(riff, 4));
    PutU32(b, 36 + dataBytes);
    const uint8 wave[4] = {'W', 'A', 'V', 'E'};
    b.AddRange(foundation::BorrowedView<const uint8>(wave, 4));
    const uint8 fmt[4] = {'f', 'm', 't', ' '};
    b.AddRange(foundation::BorrowedView<const uint8>(fmt, 4));
    PutU32(b, 16);
    PutU16(b, 1);
    PutU16(b, channels);
    PutU32(b, sampleRate);
    PutU32(b, byteRate);
    PutU16(b, blockAlign);
    PutU16(b, bitsPerSample);
    const uint8 data[4] = {'d', 'a', 't', 'a'};
    b.AddRange(foundation::BorrowedView<const uint8>(data, 4));
    PutU32(b, dataBytes);
    for (uint32 f = 0; f < frames; ++f)
    {
        PutU16(b, static_cast<uint16>(left));
        PutU16(b, static_cast<uint16>(right));
    }
    return b;
}

} // namespace ludus::audio::test
