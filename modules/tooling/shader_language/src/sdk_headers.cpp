// Recognition of engine SDK headers by exact content
// (docs/architecture/shading-language.md#visibility-origin-warning). The expected digests come from
// the checked-in generated headers at configure time, so ShaderLanguage needs no Renderer link.

#include "internal/sdk_headers.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/hash/sha256.hpp>

#include <span>
#include <string_view>

#include "sdk_header_digests.inc"

namespace ludus::tooling::shader_language::internal
{
namespace
{
/// Lowercase hexadecimal digits.
constexpr std::string_view HEXADECIMAL_DIGITS = "0123456789abcdef";
/// Bits of one hexadecimal digit.
constexpr foundation::uint32 HEXADECIMAL_DIGIT_BITS = 4;
/// Mask of one hexadecimal digit.
constexpr foundation::uint8 HEXADECIMAL_DIGIT_MASK = 0x0f;

static_assert(SCENE_SHADER_HEADER_SHA256.size() == 2 * foundation::SHA256_DIGEST_BYTES);

[[nodiscard]] bool IsDigest(const foundation::Sha256Digest& digest, std::string_view hexadecimal) noexcept
{
    for (foundation::usize i = 0; i < foundation::SHA256_DIGEST_BYTES; ++i)
    {
        const foundation::uint8 byte = digest.Bytes[i];
        if (hexadecimal[2 * i] != HEXADECIMAL_DIGITS[byte >> HEXADECIMAL_DIGIT_BITS] ||
            hexadecimal[2 * i + 1] != HEXADECIMAL_DIGITS[byte & HEXADECIMAL_DIGIT_MASK])
        {
            return false;
        }
    }
    return true;
}
} // namespace

SdkHeader IdentifySdkHeader(std::string_view text) noexcept
{
    if (text.size() != SCENE_SHADER_HEADER_BYTES)
    {
        return SdkHeader::None;
    }
    const foundation::Sha256Digest digest = foundation::ComputeSha256(
        std::span<const foundation::uint8>(reinterpret_cast<const foundation::uint8*>(text.data()), text.size()));
    return IsDigest(digest, SCENE_SHADER_HEADER_SHA256) == true ? SdkHeader::SceneShader : SdkHeader::None;
}
} // namespace ludus::tooling::shader_language::internal
