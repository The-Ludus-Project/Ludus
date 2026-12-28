#include "internal/format_controls.hpp"

#include "internal/macro_table.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/tooling/shader_language/limits.hpp>

namespace ludus::tooling::shader_language::internal
{
namespace
{
class UnitReader final
{
public:
    UnitReader(const FormatInput& input, const Array<LayoutCell>& cells, usize depth = 0) noexcept
        : mInput(input), mCells(cells), mDepth(depth)
    {
    }

    // Return one past a complete unit, or zero. Consume control-flow bodies recursively so an
    // unbraced if/else, a loop header's semicolons and a do/while tail stay with their owner.
    [[nodiscard]] usize Read(usize start) const noexcept
    {
        usize index = skipComments(start);
        if (mDepth >= MAX_SYNTAX_DEPTH || index == mCells.GetSize() || mCells[index].IsDirective == true)
        {
            return 0;
        }
        while (at(index, Punctuator::LeftBracket) == true)
        {
            index = balancedEnd(index);
            if (index == 0)
            {
                return 0;
            }
            index = skipComments(index);
        }
        const UnitReader nested(mInput, mCells, mDepth + 1);
        const std::string_view first = word(index);
        if (first == "do")
        {
            const usize body = nested.Read(index + 1);
            index = skipComments(body);
            if (body == 0 || word(index) != "while")
            {
                return 0;
            }
        }
        if (first == "if" || first == "for" || first == "while" || first == "switch" || first == "do")
        {
            index = skipComments(index + 1);
            if (at(index, Punctuator::LeftParenthesis) == false)
            {
                return 0;
            }
            const usize header = balancedEnd(index);
            if (header == 0)
            {
                return 0;
            }
            if (first == "do")
            {
                const usize tail = skipComments(header);
                return at(tail, Punctuator::Semicolon) == true ? tail + 1 : 0;
            }
            const usize body = nested.Read(header);
            if (first == "if" && body != 0)
            {
                const usize next = skipComments(body);
                if (word(next) == "else")
                {
                    return nested.Read(next + 1);
                }
            }
            return body;
        }
        bool hasInitializer = false;
        while (index < mCells.GetSize() && mCells[index].IsDirective == false)
        {
            const Punctuator symbol = mInput.Tokens[index].Symbol;
            if (symbol == Punctuator::Semicolon)
            {
                return index + 1;
            }
            if (symbol == Punctuator::RightBrace || symbol == Punctuator::RightParenthesis ||
                symbol == Punctuator::RightBracket)
            {
                return 0;
            }
            if (symbol == Punctuator::Equal)
            {
                hasInitializer = true;
            }
            if (symbol == Punctuator::LeftBrace || symbol == Punctuator::LeftParenthesis ||
                symbol == Punctuator::LeftBracket)
            {
                index = balancedEnd(index);
                if (index == 0)
                {
                    return 0;
                }
                if (symbol == Punctuator::LeftBrace && hasInitializer == false)
                {
                    const usize next = skipComments(index);
                    return at(next, Punctuator::Semicolon) == true ? next + 1 : index;
                }
                continue;
            }
            ++index;
        }
        return 0;
    }

private:
    [[nodiscard]] usize skipComments(usize index) const noexcept
    {
        while (index < mCells.GetSize() && mInput.Tokens[index].Kind == TokenKind::Comment)
        {
            ++index;
        }
        return index;
    }

    [[nodiscard]] LUDUS_INLINE bool at(usize index, Punctuator symbol) const noexcept
    {
        return index < mCells.GetSize() && mInput.Tokens[index].Symbol == symbol;
    }

    [[nodiscard]] LUDUS_INLINE std::string_view word(usize index) const noexcept
    {
        return index < mCells.GetSize() ? mInput.Spell(index) : std::string_view{};
    }

    [[nodiscard]] usize balancedEnd(usize index) const noexcept
    {
        StaticArray<Punctuator, MAX_SYNTAX_DEPTH> stack{};
        usize depth = 0;
        for (; index < mCells.GetSize(); ++index)
        {
            if (mCells[index].IsDirective == true)
            {
                continue;
            }
            const Punctuator symbol = mInput.Tokens[index].Symbol;
            if (symbol == Punctuator::LeftBrace || symbol == Punctuator::LeftParenthesis ||
                symbol == Punctuator::LeftBracket)
            {
                if (depth == stack.GetSize())
                {
                    return 0;
                }
                stack[depth++] = symbol == Punctuator::LeftBrace     ? Punctuator::RightBrace
                                 : symbol == Punctuator::LeftBracket ? Punctuator::RightBracket
                                                                     : Punctuator::RightParenthesis;
            }
            else if (symbol == Punctuator::RightBrace || symbol == Punctuator::RightParenthesis ||
                     symbol == Punctuator::RightBracket)
            {
                if (depth == 0 || stack[depth - 1] != symbol)
                {
                    return 0;
                }
                --depth;
                if (depth == 0)
                {
                    return index + 1;
                }
            }
        }
        return 0;
    }

