#pragma once

// Bounded, truncating text assembly for EG1 diagnostics and property paths.

#include <ludus/content/content.h>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

namespace ludus::content::procedural
{
/// Working buffer of a diagnostic message or repair description.
using BiomeMessageBuffer = foundation::StaticString<content::MAX_MESSAGE_BYTES>;

/// Append as much of value as fits; a diagnostic keeps its prefix rather than failing.
template <foundation::usize CAPACITY>
void AppendBiomeText(foundation::StaticString<CAPACITY>& inoutText, std::string_view value) noexcept
{
    const foundation::usize room = CAPACITY - inoutText.GetSize();
    const std::string_view prefix = value.substr(0, value.size() < room ? value.size() : room);
    const foundation::StringStatus status = inoutText.TryAppend(prefix);
    static_cast<void>(status);
}

/// Decimal text of an unsigned integer.
void AppendBiomeUnsigned(BiomeMessageBuffer& inoutText, foundation::uint64 value) noexcept;
/// Shortest round-trip text of a finite number, or "non-finite".
void AppendBiomeNumber(BiomeMessageBuffer& inoutText, foundation::float64 value) noexcept;

/// Copy a finished buffer into a bounded message.
inline void SetBiomeMessage(content::MessageText& outMessage, const BiomeMessageBuffer& text) noexcept
{
    const bool isSet = outMessage.Set(text.GetView());
    static_cast<void>(isSet);
}
} // namespace ludus::content::procedural
