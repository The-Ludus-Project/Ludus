#pragma once

#include <ludus/tooling/shader_language/diagnostic.hpp>
#include <ludus/tooling/shader_language/syntax.hpp>

#include <string_view>

// Names of writable parameters before and after their direction prefix is dropped
// (docs/architecture/shading-language.md#directional-argument-bindings).
namespace ludus::tooling::shader_language::internal
{
/// @brief `name` without the `out` or `inout` prefix that repeats `direction`.
///
/// `outRadiance` becomes `radiance`, and a boolean keeps reading as a question: `outVisible` becomes
/// `isVisible`. A repeated prefix goes too, so the result has none.
/// @return Empty when `name` has no such prefix, as `outgoingWorld`, or the result does not fit.
[[nodiscard]] FixText MakeUnprefixedName(std::string_view name, ParameterDirection direction, bool isBool) noexcept;

/// True when dropping the direction prefix of `label` gives `name`.
[[nodiscard]] bool
IsPrefixedNameOf(std::string_view label, std::string_view name, ParameterDirection direction, bool isBool) noexcept;
} // namespace ludus::tooling::shader_language::internal