    const FormatInput& mInput;
    const Array<LayoutCell>& mCells;
    usize mDepth;
};

// The preprocessor stringifies arguments with their original space boundaries. When a local
// definition uses #, protect all local macro arguments, including forwarding calls in either arm.
[[nodiscard]] bool
ProtectMacroArguments(const FormatInput& input, Array<LayoutCell>& inoutCells, DiagnosticSink& inoutSink) noexcept
{
    const Array<Token>& tokens = input.Tokens;
    bool hasStringification = false;
    for (usize i = 1; i < tokens.GetSize(); ++i)
    {
        if (inoutCells[i].IsDirective == true && tokens[i].Symbol == Punctuator::Hash &&
            tokens[i].IsAtLineStart == false)
        {
            hasStringification = true;
            break;
        }
    }
    if (hasStringification == false)
    {
        return true;
    }
    MacroTable names;
    if (names.Initialize() != MacroTableOutcome::Ok)
    {
        inoutSink.ReportOutOfMemory();
        return false;
    }
    for (usize i = 1; i + 1 < tokens.GetSize(); ++i)
    {
        if (inoutCells[i].IsDirective == false || input.Spell(i) != "define" ||
            tokens[i - 1].Symbol != Punctuator::Hash)
        {
            continue;
        }
        usize name = i + 1;
        while (name < tokens.GetSize() && tokens[name].Kind == TokenKind::Comment)
        {
            ++name;
        }
        if (name == tokens.GetSize() || inoutCells[name].IsDirective == false ||
            tokens[name].Kind != TokenKind::Identifier)
        {
            continue;
        }
        uint32 unused = 0;
        const MacroTableOutcome status = names.TryIntern(input.Spell(name), tokens[name], unused);
        if (status == MacroTableOutcome::OutOfMemory)
        {
            inoutSink.ReportOutOfMemory();
            return false;
        }
        if (status == MacroTableOutcome::Limit)
        {
            inoutSink.ReportError(
                DiagnosticCode::UnexpectedToken,
                tokens[name].Location,
                {},
                ComposeMessage("Cannot protect macro arguments. Shorten names or split the definitions."));
            return false;
        }
    }
    usize depth = 0;
    bool isMacro = false;
    for (usize i = 0; i < tokens.GetSize(); ++i)
    {
        if (inoutCells[i].IsDirective == true)
        {
            isMacro = false;
            continue;
        }
        const Token& token = tokens[i];
        if (depth != 0)
        {
            inoutCells[i].IsVerbatim = true;
            if (token.Symbol == Punctuator::LeftParenthesis)
            {
                ++depth;
            }
            else if (token.Symbol == Punctuator::RightParenthesis)
            {
                --depth;
            }
        }
        else if (token.Kind != TokenKind::Comment)
        {
            if (isMacro == true && token.Symbol == Punctuator::LeftParenthesis)
            {
                depth = 1;
            }
            isMacro = token.Kind == TokenKind::Identifier && names.Find(input.Spell(i)) != NO_MACRO;
        }
    }
    return true;
}
} // namespace

bool ResolveControls(const FormatInput& input, Array<LayoutCell>& inoutCells, DiagnosticSink& inoutSink) noexcept
{
    const std::string_view off = ReadStyleValue(input.StyleOrNull, "Ludus.Overrides.Disable");
    const std::string_view on = ReadStyleValue(input.StyleOrNull, "Ludus.Overrides.Enable");
    const std::string_view skip = ReadStyleValue(input.StyleOrNull, "Ludus.Overrides.SkipNext");
    const std::string_view keep = ReadStyleValue(input.StyleOrNull, "Ludus.Overrides.KeepLineBreaksNext");
    const usize count = input.Tokens.GetSize();
    usize disabled = count;
    usize pendingUnit = 0;
    const auto reject = [&](usize index, const DiagnosticMessage& repair) {
        inoutSink.ReportError(DiagnosticCode::UnexpectedToken, input.Tokens[index].Location, {}, repair);
        return false;
    };
    for (usize i = 0; i < count; ++i)
    {
        LayoutCell& cell = inoutCells[i];
        if (disabled != count)
        {
            cell.IsVerbatim = true;
        }
        const Token& token = input.Tokens[i];
        if (token.Kind != TokenKind::Comment || token.IsAtLineStart == false || cell.IsDirective == true)
        {
            continue;
        }
        const std::string_view line = input.Spell(i);
        const std::string_view marker = line.substr(0, line.find_last_not_of(" \t\r") + 1);
        if (marker == off)
        {
            if (disabled != count)
            {
                return reject(i, ComposeMessage("Remove nested ", off, " or insert ", on, " first."));
            }
            disabled = i;
        }
        else if (marker == on)
        {
            if (disabled == count)
            {
                return reject(i, ComposeMessage("Remove unmatched ", on, " or insert ", off, " first."));
            }
            disabled = count;
        }
        else if ((marker == skip || marker == keep) && disabled == count)
        {
            if (i < pendingUnit)
            {
                return reject(i, ComposeMessage("Remove ", marker, " or move it before a separate statement."));
            }
            pendingUnit = i + 1;
            while (pendingUnit < count && input.Tokens[pendingUnit].Kind == TokenKind::Comment)
            {
                ++pendingUnit;
            }
            const usize end = UnitReader(input, inoutCells).Read(pendingUnit);
            if (end == 0)
            {
                return reject(
                    i,
                    ComposeMessage("Remove ", marker, " or follow it with a complete statement or declaration."));
            }
            for (usize next = i + 1; next < end; ++next)
            {
                if (marker == skip)
                {
                    inoutCells[next].IsVerbatim = true;
                }
                else
                {
                    inoutCells[next].ShouldKeepBreaks = true;
                }
            }
        }
        else
        {
            continue;
        }
        cell.IsMarker = true;
    }
    if (disabled != count)
    {
        return reject(disabled, ComposeMessage("Close ", off, " with ", on, " or remove the opening marker."));
    }
    return ProtectMacroArguments(input, inoutCells, inoutSink);
}
} // namespace ludus::tooling::shader_language::internal
