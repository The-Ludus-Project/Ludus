#pragma once

// Byte and digest helpers shared by the human character test suites.

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_bytes.h>

#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace ludus::content::procedural::human_test
{
inline constexpr usize HEX_DIGITS = 16;
inline constexpr usize HEX_BITS = 4;
inline constexpr std::string_view HEX = "0123456789abcdef";
/// The H0 neutral mesh fingerprints from `family.json`.
inline constexpr std::string_view NEUTRAL_POSITIONS =
    "242b75c27a13052d726323443205b6e642c2b8606f8426da191cea3df0f6d1d1";
inline constexpr std::string_view NEUTRAL_TRIANGLES =
    "7bb82c27a63f39ba1672f3c0a0150767627862f8f6d379613043700b39cbd813";

inline std::string_view View(const Bytes& bytes)
{
    return bytes.String();
}

inline foundation::BorrowedView<const uint8> Borrow(std::string_view text)
{
    return {reinterpret_cast<const uint8*>(text.data()), text.size()};
}

inline GenerationDigest ParseDigest(std::string_view hex)
{
    GenerationDigest digest;
    REQUIRE(hex.size() == GENERATION_DIGEST_BYTES * 2);
    for (usize i = 0; i < GENERATION_DIGEST_BYTES; ++i)
    {
        digest.Data[i] = static_cast<uint8>((HEX.find(hex[i * 2]) << HEX_BITS) | HEX.find(hex[(i * 2) + 1]));
    }
    return digest;
}

inline void FormatDigest(const GenerationDigest& digest, Bytes& outText)
{
    REQUIRE(outText.Resize(GENERATION_DIGEST_BYTES * 2));
    for (usize i = 0; i < GENERATION_DIGEST_BYTES; ++i)
    {
        outText.Data()[i * 2] = static_cast<uint8>(HEX[digest.Data[i] / HEX_DIGITS]);
        outText.Data()[(i * 2) + 1] = static_cast<uint8>(HEX[digest.Data[i] % HEX_DIGITS]);
    }
}

/// The lowercase hexadecimal SHA-256 of bytes.
inline Bytes FormatSha(foundation::BorrowedView<const uint8> bytes)
{
    Bytes text;
    FormatDigest(ComputeGenerationDigest(bytes), text);
    return text;
}

/// Replace the first occurrence of before, which must exist.
inline Bytes Replace(std::string_view source, std::string_view before, std::string_view after)
{
    const usize offset = source.find(before);
    REQUIRE(offset != std::string_view::npos);
    Bytes result;
    REQUIRE(result.Resize(source.size() - before.size() + after.size()));
    usize index = 0;
    for (std::string_view part : {source.substr(0, offset), after, source.substr(offset + before.size())})
    {
        for (char character : part)
        {
            result.Data()[index++] = static_cast<uint8>(character);
        }
    }
    return result;
}

inline Bytes Copy(std::string_view text)
{
    Bytes result;
    REQUIRE(result.Resize(text.size()));
    for (usize i = 0; i < text.size(); ++i)
    {
        result.Data()[i] = static_cast<uint8>(text[i]);
    }
    return result;
}
} // namespace ludus::content::procedural::human_test
