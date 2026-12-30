#pragma once

#include <ludus/audio/midi/render.h>

namespace ludus::audio::midi::internal
{
constexpr uint8 CHANNEL_COUNT = 16;
constexpr uint8 PERCUSSION_CHANNEL = 10;
constexpr uint8 MAX_DATA = 127;
constexpr uint16 MAX_BANK = 16383;
constexpr uint32 PCM_SCALE = 32768;

[[nodiscard]] Diagnostic ValidateBank(const Bank& bank) noexcept;
} // namespace ludus::audio::midi::internal
