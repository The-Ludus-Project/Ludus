// Text analysis behind `textDocument/signatureHelp`; see signature_text.hpp.

#include "signature_text.hpp"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/tooling/shader_language/syntax.hpp>

namespace ludus::tools::luslc
{
namespace
{
/// The marker of a documentation comment line.
constexpr std::string_view DOCUMENTATION_MARKER = "///";
/// The tag of a parameter's documentation.
constexpr std::string_view PARAMETER_TAG = "@param";

[[nodiscard]] bool IsIdentifierCharacter(char value) noexcept
{
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') ||
           value == '_';
}

[[nodiscard]] bool IsSpace(char value) noexcept
{
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

[[nodiscard]] bool Append(std::string_view text, Array<char>& inoutText) noexcept
{
    return inoutText.TryAddRange(BorrowedView<const char>(text.data(), text.size())) == true;
}

/// The identifier that ends at `end` (exclusive) after skipping whitespace backwards, or empty.
[[nodiscard]] std::string_view GetPrecedingWord(std::string_view text, usize end, usize& outStart) noexcept
{
    while (end > 0 && IsSpace(text[end - 1]) == true)
    {
        --end;
    }
    usize start = end;
    while (start > 0 && IsIdentifierCharacter(text[start - 1]) == true)
    {
        --start;
    }
    outStart = start;
    const bool isIdentifier = start < end && (text[start] < '0' || text[start] > '9');
    return isIdentifier == true ? text.substr(start, end - start) : std::string_view{};
}

/// The character before `end` after skipping whitespace backwards, or zero.
[[nodiscard]] char GetPrecedingCharacter(std::string_view text, usize end) noexcept
{
    while (end > 0 && IsSpace(text[end - 1]) == true)
    {
        --end;
    }
    return end > 0 ? text[end - 1] : '\0';
}

[[nodiscard]] bool IsKeyword(std::string_view word) noexcept
{
    const BorrowedView<const std::string_view> keywords = language::GetKeywords();
    for (usize i = 0; i < keywords.GetSize(); ++i)
    {
        if (keywords[i] == word)
        {
            return true;
        }
    }
    return false;
}

/// How a closed copy of the text closes the delimiter `kind` at `offset`.
[[nodiscard]] DelimiterRole GetRole(char kind, std::string_view text, usize offset) noexcept
{
    usize wordStart = 0;
    const std::string_view word = GetPrecedingWord(text, offset, wordStart);
    if (kind == '(')
    {
        if (word == "if" || word == "while" || word == "switch")
        {
            return DelimiterRole::Condition;
        }
        return word == "for" ? DelimiterRole::Unclosable : DelimiterRole::Expression;
    }
    if (kind == '[')
    {
        return DelimiterRole::Expression;
    }
    // A brace after `=`, `(` or `,` opens an initializer list, not a block.
    const char previous = GetPrecedingCharacter(text, offset);
    return previous == '=' || previous == '(' || previous == ',' ? DelimiterRole::Unclosable : DelimiterRole::Block;
}

/// The parameter name of an argument written `name = value`, `name => value` or `name <=> value` in
/// text[start, end), or empty. `name <=` and `name ==` are comparisons.
[[nodiscard]] std::string_view GetArgumentLabel(std::string_view text, usize start, usize end) noexcept
{
    usize offset = SkipTrivia(text, start, end);
    const usize nameStart = offset;
    while (offset < end && IsIdentifierCharacter(text[offset]) == true)
    {
        ++offset;
    }
    if (offset == nameStart || (text[nameStart] >= '0' && text[nameStart] <= '9'))
    {
        return {};
    }
    const std::string_view name = text.substr(nameStart, offset - nameStart);
    offset = SkipTrivia(text, offset, end);
    const bool isAssignment = offset < end && text[offset] == '=' && (offset + 1 >= end || text[offset + 1] != '=');
    const bool isBinding = isAssignment == true || text.substr(offset, end - offset).starts_with("<=>") == true;
    return isBinding == true && IsKeyword(name) == false ? name : std::string_view{};
}

/// The scanner's record of one open delimiter.
struct OpenEntry final
{
    OpenDelimiter Delimiter;
    /// Start of the current argument of a `(`.
    usize ArgumentStart = 0;
    /// The last top-level comma of a `(`, or NO_OFFSET.
    usize LastComma = 0;
    uint32 Arguments = 0;
    uint32 Positional = 0;
    /// Entries of the label stack that belong to this delimiter start here.
    usize FirstLabel = 0;
};

constexpr usize NO_OFFSET = ~usize{0};

/// The delimiter that `closing` closes.
[[nodiscard]] char GetOpening(char closing) noexcept
{
    return closing == ')' ? '(' : (closing == ']' ? '[' : '{');
}
} // namespace

bool FindCallSite(std::string_view text, usize caret, CallSite& outCall) noexcept
{
    outCall = CallSite{};
    caret = caret < text.size() ? caret : text.size();
    StaticArray<OpenEntry, MAX_OPEN_DELIMITERS> stack{};
    usize depth = 0;
    StaticArray<std::string_view, MAX_CALL_LABELS> labels{};
    usize labelCount = 0;
    bool isLineStart = true;
    usize offset = 0;
    while (offset < caret)
    {
        const char value = text[offset];
        if (value == '/' && offset + 1 < caret && text[offset + 1] == '/')
        {
            const usize end = text.find('\n', offset);
            if (end == std::string_view::npos || end >= caret)
            {
                return false;
            }
            offset = end;
            continue;
        }
        if (value == '/' && offset + 1 < text.size() && text[offset + 1] == '*')
        {
            const usize close = text.find("*/", offset + 2);
            if (close == std::string_view::npos || close + 2 > caret)
            {
                return false;
            }
            offset = close + 2;
            continue;
        }
        if (value == '#' && isLineStart == true)
        {
            // A preprocessor line, with its continuations.
            while (offset < caret && (text[offset] != '\n' || text[offset - 1] == '\\'))
            {
                ++offset;
            }
            if (offset >= caret)
            {
                // The caret is on a preprocessor line.
                return false;
            }
            continue;
        }
        isLineStart = value == '\n' || (isLineStart == true && (value == ' ' || value == '\t'));
        if (value == '(' || value == '[' || value == '{')
        {
            if (depth == MAX_OPEN_DELIMITERS)
            {
                return false;
            }
            stack[depth] = OpenEntry
            {
                .Delimiter = { .Offset = offset, .Kind = value, .Role = GetRole(value, text, offset) },
                .ArgumentStart = offset + 1,
                .LastComma = NO_OFFSET,
                .Arguments = 0,
                .Positional = 0,
                .FirstLabel = labelCount,
            };
            ++depth;
        }
        else if (value == ')' || value == ']' || value == '}')
        {
            // An unmatched closer pops what it closes; a stray one is ignored.
            const char opening = GetOpening(value);
            usize match = depth;
            while (match > 0 && stack[match - 1].Delimiter.Kind != opening)
            {
                --match;
            }
            if (match > 0)
            {
                depth = match - 1;
                labelCount = stack[depth].FirstLabel;
            }
        }
        else if (value == ',' && depth > 0 && stack[depth - 1].Delimiter.Kind == '(')
        {
            OpenEntry& call = stack[depth - 1];
            const std::string_view label = GetArgumentLabel(text, call.ArgumentStart, offset);
            if (label.empty() == true)
            {
                ++call.Positional;
            }
            else if (labelCount < MAX_CALL_LABELS)
            {
                labels[labelCount] = label;
                ++labelCount;
            }
            ++call.Arguments;
            call.LastComma = offset;
            call.ArgumentStart = offset + 1;
        }
        ++offset;
    }
    for (usize level = depth; level > 0; --level)
    {
        const OpenEntry& entry = stack[level - 1];
        if (entry.Delimiter.Kind == '{')
        {
            return false;
        }
        if (entry.Delimiter.Kind != '(')
        {
            continue;
        }
        usize calleeOffset = 0;
        const std::string_view callee = GetPrecedingWord(text, entry.Delimiter.Offset, calleeOffset);
        if (callee.empty() == true || IsKeyword(callee) == true)
        {
            // A grouping parenthesis or a statement's condition belongs to what encloses it.
            continue;
        }
        outCall.IsMethod = GetPrecedingCharacter(text, calleeOffset) == '.';
        outCall.Callee = callee;
        outCall.CalleeOffset = calleeOffset;
        outCall.OpenParenthesis = entry.Delimiter.Offset;
        outCall.ArgumentStart = entry.ArgumentStart;
        outCall.CompletedEnd = entry.LastComma == NO_OFFSET ? entry.Delimiter.Offset + 1 : entry.LastComma;
        outCall.ArgumentsBefore = entry.Arguments;
        outCall.PositionalBefore = entry.Positional;
        outCall.Label = GetArgumentLabel(text, entry.ArgumentStart, caret);
        outCall.IsArgumentWritten = entry.Arguments > 0 || SkipTrivia(text, entry.ArgumentStart, caret) < caret;
        const usize labelEnd = level < depth ? stack[level].FirstLabel : labelCount;
        for (usize i = entry.FirstLabel; i < labelEnd; ++i)
        {
            outCall.Labels[outCall.LabelCount] = labels[i];
            ++outCall.LabelCount;
        }
        for (usize i = 0; i + 1 < level; ++i)
        {
            outCall.Enclosing[outCall.EnclosingCount] = stack[i].Delimiter;
            ++outCall.EnclosingCount;
        }
        return true;
    }
    return false;
}

usize SkipTrivia(std::string_view text, usize offset, usize end) noexcept
{
    while (offset < end)
    {
        if (IsSpace(text[offset]) == true)
        {
            ++offset;
        }
        else if (text[offset] == '/' && offset + 1 < end && text[offset + 1] == '/')
        {
            while (offset < end && text[offset] != '\n')
            {
                ++offset;
            }
        }
        else if (text[offset] == '/' && offset + 1 < end && text[offset + 1] == '*')
        {
            const usize close = text.substr(0, end).find("*/", offset + 2);
            offset = close == std::string_view::npos ? end : close + 2;
        }
        else
        {
            break;
        }
    }
    return offset;
}

bool FindCallEnd(std::string_view text, usize openParenthesis, usize& outEnd) noexcept
{
    usize depth = 0;
    for (usize offset = SkipTrivia(text, openParenthesis, text.size()); offset < text.size();
         offset = SkipTrivia(text, offset + 1, text.size()))
    {
        const char value = text[offset];
        if (value == '(' || value == '[' || (value == '{' && GetPrecedingCharacter(text, offset) != ')'))
        {
            ++depth;
        }
        else if (value == ')' || value == ']' || value == '}')
        {
            depth -= depth > 0 ? 1 : 0;
            if (depth == 0 && value != ')')
            {
                return false;
            }
            if (depth == 0)
            {
                outEnd = offset + 1;
                return true;
            }
        }
        else if (value == '{' || value == ';')
        {
            return false;
        }
    }
    return false;
}

bool MakeClosedCallText(std::string_view text, const CallSite& call, Array<char>& outText) noexcept
{
    outText.Clear();
    return Append(text.substr(0, call.CompletedEnd), outText) == true && Append(")", outText) == true &&
           AppendCallClosers(call, outText) == true;
}

bool AppendCallClosers(const CallSite& call, Array<char>& inoutText) noexcept
{
    bool isStatementComplete = false;
    for (usize i = call.EnclosingCount; i > 0; --i)
    {
        const OpenDelimiter& delimiter = call.Enclosing[i - 1];
        bool isOk = true;
        switch (delimiter.Role)
        {
            case DelimiterRole::Expression:
                isOk = Append(delimiter.Kind == '[' ? "]" : ")", inoutText);
                isStatementComplete = false;
                break;
            case DelimiterRole::Condition:
                isOk = Append(") {}", inoutText);
                isStatementComplete = true;
                break;
            case DelimiterRole::Block:
                isOk =
                    (isStatementComplete == true || Append(";", inoutText) == true) && Append("}", inoutText) == true;
                isStatementComplete = true;
                break;
            case DelimiterRole::Unclosable:
                return false;
        }
        if (isOk == false)
        {
            return false;
        }
    }
    return (isStatementComplete == true || Append(";", inoutText) == true) && Append("\n", inoutText) == true;
}

bool MakeEmptiedBodyText(std::string_view text, const CallSite& call, Array<char>& outText) noexcept
{
    outText.Clear();
    for (usize i = 0; i < call.EnclosingCount; ++i)
    {
        if (call.Enclosing[i].Role == DelimiterRole::Block)
        {
            return Append(text.substr(0, call.Enclosing[i].Offset + 1), outText) == true &&
                   Append("}\n", outText) == true;
        }
    }
    // No block: keep the declarations that end before the one holding the call.
    const usize start = call.EnclosingCount > 0 ? call.Enclosing[0].Offset : call.CalleeOffset;
    const usize end = text.substr(0, start).find_last_of(";}");
    return Append(text.substr(0, end == std::string_view::npos ? 0 : end + 1), outText) == true &&
           Append("\n", outText) == true;
}

bool Documentation::IsEmpty() const noexcept
{
    return Summary.IsEmpty() == true && ParameterCount == 0;
}

std::string_view Documentation::GetSummary() const noexcept
{
    return std::string_view(Summary.GetData(), Summary.GetSize());
}

std::string_view Documentation::GetParameter(std::string_view name) const noexcept
{
    for (usize i = 0; i < ParameterCount; ++i)
    {
        if (Parameters[i].Name == name)
        {
            return std::string_view(ParameterText.GetData() + Parameters[i].First, Parameters[i].Size);
        }
    }
    return {};
}

namespace
{
/// Append `content` to `inoutText`, after a space when `shouldSeparate` is true, keeping the text
/// within `limit` bytes.
void AppendWords(std::string_view content, bool shouldSeparate, usize limit, Array<char>& inoutText) noexcept
{
    if (inoutText.GetSize() >= limit || (shouldSeparate == true && inoutText.TryAdd(' ') == false))
    {
        return;
    }
    const usize room = limit - inoutText.GetSize();
    static_cast<void>(Append(content.substr(0, content.size() < room ? content.size() : room), inoutText));
}

[[nodiscard]] std::string_view TrimSpaces(std::string_view text) noexcept
{
    usize first = 0;
    while (first < text.size() && IsSpace(text[first]) == true)
    {
        ++first;
    }
    usize last = text.size();
    while (last > first && IsSpace(text[last - 1]) == true)
    {
        --last;
    }
    return text.substr(first, last - first);
}
} // namespace

void ReadDocumentation(std::string_view text, usize offset, Documentation& outDocumentation) noexcept
{
    outDocumentation.Summary.Clear();
    outDocumentation.ParameterText.Clear();
    outDocumentation.ParameterCount = 0;
    offset = offset < text.size() ? offset : text.size();
    usize lineStart = offset;
    while (lineStart > 0 && text[lineStart - 1] != '\n')
    {
        if (text[lineStart - 1] != ' ' && text[lineStart - 1] != '\t')
        {
            return;
        }
        --lineStart;
    }
    // Collect the adjacent comment lines from the bottom up.
    StaticArray<std::string_view, MAX_DOCUMENTATION_LINES> lines{};
    usize lineCount = 0;
    while (lineStart > 0 && lineCount < MAX_DOCUMENTATION_LINES)
    {
        const usize end = lineStart - 1;
        const usize previous = text.rfind('\n', end == 0 ? 0 : end - 1);
        const usize start = previous == std::string_view::npos || end == 0 ? 0 : previous + 1;
        const std::string_view line = TrimSpaces(text.substr(start, end - start));
        if (line.starts_with(DOCUMENTATION_MARKER) == false || line.starts_with("////") == true)
        {
            break;
        }
        lines[lineCount] = line.substr(DOCUMENTATION_MARKER.size());
        ++lineCount;
        lineStart = start;
    }
    // Read them top down: `@param name` entries, other tags, paragraphs and wrapped lines.
    bool isInParameter = false;
    for (usize i = lineCount; i > 0; --i)
    {
        const std::string_view content = TrimSpaces(lines[i - 1]);
        if (content.empty() == true)
        {
            isInParameter = false;
            if (outDocumentation.Summary.IsEmpty() == false &&
                outDocumentation.Summary[outDocumentation.Summary.GetSize() - 1] != '\n')
            {
                static_cast<void>(outDocumentation.Summary.TryAdd('\n'));
            }
            continue;
        }
        const bool isParameter = content.starts_with(PARAMETER_TAG) == true && content.size() > PARAMETER_TAG.size() &&
                                 IsSpace(content[PARAMETER_TAG.size()]) == true;
        if (isParameter == true && outDocumentation.ParameterCount < MAX_DOCUMENTED_PARAMETERS)
        {
            const std::string_view rest = TrimSpaces(content.substr(PARAMETER_TAG.size()));
            usize nameEnd = 0;
            while (nameEnd < rest.size() && IsIdentifierCharacter(rest[nameEnd]) == true)
            {
                ++nameEnd;
            }
            DocumentedParameter& parameter = outDocumentation.Parameters[outDocumentation.ParameterCount];
            parameter.Name = rest.substr(0, nameEnd);
            parameter.First = outDocumentation.ParameterText.GetSize();
            ++outDocumentation.ParameterCount;
            AppendWords(TrimSpaces(rest.substr(nameEnd)),
                        false,
                        MAX_DOCUMENTATION_BYTES,
                        outDocumentation.ParameterText);
            parameter.Size = outDocumentation.ParameterText.GetSize() - parameter.First;
            isInParameter = true;
            continue;
        }
        if (content.front() == '@')
        {
            // Another tag ends a parameter and starts a line of the summary.
            isInParameter = false;
            if (outDocumentation.Summary.IsEmpty() == false &&
                outDocumentation.Summary[outDocumentation.Summary.GetSize() - 1] != '\n')
            {
                static_cast<void>(outDocumentation.Summary.TryAdd('\n'));
            }
        }
        if (isInParameter == true)
        {
            DocumentedParameter& parameter = outDocumentation.Parameters[outDocumentation.ParameterCount - 1];
            // Only the last entry's text ends the buffer, so it can grow in place.
            AppendWords(content, parameter.Size > 0, MAX_DOCUMENTATION_BYTES, outDocumentation.ParameterText);
            parameter.Size = outDocumentation.ParameterText.GetSize() - parameter.First;
            continue;
        }
        const Array<char>& summary = outDocumentation.Summary;
        const bool shouldSeparate = summary.IsEmpty() == false && summary[summary.GetSize() - 1] != '\n';
        AppendWords(content, shouldSeparate, MAX_DOCUMENTATION_BYTES, outDocumentation.Summary);
    }
    while (outDocumentation.Summary.IsEmpty() == false &&
           outDocumentation.Summary[outDocumentation.Summary.GetSize() - 1] == '\n')
    {
        outDocumentation.Summary.RemoveLast();
    }
}

bool IsBlank(std::string_view text) noexcept
{
    for (const char value : text)
    {
        if (IsSpace(value) == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace ludus::tools::luslc
