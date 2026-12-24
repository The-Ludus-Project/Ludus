#pragma once

// Bounded, truncating text assembly for EG5 names, property paths and diagnostics.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/foundation/strings/utf8.hpp>

#include <initializer_list>
#include <span>
#include <string_view>

namespace ludus::content::procedural
{
/// Working buffer of a diagnostic message or repair.
using ClimateMessageBuffer = foundation::StaticString<content::MAX_MESSAGE_BYTES>;

/// Append as much of value as fits without splitting a UTF-8 sequence; a diagnostic keeps its prefix.
template <foundation::usize CAPACITY>
void AppendClimateText(foundation::StaticString<CAPACITY>& inoutText, std::string_view value) noexcept
{
    foundation::usize room = CAPACITY - inoutText.GetSize();
    foundation::Utf8View text;
    foundation::usize errorOffset = 0;
    if (value.size() > room && foundation::ValidateUtf8(value, text, errorOffset) == foundation::StringStatus::Ok)
    {
        room = foundation::FindPrecedingUtf8Boundary(text, room);
    }
    const foundation::StringStatus status = inoutText.TryAppend(value.substr(0, room));
    static_cast<void>(status);
}

/// Append the shortest round-trip text of a finite number; a whole number has no decimal point.
template <foundation::usize CAPACITY>
void AppendClimateNumber(foundation::StaticString<CAPACITY>& inoutText, foundation::float64 value) noexcept
{
    constexpr foundation::usize NUMBER_TEXT_BYTES = 64;
    foundation::StaticArray<foundation::uint8, NUMBER_TEXT_BYTES> storage{};
    foundation::parsing::JsonWriter writer(std::span<foundation::uint8>(storage.GetData(), storage.GetSize()));
    // Whole numbers up to this magnitude convert to an integer exactly.
    constexpr foundation::float64 MAX_WHOLE_VALUE = 9007199254740992.0;
    const foundation::float64 magnitude = foundation::math::Abs(value);
    if (magnitude <= MAX_WHOLE_VALUE && foundation::math::Floor(magnitude) == magnitude)
    {
        writer.Raw(value < 0 ? "-" : "");
        writer.Integer(static_cast<foundation::uint64>(magnitude));
    }
    else
    {
        writer.Number(value);
    }
    std::span<const foundation::uint8> output;
    if (writer.Finish(output) != foundation::parsing::ParseStatus::Ok || output.empty() == true)
    {
        AppendClimateText(inoutText, "a non-finite number");
        return;
    }
    // Finish appends one newline.
    AppendClimateText(inoutText, std::string_view(reinterpret_cast<const char*>(output.data()), output.size() - 1));
}

/// Append several texts.
template <foundation::usize CAPACITY>
void AppendClimateTexts(foundation::StaticString<CAPACITY>& inoutText,
                        std::initializer_list<std::string_view> values) noexcept
{
    for (const std::string_view value : values)
    {
        AppendClimateText(inoutText, value);
    }
}

/// Copy a finished buffer into a bounded message.
inline void SetClimateMessage(content::MessageText& outMessage, const ClimateMessageBuffer& text) noexcept
{
    const bool isSet = outMessage.Set(text.GetView());
    static_cast<void>(isSet);
}
} // namespace ludus::content::procedural
