#pragma once

#include <ludus/foundation/base/core.h>

#include <string_view>

// Spelling rules of names, shared by the style rules and the argument migration.
namespace ludus::tooling::shader_language::internal
{
inline constexpr foundation::usize MAX_SUGGESTION_LENGTH = 64;
[[nodiscard]] foundation::uint32 EditDistanceIgnoreCase(std::string_view left, std::string_view right) noexcept;

[[nodiscard]] LUDUS_INLINE constexpr bool IsUpper(char value) noexcept
{
    return value >= 'A' && value <= 'Z';
}

[[nodiscard]] LUDUS_INLINE constexpr bool IsLower(char value) noexcept
{
    return value >= 'a' && value <= 'z';
}

[[nodiscard]] LUDUS_INLINE constexpr char ToUpper(char value) noexcept
{
    return IsLower(value) == true ? static_cast<char>(value - 'a' + 'A') : value;
}

[[nodiscard]] LUDUS_INLINE constexpr char ToLower(char value) noexcept
{
    return IsUpper(value) == true ? static_cast<char>(value - 'A' + 'a') : value;
}

/// True when `name` starts with `prefix` followed by an uppercase letter, so `outgoingWorld` does
/// not start with the word `out`.
[[nodiscard]] constexpr bool HasWordPrefix(std::string_view name, std::string_view prefix) noexcept
{
    return name.size() > prefix.size() && name.starts_with(prefix) == true && IsUpper(name[prefix.size()]) == true;
}

/// True when a boolean name reads as a question: is, has, should or can, then an uppercase letter.
[[nodiscard]] constexpr bool IsQuestion(std::string_view name, bool isPascal) noexcept
{
    if (isPascal == true)
    {
        return HasWordPrefix(name, "Is") == true || HasWordPrefix(name, "Has") == true ||
               HasWordPrefix(name, "Should") == true || HasWordPrefix(name, "Can") == true;
    }
    return HasWordPrefix(name, "is") == true || HasWordPrefix(name, "has") == true ||
           HasWordPrefix(name, "should") == true || HasWordPrefix(name, "can") == true;
}
} // namespace ludus::tooling::shader_language::internal
