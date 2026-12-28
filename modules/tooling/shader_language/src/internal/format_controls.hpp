#pragma once

#include "call_layout.hpp"
#include "diagnostic_sink.hpp"
#include "format_style.hpp"

#include <ludus/foundation/base/core.h>

namespace ludus::tooling::shader_language::internal
{
struct FormatInput final
{
    std::string_view Text;
    const Array<Token>& Tokens;
    const FormatStyle* StyleOrNull;

    [[nodiscard]] LUDUS_INLINE std::string_view Spell(usize index) const noexcept
    {
        return Text.substr(Tokens[index].SpellingOffset, Tokens[index].SpellingSize);
    }
};

/// Mark complete units before layout. Directive tokens already belong to their logical line.
[[nodiscard]] bool
ResolveControls(const FormatInput& input, Array<LayoutCell>& inoutCells, DiagnosticSink& inoutSink) noexcept;
} // namespace ludus::tooling::shader_language::internal
