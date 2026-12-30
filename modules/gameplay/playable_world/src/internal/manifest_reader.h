#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <string_view>

namespace ludus::first_person::detail
{
/// Compare lowercase hexadecimal text with a digest.
[[nodiscard]] bool MatchesDigest(std::string_view encoded, const content::Digest& digest) noexcept;

/// Read an invertible affine frame: twelve numbers, the three columns and then the translation. outFrame changes on
/// success only.
[[nodiscard]] bool ReadAffineFrame(foundation::parsing::JsonValue value, foundation::math::Affine3& outFrame) noexcept;
} // namespace ludus::first_person::detail
