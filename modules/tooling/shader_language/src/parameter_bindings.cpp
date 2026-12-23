// Resolved parameter names and call arguments, read from the checked model for editors and migration
// tools (docs/modules/tooling/shader-language.md#parameter-bindings).

#include <ludus/tooling/shader_language/parameter_bindings.hpp>

#include "internal/intrinsics.hpp"
#include "internal/token_text.hpp"

namespace ludus::tooling::shader_language
{
namespace
{
using foundation::Array;
using foundation::uint32;
using foundation::usize;

[[nodiscard]] std::string_view
SpellToken(const PreprocessRequest& request, const PreprocessResult& preprocessed, uint32 token) noexcept
{
    return token < preprocessed.Tokens.GetSize()
               ? internal::SpellToken(
                     request.Files,
                     std::string_view(preprocessed.SynthesizedText.GetData(), preprocessed.SynthesizedText.GetSize()),
                     preprocessed.Tokens[token])
               : std::string_view{};
}

/// The text of tokens `first` to `last`.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the first token of a range, then the last.
[[nodiscard]] SourceSpan
MakeSpan(const PreprocessRequest& request, const PreprocessResult& preprocessed, uint32 first, uint32 last) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    SourceSpan span;
    if (first >= preprocessed.Tokens.GetSize() || last >= preprocessed.Tokens.GetSize())
    {
        return span;
    }
    const Token& start = preprocessed.Tokens[first];
    span.Location = start.Location;
    span.Bytes = internal::GetTokenRangeBytes(preprocessed, first, last);
    span.IsEditable =
        span.Bytes != 0 && start.ExpansionIndex == NO_EXPANSION && start.Location.FileIndex < request.Files.GetSize();
    return span;
}

class BindingCollector final
{
public:
    BindingCollector(const PreprocessRequest& request,
                     const PreprocessResult& preprocessed,
                     const SyntaxTree& tree,
                     const SemanticModel& model,
                     ParameterBindings& outBindings) noexcept
        : mRequest(request), mPreprocessed(preprocessed), mTree(tree), mModel(model), mBindings(outBindings)
    {
    }

    [[nodiscard]] bool Run() noexcept
    {
        for (usize index = 0; index < mTree.Nodes.GetSize() && mIsOutOfMemory == false; ++index)
        {
            const uint32 node = static_cast<uint32>(index);
            switch (mTree.Nodes[node].Kind)
            {
                case SyntaxKind::Parameter:
                    addOccurrence(ParameterUse::Declaration, node, getSymbol(node));
                    break;
                case SyntaxKind::Name:
                    addOccurrence(ParameterUse::Reference, node, getSymbol(node));
                    break;
                case SyntaxKind::CallExpression:
                    addArguments(node);
                    break;
                default:
                    break;
            }
        }
        return mIsOutOfMemory == false;
    }

private:
    [[nodiscard]] static bool isInside(const Specialization& specialization, uint32 node) noexcept
    {
        return node >= specialization.FirstNode && node - specialization.FirstNode < specialization.NodeCount;
    }

    /// The per-node fact of `node`: the model's own, else that of the first specialization with one.
    // NOLINTBEGIN(bugprone-easily-swappable-parameters): the general facts, then the specialized ones.
    [[nodiscard]] uint32
    getFact(const Array<uint32>& facts, const Array<uint32>& specializedFacts, uint32 node) const noexcept
    {
        if (facts[node] != NO_SYMBOL)
        {
            return facts[node];
        }
        for (const Specialization& specialization : mModel.Specializations)
        {
            const usize fact = static_cast<usize>(specialization.FirstFact) + (node - specialization.FirstNode);
            if (isInside(specialization, node) == true && fact < specializedFacts.GetSize() &&
                specializedFacts[fact] != NO_SYMBOL)
            {
                return specializedFacts[fact];
            }
        }
        return NO_SYMBOL;
    }
    // NOLINTEND(bugprone-easily-swappable-parameters)

    /// The symbol `node` declares or refers to. An instance of a specialized template declares its
    /// parameters again at the same syntax nodes; the template's own symbols stand for them.
    [[nodiscard]] uint32 getSymbol(uint32 node) const noexcept
    {
        return getDeclared(getFact(mModel.NodeSymbols, mModel.SpecializedNodeSymbols, node));
    }

