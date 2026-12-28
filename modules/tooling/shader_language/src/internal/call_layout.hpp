#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/tooling/shader_language/token.hpp>

#include <string_view>

namespace ludus::tooling::shader_language::internal
{
struct CallStyle final
{
    foundation::usize Limit;
    foundation::usize MaxAlignment;
    foundation::usize Continuation;
    foundation::usize Tab;
};

/// A token and its preceding gap. The normal printer supplies spacing and hard breaks.
/// The call planner may replace only the soft breaks of a complete expression.
struct LayoutCell final
{
    foundation::usize Indent = 0;
    foundation::usize FlatEnd = 0;
    foundation::usize Close = 0;
    foundation::usize Spare = 0;
    /// Opening parenthesis that moves this continuation when padded. Call openers always follow a name.
    foundation::usize AlignedTo = 0;
    /// Identifier before the optional generic argument list, for call openers only.
    foundation::usize Callee = 0;
    foundation::usize Padding = 0;
    foundation::uint8 GridColumns = 0;
    bool HasGrid = false;
    bool HasFixedIndent = false;
    bool IsBlock = false;
    bool IsStatementStart = false;
    bool IsAttribute = false;
    bool IsSignature = false;
    bool IsUnary = false;
    bool ShouldStartLine = false;
    bool HasSpace = false;
    bool IsCall = false;
    bool IsBarrier = false;
    bool IsDirective = false;
    bool IsGeneric = false;
    bool IsVerbatim = false; // Includes the preceding gap, starting after a standalone marker.
    bool ShouldKeepBreaks = false;
    bool IsMarker = false;
    bool IsPlanned = false;
    /// A `{` that opens a block rather than an initializer list.
    bool IsBlockOpen = false;
    /// The `:` that ends a `case` or `default` label.
    bool IsLabelColon = false;
};

/// Advance a display column through validated UTF-8 without consulting a locale.
[[nodiscard]] foundation::usize
AdvanceColumn(std::string_view text, foundation::usize column, foundation::usize tab) noexcept;

/// Plan shader declarations and expressions on the paired, unexpanded stream before packing calls.
void PlanShaderLayout(std::string_view source,
                      const foundation::Array<Token>& tokens,
                      const CallStyle& style,
                      foundation::Array<LayoutCell>& inoutCells) noexcept;

struct ArgumentRange final
{
    foundation::usize First;
    foundation::usize End;
    foundation::usize Column;
    foundation::usize Suffix;
};

/// Split the expression inside one oversized argument after the outer pack has placed it.
void PlanArgument(std::string_view source,
                  const foundation::Array<Token>& tokens,
                  const CallStyle& style,
                  foundation::Array<LayoutCell>& inoutCells,
                  ArgumentRange argument) noexcept;

/// Align only complete flat rows once all call continuations are known.
void AlignShaderStatements(std::string_view source,
                           const foundation::Array<Token>& tokens,
                           const CallStyle& style,
                           foundation::Array<LayoutCell>& inoutCells) noexcept;

/// Measure complete call lists in the original token stream. No allocation or source mutation.
void PlanCalls(std::string_view source,
               const foundation::Array<Token>& tokens,
               const CallStyle& style,
               foundation::Array<LayoutCell>& inoutCells) noexcept;
} // namespace ludus::tooling::shader_language::internal
