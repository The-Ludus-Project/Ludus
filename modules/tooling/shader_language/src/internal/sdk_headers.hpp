#pragma once

#include <ludus/tooling/shader_language/preprocessor.hpp>

#include <string_view>

namespace ludus::tooling::shader_language::internal
{
/// @brief The SDK header whose exact content is `text`, or SdkHeader::None.
///
/// Hashes only a file whose size equals a known header's, so other files cost one comparison.
[[nodiscard]] SdkHeader IdentifySdkHeader(std::string_view text) noexcept;
} // namespace ludus::tooling::shader_language::internal
