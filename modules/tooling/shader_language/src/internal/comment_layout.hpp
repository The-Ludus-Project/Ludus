#pragma once

#include "format_controls.hpp"

namespace ludus::tooling::shader_language::internal
{
/// Token interval in the whitespace-only layout and count of replacement line comments.
struct ProseChange final
{
    usize First;
    usize End;
    usize Lines;
};

/// Work on verified layout columns. Leave outText empty when there are no replacements.
[[nodiscard]] Status FormatComments(const FormatInput& input,
                                    const Array<LayoutCell>& cells,
                                    const CallStyle& style,
                                    bool canReflow,
                                    Array<char>& outText,
                                    Array<ProseChange>& outChanges) noexcept;

/// Check one standalone paragraph at its original code anchor. Prefix, words and punctuation must match.
[[nodiscard]] bool HasSameWords(const FormatInput& original,
                                const FormatInput& printed,
                                const ProseChange& change,
                                usize replacement) noexcept;
} // namespace ludus::tooling::shader_language::internal
