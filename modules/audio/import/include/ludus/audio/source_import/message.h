#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

namespace ludus::audio::source_import
{
/// Longest import explanation in bytes: a resource path, two IDs and the surrounding sentences.
inline constexpr foundation::usize MAX_IMPORT_MESSAGE_BYTES = 2048;

/// Bounded plain-text explanation that owns its bytes and never allocates.
/// A piece that does not fit is left out whole, so the text stays valid UTF-8.
class ImportMessage final
{
public:
    /// Append UTF-8 text. @return This message, for chaining.
    ImportMessage& Append(std::string_view text) noexcept;
    /// Append an unsigned decimal number. @return This message, for chaining.
    ImportMessage& AppendNumber(foundation::uint64 value) noexcept;
    /// Borrow the text until the next append or destruction.
    [[nodiscard]] std::string_view GetView() const& noexcept
    {
        return mText.GetView();
    }
    /// Deleted so a view cannot outlive a temporary message.
    [[nodiscard]] std::string_view GetView() const&& = delete;
    /// Return whether no text was added.
    [[nodiscard]] bool IsEmpty() const noexcept
    {
        return mText.IsEmpty();
    }

private:
    foundation::StaticString<MAX_IMPORT_MESSAGE_BYTES> mText;
};
} // namespace ludus::audio::source_import
