#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/strings/utf8.hpp>

namespace ludus::foundation
{
/// Byte positions delimiting the default extended grapheme cluster at a requested offset.
struct GraphemeBoundaries final
{
    usize AtOrBefore = 0; ///< Largest boundary no greater than the offset.
    usize Next = 0;       ///< First boundary strictly after the offset, or the byte length at end.
};

/// Find Unicode 17 extended grapheme boundaries in validated UTF-8.
/// An offset beyond the text selects the end. No storage is allocated or retained.
/// The operation may scan from the start to account for contextual boundaries.
[[nodiscard]] GraphemeBoundaries FindGraphemeBoundaries(Utf8View text, usize offset) noexcept;
} // namespace ludus::foundation
