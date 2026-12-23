// The repair of the visibility-origin advisory (docs/architecture/shading-language.md#edits-and-feedback).

#include "internal/visibility_receiver_fix.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include "internal/call_binding.hpp"
#include "internal/fix_builder.hpp"

#include <string_view>

namespace ludus::tooling::shader_language::internal
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::uint32;
using foundation::usize;

[[nodiscard]] std::string_view ViewText(const BorrowedView<const char>& text) noexcept
{
    return text.IsValid() == true ? std::string_view(text.GetDataOrNull(), text.GetSize()) : std::string_view{};
}

[[nodiscard]] std::string_view SpellToken(const AnalysisInputs& inputs, uint32 token) noexcept
{
    return token < inputs.Preprocessed.Tokens.GetSize()
               ? GetTokenSpelling(inputs.Request, inputs.Preprocessed, inputs.Preprocessed.Tokens[token])
               : std::string_view{};
}

/// True when `function` is the instance of a specialized template, which calls reach only through it.
[[nodiscard]] bool IsSpecializationInstance(const SemanticModel& model, uint32 function) noexcept
{
    for (const Specialization& specialization : model.Specializations)
    {
        if (specialization.Function == function)
        {
            return true;
        }
    }
    return false;
}

/// True when the call with the hit in place of its position binds exactly the expected receiver
/// overload, and every argument keeps its parameter position. The binder and its ranking are the
/// checker's: fewer conversions win, and at equal conversions a function beats a template.
[[nodiscard]] bool IsReceiverCallUnique(const AnalysisInputs& inputs, const VisibilityReceiverSite& site) noexcept
{
    const SemanticModel& model = inputs.Model;
    const Array<SyntaxNode>& nodes = inputs.Tree.Nodes;
    foundation::StaticArray<ArgumentFacts, MAX_FUNCTION_PARAMETERS> arguments{};
    foundation::StaticArray<uint32, MAX_FUNCTION_PARAMETERS> positions{};
    usize count = 0;
    const uint32 callee = nodes[site.Call].FirstChild;
    for (uint32 argument = nodes[callee].NextSibling; argument != NO_NODE; argument = nodes[argument].NextSibling)
    {
        const uint32 value = nodes[argument].FirstChild;
        if (count == MAX_FUNCTION_PARAMETERS || value == NO_NODE || nodes[value].Kind == SyntaxKind::InitializerList)
        {
            return false;
        }
        arguments[count] = ArgumentFacts
        {
            .Name = SpellToken(inputs, nodes[argument].Token),
            .Type = model.NodeTypes[value],
        };
        if (argument == site.Argument)
        {
            arguments[count].Type = site.SurfaceHitType;
            arguments[count].Name = arguments[count].Name.empty() == true ? std::string_view{} : RECEIVER_PARAMETER;
        }
        positions[count] = model.NodeParameters[argument];
        ++count;
    }
    const std::string_view name = SpellToken(inputs, model.Symbols[site.ReceiverOverload].NameToken);
    bool isResolved = false;
    foundation::StaticArray<ParameterFacts, MAX_FUNCTION_PARAMETERS> parameters{};
    for (uint32 candidate = 0; candidate < model.Symbols.GetSize(); ++candidate)
    {
        const Symbol& function = model.Symbols[candidate];
        // The exact receiver overload outranks every template.
        if (function.Kind != SymbolKind::Function || function.Parent != NO_SYMBOL || function.TypeParameterCount != 0 ||
            function.MemberCount > MAX_FUNCTION_PARAMETERS || SpellToken(inputs, function.NameToken) != name ||
            IsSpecializationInstance(model, candidate) == true)
        {
            continue;
        }
        for (uint32 p = 0; p < function.MemberCount; ++p)
        {
            const Symbol& declared = model.Symbols[model.Members[function.FirstMember + p]];
            parameters[p] = ParameterFacts{};
            parameters[p].Name = SpellToken(inputs, declared.NameToken);
            parameters[p].Type = declared.Type;
            parameters[p].HasDefault = declared.HasDefault;
        }
        BindingResult binding;
        const bool isViable =
            BindArguments(BorrowedView<const ArgumentFacts>(arguments.GetData(), count),
                          BorrowedView<const ParameterFacts>(parameters.GetData(), function.MemberCount),
                          model.Types.AsView(),
                          binding);
        if (isViable == false || (candidate != site.ReceiverOverload && binding.ConversionCount != 0))
        {
            continue;
        }
        if (candidate != site.ReceiverOverload || binding.ConversionCount != 0)
        {
            return false;
        }
        for (usize i = 0; i < count; ++i)
        {
            if (binding.ParameterOfArgument[i] != positions[i])
            {
                return false;
            }
        }
        isResolved = true;
    }
    return isResolved;
}

/// True when tokens `first` to `last` are all written in the translation unit's root file, outside
/// macro expansions, with no preprocessor line between them.
[[nodiscard]] bool IsAuthoredInRoot(const AnalysisInputs& inputs, uint32 first, uint32 last) noexcept
{
    const Array<Token>& tokens = inputs.Preprocessed.Tokens;
    if (first > last || last >= tokens.GetSize())
    {
        return false;
    }
    const usize file = tokens[first].Location.FileIndex;
    if (file >= inputs.Request.Files.GetSize() ||
        ViewText(inputs.Request.Files[file].Path) != ViewText(inputs.Request.Source))
    {
        return false;
    }
    for (uint32 token = first; token <= last; ++token)
    {
        if (tokens[token].IsSynthesized == true || tokens[token].ExpansionIndex != NO_EXPANSION ||
            tokens[token].Location.FileIndex != file)
        {
            return false;
        }
    }
    const std::string_view text = ViewText(inputs.Request.Files[file].Text);
    const usize end = usize{tokens[last].SpellingOffset} + tokens[last].SpellingSize;
    bool isLineStart = false;
    for (usize i = tokens[first].SpellingOffset; i < end && i < text.size(); ++i)
    {
        if (isLineStart == true && text[i] == '#')
        {
            return false;
        }
        isLineStart = text[i] == '\n' || (isLineStart == true && (text[i] == ' ' || text[i] == '\t'));
    }
    return true;
}

[[nodiscard]] bool IsMacroName(const AnalysisInputs& inputs, std::string_view name) noexcept
{
    for (const Token& macro : inputs.Preprocessed.MacroNames)
    {
        if (GetTokenSpelling(inputs.Request, inputs.Preprocessed, macro) == name)
        {
            return true;
        }
    }
    return false;
}
} // namespace

DiagnosticFix MakeVisibilityReceiverFix(const AnalysisInputs& inputs, const VisibilityReceiverSite& site) noexcept
{
    const Array<SyntaxNode>& nodes = inputs.Tree.Nodes;
    if (site.ReceiverOverload == NO_SYMBOL ||
        IsAuthoredInRoot(inputs, nodes[nodes[site.Call].FirstChild].FirstToken, nodes[site.Call].LastToken) == false ||
        IsReceiverCallUnique(inputs, site) == false)
    {
        return {};
    }
    FixBuilder fix(inputs.Request, inputs.Preprocessed);
    const uint32 label = nodes[site.Argument].Token;
    if (label != NO_TOKEN)
    {
        if (IsMacroName(inputs, RECEIVER_PARAMETER) == true)
        {
            return {};
        }
        fix.Replace(label, RECEIVER_PARAMETER);
    }
    // The member name's token follows its `.`.
    const uint32 name = nodes[site.Member].Token;
    fix.RemoveRange(name - 1, name);
    return fix.GetFix();
}
} // namespace ludus::tooling::shader_language::internal
