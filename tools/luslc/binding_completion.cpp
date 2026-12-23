// Same-name binding completion; see binding_completion.hpp.

#include "binding_completion.hpp"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/tooling/shader_language/parameter_bindings.hpp>
#include <ludus/tooling/shader_language/syntax.hpp>

namespace ludus::tools::luslc
{
namespace
{
[[nodiscard]] bool IsNameByte(char value) noexcept
{
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') ||
           value == '_';
}

[[nodiscard]] char ToLowerCase(char value) noexcept
{
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
}

[[nodiscard]] bool HasPrefix(std::string_view name, std::string_view prefix) noexcept
{
    if (prefix.size() > name.size())
    {
        return false;
    }
    for (usize i = 0; i < prefix.size(); ++i)
    {
        if (ToLowerCase(name[i]) != ToLowerCase(prefix[i]))
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool Append(std::string_view text, Array<char>& inoutText) noexcept
{
    return inoutText.TryAddRange(MakeView(text)) == true;
}

/// Tries bindings of one argument against the checker.
class BindingProbe final
{
public:
    explicit BindingProbe(const BindingQuery& query) noexcept : mQuery(query) {}

    /// Locate the argument; false when the caret does not end a name that is the whole argument.
    [[nodiscard]] bool Locate() noexcept
    {
        const std::string_view text = mQuery.Text;
        const usize caret = mQuery.Caret;
        mStart = caret;
        while (mStart > 0 && IsNameByte(text[mStart - 1]) == true)
        {
            --mStart;
        }
        const usize argument = SkipTrivia(text, mQuery.Site.ArgumentStart, caret);
        if (mQuery.Site.Label.empty() == false || argument != mStart ||
            (caret < text.size() && IsNameByte(text[caret]) == true) ||
            (mStart < caret && text[mStart] >= '0' && text[mStart] <= '9'))
        {
            return false;
        }
        // A complete argument ends at `,` or `)`. An unfinished call ends with its line, statement or
        // block. Anything else, such as an operator, makes the name part of a longer expression.
        const usize next = SkipTrivia(text, caret, text.size());
        const char following = next < text.size() ? text[next] : ';';
        mIsCallClosed = FindCallEnd(text, mQuery.Site.OpenParenthesis, mCallEnd);
        if (mIsCallClosed == true)
        {
            return following == ',' || following == ')';
        }
        return following == ';' || following == '}' ||
               text.substr(caret, next - caret).find('\n') != std::string_view::npos;
    }

    [[nodiscard]] std::string_view GetPrefix() const noexcept
    {
        return mQuery.Text.substr(mStart, mQuery.Caret - mStart);
    }

    /// True when the checker accepts `suggestion` as this argument.
    [[nodiscard]] bool Accepts(const BindingSuggestion& suggestion) noexcept
    {
        if (mIsCallClosed == true && mHasUnrelatedErrors == false)
        {
            const Outcome outcome = check(suggestion, false);
            if (outcome != Outcome::Unknown)
            {
                return outcome == Outcome::Accepted;
            }
            // The rest of the document has errors, whichever binding is tried.
            mHasUnrelatedErrors = true;
        }
        return check(suggestion, true) == Outcome::Accepted;
    }

private:
    enum class Outcome : uint8
    {
        Accepted,
        Rejected,
        /// Errors outside the call kept the flow rules from deciding, or the copy cannot be made.
        Unknown,
    };

    /// Check a private copy with the binding written; `isTruncated` ends it at the call.
    [[nodiscard]] Outcome check(const BindingSuggestion& suggestion, bool isTruncated) noexcept
    {
        const std::string_view text = mQuery.Text;
        Array<char> copy;
        if (Append(text.substr(0, mStart), copy) == false || Append(suggestion.Name, copy) == false ||
            Append(" ", copy) == false || Append(GetBindingOperator(suggestion.Direction), copy) == false ||
            Append(" ", copy) == false || Append(suggestion.Name, copy) == false)
        {
            return Outcome::Unknown;
        }
        usize callEnd = copy.GetSize() + 1;
        if (mIsCallClosed == true)
        {
            callEnd = copy.GetSize() + (mCallEnd - mQuery.Caret);
        }
        const usize last = isTruncated == true ? mCallEnd : text.size();
        const bool isWritten =
            mIsCallClosed == true ? Append(text.substr(mQuery.Caret, last - mQuery.Caret), copy) : Append(")", copy);
        if (isWritten == false || (isTruncated == true && AppendCallClosers(mQuery.Site, copy) == false))
        {
            return Outcome::Unknown;
        }
        Array<compiler::SourceFile> files;
        const BorrowedView<const compiler::SourceFile> original = mQuery.Request.Files;
        if (original.GetSize() == 0 || files.TryAddRange(original) == false)
        {
            return Outcome::Unknown;
        }
        files[0].Text = BorrowedView<const char>(copy.GetData(), copy.GetSize());
        language::PreprocessRequest request = mQuery.Request;
        request.Files = BorrowedView<const compiler::SourceFile>(files.GetData(), files.GetSize());
        language::PreprocessResult preprocessed;
        language::SyntaxTree tree;
        if (language::Preprocess(request, preprocessed) != language::Status::Ready ||
            language::Parse(request, preprocessed, tree) != language::Status::Ready)
        {
            return Outcome::Unknown;
        }
        language::CheckOptions options = mQuery.Options;
        options.UnfinishedCall = static_cast<uint32>(mQuery.Site.CalleeOffset);
        language::SemanticModel model;
        (void)language::Check(request, preprocessed, tree, options, model);
        for (const language::Diagnostic& diagnostic : model.Diagnostics)
        {
            if (diagnostic.Level == language::Severity::Error && diagnostic.Location.FileIndex == 0 &&
                diagnostic.Location.ByteOffset >= mQuery.Site.CalleeOffset && diagnostic.Location.ByteOffset < callEnd)
            {
                return Outcome::Rejected;
            }
        }
        if (model.HasFlowResults == false || model.DroppedDiagnosticCount != 0)
        {
            return Outcome::Unknown;
        }
        return isBound(preprocessed, tree, model) == true ? Outcome::Accepted : Outcome::Rejected;
    }

    /// True when the written argument is bound to a parameter of a resolved call.
    [[nodiscard]] bool isBound(const language::PreprocessResult& preprocessed,
                               const language::SyntaxTree& tree,
                               const language::SemanticModel& model) const noexcept
    {
        for (uint32 i = 0; i < tree.Nodes.GetSize(); ++i)
        {
            const uint32 token = tree.Nodes[i].Token;
            if (tree.Nodes[i].Kind != language::SyntaxKind::Argument || token == language::NO_TOKEN)
            {
                continue;
            }
            const language::Token& label = preprocessed.Tokens[token];
            if (label.Location.FileIndex == 0 && label.ExpansionIndex == language::NO_EXPANSION &&
                label.Location.ByteOffset == mStart)
            {
                return model.NodeParameters[i] != language::NO_SYMBOL || isSpecializedBinding(model, i) == true;
            }
        }
        return false;
    }

    /// True when a specialization of the template around argument `node` binds it.
    [[nodiscard]] static bool isSpecializedBinding(const language::SemanticModel& model, uint32 node) noexcept
    {
        for (const language::Specialization& specialization : model.Specializations)
        {
            if (node >= specialization.FirstNode && node - specialization.FirstNode < specialization.NodeCount &&
                model.SpecializedNodeParameters[specialization.FirstFact + (node - specialization.FirstNode)] !=
                    language::NO_SYMBOL)
            {
                return true;
            }
        }
        return false;
    }

    const BindingQuery& mQuery;
    /// Byte offset of the typed name.
    usize mStart = 0;
    /// Byte offset after the call's `)` in the query's text.
    usize mCallEnd = 0;
    bool mIsCallClosed = false;
    bool mHasUnrelatedErrors = false;
};

[[nodiscard]] std::string_view SpellSymbol(const BindingQuery& query, uint32 symbol) noexcept
{
    const uint32 name = query.Model.Symbols[symbol].NameToken;
    return name < query.Preprocessed.Tokens.GetSize()
               ? language::GetTokenSpelling(query.Request, query.Preprocessed, query.Preprocessed.Tokens[name])
               : std::string_view{};
}

/// The function whose name is the last one before the caret, which holds the call, or NO_SYMBOL.
[[nodiscard]] uint32 FindEnclosingFunction(const BindingQuery& query) noexcept
{
    const language::SemanticModel& model = query.Model;
    uint32 function = language::NO_SYMBOL;
    usize last = 0;
    for (uint32 i = 0; i < model.Symbols.GetSize(); ++i)
    {
        const uint32 name = model.Symbols[i].NameToken;
        if (model.Symbols[i].Kind != language::SymbolKind::Function || name >= query.Preprocessed.Tokens.GetSize())
        {
            continue;
        }
        const language::SourceLocation& location = query.Preprocessed.Tokens[name].Location;
        if (location.FileIndex == 0 && location.ByteOffset < query.Caret && location.ByteOffset >= last)
        {
            function = i;
            last = location.ByteOffset;
        }
    }
    return function;
}

/// True when a variable, or a parameter other than those the call would bind, is named `name`. The function
/// around the call may be an overload of the callee; its own parameters are variables there.
[[nodiscard]] bool HasVariable(const BindingQuery& query, std::string_view name) noexcept
{
    const language::SemanticModel& model = query.Model;
    const uint32 enclosing = FindEnclosingFunction(query);
    for (uint32 i = 0; i < model.Symbols.GetSize(); ++i)
    {
        const language::Symbol& declared = model.Symbols[i];
        const bool isValue = declared.Kind == language::SymbolKind::Variable ||
                             (declared.Kind == language::SymbolKind::Parameter &&
                              (declared.Parent == language::NO_SYMBOL || declared.Parent == enclosing ||
                               SpellSymbol(query, declared.Parent) != query.Site.Callee));
        if (isValue == true && SpellSymbol(query, i) == name)
        {
            return true;
        }
    }
    return false;
}
} // namespace

std::string_view GetBindingOperator(language::ParameterDirection direction) noexcept
{
    return direction == language::ParameterDirection::Out     ? "=>"
           : direction == language::ParameterDirection::Inout ? "<=>"
                                                              : "=";
}

usize FindBindingSuggestions(const BindingQuery& query,
                             StaticArray<BindingSuggestion, MAX_BINDING_SUGGESTIONS>& outSuggestions) noexcept
{
    BindingProbe probe(query);
    if (query.Request.Files.GetSize() == 0 || probe.Locate() == false)
    {
        return 0;
    }
    StaticArray<BindingSuggestion, MAX_BINDING_SUGGESTIONS> candidates{};
    usize candidateCount = 0;
    const auto addCandidate = [&query, &probe, &candidates, &candidateCount](std::string_view name,
                                                                             language::ParameterDirection direction,
                                                                             uint32 parameter) {
        // Unmarked and In both bind with `=`.
        const std::string_view binding = GetBindingOperator(direction);
        for (usize i = 0; i < candidateCount; ++i)
        {
            if (candidates[i].Name == name && GetBindingOperator(candidates[i].Direction) == binding)
            {
                return;
            }
        }
        if (candidateCount < MAX_BINDING_SUGGESTIONS && name.empty() == false &&
            HasPrefix(name, probe.GetPrefix()) == true && HasVariable(query, name) == true)
        {
            candidates[candidateCount] = { .Name = name, .Direction = direction, .Parameter = parameter };
            ++candidateCount;
        }
    };
    const language::SemanticModel& model = query.Model;
    for (uint32 i = 0; i < model.Symbols.GetSize(); ++i)
    {
        const language::Symbol& function = model.Symbols[i];
        const bool isMethod = function.Parent != language::NO_SYMBOL && function.Kind == language::SymbolKind::Function;
        if (function.Kind != language::SymbolKind::Function || isMethod != query.Site.IsMethod ||
            SpellSymbol(query, i) != query.Site.Callee)
        {
            continue;
        }
        for (uint32 p = 0; p < function.MemberCount; ++p)
        {
            const uint32 parameter = model.Members[function.FirstMember + p];
            addCandidate(SpellSymbol(query, parameter), model.Symbols[parameter].Direction, parameter);
        }
    }
    language::BuiltInParameter builtIn;
    for (uint32 position = 0;
         query.Site.IsMethod == false && language::GetBuiltInParameter(query.Site.Callee, position, builtIn) == true;
         ++position)
    {
        addCandidate(builtIn.Name, builtIn.Direction, language::NO_SYMBOL);
    }
    StaticArray<bool, MAX_BINDING_SUGGESTIONS> isAccepted{};
    for (usize i = 0; i < candidateCount; ++i)
    {
        isAccepted[i] = probe.Accepts(candidates[i]);
    }
    usize count = 0;
    for (usize i = 0; i < candidateCount; ++i)
    {
        bool isAmbiguous = false;
        for (usize other = 0; other < candidateCount; ++other)
        {
            isAmbiguous = isAmbiguous == true ||
                          (other != i && isAccepted[other] == true && candidates[other].Name == candidates[i].Name);
        }
        // Overloads that take the variable in different directions leave no single operator.
        if (isAccepted[i] == true && isAmbiguous == false)
        {
            outSuggestions[count] = candidates[i];
            ++count;
        }
    }
    return count;
}
} // namespace ludus::tools::luslc