    [[nodiscard]] uint32 getDeclared(uint32 symbol) const noexcept
    {
        if (symbol >= mModel.Symbols.GetSize() || mModel.Symbols[symbol].Kind != SymbolKind::Parameter)
        {
            return symbol;
        }
        const uint32 declaration = mModel.Symbols[symbol].Declaration;
        const uint32 declared =
            declaration < mModel.NodeSymbols.GetSize() ? mModel.NodeSymbols[declaration] : NO_SYMBOL;
        return declared == NO_SYMBOL ? symbol : declared;
    }

    [[nodiscard]] CallKind getCallKind(uint32 node) const noexcept
    {
        if (mModel.NodeCallKinds[node] != CallKind::None)
        {
            return mModel.NodeCallKinds[node];
        }
        for (const Specialization& specialization : mModel.Specializations)
        {
            const usize fact = static_cast<usize>(specialization.FirstFact) + (node - specialization.FirstNode);
            if (isInside(specialization, node) == true && fact < mModel.SpecializedNodeCallKinds.GetSize() &&
                mModel.SpecializedNodeCallKinds[fact] != CallKind::None)
            {
                return mModel.SpecializedNodeCallKinds[fact];
            }
        }
        return CallKind::None;
    }

    [[nodiscard]] std::string_view spell(uint32 token) const noexcept
    {
        return SpellToken(mRequest, mPreprocessed, token);
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the first token of a range, then the last.
    [[nodiscard]] SourceSpan makeSpan(uint32 first, uint32 last) const noexcept
    {
        return MakeSpan(mRequest, mPreprocessed, first, last);
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the use site, then what it names.
    void addOccurrence(ParameterUse use, uint32 node, uint32 symbol) noexcept
    {
        const uint32 token = mTree.Nodes[node].Token;
        if (symbol >= mModel.Symbols.GetSize() || mModel.Symbols[symbol].Kind != SymbolKind::Parameter ||
            token == NO_TOKEN)
        {
            return;
        }
        ParameterOccurrence occurrence;
        occurrence.Use = use;
        occurrence.Parameter = symbol;
        occurrence.Node = node;
        occurrence.Name = makeSpan(token, token);
        if (mBindings.Occurrences.TryAdd(occurrence) == false)
        {
            mIsOutOfMemory = true;
        }
    }

    void addArguments(uint32 call) noexcept
    {
        const CallKind kind = getCallKind(call);
        const uint32 function = getSymbol(call);
        const uint32 callee = mTree.Nodes[call].FirstChild;
        const bool isDeclared = kind == CallKind::Function || kind == CallKind::Method;
        if (callee == NO_NODE || function == NO_SYMBOL || (isDeclared == false && kind != CallKind::Atomic))
        {
            return;
        }
        for (uint32 argument = mTree.Nodes[callee].NextSibling; argument != NO_NODE && mIsOutOfMemory == false;
             argument = mTree.Nodes[argument].NextSibling)
        {
            ResolvedArgument resolved;
            resolved.Call = call;
            resolved.Argument = argument;
            resolved.Position = getFact(mModel.NodeParameters, mModel.SpecializedNodeParameters, argument);
            const bool isBound = isDeclared == true ? bindDeclared(function, resolved) : bindBuiltIn(callee, resolved);
            if (isBound == false)
            {
                continue;
            }
            addSpans(resolved);
            if (mBindings.Arguments.TryAdd(resolved) == false)
            {
                mIsOutOfMemory = true;
            }
            if (resolved.Binding != ArgumentBinding::Positional)
            {
                addOccurrence(ParameterUse::Label, argument, resolved.Parameter);
            }
        }
    }

    [[nodiscard]] bool bindDeclared(uint32 function, ResolvedArgument& inoutArgument) const noexcept
    {
        if (function >= mModel.Symbols.GetSize() || mModel.Symbols[function].Kind != SymbolKind::Function ||
            inoutArgument.Position >= mModel.Symbols[function].MemberCount)
        {
            return false;
        }
        const uint32 member = mModel.Symbols[function].FirstMember + inoutArgument.Position;
        inoutArgument.Parameter = getDeclared(mModel.Members[member]);
        const Symbol& parameter = mModel.Symbols[inoutArgument.Parameter];
        inoutArgument.Name = spell(parameter.NameToken);
        inoutArgument.Direction = parameter.Direction;
        return true;
    }

    [[nodiscard]] bool bindBuiltIn(uint32 callee, ResolvedArgument& inoutArgument) const noexcept
    {
        BuiltInParameter parameter;
        if (GetBuiltInParameter(spell(mTree.Nodes[callee].Token), inoutArgument.Position, parameter) == false)
        {
            return false;
        }
        inoutArgument.Name = parameter.Name;
        inoutArgument.Direction = parameter.Direction;
        return true;
    }

    void addSpans(ResolvedArgument& inoutArgument) const noexcept
    {
        const SyntaxNode& syntax = mTree.Nodes[inoutArgument.Argument];
        const SyntaxNode& value = mTree.Nodes[syntax.FirstChild];
        inoutArgument.Binding = syntax.Binding;
        inoutArgument.Value = makeSpan(value.FirstToken, value.LastToken);
        const bool isMarkable =
            syntax.Binding == ArgumentBinding::Positional || syntax.Binding == ArgumentBinding::Equal;
        if (isMarkable == true && syntax.Direction != ParameterDirection::Unmarked)
        {
            inoutArgument.Mark = makeSpan(value.FirstToken - 1, value.FirstToken - 1);
        }
        if (syntax.Binding != ArgumentBinding::Positional)
        {
            inoutArgument.Label = makeSpan(syntax.Token, syntax.Token);
            inoutArgument.Operator = makeSpan(syntax.Token + 1, syntax.Token + 1);
        }
    }

    const PreprocessRequest& mRequest;
    const PreprocessResult& mPreprocessed;
    const SyntaxTree& mTree;
    const SemanticModel& mModel;
    ParameterBindings& mBindings;
    bool mIsOutOfMemory = false;
};
} // namespace

bool DescribeParameter(const PreprocessRequest& request,
                       const PreprocessResult& preprocessed,
                       const SyntaxTree& tree,
                       const SemanticModel& model,
                       uint32 parameter,
                       DeclaredParameter& outParameter) noexcept
{
    if (parameter >= model.Symbols.GetSize() || model.Symbols[parameter].Kind != SymbolKind::Parameter ||
        model.Symbols[parameter].Declaration >= tree.Nodes.GetSize())
    {
        return false;
    }
    const Symbol& declared = model.Symbols[parameter];
    DeclaredParameter described;
    described.Name = SpellToken(request, preprocessed, declared.NameToken);
    described.Direction = declared.Direction;
    described.IsRequired = declared.HasDefault == false;
    if (declared.HasDefault == true || declared.HasEntryValue == true)
    {
        // The initializer is the declaration's last child.
        for (uint32 child = tree.Nodes[declared.Declaration].FirstChild; child != NO_NODE;
             child = tree.Nodes[child].NextSibling)
        {
            described.InitializerNode = child;
        }
        const SyntaxNode& initializer = tree.Nodes[described.InitializerNode];
        described.Initializer = MakeSpan(request, preprocessed, initializer.FirstToken, initializer.LastToken);
    }
    outParameter = described;
    return true;
}

bool GetBuiltInParameter(std::string_view function, uint32 position, BuiltInParameter& outParameter) noexcept
{
    for (const internal::IntrinsicSpelling& intrinsic : internal::INTRINSICS)
    {
        if (intrinsic.Name != function)
        {
            continue;
        }
        const internal::AtomicOriginal original = internal::GetAtomicOriginal(intrinsic.Family);
        const uint32 leading = internal::GetAtomicArgumentCount(intrinsic.Family, false);
        const uint32 count =
            internal::GetAtomicArgumentCount(intrinsic.Family, original != internal::AtomicOriginal::None);
        if (internal::IsAtomicFamily(intrinsic.Family) == false || position >= count)
        {
            return false;
        }
        outParameter.Name = internal::GetAtomicArgumentName(intrinsic.Family, position);
        outParameter.Direction = position == leading ? ParameterDirection::Out : ParameterDirection::In;
        outParameter.IsOptional = position == leading && original == internal::AtomicOriginal::Optional;
        return true;
    }
    return false;
}

Status CollectParameterBindings(const PreprocessRequest& request,
                                const PreprocessResult& preprocessed,
                                const SyntaxTree& tree,
                                const SemanticModel& model,
                                ParameterBindings& outBindings) noexcept
{
    outBindings.Occurrences.Clear();
    outBindings.Arguments.Clear();
    const usize count = tree.Nodes.GetSize();
    if (model.NodeSymbols.GetSize() != count || model.NodeParameters.GetSize() != count ||
        model.NodeCallKinds.GetSize() != count)
    {
        return Status::InvalidRequest;
    }
    BindingCollector collector(request, preprocessed, tree, model, outBindings);
    if (collector.Run() == false)
    {
        outBindings.Occurrences.Clear();
        outBindings.Arguments.Clear();
        return Status::OutOfMemory;
    }
    return Status::Ready;
}
} // namespace ludus::tooling::shader_language
