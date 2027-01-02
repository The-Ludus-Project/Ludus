#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>

#include <ludus/audio/midi/render.h>

#include <string_view>

namespace ludus::audio::midi::internal
{
constexpr uint8 CHANNEL_COUNT = 16;
constexpr uint8 PERCUSSION_CHANNEL = 10;
constexpr uint8 MAX_DATA = 127;
constexpr uint16 MAX_BANK = 16383;
constexpr uint32 PCM_SCALE = 32768;

/// Supplies encoded samples to the bank reader. A successful view stays valid until the next call.
struct SampleSource final
{
    void* ContextOrNull = nullptr;
    Diagnostic (*Load)(void* contextOrNull,
                       std::string_view path,
                       foundation::BorrowedView<const uint8>& outEncoded) noexcept;
};
inline constexpr Diagnostic SAMPLE_UNREADABLE{
    Status::Malformed,
    {},
    "Restore a readable regular sample under the project root within the encoded size limit.",
    0,
    BROWSER_ENCODED_CAP_BYTES};

/// ReadBank without a root, for importers that keep the exact encoded bytes they decode.
[[nodiscard]] Diagnostic ReadBankFrom(const SampleSource& samples,
                                      foundation::BorrowedView<const uint8> manifest,
                                      Bank& inoutBank,
                                      Cancellation cancellation) noexcept;
[[nodiscard]] Diagnostic ValidateBank(const Bank& bank) noexcept;
} // namespace ludus::audio::midi::internal
