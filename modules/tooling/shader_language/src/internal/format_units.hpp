#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>
#include <ludus/tooling/shader_language/token.hpp>

#include "call_layout.hpp"

#include <string_view>

namespace ludus::tooling::shader_language::internal
{
/// Index of no unit: the file itself.
inline constexpr foundation::usize NO_FORMAT_UNIT = ~foundation::usize{0};

/// A run of tokens that formatting treats as one thing: a statement, declaration, enumerator, `case`
/// label, block, own-line comment or directive. Units nest and never partly overlap.
struct FormatUnit final
{
    /// First token index.
    foundation::usize First = 0;
    /// Last token index, included.
    foundation::usize Last = 0;
    /// Index of the innermost enclosing unit, or NO_FORMAT_UNIT.
    foundation::usize Parent = NO_FORMAT_UNIT;
    /// Written in a file, namespace or struct body rather than among statements.
    bool IsDeclaration = false;
    /// The braces of the parent unit. A caret on them means the parent.
    bool IsBody = false;
    /// A comment that follows the preceding unit on its line.
    bool IsAttached = false;
    /// A comment that precedes the next unit on its line.
    bool IsLeading = false;
    /// Every bracket and terminator of the unit and its children is present.
    bool IsComplete = true;
};

/// The units of one source.
struct FormatUnits final
{
    /// Every unit, each before its children, in source order.
    foundation::Array<FormatUnit> Units;
    /// Per token, the index of its innermost unit.
    foundation::Array<foundation::usize> Leaves;
};

/// @brief Find the units of a lexed source whose brackets the printer has classified.
///
/// Works on the unpreprocessed tokens, as the printer does. Broken code yields incomplete units
/// instead of an error, so the statements around it stay usable.
/// @param text Source the tokens were lexed from.
/// @param tokens Tokens of `text`, comments included.
/// @param cells One printed cell per token.
/// @param outUnits Receives the units; earlier contents are replaced.
/// @return False when out of memory.
[[nodiscard]] bool BuildFormatUnits(std::string_view text,
                                    const foundation::Array<Token>& tokens,
                                    const foundation::Array<LayoutCell>& cells,
                                    FormatUnits& outUnits) noexcept;

/// The comparison bytes can be smaller than the editable unit (e.g. a block header).
struct FormatSection final
{
    std::string_view Bytes;
    FormatSpan Target;
    bool IsComplete = true;
};

[[nodiscard]] Status CollectFormatSections(std::string_view text,
                                           const foundation::Array<Token>& tokens,
                                           const foundation::Array<LayoutCell>& cells,
                                           AutomaticFormatScope scope,
                                           foundation::usize typedOffset,
                                           foundation::Array<FormatSection>& outSections) noexcept;
[[nodiscard]] Status SelectChangedSections(const foundation::Array<FormatSection>& before,
                                           const foundation::Array<FormatSection>& after,
                                           foundation::Array<FormatSpan>& outTargets) noexcept;
} // namespace ludus::tooling::shader_language::internal
