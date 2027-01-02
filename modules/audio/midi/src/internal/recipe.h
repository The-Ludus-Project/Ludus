#pragma once

#include <ludus/audio/midi/render.h>

#include <ludus/foundation/base/checked_integer.hpp>

#include <ludus/content/content.h>
#include <ludus/content/json.h>

namespace ludus::audio::midi::internal
{
/// Lowercase hexadecimal characters in a SHA-256 digest.
constexpr usize DIGEST_TEXT_BYTES = 2 * sizeof(ludus::content::Digest::Data);
using DigestText = ludus::content::Text<DIGEST_TEXT_BYTES>;
[[nodiscard]] DigestText FormatDigest(const ludus::content::Digest& digest) noexcept;
/// Identify the built-in patches and PCM, so a changed starter bank cannot pass as the saved one.
[[nodiscard]] ludus::content::Digest HashStarterBank(const Bank& bank) noexcept;

template <typename Integer>
[[nodiscard]] bool ReadInteger(ludus::content::JsonValue row, const char* name, Integer& outValue) noexcept
{
    uint64 value = 0;
    return row.Get(name).Integer(value) == true && foundation::TryIntegerCast(value, outValue) == true;
}
} // namespace ludus::audio::midi::internal
